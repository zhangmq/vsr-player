#include "PreviewWorker.h"

#include "Log.h"
#include "PreviewThumbnailer.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <clocale>
#include <cstdio>
#include <cstring>

namespace {

/// 闲置多久后把源 unload 掉（释放 DVD 句柄 / 解码器，进程保留）。
/// 盘还开着会让光驱一直处于占用状态，而重新打开的代价（IFO 解析 + seek）
/// 只在用户重新悬停时付一次。
constexpr int kIdleCloseMs = 30000;
/// 子进程启动到 socket 连上的上限。超过就当这次启动失败（下一次悬停重试）。
constexpr int kConnectTimeoutMs = 5000;

bool sameParams(const PreviewParams &a, const PreviewParams &b) {
    return a.path == b.path && a.shortEdge == b.shortEdge && a.eye == b.eye &&
           a.layout == b.layout && a.half == b.half && a.rotate == b.rotate &&
           a.hdr == b.hdr && a.ytdl == b.ytdl && a.userAgent == b.userAgent &&
           a.headers == b.headers;
}

}  // namespace

// ─────────────────────────────────────────────────────────────────────
// 父进程侧：进程生命期 + socket 客户端
// ─────────────────────────────────────────────────────────────────────

PreviewWorker::PreviewWorker(QObject *parent) : PreviewSource(parent) {
    idleTimer_ = new QTimer(this);
    idleTimer_->setSingleShot(true);
    // 诊断/测试钩子：把闲置释放窗口缩短（默认 30 s；别写进设置/UI）。
    const int idleMs = qEnvironmentVariableIntValue("VSR_PREVIEW_WORKER_IDLE_MS");
    idleTimer_->setInterval(idleMs > 0 ? idleMs : kIdleCloseMs);
    connect(idleTimer_, &QTimer::timeout, this, [this] {
        if (sourcePath_.isEmpty())
            return;
        MLOG_INFO("preview worker: idle %dms -> close (release decoder)", idleTimer_->interval());
        sendLine("close\n");
        sentParams_ = false;
        dropSourceState();
    });
    // 退出路径（比析构可靠：那时事件循环已经停了，子进程也拿不到 quit）。
    if (QCoreApplication *app = QCoreApplication::instance())
        connect(app, &QCoreApplication::aboutToQuit, this, [this] { stopWorker(); });
}

PreviewWorker::~PreviewWorker() {
    stopWorker();
}

void PreviewWorker::setEnabled(bool on) {
    if (enabled_ == on)
        return;
    enabled_ = on;
    if (!on) {
        MLOG_INFO("preview worker: disabled");
        idleTimer_->stop();
        stopWorker();
        dropSourceState();
    } else {
        MLOG_INFO("preview worker: enabled (lazy start)");
    }
}

void PreviewWorker::setParams(const Params &p) {
    const bool pathChanged = p.path != params_.path;
    const bool changed = !sameParams(p, params_);
    params_ = p;
    if (!changed)
        return;

    if (p.path.isEmpty()) {
        // 卸载（换源/停止/关开关）：盘或解码器立刻释放，进程等下次悬停再用。
        if (sentParams_)
            sendLine("close\n");
        sentParams_ = false;
        idleTimer_->stop();
        dropSourceState();
        return;
    }

    if (!enabled_)
        return;
    ensureStarted();
    // 已连接：立刻下发新参数。未连接时由 onConnected() 补发（这里不缓存，
    // params_ 就是唯一来源）。
    if (sock_ && sock_->state() == QLocalSocket::ConnectedState)
        sendParams();
    if (pathChanged)
        MLOG_INFO("preview worker: source changed");
}

void PreviewWorker::request(qint64 ms) {
    if (!enabled_ || params_.path.isEmpty())
        return;
    ensureStarted();
    lastRequestStamp_ = QDateTime::currentMSecsSinceEpoch();
    idleTimer_->start();
    if (!sock_ || sock_->state() != QLocalSocket::ConnectedState) {
        pendingThumbMs_ = ms;   // 连上后补发
        return;
    }
    pendingThumbMs_ = -1;
    if (!sentParams_)
        sendParams();
    sendLine(QStringLiteral("thumb %1\n").arg(ms).toUtf8());
    MLOG_VERBOSE("preview worker: request %.1fs", double(ms) / 1000.0);
}

