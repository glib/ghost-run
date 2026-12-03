#pragma once

// Course statistics: best lap, fastest sector each, and the optimal lap (the
// sum of the fastest sectors), over committed, non-ignored, valid runs.

#include "timer/models.h"

#include <optional>
#include <vector>

namespace ghostrun::timer {

struct RunTiming {
    const RunRecord *run = nullptr;
    TimingResult timing;
};

struct FastestSector {
    std::int64_t sector = 0;
    const RunRecord *run = nullptr;
    double durationSeconds = 0;
    std::int64_t durationFrames = 0;
};

struct CourseStats {
    /// Eligible runs in comparison order (capture time, then id).
    std::vector<RunTiming> eligibleRuns;
    /// The fastest lap; the earliest run wins a tie.
    std::optional<RunTiming> bestLap;
    std::vector<FastestSector> fastestSectors;
    std::optional<double> optimalSeconds;
    std::optional<std::int64_t> optimalFrames;
};

struct StatsOptions {
    /// Leave this run out (e.g. the run being previewed).
    std::optional<QString> excludeRunId;
    /// Only count runs captured before this time.
    std::optional<QString> asOfCaptureTime;
};

/// The returned stats point into `runs`, which must outlive them.
CourseStats computeCourseStats(
    const Course &course, const std::vector<RunRecord> &runs, const StatsOptions &options = {});

} // namespace ghostrun::timer
