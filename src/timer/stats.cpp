#include "timer/stats.h"

#include "timer/capturetime.h"
#include "timer/markers.h"
#include "timer/matching.h"
#include "timer/order.h"
#include "timer/timing.h"

#include <algorithm>

namespace ghostrun::timer {

CourseStats computeCourseStats(
    const Course &course, const std::vector<RunRecord> &runs, const StatsOptions &options)
{
    std::optional<QString> asOf;
    if (options.asOfCaptureTime) {
        if (auto n = capture_time::normalize(*options.asOfCaptureTime); n) {
            asOf = *n;
        }
    }
    CourseStats out;
    for (const auto &run : runs) {
        if (options.excludeRunId && *options.excludeRunId == run.id) {
            continue;
        }
        if (run.courseId != course.id || !run.committed || run.ignored) {
            continue;
        }
        if (asOf) {
            const auto captured = capture_time::effective(run.captureTime, run.date);
            if (captured && !(*captured < *asOf)) {
                continue;
            }
        }
        const auto snapshot = parseMarkerSnapshot(rawMarkers(run.markerFrames), course);
        if (!snapshot.ok()) {
            continue;
        }
        auto timing = computeTiming(*snapshot.snapshot, course, run.sourceFps);
        if (!timing) {
            continue;
        }
        out.eligibleRuns.push_back({ &run, std::move(*timing) });
    }
    std::stable_sort(
        out.eligibleRuns.begin(), out.eligibleRuns.end(), [](const RunTiming &a, const RunTiming &b) {
            const QString ta = runOrderTime(*a.run);
            const QString tb = runOrderTime(*b.run);
            return std::tie(ta, a.run->id) < std::tie(tb, b.run->id);
        });

    // The first of equal laps wins, as Python's min().
    for (const auto &item : out.eligibleRuns) {
        if (!out.bestLap || totalCmp(item.timing.lapSeconds, out.bestLap->timing.lapSeconds) < 0) {
            out.bestLap = item;
        }
    }

    for (std::int64_t index = 0; index < std::max<std::int64_t>(course.sectorCount, 0); ++index) {
        const RunTiming *bestItem = nullptr;
        for (const auto &item : out.eligibleRuns) {
            if (bestItem == nullptr) {
                bestItem = &item;
                continue;
            }
            const auto &sa = item.timing.sectors[std::size_t(index)];
            const auto &sb = bestItem->timing.sectors[std::size_t(index)];
            int c = totalCmp(sa.durationSeconds, sb.durationSeconds);
            if (c == 0) {
                const QString ta = runOrderTime(*item.run);
                const QString tb = runOrderTime(*bestItem->run);
                c = ta < tb ? -1 : (tb < ta ? 1 : 0);
            }
            if (c == 0) {
                c = item.run->id < bestItem->run->id ? -1 : (bestItem->run->id < item.run->id ? 1 : 0);
            }
            if (c < 0) {
                bestItem = &item;
            }
        }
        if (bestItem != nullptr) {
            const auto &s = bestItem->timing.sectors[std::size_t(index)];
            out.fastestSectors.push_back({ s.sector, bestItem->run, s.durationSeconds, s.durationFrames });
        }
    }

    if (!out.fastestSectors.empty()) {
        // Summed left to right from zero, as Python's sum().
        double seconds = 0.0;
        std::int64_t frames = 0;
        for (const auto &s : out.fastestSectors) {
            seconds += s.durationSeconds;
            frames += s.durationFrames;
        }
        out.optimalSeconds = seconds;
        out.optimalFrames = frames;
    }
    return out;
}

} // namespace ghostrun::timer