void PreviewWorker::cancel() {
    pendingThumbMs_ = -1;
    if (sock_ && sock_->state() == QLocalSocket::ConnectedState)
        sendLine("cancel\n");
    // The panel is closing: drop the picture too. Keeping it would let the next
    // hover show a frame from the previous position (or the previous video) until
    // the new one arrives - the whole point of closing is that nothing stale is
    // left behind (user 2026-12-01: "clear it whenever the thumbnails are closed,
    // not just on a video switch").
    bool cleared = false;
    {
        QMutexLocker l(&mutex_);
        if (!image_.isNull()) {
            image_ = QImage();
            serial_.fetch_add(1);
            cleared = true;
        }
    }
    if (cleared)
        emit imageChanged();
}

QImage PreviewWorker::image() const {
    QMutexLocker l(&mutex_);
    return image_;
}

QSize PreviewWorker::imageSize() const {
    QMutexLocker l(&mutex_);
    return image_.size();
}

QString PreviewWorker::sourcePath() const {
    QMutexLocker l(&mutex_);
    return sourcePath_;
}

QString PreviewWorker::lastError() const {
    QMutexLocker l(&mutex_);
    return error_;
}

qint64 PreviewWorker::workerPid() const {
    return proc_ ? proc_->processId() : 0;
}

bool PreviewWorker::waitForServe(quint64 afterEpoch, int timeoutMs, QImage *out) {
    QMutexLocker l(&mutex_);
    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + timeoutMs;
    while (servedEpoch_.load() <= afterEpoch) {
        const qint64 left = deadline - QDateTime::currentMSecsSinceEpoch();
        if (left <= 0)
            return false;
        servedCond_.wait(&mutex_, ulong(std::min<qint64>(left, 100)));
    }
    if (out)
        *out = image_;
    return true;
}

void PreviewWorker::dropSourceState() {
    {
        QMutexLocker l(&mutex_);
        sourcePath_.clear();
    }
    haveSource_.store(false);
    emit stateChanged();
}

void PreviewWorker::ensureStarted() {
    if (!enabled_ || proc_)
        return;

    // socket 路径：XDG_RUNTIME_DIR（unix socket 的常规位置，长度也安全），
    // 拿不到才退临时目录。路径带 pid，避免多实例互撞。
    QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty())
        dir = QDir::tempPath();
    sockPath_ = dir + QStringLiteral("/vsr-player-preview-%1.sock")
                          .arg(QCoreApplication::applicationPid());
    QLocalServer::removeServer(sockPath_);

    if (!connectTimer_) {
        connectTimer_ = new QTimer(this);
        connectTimer_->setSingleShot(true);
        connectTimer_->setInterval(kConnectTimeoutMs);
        connect(connectTimer_, &QTimer::timeout, this, [this] {
            if (!sock_)
                fail(QStringLiteral("worker did not connect within %1 ms")
                         .arg(kConnectTimeoutMs));
        });
    }

    if (!server_) {
        server_ = new QLocalServer(this);
        server_->setSocketOptions(QLocalServer::UserAccessOption);
        connect(server_, &QLocalServer::newConnection, this, [this] {
            QLocalSocket *s = server_->nextPendingConnection();
            if (!s)
                return;
            if (sock_) {   // 只接受一个连接（重启时会话已被拆掉）
                s->abort();
                s->deleteLater();
                return;
            }
            sock_ = s;
            sock_->setParent(this);
            connect(sock_, &QLocalSocket::readyRead, this, &PreviewWorker::onReadyRead);
            connect(sock_, &QLocalSocket::disconnected, this, &PreviewWorker::onDisconnected);
            connect(sock_, &QLocalSocket::errorOccurred, this,
                    [this](QLocalSocket::LocalSocketError) { onSocketError(); });
            onConnected();
        });
    }
    if (!server_->listen(sockPath_)) {
        fail(QStringLiteral("worker socket '%1': %2").arg(sockPath_, server_->errorString()));
        return;
    }

    proc_ = new QProcess(this);
    proc_->setProgram(QCoreApplication::applicationFilePath());
    proc_->setArguments({QStringLiteral("--preview-worker"), sockPath_});
    // 子进程的日志直接进父进程的 stderr：不用读管道，也不会因为没人读而堵住。
    proc_->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    proc_->setStandardOutputFile(QProcess::nullDevice());
    connect(proc_, &QProcess::finished, this, &PreviewWorker::onProcFinished);
    connect(proc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            fail(QStringLiteral("worker failed to start: %1").arg(proc_->errorString()));
    });
    MLOG_INFO("preview worker: starting ('%s')", qPrintable(QCoreApplication::applicationFilePath()));
    proc_->start();
    // 子进程起不来/卡在连 socket：等 kConnectTimeoutMs 后放弃（下一次悬停重试）。
    connectTimer_->start();
}

