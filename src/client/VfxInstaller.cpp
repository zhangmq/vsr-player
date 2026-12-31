#include "VfxInstaller.h"

#include "Log.h"

#include <archive.h>
#include <archive_entry.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QSharedPointer>
#include <QSslSocket>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>

namespace {

// Keep these values in sync with scripts/install.sh. The runtime is pinned and
// its SHA-256 is verified before a single byte is installed. Upgrading VFX is
// an explicit change to both sites.
constexpr char kWheelVersion[] = "0.2.1.0";
constexpr char kWheelFile[] =
    "nvidia_vfx-0.2.1.0-cp312-abi3-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl";
constexpr char kWheelSha256[] =
    "ade6f9191d43cf9d94d9e950cc11e38c3a790788f85b4565df8ceb578baf37e8";
constexpr char kIndexUrl[] = "https://pypi.nvidia.com/nvidia-vfx/";
constexpr char kPypiJsonUrl[] =
    "https://pypi.org/pypi/nvidia-vfx/0.2.1.0/json";
constexpr char kLicenseUrl[] =
    "https://www.nvidia.com/en-us/agreements/enterprise-software/"
    "nvidia-software-license-agreement/";
constexpr char kVersionFileName[] = "VSR-VFX-WHEEL";

const char *const kRequiredLibs[] = {
    "libNVCVImage.so",
    "libVideoFXLocal.so",
    "libnvVFXVideoSuperRes.so",
    "libnvVFXTrueHDR.so",
    "libnvngxruntime.so",
};

// Unversioned names the VFX SDK loads by name; the wheel only ships the
// versioned files, exactly like scripts/install.sh's symlink pass.
const char *const kSymlinkBases[] = {
    "libnppc", "libnppial", "libnppicc", "libnppidei", "libnppig",
    "libnppif", "libnppim", "libnppist", "libnppitc", "libcudnn",
    "libnvidia-ngx-vsr", "libnvidia-ngx-truehdr",
};

constexpr qint64 kCopyChunk = 1024 * 1024;

struct InstallOutcome {
    bool ok = false;
    QString error;
};

bool fileHasData(const QString &path) {
    const QFileInfo fi(path);
    return fi.isFile() && fi.size() > 0;
}

QString errnoText(int e) {
    return QString::fromLocal8Bit(std::strerror(e));
}

QNetworkRequest makeRequest(const QUrl &url) {
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QByteArrayLiteral("vsr-player"));
    return req;
}

bool atomicWriteFile(const QString &path, const QByteArray &data, QString *error) {
    if (path.isEmpty()) {
        if (error) *error = QStringLiteral("empty destination path");
        return false;
    }
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error) *error = QStringLiteral("could not create directory for %1").arg(path);
        return false;
    }
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error) *error = out.errorString();
        return false;
    }
    if (out.write(data) != data.size()) {
        if (error) *error = out.errorString();
        out.cancelWriting();
        return false;
    }
    if (!out.commit()) {
        if (error) *error = out.errorString();
        return false;
    }
    return true;
}

bool atomicCopyFile(const QString &srcPath, const QString &dstDir, QString *error,
                    const std::atomic<bool> *cancel = nullptr) {
    const QFileInfo fi(srcPath);
    if (!fi.isFile()) {
        if (error) *error = QStringLiteral("not a regular file: %1").arg(srcPath);
        return false;
    }
    if (!QDir().mkpath(dstDir)) {
        if (error) *error = QStringLiteral("could not create directory %1").arg(dstDir);
        return false;
    }
    const QString dst = QDir(dstDir).filePath(fi.fileName());
    QFile in(srcPath);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error) *error = in.errorString();
        return false;
    }
    QSaveFile out(dst);
    if (!out.open(QIODevice::WriteOnly)) {
        if (error) *error = out.errorString();
        return false;
    }
    while (!in.atEnd()) {
        if (cancel && cancel->load()) {
            if (error) *error = QStringLiteral("cancelled");
            out.cancelWriting();
            return false;
        }
        const QByteArray chunk = in.read(kCopyChunk);
        if (chunk.isEmpty()) {
            if (in.error() != QFileDevice::NoError) {
                if (error) *error = in.errorString();
                out.cancelWriting();
                return false;
            }
            break;
        }
        if (out.write(chunk) != chunk.size()) {
            if (error) *error = out.errorString();
            out.cancelWriting();
            return false;
        }
    }
    if (!out.commit()) {
        if (error) *error = out.errorString();
        return false;
    }
    // Shared libraries only need read access. Install 0644 like the tarball
    // installer (no execute bit on the NVIDIA .so files).
    QFile::setPermissions(dst, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                   QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return true;
}

