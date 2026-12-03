#pragma once

// Marker validation: a course with N sectors needs `Start`, `S1`…`S(N-1)`
// and `Finish`, once each, in increasing frame order. Others are ignored.

#include "base/error.h"
#include "timer/models.h"

#include <QStringList>
#include <vector>

namespace ghostrun::timer {

/// Kinds of `Error` from `parseMarkerSnapshot`.
enum SnapshotErrorKind { SnapshotMarkers = 1, SnapshotSectorCount = 2 };

struct SnapshotResult {
    std::optional<MarkerSnapshot> snapshot;
    /// When the markers are wrong: every problem, in the Python tool's order.
    QStringList errors;
    /// When the course itself is wrong (no sectors).
    bool badSectorCount = false;

    [[nodiscard]] bool ok() const { return snapshot.has_value(); }
    /// The problems as one message (`; `-joined).
    [[nodiscard]] QString message() const;
};

/// `sector_count must be at least 1` when the course has no sectors.
Result<QStringList> expectedMarkerNames(const Course &course);
/// Validates a clip's markers for `course` and returns its timing frames.
SnapshotResult parseMarkerSnapshot(const std::vector<RawMarker> &markers, const Course &course);
/// Markers from a stored run, for re-validating it.
std::vector<RawMarker> rawMarkers(const MarkerFrames &frames);

} // namespace ghostrun::timer