void PreviewWorker::stopWorker() {
    stopping_ = true;
    if (sock_) {
        if (sock_->state() == QLocalSocket::ConnectedState) {
            sock_->write("quit\n");
            sock_->flush();
            sock_->disconnectFromServer();
        }
        sock_->abort();
        sock_->deleteLater();
        sock_ = nullptr;
    }
    if (proc_) {
        QProcess *p = proc_;
        proc_ = nullptr;   // onProcFinished 会在这之后的 waitForFinished 里被触发
        if (p->state() != QProcess::NotRunning) {
            p->waitForFinished(500);
            if (p->state() != QProcess::NotRunning) {
                p->kill();
                p->waitForFinished(500);
            }
        }
        p->deleteLater();
    }
    if (server_) {
        server_->close();
        QLocalServer::removeServer(sockPath_);
        server_->deleteLater();
        server_ = nullptr;
    }
    buf_.clear();
    sentParams_ = false;
    haveSource_.store(false);
    if (connectTimer_)
        connectTimer_->stop();
    stopping_ = false;
}

void PreviewWorker::sendLine(const QByteArray &line) {
    if (!sock_ || sock_->state() != QLocalSocket::ConnectedState)
        return;
    sock_->write(line);
    sock_->flush();
}

void PreviewWorker::sendParams() {
    if (!sock_ || sock_->state() != QLocalSocket::ConnectedState)
        return;
    const QByteArray ua = params_.userAgent.toUtf8();
    const QByteArray hdr = params_.headers.toUtf8();
    const QByteArray path = params_.path.toUtf8();
    // 协议第一字段是渲染**短边**（2026-11-30 起按短边定尺寸；字段位置不变）。
    QByteArray msg = QStringLiteral("set %1 %2 %3 %4 %5 %6 %7 %8 %9 %10\n")
                         .arg(params_.shortEdge)
                         .arg(params_.eye)
                         .arg(params_.layout)
                         .arg(params_.half ? 1 : 0)
                         .arg(params_.rotate)
                         .arg(params_.hdr ? 1 : 0)
                         .arg(params_.ytdl ? 1 : 0)
                         .arg(ua.size())
                         .arg(hdr.size())
                         .arg(path.size())
                         .toUtf8();
    msg += ua;
    msg += hdr;
    msg += path;
    sock_->write(msg);
    sock_->flush();
    sentParams_ = true;
    bool sourceChanged = false;
    {
        QMutexLocker l(&mutex_);
        if (sourcePath_ != params_.path) {
            sourcePath_ = params_.path;
            haveSource_.store(false);   // 新源：等子进程的 `state 1`
            // The stored picture belongs to the *previous* video: drop it and bump
            // the serial, otherwise the panel keeps showing that frame as the new
            // video's first preview (measured: first hover after a switch showed the
            // previous video's picture). The provider serves whatever `image()`
            // holds, so a null image is what makes QML render nothing until the new
            // source produces its first frame.
            image_ = QImage();
            serial_.fetch_add(1);
            sourceChanged = true;
        }
        error_.clear();
    }
    if (sourceChanged)
        emit imageChanged();
    MLOG_VERBOSE("preview worker: params short=%d eye=%d layout=%d half=%d rot=%d hdr=%d "
                 "path=%s", params_.shortEdge, params_.eye, params_.layout,
                 params_.half ? 1 : 0, params_.rotate, params_.hdr ? 1 : 0,
                 path.isEmpty() ? "(none)" : "set");
}