bool atomicSymlink(const QString &linkPath, const QString &target, QString *error) {
    const QByteArray link = QFile::encodeName(linkPath);
    const QByteArray targetBytes = QFile::encodeName(target);
    const QByteArray tmp = QFile::encodeName(linkPath + QStringLiteral(".tmp-") +
                                             QString::number(::getpid()));
    ::unlink(tmp.constData());
    if (::symlink(targetBytes.constData(), tmp.constData()) != 0) {
        if (error) *error = errnoText(errno);
        return false;
    }
    if (::rename(tmp.constData(), link.constData()) != 0) {
        const int e = errno;
        ::unlink(tmp.constData());
        if (error) *error = errnoText(e);
        return false;
    }
    return true;
}

bool mapWheelEntry(const QByteArray &raw, QString *destRel) {
    const QString name = QString::fromUtf8(raw);
    QString rest;

    static const QLatin1String libsPrefix("nvvfx/libs/");
    static const QLatin1String siblingPrefix("nvidia_vfx.libs/");
    static const QLatin1String licMarker(".dist-info/licenses/packaging/");

    if (name.startsWith(libsPrefix)) {
        rest = name.mid(libsPrefix.size());
        if (!rest.contains(QLatin1String(".so"))) return false;
        if (rest.isEmpty() || rest.contains(QLatin1Char('/')) ||
            rest.contains(QLatin1Char('\\')) || rest == QLatin1String(".") ||
            rest == QLatin1String(".."))
            return false;
        *destRel = QStringLiteral("libs/") + rest;
        return true;
    }
    if (name.startsWith(siblingPrefix)) {
        rest = name.mid(siblingPrefix.size());
        if (!rest.contains(QLatin1String(".so"))) return false;
        if (rest.isEmpty() || rest.contains(QLatin1Char('/')) ||
            rest.contains(QLatin1Char('\\')) || rest == QLatin1String(".") ||
            rest == QLatin1String(".."))
            return false;
        *destRel = QStringLiteral("libs_other/") + rest;
        return true;
    }
    const int idx = name.indexOf(licMarker);
    if (idx >= 0) {
        rest = name.mid(idx + licMarker.size());
        if (rest.isEmpty() || rest.contains(QLatin1Char('/')) ||
            rest.contains(QLatin1Char('\\')) || rest == QLatin1String(".") ||
            rest == QLatin1String(".."))
            return false;
        *destRel = QStringLiteral("licenses/") + rest;
        return true;
    }
    return false;
}

