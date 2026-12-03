#include "timer/timing.h"

#include "timer/markers.h"
#include "timer/py.h"

#include <cmath>

namespace ghostrun::timer {

Result<TimingResult> computeTiming(const MarkerSnapshot &snapshot, const Course &course, double sourceFps)
{
    // NaN is refused too (Python let it through and divided by it).
    if (std::isnan(sourceFps) || sourceFps <= 0.0) {
        return fail(QStringLiteral("source_fps must be greater than 0"));
    }
    const auto expected = expectedMarkerNames(course);
    if (!expected) {
        return std::unexpected(expected.error());
    }
    QStringList missing;
    for (const QString &n : *expected) {
        if (!snapshot.frames.contains(n)) {
            missing << n;
        }
    }
    if (!missing.isEmpty()) {
        return fail(QStringLiteral("snapshot missing markers: %1").arg(missing.join(QStringLiteral(", "))));
    }
    TimingResult out;
    for (std::int64_t sector = 1; sector <= course.sectorCount; ++sector) {
        SectorTiming s;
        s.sector = sector;
        s.startMarker = sectorStartMarker(sector);
        s.endMarker = sectorEndMarker(sector, course.sectorCount);
        s.startFrame = snapshot.frames.at(s.startMarker);
        s.endFrame = snapshot.frames.at(s.endMarker);
        s.durationFrames = s.endFrame - s.startFrame;
        if (s.durationFrames <= 0) {
            return fail(QStringLiteral("sector %1 duration must be positive").arg(sector));
        }
        s.durationSeconds = double(s.durationFrames) / sourceFps;
        out.sectors.push_back(std::move(s));
    }
    out.lapFrames
        = snapshot.frames.at(QStringLiteral("Finish")) - snapshot.frames.at(QStringLiteral("Start"));
    if (out.lapFrames <= 0) {
        return fail(QStringLiteral("lap duration must be positive"));
    }
    out.lapSeconds = double(out.lapFrames) / sourceFps;
    return out;
}

std::optional<QString> formatDuration(double seconds)
{
    if (seconds < 0.0) {
        return std::nullopt;
    }
    const std::int64_t totalMs = py::roundHalfEven(seconds * 1000.0);
    const std::int64_t minutes = totalMs / 60000;
    const std::int64_t rem = totalMs % 60000;
    return QStringLiteral("%1:%2.%3")
        .arg(minutes)
        .arg(rem / 1000, 2, 10, QLatin1Char('0'))
        .arg(rem % 1000, 3, 10, QLatin1Char('0'));
}

QString formatDelta(double seconds)
{
    const std::int64_t totalMs = py::roundHalfEven(std::fabs(seconds) * 1000.0);
    const QChar sign = seconds < 0.0 ? QLatin1Char('-') : QLatin1Char('+');
    return QStringLiteral("%1%2.%3")
        .arg(sign)
        .arg(totalMs / 1000)
        .arg(totalMs % 1000, 3, 10, QLatin1Char('0'));
}

} // namespace ghostrun::timer
