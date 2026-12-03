#pragma once

// The timing of markers still being placed: each sector whose two ends are
// set, the lap once Start and Finish are, and how they compare with the
// course's best, so the Time page can show it as you go.

#include "timer/models.h"

#include <QStringList>
#include <optional>
#include <vector>

namespace ghostrun::timer {

struct SectorPreview {
    std::int64_t sector = 0;
    /// Seconds, once both ends are set and in order.
    std::optional<double> seconds;
    /// Both ends set, but the end isn't after the start.
    bool outOfOrder = false;
    /// Against the same sector of the best lap.
    std::optional<double> deltaBest;
    /// As fast as (or faster than) the course's fastest time for it.
    bool fastest = false;
    bool operator==(const SectorPreview &) const = default;
};

struct Preview {
    /// The course's markers in order: Start, S1…, Finish.
    QStringList names;
    /// The first marker not yet set.
    std::optional<QString> next;
    std::vector<SectorPreview> sectors;
    std::optional<double> lapSeconds;
    bool lapOutOfOrder = false;
    std::optional<double> bestLapSeconds;
    std::optional<double> deltaBest;
    /// Where the lap would rank among the course's counted runs, of how many.
    std::optional<std::pair<std::size_t, std::size_t>> rank;
    /// Every marker set and in order: it can be committed.
    bool complete = false;
    bool operator==(const Preview &) const = default;
};

/// Previews `markers` on `course` against `runs`, leaving out `thisRun`.
Preview preview(const Course &course, const std::vector<RunRecord> &runs, const MarkerFrames &markers,
    double fps, const std::optional<QString> &thisRun);
/// The markers that belong on `course` (others drop when the course changes).
MarkerFrames keepForCourse(const MarkerFrames &markers, const Course &course);

} // namespace ghostrun::timer