/// Extract only the runtime libraries and NVIDIA license files from the wheel.
/// The archive is SHA-256-pinned by the caller, but still never extract paths
/// that could escape the temporary directory.
bool extractSelectedArchive(const QString &wheelPath, const QString &tmpRoot,
                            QString *error) {
    const QDir tmpDir(tmpRoot);
    if (!tmpDir.mkpath(QStringLiteral("libs")) ||
        !tmpDir.mkpath(QStringLiteral("libs_other")) ||
        !tmpDir.mkpath(QStringLiteral("licenses"))) {
        if (error) *error = QStringLiteral("could not create extraction directories");
        return false;
    }

    archive *a = archive_read_new();
    archive *disk = nullptr;
    bool ok = false;
    do {
        if (!a) {
            if (error) *error = QStringLiteral("could not allocate archive reader");
            break;
        }
        archive_read_support_filter_all(a);
        archive_read_support_format_zip(a);
        const QByteArray wheelName = QFile::encodeName(wheelPath);
        if (archive_read_open_filename(a, wheelName.constData(), 10240) != ARCHIVE_OK) {
            if (error)
                *error = QStringLiteral("could not open VFX archive: %1")
                             .arg(QString::fromLocal8Bit(archive_error_string(a)));
            break;
        }
        disk = archive_write_disk_new();
        if (!disk) {
            if (error) *error = QStringLiteral("could not allocate archive writer");
            break;
        }
        archive_write_disk_set_options(
            disk, ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_SECURE_NODOTDOT |
                      ARCHIVE_EXTRACT_SECURE_SYMLINKS);

        archive_entry *entry = nullptr;
        int r = ARCHIVE_OK;
        while ((r = archive_read_next_header(a, &entry)) == ARCHIVE_OK) {
            const char *rawName = archive_entry_pathname(entry);
            QString rel;
            if (!rawName || !mapWheelEntry(QByteArray(rawName), &rel)) {
                archive_read_data_skip(a);
                continue;
            }
            const auto type = archive_entry_filetype(entry);
            if (type != AE_IFREG && type != AE_IFLNK) {
                archive_read_data_skip(a);
                continue;
            }
            const QString dest = tmpDir.filePath(rel);
            const QByteArray destBytes = QFile::encodeName(dest);
            archive_entry_set_pathname(entry, destBytes.constData());
            if (archive_write_header(disk, entry) != ARCHIVE_OK) {
                if (error)
                    *error = QStringLiteral("archive header failed: %1")
                                 .arg(QString::fromLocal8Bit(archive_error_string(disk)));
                break;
            }
            const void *buff = nullptr;
            size_t size = 0;
            la_int64_t offset = 0;
            int rr = ARCHIVE_OK;
            while ((rr = archive_read_data_block(a, &buff, &size, &offset)) == ARCHIVE_OK) {
                if (archive_write_data_block(disk, buff, size, offset) != ARCHIVE_OK) {
                    if (error)
                        *error = QStringLiteral("archive write failed: %1")
                                     .arg(QString::fromLocal8Bit(archive_error_string(disk)));
                    rr = ARCHIVE_FATAL;
                    break;
                }
            }
            if (rr != ARCHIVE_EOF) {
                if (error)
                    *error = QStringLiteral("archive read failed: %1")
                                 .arg(QString::fromLocal8Bit(archive_error_string(a)));
                break;
            }
            if (archive_write_finish_entry(disk) != ARCHIVE_OK) {
                if (error)
                    *error = QStringLiteral("archive finish failed: %1")
                                 .arg(QString::fromLocal8Bit(archive_error_string(disk)));
                break;
            }
        }
        if (r != ARCHIVE_EOF) {
            if (error && error->isEmpty())
                *error = QStringLiteral("archive iteration failed: %1")
                             .arg(QString::fromLocal8Bit(archive_error_string(a)));
            break;
        }
        ok = true;
    } while (false);

    if (disk) {
        if (ok && archive_write_close(disk) != ARCHIVE_OK) {
            if (error) *error = QStringLiteral("archive close failed");
            ok = false;
        }
        archive_write_free(disk);
    }
    if (a) {
        archive_read_free(a);
    }
    return ok;
}

