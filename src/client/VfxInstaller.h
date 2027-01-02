#pragma once

#include <QCryptographicHash>
#include <QObject>
#include <QString>
#include <QUrl>

#include <atomic>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;
class QSaveFile;
class QThread;

/// Optional NVIDIA Video Effects SDK runtime installer for the GUI.
///
/// The AppImage itself is the ordinary player; VFX (VSR/FRUC/TrueHDR) is a
/// separately downloaded NVIDIA component. This class owns the pre-download
/// checks, the GUI-triggered download, checksum verification, extraction and
/// the final user-level install into the same paths used by scripts/install.sh.
///
/// The pinned artifact/source must stay identical to scripts/install.sh:
/// nvidia-vfx 0.2.1.0 (SDK 1.3.1.0) from pypi.nvidia.com, SHA-256 verified.
class VfxInstaller : public QObject {
    Q_OBJECT

    Q_PROPERTY(bool runtimeInstalled READ runtimeInstalled NOTIFY statusChanged)
    Q_PROPERTY(bool hardwareSupported READ hardwareSupported NOTIFY statusChanged)
    Q_PROPERTY(bool trustStoreAvailable READ trustStoreAvailable NOTIFY statusChanged)
    Q_PROPERTY(QString preflightError READ preflightError NOTIFY statusChanged)
    Q_PROPERTY(QString taskState READ taskState NOTIFY taskStateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY taskStateChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString errorString READ errorString NOTIFY errorStringChanged)
    Q_PROPERTY(QString licenseUrl READ licenseUrl CONSTANT)
    Q_PROPERTY(QString runtimeVersion READ runtimeVersion CONSTANT)
    Q_PROPERTY(bool skipStartupPrompt READ skipStartupPrompt WRITE setSkipStartupPrompt
               NOTIFY skipStartupPromptChanged)

public:
    explicit VfxInstaller(bool aiAvailable, int computeMajor, int computeMinor,
                          QObject *parent = nullptr);
    ~VfxInstaller() override;

    bool runtimeInstalled() const { return runtimeInstalled_; }
    bool hardwareSupported() const { return hardwareSupported_; }
    bool trustStoreAvailable() const { return trustStoreAvailable_; }
    QString preflightError() const { return preflightError_; }
    QString taskState() const { return taskState_; }
    bool busy() const;
    double progress() const { return progress_; }
    QString errorString() const { return errorString_; }
    QString licenseUrl() const;
    QString runtimeVersion() const;
    bool skipStartupPrompt() const { return skipStartupPrompt_; }
    void setSkipStartupPrompt(bool suppress);

    Q_INVOKABLE void startDownload();
    Q_INVOKABLE void cancelDownload();

public slots:
    /// Called once after the player window is ready. Emits promptRequested()
    /// when VFX 0.2.1.0 is missing, the GPU/driver can run it, and the user has
    /// not suppressed the startup prompt.
    void checkAtStartup();

signals:
    void promptRequested();
    void statusChanged();
    void taskStateChanged();
    void progressChanged();
    void errorStringChanged();
    void skipStartupPromptChanged();

private:
    enum class LookupStage { None, Index, Json, Wheel };

    void refreshStatus();
    void readDriverVersion();
    bool driverVersionSupported() const;
    bool runtimeFilesPresent() const;
    bool systemTrustStorePresent() const;

    void fetchIndex();
    void fetchJson();
    void startWheelDownload(const QUrl &url);
    void onReplyFinished();
    void onDownloadReadyRead();
    void onDownloadProgress(qint64 received, qint64 total);
    void finishWheelDownload();
    void startInstall();
    void onInstallFinished(bool ok, bool cancelled, const QString &error);
    void failTask(const QString &message);
    void resetTaskToIdle();
    void cleanupDownloadFile();
    void setTaskState(const QString &state);

    QNetworkAccessManager *network_ = nullptr;
    QNetworkReply *reply_ = nullptr;
    std::unique_ptr<QSaveFile> saveFile_;
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    QThread *installThread_ = nullptr;
    std::atomic<bool> cancelInstall_{false};

    LookupStage lookupStage_ = LookupStage::None;
    bool cancelled_ = false;
    bool writeFailed_ = false;
    QString writeError_;
    QString downloadPath_;
    QString home_;
    QString libDir_;
    QString siblingDir_;
    QString licenseDir_;
    QString cacheDir_;

    bool runtimeInstalled_ = false;
    bool hardwareSupported_ = false;
    bool trustStoreAvailable_ = false;
    bool aiAvailable_ = false;
    bool computeKnown_ = false;
    int computeMajor_ = 0;
    int computeMinor_ = 0;
    bool driverKnown_ = false;
    int driverMajor_ = 0;
    int driverMinor_ = 0;
    QString driverVersion_;
    QString preflightError_;

    QString taskState_ = QStringLiteral("idle");
    QString errorString_;
    double progress_ = 0.0;
    qint64 receivedBytes_ = 0;
    qint64 totalBytes_ = 0;
    bool promptedThisRun_ = false;
    bool skipStartupPrompt_ = false;
};
