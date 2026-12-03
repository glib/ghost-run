#pragma once

// Finding the stored run a clip belongs to: by Resolve clip id, then by
// fingerprint (file name + marker hash), then by file name and exact frames.

#include "timer/models.h"

#include <optional>
#include <vector>

namespace ghostrun::timer {

/// First 16 hex digits of SHA-256 over the frames as compact, key-sorted
/// JSON: what the Python tool hashed.
QString markerSnapshotHash(const MarkerFrames &frames);
QString clipFingerprint(const QString &filename, const MarkerFrames &frames);
const RunRecord *findMatchingRun(const std::vector<RunRecord> &runs, const QString &courseId,
    const QString &filename, const MarkerFrames &frames, const std::optional<QString> &clipId);
/// The order runs are compared in: capture time, else commit time, else date.
QString runOrderTime(const RunRecord &run);

} // namespace ghostrun::timer