InstallOutcome installRuntime(const QString &wheelPath, const QString &libDir,
                              const QString &siblingDir, const QString &licenseDir,
                              const QString &cacheDir,
                              const std::atomic<bool> *cancel) {
    auto fail = [&](const QString &message) {
        QFile::remove(wheelPath);
        return InstallOutcome{false, message};
    };
    auto cancelled = [&]() { return cancel && cancel->load(); };

    if (wheelPath.isEmpty()) return fail(QStringLiteral("missing wheel path"));
    if (!QDir().mkpath(cacheDir)) {
        return fail(QStringLiteral("could not create cache directory"));
    }
    QTemporaryDir tmp(QDir(cacheDir).filePath(QStringLiteral("vfx-extract-XXXXXX")));
    if (!tmp.isValid()) {
        return fail(QStringLiteral("could not create a temporary extraction directory"));
    }
    QString err;
    if (!extractSelectedArchive(wheelPath, tmp.path(), &err)) {
        return fail(err.isEmpty() ? QStringLiteral("could not extract VFX archive") : err);
    }

    const QDir tmpDir(tmp.path());
    const QString libsSrc = tmpDir.filePath(QStringLiteral("libs"));
    const QString otherSrc = tmpDir.filePath(QStringLiteral("libs_other"));
    const QString licSrc = tmpDir.filePath(QStringLiteral("licenses"));
    const QStringList libs = QDir(libsSrc).entryList(QDir::Files);
    if (libs.size() < 10) {
        return fail(QStringLiteral("VFX archive produced too few runtime libraries (%1)")
                        .arg(libs.size()));
    }
    for (const char *req : kRequiredLibs) {
        if (!libs.contains(QString::fromLatin1(req))) {
            return fail(QStringLiteral("VFX archive is missing %1").arg(QString::fromLatin1(req)));
        }
    }

    if (!QDir().mkpath(libDir) || !QDir().mkpath(siblingDir) ||
        !QDir().mkpath(licenseDir)) {
        return fail(QStringLiteral("could not create VFX installation directories"));
    }

    for (const QString &name : libs) {
        if (cancelled()) return fail(QStringLiteral("cancelled"));
        if (!atomicCopyFile(QDir(libsSrc).filePath(name), libDir, &err, cancel)) {
            return fail(QStringLiteral("could not install %1: %2").arg(name, err));
        }
    }

    const QStringList other = QDir(otherSrc).entryList(QDir::Files);
    if (other.isEmpty()) {
        return fail(QStringLiteral("VFX archive is missing nvidia_vfx.libs"));
    }
    for (const QString &name : other) {
        if (cancelled()) return fail(QStringLiteral("cancelled"));
        if (!atomicCopyFile(QDir(otherSrc).filePath(name), siblingDir, &err, cancel)) {
            return fail(QStringLiteral("could not install %1: %2").arg(name, err));
        }
    }

    const QStringList licenses = QDir(licSrc).entryList(QDir::Files);
    if (licenses.isEmpty()) {
        return fail(QStringLiteral("VFX archive is missing NVIDIA license texts"));
    }
    for (const QString &name : licenses) {
        if (!atomicCopyFile(QDir(licSrc).filePath(name), licenseDir, &err)) {
            return fail(QStringLiteral("could not install license %1: %2").arg(name, err));
        }
    }

    for (const char *base : kSymlinkBases) {
        const QString prefix = QString::fromLatin1(base) + QStringLiteral(".so.");
        const QStringList matches =
            QDir(libsSrc).entryList(QStringList() << (prefix + QStringLiteral("*")),
                                    QDir::Files, QDir::Name);
        if (matches.isEmpty()) continue;
        const QString target = QString::fromLatin1(base) + QStringLiteral(".so");
        if (!atomicSymlink(QDir(libDir).filePath(target), matches.first(), &err)) {
            return fail(QStringLiteral("could not create symlink %1: %2").arg(target, err));
        }
    }

    for (const char *req : kRequiredLibs) {
        if (!QFileInfo(QDir(libDir).filePath(QString::fromLatin1(req))).isFile()) {
            return fail(QStringLiteral("installed VFX runtime is missing %1")
                            .arg(QString::fromLatin1(req)));
        }
    }
    if (QDir(siblingDir).entryList(QStringList() << QStringLiteral("libcudart-*.so.*"),
                                   QDir::Files)
            .isEmpty()) {
        return fail(QStringLiteral("installed VFX runtime is missing libcudart sibling"));
    }

    if (!atomicWriteFile(QDir(libDir).filePath(QString::fromLatin1(kVersionFileName)),
                         QByteArray(kWheelVersion) + QByteArrayLiteral("\n"), &err)) {
        return fail(QStringLiteral("could not write VFX version marker: %1").arg(err));
    }

    QFile::remove(wheelPath);
    return InstallOutcome{true, QString()};
}

}  // namespace

VfxInstaller::VfxInstaller(bool aiAvailable, int computeMajor, int computeMinor,
                           QObject *parent)
    : QObject(parent),
      aiAvailable_(aiAvailable),
      computeKnown_(computeMajor > 0),
      computeMajor_(computeMajor),
      computeMinor_(computeMinor) {
    home_ = qEnvironmentVariable("HOME");
    if (!home_.isEmpty()) {
        home_ = QDir::cleanPath(home_);
        libDir_ = QDir(home_).filePath(QStringLiteral(".local/lib/vsr-player"));
        siblingDir_ = QDir(home_).filePath(QStringLiteral(".local/nvidia_vfx.libs"));
        licenseDir_ =
            QDir(home_).filePath(QStringLiteral(".local/share/vsr-player/licenses/nvidia-vfx"));
        cacheDir_ = QDir(home_).filePath(QStringLiteral(".cache/vsr-player"));
    }
    {
        QSettings settings(QStringLiteral("vsr-player"), QStringLiteral("vsr-player"));
        skipStartupPrompt_ =
            settings.value(QStringLiteral("vfxSkipStartupPrompt"), false).toBool();
    }
    readDriverVersion();
    refreshStatus();
    network_ = new QNetworkAccessManager(this);
}

VfxInstaller::~VfxInstaller() {
    if (reply_) {
        disconnect(reply_, nullptr, this, nullptr);
        reply_->abort();
        reply_->deleteLater();
        reply_ = nullptr;
    }
    if (saveFile_) {
        if (saveFile_->isOpen()) saveFile_->cancelWriting();
        saveFile_.reset();
    }
    if (installThread_) {
        cancelInstall_.store(true);
        disconnect(installThread_, nullptr, this, nullptr);
        installThread_->wait();
        delete installThread_;
        installThread_ = nullptr;
    }
    if (!downloadPath_.isEmpty()) QFile::remove(downloadPath_);
}

