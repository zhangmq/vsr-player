#include "StereoController.h"

#include <algorithm>
#include <cmath>

#include "Log.h"

#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QQuickWindow>
#include <QScreen>
#include <QVariantMap>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>

StereoController::StereoController(QObject *parent) : QObject(parent) {
    // 输出设备类型（默认 0 = XR 眼镜；本期唯一实现，读回只为将来扩展）
    {
        const int t = settings_.value("stereoOutput", 0).toInt();
        if (t == 0) outputType_ = 0;
    }
    connect(qApp, &QGuiApplication::screenAdded, this, [this](QScreen *s) {
        connect(s, &QScreen::geometryChanged, this,
                &StereoController::refreshScreens, Qt::UniqueConnection);
        refreshScreens();
    });
    connect(qApp, &QGuiApplication::screenRemoved, this,
            &StereoController::refreshScreens);
    for (QScreen *s : QGuiApplication::screens())
        connect(s, &QScreen::geometryChanged, this,
                &StereoController::refreshScreens, Qt::UniqueConnection);
    preferredScreenName_ = settings_.value("stereoScreen").toString();
    refreshScreens();
}

StereoController::~StereoController() = default;

QScreen *StereoController::screenAt(int index) const {
    if (index < 0 || index >= screenPtrs_.size())
        return nullptr;
    return screenPtrs_[index];
}

