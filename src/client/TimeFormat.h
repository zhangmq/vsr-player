#pragma once

#include <QString>

/// Clock text for the UI — **the single source of truth**.
///
/// Rule (matches what the disc-title rows and the chapter rows have always
/// shown): `h:mm:ss` once the value is at least one hour, `m:ss` below that.
/// mpv's own `%H:%M:%S` always prints the hour field, which turns a 1:37:47
/// movie into `97:47` in anything that drops the hour — the bottom bar and the
/// seek-preview bubble used to do exactly that.
///
/// QML asks `PlayerViewModel::formatTime()` (Q_INVOKABLE); C++ includes this
/// header. **Do not re-implement the arithmetic** in another file.
inline QString vsrClockFromSeconds(double sec)
{
    if (!(sec > 0))   // also rejects NaN
        return QStringLiteral("0:00");
    const qint64 s = qint64(sec);
    const qint64 m = (s % 3600) / 60;
    const qint64 r = s % 60;
    const auto p2 = [](qint64 v) {
        return QString::number(v).rightJustified(2, QLatin1Char('0'));
    };
    const qint64 h = s / 3600;
    return h > 0 ? QStringLiteral("%1:%2:%3").arg(h).arg(p2(m), p2(r))
                 : QStringLiteral("%1:%2").arg(m).arg(p2(r));
}

inline QString vsrClockFromMs(qint64 ms)
{
    return vsrClockFromSeconds(double(ms) / 1000.0);
}