void PreviewWorker::onConnected() {
    MLOG_INFO("preview worker: connected (pid %lld)", (long long)workerPid());
    if (connectTimer_)
        connectTimer_->stop();
    buf_.clear();
    sentParams_ = false;
    if (!params_.path.isEmpty())
        sendParams();   // 懒启动：连上时把当前参数补上（player 侧可能早就设过了）
    if (pendingThumbMs_ >= 0) {
        const qint64 ms = pendingThumbMs_;
        pendingThumbMs_ = -1;
        request(ms);
    }
}

void PreviewWorker::onDisconnected() {
    if (stopping_)
        return;
    fail(QStringLiteral("worker connection closed"));
}

void PreviewWorker::onSocketError() {
    if (stopping_ || !sock_)
        return;
    if (sock_->state() == QLocalSocket::UnconnectedState)
        fail(QStringLiteral("worker socket error: %1").arg(sock_->errorString()));
}

void PreviewWorker::onProcFinished(int code, int) {
    if (stopping_ || !proc_)
        return;
    fail(QStringLiteral("worker exited (code %1)").arg(code));
}

void PreviewWorker::fail(const QString &msg) {
    {
        QMutexLocker l(&mutex_);
        error_ = msg;
    }
    MLOG_WARN("preview worker: %s", qPrintable(msg));
    emit stateChanged();
    // 进程/连接已坏：收干净，下一次悬停（request/setParams）会重新拉起一次。
    // 不做后台循环重试。
    stopWorker();
}

void PreviewWorker::acceptFrame(qint64 ms, int w, int h, int stride, const QByteArray &data) {
    if (w <= 0 || h <= 0 || stride < w * 4 || data.size() < stride * h) {
        MLOG_WARN("preview worker: bad frame %dx%d stride=%d len=%d", w, h, stride,
                  int(data.size()));
        return;
    }
    QImage img(w, h, QImage::Format_ARGB32);
    if (img.isNull())
        return;
    for (int y = 0; y < h; y++)
        std::memcpy(img.scanLine(y), data.constData() + qint64(y) * stride, size_t(w) * 4);

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 latency = lastRequestStamp_ > 0 ? now - lastRequestStamp_ : -1;
    {
        QMutexLocker l(&mutex_);
        image_ = img;
        lastLatencyMs_.store(latency);
        serial_.fetch_add(1);
        servedEpoch_.fetch_add(1);
        servedCond_.wakeAll();
    }
    frames_.fetch_add(1);
    MLOG_VERBOSE("preview worker: frame %dx%d (%d bytes, %lldms)", w, h, int(data.size()),
                 (long long)latency);
    Q_UNUSED(ms);
    emit imageChanged();
}