bool VfxInstaller::busy() const {
    return taskState_ == QLatin1String("downloading") ||
           taskState_ == QLatin1String("verifying") ||
           taskState_ == QLatin1String("installing");
}

QString VfxInstaller::licenseUrl() const {
    return QString::fromLatin1(kLicenseUrl);
}

QString VfxInstaller::runtimeVersion() const {
    return QString::fromLatin1(kWheelVersion);
}

void VfxInstaller::readDriverVersion() {
    driverKnown_ = false;
    driverMajor_ = 0;
    driverMinor_ = 0;
    driverVersion_.clear();

    QFile f(QStringLiteral("/proc/driver/nvidia/version"));
    if (!f.open(QIODevice::ReadOnly)) return;
    const QString line = QString::fromLatin1(f.readLine());
    static const QRegularExpression re(QStringLiteral(R"((\d{3})\.(\d{1,3})(?:\.\d+)?)"));
    const auto match = re.match(line);
    if (!match.hasMatch()) return;
    driverMajor_ = match.captured(1).toInt();
    driverMinor_ = match.captured(2).toInt();
    driverVersion_ = match.captured(0);
    driverKnown_ = true;
}

bool VfxInstaller::driverVersionSupported() const {
    if (!driverKnown_) return true;  // unknown: do not block on a procfs read
    // NVIDIA VFX 0.2.1.0 README: Linux driver 570.190+, 580.82+, or 590.44+.
    // Newer branches are accepted; branch minima above are checked explicitly.
    if (driverMajor_ > 590) return true;
    if (driverMajor_ == 590) return driverMinor_ >= 44;
    if (driverMajor_ == 580) return driverMinor_ >= 82;
    if (driverMajor_ == 570) return driverMinor_ >= 190;
    return driverMajor_ > 570;  // feature branches between 570 and 580
}

bool VfxInstaller::runtimeFilesPresent() const {
    if (home_.isEmpty()) return false;
    for (const char *lib : kRequiredLibs) {
        if (!QFileInfo(QDir(libDir_).filePath(QString::fromLatin1(lib))).isFile())
            return false;
    }
    return !QDir(siblingDir_)
                .entryList(QStringList() << QStringLiteral("libcudart-*.so.*"),
                           QDir::Files)
                .isEmpty();
}

bool VfxInstaller::systemTrustStorePresent() const {
    if (!QSslSocket::supportsSsl()) return false;
    const QString envFile = qEnvironmentVariable("SSL_CERT_FILE");
    if (!envFile.isEmpty() && fileHasData(envFile)) return true;
    const QString envDir = qEnvironmentVariable("SSL_CERT_DIR");
    if (!envDir.isEmpty()) {
        const QDir d(envDir);
        if (d.exists() &&
            !d.entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty())
            return true;
    }
    static const char *const kPaths[] = {
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/pki/tls/cert.pem",
        "/etc/ssl/cert.pem",
    };
    for (const char *p : kPaths) {
        if (fileHasData(QString::fromLatin1(p))) return true;
    }
    return false;
}

void VfxInstaller::refreshStatus() {
    const bool installed = runtimeFilesPresent();
    const bool trust = systemTrustStorePresent();
    bool hw = false;
    QString perr;

    if (aiAvailable_) {
        if (computeKnown_ &&
            (computeMajor_ < 7 || (computeMajor_ == 7 && computeMinor_ < 5))) {
            perr = tr("NVIDIA VFX requires a Turing or newer GPU.");
        } else if (driverKnown_ && !driverVersionSupported()) {
            perr = tr("NVIDIA driver %1 does not meet the VFX SDK requirement "
                      "(570.190+, 580.82+, or 590.44+).")
                       .arg(driverVersion_);
        } else {
            hw = true;
            if (!trust) {
                perr = tr("System CA certificates or OpenSSL/TLS support are unavailable. "
                          "Install the ca-certificates package, then try again.");
            }
        }
    }

    const bool changed = installed != runtimeInstalled_ || hw != hardwareSupported_ ||
                         trust != trustStoreAvailable_ || perr != preflightError_;
    runtimeInstalled_ = installed;
    hardwareSupported_ = hw;
    trustStoreAvailable_ = trust;
    preflightError_ = perr;
    if (changed) emit statusChanged();
}

