#include "timer/preview.h"

#include "timer/markers.h"
#include "timer/stats.h"

#include <cmath>

namespace ghostrun::timer {

Preview preview(const Course &course, const std::vector<RunRecord> &runs, const MarkerFrames &markers,
    double fps, const std::optional<QString> &thisRun)
{
    Preview p;
    p.names = expectedMarkerNames(course).value_or(QStringList());
    StatsOptions options;
    options.excludeRunId = thisRun;
    const CourseStats stats = computeCourseStats(course, runs, options);
    const RunTiming *best = stats.bestLap ? &*stats.bestLap : nullptr;
    const bool fpsOk = std::isfinite(fps) && fps > 0;
    auto span = [&](const QString &a, const QString &b) -> std::pair<std::optional<double>, bool> {
        const auto s = markers.find(a);
        const auto e = markers.find(b);
        if (s == markers.end() || e == markers.end()) {
            return { std::nullopt, false };
        }
        if (fpsOk && e->second > s->second) {
            return { double(e->second - s->second) / fps, false };
        }
        return { std::nullopt, true };
    };
    for (qsizetype i = 0; i + 1 < p.names.size(); ++i) {
        auto [seconds, outOfOrder] = span(p.names[i], p.names[i + 1]);
        SectorPreview s;
        s.sector = i + 1;
        s.seconds = seconds;
        s.outOfOrder = outOfOrder;
        if (seconds && best != nullptr && std::size_t(i) < best->timing.sectors.size()) {
            s.deltaBest = *seconds - best->timing.sectors[std::size_t(i)].durationSeconds;
        }
        s.fastest = seconds && std::size_t(i) < stats.fastestSectors.size()
            && *seconds <= stats.fastestSectors[std::size_t(i)].durationSeconds;
        p.sectors.push_back(s);
    }
    auto [lap, lapOutOfOrder] = span(QStringLiteral("Start"), QStringLiteral("Finish"));
    p.lapSeconds = lap;
    p.lapOutOfOrder = lapOutOfOrder;
    if (best != nullptr) {
        p.bestLapSeconds = best->timing.lapSeconds;
    }
    bool allSet = !p.names.isEmpty();
    for (const QString &n : p.names) {
        allSet = allSet && markers.contains(n);
    }
    bool allTimed = true;
    for (const auto &s : p.sectors) {
        allTimed = allTimed && s.seconds.has_value();
    }
    p.complete = allSet && allTimed;
    if (lap && p.complete) {
        std::size_t faster = 0;
        for (const auto &r : stats.eligibleRuns) {
            if (r.timing.lapSeconds < *lap) {
                ++faster;
            }
        }
        p.rank = std::pair { faster + 1, stats.eligibleRuns.size() + 1 };
    }
    for (const QString &n : p.names) {
        if (!markers.contains(n)) {
            p.next = n;
            break;
        }
    }
    if (lap && p.bestLapSeconds) {
        p.deltaBest = *lap - *p.bestLapSeconds;
    }
    return p;
}

MarkerFrames keepForCourse(const MarkerFrames &markers, const Course &course)
{
    const QStringList names = expectedMarkerNames(course).value_or(QStringList());
    MarkerFrames out;
    for (const auto &[n, f] : markers) {
        if (names.contains(n)) {
            out[n] = f;
        }
    }
    return out;
}

} // namespace ghostrun::timer