void PreviewWorker::onReadyRead() {
    if (!sock_)
        return;
    buf_ += sock_->readAll();
    for (;;) {
        const int nl = buf_.indexOf('\n');
        if (nl < 0)
            return;   // 头还没收全
        const QByteArray head = buf_.left(nl);

        if (head.startsWith("frame ")) {
            const QList<QByteArray> f = head.split(' ');
            if (f.size() != 6) {
                fail(QStringLiteral("bad frame header: %1").arg(QString::fromLatin1(head)));
                return;
            }
            const int len = f[5].toInt();
            if (buf_.size() < nl + 1 + len)
                return;   // 载荷还没收全
            const QByteArray data = buf_.mid(nl + 1, len);
            buf_.remove(0, nl + 1 + len);
            acceptFrame(f[1].toLongLong(), f[2].toInt(), f[3].toInt(), f[4].toInt(), data);
            continue;
        }
        if (head.startsWith("err ")) {
            const int len = head.mid(4).toInt();
            if (buf_.size() < nl + 1 + len)
                return;
            const QString msg = QString::fromUtf8(buf_.mid(nl + 1, len));
            buf_.remove(0, nl + 1 + len);
            {
                QMutexLocker l(&mutex_);
                error_ = msg;
            }
            MLOG_WARN("preview worker: %s", qPrintable(msg));
            emit stateChanged();
            continue;
        }

        buf_.remove(0, nl + 1);
        if (head.startsWith("served")) {
            // 请求已被满足但可能没有新图（同一时间桶的重复请求）→ 只推进计数。
            // 子进程顺带报它的 cacheHits（父进程没有那份计数）。
            const QByteArray arg = head.mid(6).trimmed();
            if (!arg.isEmpty())
                cacheHits_.store(arg.toULongLong());
            QMutexLocker l(&mutex_);
            lastLatencyMs_.store(0);   // 命中缓存 = 0ms（与进程内实现的语义一致）
            servedEpoch_.fetch_add(1);
            servedCond_.wakeAll();
        } else if (head.startsWith("state ")) {
            const bool loaded = head.mid(6).trimmed() == "1";
            haveSource_.store(loaded);
            if (loaded) {
                // 装载成功 = 之前那次失败（`err`）不再成立：子进程重试成功后
                // 只会发 `state 1`，不会补一条"错误已清空"，所以这里自己清
                //（否则 RPC/气泡会一直显示陈旧的 load failed）。
                QMutexLocker l(&mutex_);
                error_.clear();
            }
            MLOG_VERBOSE("preview worker: state loaded=%d", loaded ? 1 : 0);
            emit stateChanged();
        } else {
            MLOG_VERBOSE("preview worker: unknown message '%s'", head.constData());
        }
    }
}

// ─────────────────────────────────────────────────────────────────────
// 子进程侧：`vsr-player --preview-worker <socket>`
// ─────────────────────────────────────────────────────────────────────