void VfxInstaller::checkAtStartup() {
    refreshStatus();
    MLOG_INFO("vfx-install: startup check runtime=%s hardware=%s driver=%s trust_store=%s",
              runtimeInstalled_ ? "yes" : "no", hardwareSupported_ ? "yes" : "no",
              driverKnown_ ? driverVersion_.toUtf8().constData() : "unknown",
              trustStoreAvailable_ ? "yes" : "no");
    if (qEnvironmentVariableIsSet("VSR_SKIP_VFX_PROMPT")) {
        MLOG_INFO("vfx-install: startup prompt skipped by VSR_SKIP_VFX_PROMPT");
        return;
    }
    if (promptedThisRun_) return;
    if (home_.isEmpty() || runtimeInstalled_ || !hardwareSupported_) return;
    if (skipStartupPrompt_) {
        MLOG_INFO("vfx-install: startup prompt disabled by preference");
        return;
    }
    promptedThisRun_ = true;
    MLOG_INFO("vfx-install: runtime missing; requesting startup prompt");
    emit promptRequested();
}

void VfxInstaller::startDownload() {
    if (busy()) return;
    refreshStatus();
    if (runtimeInstalled_) {
        errorString_.clear();
        emit errorStringChanged();
        setTaskState(QStringLiteral("done"));
        return;
    }
    if (home_.isEmpty()) {
        failTask(tr("HOME is not set; the user VFX runtime cannot be installed."));
        return;
    }
    if (!hardwareSupported_) {
        failTask(preflightError_.isEmpty()
                     ? tr("VFX is not supported on this GPU or driver.")
                     : preflightError_);
        return;
    }
    if (!trustStoreAvailable_) {
        failTask(preflightError_.isEmpty()
                     ? tr("The system certificate store is not available.")
                     : preflightError_);
        return;
    }
    if (!QDir().mkpath(cacheDir_)) {
        failTask(tr("Could not create the VFX download cache directory."));
        return;
    }

    downloadPath_ = QDir(cacheDir_).filePath(QString::fromLatin1(kWheelFile));
    cancelled_ = false;
    writeFailed_ = false;
    writeError_.clear();
    receivedBytes_ = 0;
    totalBytes_ = 0;
    progress_ = 0.0;
    emit progressChanged();
    errorString_.clear();
    emit errorStringChanged();
    lookupStage_ = LookupStage::Index;
    setTaskState(QStringLiteral("downloading"));
    MLOG_INFO("vfx-install: starting download (pinned nvidia-vfx %s)", kWheelVersion);
    fetchIndex();
}

void VfxInstaller::cancelDownload() {
    if (reply_) {
        cancelled_ = true;
        reply_->abort();
        return;
    }
    if (installThread_) {
        cancelInstall_.store(true);
        return;
    }
    if (taskState_ == QLatin1String("downloading") ||
        taskState_ == QLatin1String("verifying") ||
        taskState_ == QLatin1String("installing")) {
        resetTaskToIdle();
    }
}

void VfxInstaller::setSkipStartupPrompt(bool suppress) {
    if (skipStartupPrompt_ == suppress) return;
    skipStartupPrompt_ = suppress;
    QSettings settings(QStringLiteral("vsr-player"), QStringLiteral("vsr-player"));
    settings.setValue(QStringLiteral("vfxSkipStartupPrompt"), suppress);
    MLOG_INFO("vfx-install: startup prompt preference %s", suppress ? "off" : "on");
    emit skipStartupPromptChanged();
}

void VfxInstaller::fetchIndex() {
    lookupStage_ = LookupStage::Index;
    reply_ = network_->get(makeRequest(QUrl(QString::fromLatin1(kIndexUrl))));
    connect(reply_, &QNetworkReply::finished, this, &VfxInstaller::onReplyFinished);
    MLOG_INFO("vfx-install: looking up NVIDIA index");
}

void VfxInstaller::fetchJson() {
    lookupStage_ = LookupStage::Json;
    reply_ = network_->get(makeRequest(QUrl(QString::fromLatin1(kPypiJsonUrl))));
    connect(reply_, &QNetworkReply::finished, this, &VfxInstaller::onReplyFinished);
    MLOG_INFO("vfx-install: falling back to PyPI metadata");
}

