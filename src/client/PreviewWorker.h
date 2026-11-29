#pragma once

#include <QByteArray>
#include <QImage>
#include <QMutex>
#include <QString>
#include <QWaitCondition>

#include "PreviewSource.h"

#include <atomic>

class QLocalServer;
class QLocalSocket;
class QProcess;
class QTimer;

/// 子进程预览后端：**所有源**的进度条缩略图都走它（用户 2026-11-30 定：
/// 进程隔离，预览侧崩了也带不走播放器；DVD 另外还需要隔离 libdvdread 的
/// 进程级输入后端，见 PreviewSource.h）。
///
/// 子进程就是本二进制自己：`vsr-player --preview-worker <socket>`，内部跑
/// `PreviewThumbnailer`（第二个 libmpv + SW 渲染），解码/缓存/两级 seek 就是它原本
/// 那套逻辑，只是换了个进程。父进程负责进程生命期（懒启动 / 崩溃后下一次悬停重启
/// 一次 / 闲置释放解码器 / 退出时 quit）与 socket 上的帧搬运。
///
/// 协议（unix socket，二进制帧内联，不走 JSON——mpv 的 JSON 序列化没有
/// BYTE_ARRAY 分支，`screenshot-raw` 会产出非法 JSON，实测过）：
/// ```
/// 父 → 子：set <w> <eye> <layout> <half> <rot> <hdr> <ytdl> <uaLen> <hdrLen> <pathLen>\n
///          <uaLen 字节 UA><hdrLen 字节 headers><pathLen 字节 UTF-8 路径>
///         thumb <ms>\n
///         cancel\n
///         close\n           （只 unload：解码器释放，进程保留）
///         quit\n
/// 子 → 父：frame <ms> <w> <h> <stride> <len>\n<len 字节 BGRA>
///         （ms 当前恒为 -1：父进程不需要它，帧就代表"最近一次请求"）
///         served <cacheHits>\n（请求已满足，但可能没有新图：命中同一时间桶）
///         state <loaded 0|1>\n
///         err <len>\n<msg>
/// ```
/// 每行都是 ASCII 头部 + 可选的定长二进制载荷（长度写在头部里），所以路径里的
/// 非 ASCII 字节/空格都不需要转义。
class PreviewWorker : public PreviewSource {
    Q_OBJECT
public:
    explicit PreviewWorker(QObject *parent = nullptr);
    ~PreviewWorker() override;

    void setParams(const Params &p) override;
    void request(qint64 ms) override;
    void cancel() override;

    void setEnabled(bool on);
    bool enabled() const { return enabled_; }

    QImage image() const override;
    QSize imageSize() const;
    quint64 serial() const { return serial_.load(); }

    QString sourcePath() const override;
    bool hasSource() const override { return haveSource_.load(); }
    qint64 lastLatencyMs() const { return lastLatencyMs_.load(); }
    quint64 framesProduced() const { return frames_.load(); }
    quint64 cacheHits() const override { return cacheHits_.load(); }
    QString lastError() const override;
    quint64 servedEpoch() const { return servedEpoch_.load(); }
    bool waitForServe(quint64 afterEpoch, int timeoutMs, QImage *out);

    /// 诊断（RPC `/get-preview-state`）：子进程 pid（未启动 = 0）。
    qint64 workerPid() const;

private:
    void ensureStarted();
    void stopWorker();
    void sendLine(const QByteArray &line);
    void sendParams();
    void onReadyRead();
    void onConnected();
    void onDisconnected();
    void onSocketError();
    void onProcFinished(int code, int status);
    void fail(const QString &msg);
    void acceptFrame(qint64 ms, int w, int h, int stride, const QByteArray &data);
    void dropSourceState();

    bool enabled_ = true;
    Params params_;
    QString sourcePath_;   ///< 已下发给子进程的源（空 = 未装载）
    bool sentParams_ = false;
    bool stopping_ = false;    ///< 主动停止中（忽略由此产生的信号）
    qint64 pendingThumbMs_ = -1;
    qint64 lastRequestStamp_ = 0;

    QProcess *proc_ = nullptr;
    QLocalServer *server_ = nullptr;
    QLocalSocket *sock_ = nullptr;
    QTimer *idleTimer_ = nullptr;
    QTimer *connectTimer_ = nullptr;
    QString sockPath_;
    QByteArray buf_;

    std::atomic<bool> haveSource_{false};
    std::atomic<quint64> serial_{0};
    std::atomic<quint64> servedEpoch_{0};
    std::atomic<quint64> frames_{0};
    std::atomic<quint64> cacheHits_{0};
    std::atomic<qint64> lastLatencyMs_{-1};

    mutable QMutex mutex_;
    QWaitCondition servedCond_;
    QImage image_;
    QString error_;
};

/// 子进程入口：`vsr-player --preview-worker <socket>`。在创建 QGuiApplication
/// 之前调用，只起 QCoreApplication。
int vsrRunPreviewWorker(int argc, char **argv, const QString &sockPath);