int vsrRunPreviewWorker(int argc, char **argv, const QString &sockPath) {
    // libmpv/ffmpeg 要求 LC_NUMERIC=C（主进程在 QGuiApplication 之后设的那一行
    // 走不到子进程，这里必须自己设，否则 mpv_create 直接失败）。
    std::setlocale(LC_NUMERIC, "C");
    QCoreApplication app(argc, argv);
    // Qt 构造时会按环境重置数字格式（LC_ALL="" 的常规行为），必须再设一次。
    // mpv 的 check_locale() 只认 "C"/"C.UTF-8"，zh_CN.UTF-8 也会被拒。
    std::setlocale(LC_NUMERIC, "C");

    QLocalSocket sock;
    sock.connectToServer(sockPath);
    if (!sock.waitForConnected(kConnectTimeoutMs)) {
        std::fprintf(stderr, "preview worker: cannot connect to '%s': %s\n",
                     qPrintable(sockPath), qPrintable(sock.errorString()));
        return 2;
    }
    std::fprintf(stderr, "preview worker: connected (pid %lld)\n",
                 (long long)QCoreApplication::applicationPid());

    // 与进程内完全相同的一套实现：第二个 libmpv + SW 渲染。
    PreviewThumbnailer thumb;
    PreviewParams params;
    QString lastErr;
    QByteArray buf;

    auto send = [&sock](const QByteArray &bytes) {
        sock.write(bytes);
        sock.flush();
    };

    // publish() 里 served 与 imageChanged 是同一调用栈先后发出的：先发 served
    // 会让父进程在帧字节到达前就被唤醒（RPC preview 会读到上一张/空图）。
    // 所以 served 推迟到下一轮事件循环——那时若已经发过帧，就说明这一条是多余的。
    bool servedPending = false;
    QObject::connect(&thumb, &PreviewThumbnailer::served, &thumb, [&] {
        if (servedPending)
            return;
        servedPending = true;
        QTimer::singleShot(0, &thumb, [&] {
            if (!servedPending)
                return;
            servedPending = false;
            send("served " + QByteArray::number(thumb.cacheHits()) + "\n");
        });
    });

    QObject::connect(&thumb, &PreviewThumbnailer::imageChanged, &thumb, [&] {
        servedPending = false;   // 帧本身就是"已满足"
        QImage img = thumb.image();
        if (img.isNull())
            return;
        if (img.format() != QImage::Format_ARGB32 && img.format() != QImage::Format_RGB32)
            img = img.convertToFormat(QImage::Format_ARGB32);
        const int stride = int(img.bytesPerLine());
        const int len = stride * img.height();
        const QByteArray head = QStringLiteral("frame -1 %1 %2 %3 %4\n")
                                    .arg(img.width())
                                    .arg(img.height())
                                    .arg(stride)
                                    .arg(len)
                                    .toUtf8();
        send(head);
        send(QByteArray(reinterpret_cast<const char *>(img.constBits()), len));
    });

    QObject::connect(&thumb, &PreviewThumbnailer::stateChanged, &thumb, [&] {
        send(QStringLiteral("state %1\n").arg(thumb.hasSource() ? 1 : 0).toUtf8());
        const QString e = thumb.lastError();
        if (!e.isEmpty() && e != lastErr) {
            lastErr = e;
            const QByteArray msg = e.toUtf8();
            send("err " + QByteArray::number(msg.size()) + "\n");
            send(msg);
        }
    });

    QObject::connect(&sock, &QLocalSocket::readyRead, &thumb, [&] {
        buf += sock.readAll();
        for (;;) {
            const int nl = buf.indexOf('\n');
            if (nl < 0)
                return;
            const QByteArray head = buf.left(nl);

            if (head.startsWith("set ")) {
                const QList<QByteArray> f = head.split(' ');
                if (f.size() != 11) {
                    std::fprintf(stderr, "preview worker: bad set header\n");
                    buf.remove(0, nl + 1);
                    continue;
                }
                const int uaLen = f[8].toInt(), hdrLen = f[9].toInt(), pathLen = f[10].toInt();
                const int need = uaLen + hdrLen + pathLen;
                if (buf.size() < nl + 1 + need)
                    return;   // 载荷还没收全
                int off = nl + 1;
                const QByteArray ua = buf.mid(off, uaLen);
                off += uaLen;
                const QByteArray hdrs = buf.mid(off, hdrLen);
                off += hdrLen;
                const QByteArray path = buf.mid(off, pathLen);
                buf.remove(0, off + pathLen);

                params.shortEdge = f[1].toInt();
                params.eye = f[2].toInt();
                params.layout = f[3].toInt();
                params.half = f[4].toInt() != 0;
                params.rotate = f[5].toInt();
                params.hdr = f[6].toInt() != 0;
                params.ytdl = f[7].toInt() != 0;
                params.userAgent = QString::fromUtf8(ua);
                params.headers = QString::fromUtf8(hdrs);
                params.path = QString::fromUtf8(path);
                thumb.setParams(params);
                continue;
            }
            if (head.startsWith("thumb ")) {
                buf.remove(0, nl + 1);
                thumb.request(head.mid(6).toLongLong());
                continue;
            }

            buf.remove(0, nl + 1);
            if (head == "cancel") {
                thumb.cancel();
            } else if (head == "close") {
                params.path.clear();
                thumb.setParams(params);
            } else if (head == "quit") {
                QCoreApplication::quit();
                return;
            } else {
                std::fprintf(stderr, "preview worker: unknown command '%s'\n", head.constData());
            }
        }
    });

    QObject::connect(&sock, &QLocalSocket::disconnected, &app, &QCoreApplication::quit);

    std::fprintf(stderr, "preview worker: ready\n");
    return app.exec();
}