void VfxInstaller::startWheelDownload(const QUrl &url) {
    if (!url.isValid() || url.scheme() != QLatin1String("https")) {
        failTask(tr("The NVIDIA VFX download URL is invalid or not HTTPS."));
        return;
    }
    saveFile_ = std::make_unique<QSaveFile>(downloadPath_);
    if (!saveFile_->open(QIODevice::WriteOnly)) {
        const QString e = saveFile_->errorString();
        saveFile_.reset();
        failTask(tr("Could not create the download file: %1").arg(e));
        return;
    }
    hash_.reset();
    receivedBytes_ = 0;
    totalBytes_ = 0;
    progress_ = 0.0;
    emit progressChanged();
    lookupStage_ = LookupStage::Wheel;
    MLOG_INFO("vfx-install: downloading %s", url.toString().toUtf8().constData());
    reply_ = network_->get(makeRequest(url));
    connect(reply_, &QNetworkReply::readyRead, this, &VfxInstaller::onDownloadReadyRead);
    connect(reply_, &QNetworkReply::downloadProgress, this,
            &VfxInstaller::onDownloadProgress);
    connect(reply_, &QNetworkReply::finished, this, &VfxInstaller::onReplyFinished);
}

void VfxInstaller::onDownloadReadyRead() {
    if (!reply_ || !saveFile_ || writeFailed_) return;
    const QByteArray chunk = reply_->readAll();
    if (chunk.isEmpty()) return;
    if (saveFile_->write(chunk) != chunk.size()) {
        writeFailed_ = true;
        writeError_ = saveFile_->errorString();
        reply_->abort();
        return;
    }
    hash_.addData(chunk);
}

void VfxInstaller::onDownloadProgress(qint64 received, qint64 total) {
    receivedBytes_ = received;
    totalBytes_ = total;
    double p = 0.0;
    if (total > 0) {
        p = static_cast<double>(received) / static_cast<double>(total);
        if (p < 0.0) p = 0.0;
        if (p > 1.0) p = 1.0;
    }
    if (p != progress_) {
        progress_ = p;
        emit progressChanged();
    }
}

void VfxInstaller::onReplyFinished() {
    QNetworkReply *r = reply_;
    if (!r) return;
    reply_ = nullptr;
    const LookupStage stage = lookupStage_;
    const bool wasCancelled = cancelled_;

    if (stage == LookupStage::Wheel) {
        if (saveFile_ && !writeFailed_ && !wasCancelled) {
            const QByteArray tail = r->readAll();
            if (!tail.isEmpty()) {
                if (saveFile_->write(tail) != tail.size()) {
                    writeFailed_ = true;
                    writeError_ = saveFile_->errorString();
                } else {
                    hash_.addData(tail);
                }
            }
        }
        const QNetworkReply::NetworkError netErr = r->error();
        const QString netErrStr = r->errorString();
        r->deleteLater();
        if (wasCancelled) {
            resetTaskToIdle();
            return;
        }
        if (writeFailed_) {
            failTask(tr("Could not save the downloaded VFX runtime: %1").arg(writeError_));
            return;
        }
        if (netErr != QNetworkReply::NoError) {
            failTask(tr("Download failed: %1").arg(netErrStr));
            return;
        }
        finishWheelDownload();
        return;
    }

    const QByteArray data = r->readAll();
    const QNetworkReply::NetworkError netErr = r->error();
    const QString netErrStr = r->errorString();
    r->deleteLater();

    if (wasCancelled) {
        resetTaskToIdle();
        return;
    }

    if (stage == LookupStage::Index) {
        if (netErr == QNetworkReply::NoError &&
            data.contains(QByteArray(kWheelFile))) {
            const QUrl url(QString::fromLatin1(kIndexUrl) + QString::fromLatin1(kWheelFile));
            startWheelDownload(url);
            return;
        }
        MLOG_WARN("vfx-install: NVIDIA index unavailable (%s); trying PyPI metadata",
                  netErr == QNetworkReply::NoError
                      ? "pinned wheel not listed"
                      : netErrStr.toUtf8().constData());
        fetchJson();
        return;
    }

    if (stage == LookupStage::Json) {
        if (netErr != QNetworkReply::NoError) {
            failTask(tr("Could not resolve the NVIDIA VFX download URL: %1").arg(netErrStr));
            return;
        }
        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
            failTask(tr("Could not parse the NVIDIA VFX PyPI metadata."));
            return;
        }
        QString urlString;
        const QJsonArray urls = doc.object().value(QStringLiteral("urls")).toArray();
        for (const QJsonValue &v : urls) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("filename")).toString() ==
                QLatin1String(kWheelFile)) {
                urlString = o.value(QStringLiteral("url")).toString();
                break;
            }
        }
        if (urlString.isEmpty()) {
            failTask(tr("The pinned NVIDIA VFX package was not found in the PyPI metadata."));
            return;
        }
        startWheelDownload(QUrl(urlString));
        return;
    }

    failTask(tr("Internal error: unexpected VFX download state."));
}