// Wayland 下 QScreen::geometry 是**逻辑**尺寸（高 DPI/分数缩放后），
// 不是物理输出模式；例如 3840×1080 的眼镜可能报 2844×800。
// QScreen does not expose the native pixel mode either: on the 2160x1440
// tablet, Qt reports geometry=1440x960 with devicePixelRatio=2.0, so
// geometry*dpr would be 2880x1920 (wrong). Use the kernel DRM connector's
// preferred mode as the baseline; KWin's kscreen-doctor -j overrides it with
// the current physical mode where available.
static QHash<QString, QSize> physicalModes()
{
    QHash<QString, QSize> out;
    QDir drm(QStringLiteral("/sys/class/drm"));
    for (const QString &entry : drm.entryList(
             QStringList{QStringLiteral("card*-*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        const int dash = entry.indexOf(QLatin1Char('-'));
        if (dash < 0)
            continue;
        QFile modes(drm.filePath(entry + QStringLiteral("/modes")));
        if (!modes.open(QIODevice::ReadOnly | QIODevice::Text))
            continue;
        const QStringList wh = QString::fromLatin1(modes.readLine())
                                   .trimmed().split(QLatin1Char('x'));
        if (wh.size() != 2)
            continue;
        bool okW = false, okH = false;
        const int w = wh[0].toInt(&okW);
        const int h = wh[1].toInt(&okH);
        if (okW && okH && w > 0 && h > 0)
            out.insert(entry.mid(dash + 1), QSize(w, h));
    }
    const QString exe = QStandardPaths::findExecutable("kscreen-doctor");
    if (exe.isEmpty())
        return out;
    QProcess p;
    p.start(exe, {QStringLiteral("-j")});
    if (!p.waitForFinished(800))
        return out;
    const QJsonDocument doc = QJsonDocument::fromJson(p.readAllStandardOutput());
    for (const QJsonValue &v : doc.object().value("outputs").toArray()) {
        const QJsonObject o = v.toObject();
        const QString name = o.value("name").toString();
        const QString cur = o.value("currentModeId").toString();
        for (const QJsonValue &mv : o.value("modes").toArray()) {
            const QJsonObject m = mv.toObject();
            if (m.value("id").toString() != cur)
                continue;
            const QJsonObject sz = m.value("size").toObject();
            out.insert(name, QSize(sz.value("width").toInt(),
                                   sz.value("height").toInt()));
            break;
        }
    }
    return out;
}

QSize StereoController::primaryPhysicalSize()
{
    QScreen *s = QGuiApplication::primaryScreen();
    if (!s)
        return {};
    return physicalModes().value(s->name(), s->geometry().size());
}

void StereoController::refreshScreens() {
    const QHash<QString, QSize> phys = physicalModes();
    screenPtrs_ = QGuiApplication::screens();
    screens_.clear();
    for (int i = 0; i < screenPtrs_.size(); ++i) {
        QScreen *s = screenPtrs_[i];
        const QRect g = s->geometry();
        const QSize physical = phys.value(s->name(), g.size());
        QVariantMap m;
        m.insert("index", i);
        m.insert("primary", s == QGuiApplication::primaryScreen());
        m.insert("name", s->name());
        m.insert("model", s->model());
        m.insert("manufacturer", s->manufacturer());
        m.insert("width", physical.width());
        m.insert("height", physical.height());
        m.insert("logicalWidth", g.width());
        m.insert("logicalHeight", g.height());
        screens_.append(m);
        MLOG_INFO("stereo: screen %d = %s model=%s physical=%dx%d logical=%dx%d",
                  i, s->name().toUtf8().constData(),
                  s->model().toUtf8().constData(),
                  physical.width(), physical.height(), g.width(), g.height());
    }
    emit screensChanged();

    // 目标屏被拔掉 → 结束会话并清理窗口；不做“切回 2D 自动结束”。
    if (active_) {
        bool found = false;
        for (QScreen *s : screenPtrs_)
            if (s->name() == screenName_)
                found = true;
        if (!found) {
            MLOG_WARN("stereo: active screen '%s' disappeared -> stop",
                      screenName_.toUtf8().constData());
            stop();
        }
    }
}

int StereoController::preferredScreenIndex() const {
    if (preferredScreenName_.isEmpty())
        return -1;
    for (int i = 0; i < screenPtrs_.size(); ++i)
        if (screenPtrs_[i]->name() == preferredScreenName_)
            return i;
    return -1;
}

void StereoController::start(int mode, int screenIndex) {
    // 2D→3D 本期只占位：不创建 presentation、不伪造 3D。
    if (mode != 1)
        return;
    QScreen *s = screenAt(screenIndex);
    if (!s) {
        MLOG_WARN("stereo: start ignored, invalid screen index %d", screenIndex);
        return;
    }
    if (active_)
        stop();

    mode_ = mode;
    // 片源格式（布局 / 全半）是**片源属性**：与 3D 是否激活无关，菜单 / J/L 键 /
    // 2D 输出共用同一份状态；但**不跨会话保留**（用户 2026-10-27 定：除非做到
    // 按文件保存，否则启动一律回到默认，由打开文件时的自动判定补齐）。
    layout_ = 0;

    swap_ = false;
    half_ = false;
    helpVisible_ = true;
    screenName_ = s->name();
    active_ = true;

    if (playerWin_) {
        origScreen_ = playerWin_->screen();
        origGeom_ = playerWin_->geometry();
        origFullScreen_ = (playerWin_->visibility() == QWindow::FullScreen);
        origFlags_ = playerWin_->flags();
        origCursor_ = playerWin_->cursor();
    }

    // 桌面 control 窗口：优先沿用主 UI 进入 3D 前的屏幕；但如果主 UI 当时
    // 就在目标（眼镜）屏上，control 必须换到 primary/其他非目标屏，否则
    // 右键菜单/UI 还是会出现在眼镜上。
    if (controlWin_) {
        QScreen *controlScreen = origScreen_;
        if (!controlScreen || controlScreen == s) {
            controlScreen = QGuiApplication::primaryScreen();
            if (!controlScreen || controlScreen == s) {
                for (QScreen *cand : QGuiApplication::screens()) {
                    if (cand != s) { controlScreen = cand; break; }
                }
            }
        }
        if (controlScreen) {
            // Wayland 初始放置看 active output，show() 之前 setScreen 不生效；
            // 先 show 让平台窗口存在，再 setScreen/geometry。
            controlWin_->setOpacity(0.0);
            controlWin_->show();
            controlWin_->setScreen(controlScreen);
            if (origFullScreen_) {
                controlWin_->showFullScreen();
            } else {
                controlWin_->showNormal();
                if (origGeom_.isValid())
                    controlWin_->setGeometry(origGeom_);
            }
            controlWin_->setOpacity(1.0);
        }
        controlWin_->requestActivate();
        MLOG_INFO("stereo: control window on %s geom=%dx%d+%d+%d (orig screen %s)",
                  controlWin_->screen() ? controlWin_->screen()->name().toUtf8().constData() : "?",
                  controlWin_->geometry().width(), controlWin_->geometry().height(),
                  controlWin_->geometry().x(), controlWin_->geometry().y(),
                  origScreen_ ? origScreen_->name().toUtf8().constData() : "?");
    }

    // presentation：主窗口（Video/VO）移到眼镜屏，满屏、置顶、无边框、不收焦点。
    if (playerWin_) {
        // ⚠ 已经是全屏时必须**先退出全屏**再 setScreen：KWin 把全屏窗口钉在
        // 它所在输出上，setScreen 被忽略、showFullScreen 又是 no-op → 画面
        // 留在原屏（2026-10-26 用户报"主窗口全屏状态下投不到眼镜屏"）。
        // hide→show 是 Wayland 上唯一可靠的重放置时机（初始放置看 active
        // output；映射中改 screen 同样不保证生效）。
        const bool wasFullScreen =
            (playerWin_->visibility() == QWindow::FullScreen);
        if (wasFullScreen)
            playerWin_->hide();
        playerWin_->setFlags(origFlags_ | Qt::FramelessWindowHint |
                             Qt::WindowStaysOnTopHint |
                             Qt::WindowDoesNotAcceptFocus);
        playerWin_->setCursor(Qt::BlankCursor);
        playerWin_->setScreen(s);
        playerWin_->showFullScreen();
        // 只记屏幕名 + 是否原本全屏：窗口 geometry 在 showFullScreen 后还没
        // 稳定（记出来是旧值），物理/逻辑分辨率由下面那行 "presentation on"
        // 负责（那条来自 screens 列表，含 kscreen-doctor 的物理尺寸）。
        QScreen *ps = playerWin_->screen();
        MLOG_INFO("stereo: presentation window -> %s (was%s fullscreen)",
                  ps ? ps->name().toUtf8().constData() : "?",
                  wasFullScreen ? "" : " not");
    }

    preferredScreenName_ = s->name();
    settings_.setValue("stereoScreen", preferredScreenName_);
    settings_.sync();

    emit stateChanged();
    emit helpVisibleChanged();
    const QVariantMap sm = screens_.value(screenIndex).toMap();
    MLOG_INFO("stereo: presentation on %s (physical %dx%d, logical %dx%d)",
              s->name().toUtf8().constData(),
              sm.value("width").toInt(), sm.value("height").toInt(),
              s->geometry().width(), s->geometry().height());
}

void StereoController::stop() {
    if (!active_)
        return;

    if (controlWin_)
        controlWin_->hide();

    if (playerWin_) {
        // 与 start 同理：全屏窗口必须**先 hide** 才能改 screen（KWin 把全屏
        // 窗口钉在所在输出上，直接 setScreen 被忽略 → 退出 3D 后画面留在
        // 眼镜屏，2026-10-26 实测）。
        playerWin_->hide();
        playerWin_->setFlags(origFlags_);
        playerWin_->setCursor(origCursor_);
        if (origScreen_)
            playerWin_->setScreen(origScreen_);
        if (origFullScreen_) {
            playerWin_->showFullScreen();
        } else {
            playerWin_->showNormal();
            if (origGeom_.isValid())
                playerWin_->setGeometry(origGeom_);
        }
        QScreen *rs = playerWin_->screen();
        MLOG_INFO("stereo: presentation restored to %s (fullscreen=%d)",
                  rs ? rs->name().toUtf8().constData() : "?", int(origFullScreen_));
    }

    active_ = false;
    mode_ = 0;
    screenName_.clear();
    emit stateChanged();
    MLOG_INFO("stereo: stopped");
}

void StereoController::setLayout(int layout) {
    const int nl = layout == 1 ? 1 : 0;
    if (layout_ == nl)
        return;
    layout_ = nl;
    emit stateChanged();
}

void StereoController::setHalf(bool half) {
    if (half_ == half)
        return;
    half_ = half;
    emit stateChanged();
}

void StereoController::cycleLayout() {
    if (!active_)
        return;
    layout_ = layout_ == 0 ? 1 : 0;
    emit stateChanged();
}

void StereoController::swapEyes() {
    if (!active_)
        return;
    swap_ = !swap_;
    emit stateChanged();
}

void StereoController::toggleHalf() {
    if (!active_)
        return;
    half_ = !half_;
    emit stateChanged();
}

void StereoController::setOutputType(int t) {
    // 本期只有 0（XR 眼镜）；越界忽略。持久化，下次进 3D 沿用。
    if (t != 0 || outputType_ == t)
        return;
    outputType_ = t;
    settings_.setValue("stereoOutput", t);
    emit stateChanged();
}

void StereoController::toggleHelp() {
    if (!active_)
        return;
    setHelpVisible(!helpVisible_);
}

void StereoController::setHelpVisible(bool v) {
    if (helpVisible_ == v)
        return;
    helpVisible_ = v;
    emit helpVisibleChanged();
}

// ── 合成映射快照（RPC get-stereo 用）────────────────────────────────────
void StereoController::setMapSnapshot(int active, int layout, int swap, int half,
                                      int srcW, int srcH, int outW, int outH) {
    std::lock_guard<std::mutex> lk(mapMu_);
    if (map_.valid && map_.active == active && map_.layout == layout
        && map_.swap == swap && map_.half == half && map_.srcW == srcW
        && map_.srcH == srcH && map_.outW == outW && map_.outH == outH)
        return;  // 每帧都会调用，只在变化时写
    map_ = {active, layout, swap, half, srcW, srcH, outW, outH, true};
}

QString StereoController::mapJson() const {
    MapSnap m;
    {
        std::lock_guard<std::mutex> lk(mapMu_);
        if (!map_.valid) return QString();
        m = map_;
    }
    if (!m.active)
        return QStringLiteral("active=0 src=%1x%2 out=%3x%4 (2D)")
            .arg(m.srcW).arg(m.srcH).arg(m.outW).arg(m.outH);
    // 与 composite.frag 同一套几何：眼视口 = 输出宽的一半（outW 已取偶）,
    // 眼内图 = 源眼像素（全）或沿 split 轴拉伸到整帧（半），最后 contain 到眼视口。
    const double eyeW = m.outW / 2.0, eyeH = m.outH;
    double imgW, imgH;
    if (m.layout == 0) {           // SBS 左右
        imgW = m.half ? m.srcW : m.srcW / 2.0;
        imgH = m.srcH;
    } else {                        // 上下并列
        imgW = m.srcW;
        imgH = m.half ? m.srcH : m.srcH / 2.0;
    }
    double cw = 0, ch = 0;
    if (imgW > 0 && imgH > 0 && eyeW > 0 && eyeH > 0) {
        const double s = std::min(eyeW / imgW, eyeH / imgH);
        cw = imgW * s;
        ch = imgH * s;
    }
    const double fx = eyeW > 0 ? cw / eyeW * 100.0 : 0.0;
    const double fy = eyeH > 0 ? ch / eyeH * 100.0 : 0.0;
    return QStringLiteral("active=%1 layout=%2 half=%3 swap=%4 src=%5x%6 out=%7x%8 "
                          "eye=%9x%10 content=%11x%12 fill=%13x%14")
        .arg(m.active).arg(m.layout == 0 ? "sbs" : "tab").arg(m.half).arg(m.swap)
        .arg(m.srcW).arg(m.srcH).arg(m.outW).arg(m.outH)
        .arg(eyeW, 0, 'f', 0).arg(eyeH, 0, 'f', 0)
        .arg(cw, 0, 'f', 0).arg(ch, 0, 'f', 0)
        .arg(fx, 0, 'f', 1).arg(fy, 0, 'f', 1);
}
