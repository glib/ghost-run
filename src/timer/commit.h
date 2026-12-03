#pragma once

// Committing a clip's markers as a run, as the Python tool's "Commit new run"
// / "Update existing run" did: the same id scheme, capture time, date,
// fingerprint and fields, so any tool can carry on from another.

#include "base/error.h"
#include "timer/models.h"

#include <optional>

namespace ghostrun::timer {

struct TimerDatabase;

/// The clip being timed.
struct ClipInfo {
    QString filename;
    std::optional<QString> sourcePath;
    double sourceFps = 0;
    /// UTC ISO capture time, if known, and where it came from.
    std::optional<QString> captureTime;
    std::optional<QString> captureTimeSource;

    /// The clip at `path`: capture time from a DJI file name (the camera's
    /// clock read as this computer's zone), else the file's ctime. An editing
    /// copy (`clip.MP4.mov`) is known by its original's name.
    static ClipInfo forFile(const QString &path, double sourceFps);
    bool operator==(const ClipInfo &) const = default;
};

/// `clip.MP4.mov` → `clip.MP4`; other names as they are.
QString originalName(const QString &name);
/// The stored run for this clip: same source path, else same file name.
const RunRecord *existingRun(const TimerDatabase &db, const ClipInfo &clip);
/// Writes the markers into `db` as a committed run (updating the clip's run
/// if it has one). Returns the run's id.
Result<QString> commit(TimerDatabase &db, const QString &courseId, const ClipInfo &clip,
    const MarkerFrames &markers, const QString &nowUtc);
/// `run_YYYY_MM_DD_NNN`, the first number not taken.
QString nextRunId(const TimerDatabase &db, const QString &date);
/// Now, as `committed_at` is written.
QString utcNow();

} // namespace ghostrun::timer