void VfxInstaller::finishWheelDownload() {
    if (!saveFile_) {
        failTask(tr("Internal error: download file was lost."));
        return;
    }
    progress_ = 1.0;
    emit progressChanged();
    setTaskState(QStringLiteral("verifying"));

    const QByteArray actual = hash_.result().toHex();
    if (actual != QByteArray(kWheelSha256)) {
        MLOG_WARN("vfx-install: checksum mismatch (expected %s, got %s)",
                  kWheelSha256, actual.constData());
        failTask(tr("The downloaded VFX runtime failed checksum verification."));
        return;
    }
    if (!saveFile_->commit()) {
        const QString e = saveFile_->errorString();
        saveFile_.reset();
        failTask(tr("Could not finalize the downloaded VFX runtime: %1").arg(e));
        return;
    }
    saveFile_.reset();
    lookupStage_ = LookupStage::None;
    setTaskState(QStringLiteral("installing"));
    startInstall();
}

void VfxInstaller::startInstall() {
    if (home_.isEmpty() || downloadPath_.isEmpty() || libDir_.isEmpty()) {
        failTask(tr("VFX installation paths are not available."));
        return;
    }
    if (!QDir().mkpath(cacheDir_)) {
        failTask(tr("Could not create the VFX download cache directory."));
        return;
    }
    cancelInstall_.store(false);
    auto outcome = QSharedPointer<InstallOutcome>::create();
    QThread *t = QThread::create(
        [this, outcome, wheel = downloadPath_, lib = libDir_, sibling = siblingDir_,
         lic = licenseDir_, cache = cacheDir_]() {
            *outcome = installRuntime(wheel, lib, sibling, lic, cache, &cancelInstall_);
        });
    if (!t) {
        failTask(tr("Could not start the VFX installation worker."));
        return;
    }
    installThread_ = t;
    connect(t, &QThread::finished, this, [this, t, outcome]() {
        const bool wasCancelled = cancelInstall_.load();
        if (installThread_ == t) installThread_ = nullptr;
        t->deleteLater();
        onInstallFinished(outcome->ok, wasCancelled, outcome->error);
    });
    t->start();
}

void VfxInstaller::onInstallFinished(bool ok, bool cancelled, const QString &error) {
    if (ok) {
        refreshStatus();
        if (!runtimeInstalled_) {
            failTask(tr("VFX runtime files are missing after installation."));
            return;
        }
        progress_ = 1.0;
        emit progressChanged();
        if (!errorString_.isEmpty()) {
            errorString_.clear();
            emit errorStringChanged();
        }
        setTaskState(QStringLiteral("done"));
        MLOG_INFO("vfx-install: VFX runtime installed (wheel %s)", kWheelVersion);
    } else if (cancelled) {
        resetTaskToIdle();
    } else {
        failTask(tr("VFX runtime installation failed: %1")
                     .arg(error.isEmpty() ? tr("unknown error") : error));
    }
}

void VfxInstaller::failTask(const QString &message) {
    cleanupDownloadFile();
    lookupStage_ = LookupStage::None;
    cancelled_ = false;
    writeFailed_ = false;
    writeError_.clear();
    errorString_ = message;
    emit errorStringChanged();
    MLOG_WARN("vfx-install: %s", message.toUtf8().constData());
    setTaskState(QStringLiteral("failed"));
}

void VfxInstaller::resetTaskToIdle() {
    cleanupDownloadFile();
    lookupStage_ = LookupStage::None;
    cancelled_ = false;
    writeFailed_ = false;
    writeError_.clear();
    cancelInstall_.store(false);
    progress_ = 0.0;
    emit progressChanged();
    errorString_.clear();
    emit errorStringChanged();
    setTaskState(QStringLiteral("idle"));
}

void VfxInstaller::cleanupDownloadFile() {
    if (saveFile_) {
        if (saveFile_->isOpen()) saveFile_->cancelWriting();
        saveFile_.reset();
    }
    if (!downloadPath_.isEmpty()) QFile::remove(downloadPath_);
}

void VfxInstaller::setTaskState(const QString &state) {
    if (taskState_ == state) return;
    taskState_ = state;
    emit taskStateChanged();
}
