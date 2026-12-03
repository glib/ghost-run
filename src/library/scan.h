#pragma once

// Finding clips (was crates/library/src/scan.rs): walk the footage folders,
// probe what's new or changed, note proxies that already exist, and forget
// clips that are gone. An original on the NAS is listed once: its local
// editing copy, if there is one, is noted on it rather than listed beside it,
// along with the catalog's preview. While the NAS isn't mounted, its clips
// stay as last catalogued.

#include "ingest/model.h"
#include "library/footage.h"
#include "library/store.h"

#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <utility>
#include <variant>

namespace ghostrun::library {

/// Set to stop a scan or a proxy encode at the next check.
using Cancel = ingest::Cancel;

namespace scan {

struct ScanReport {
    std::size_t found = 0;
    /// Probed because they were new or changed.
    std::size_t probed = 0;
    /// ffprobe couldn't read them.
    std::size_t unreadable = 0;
    /// Gone from the folders, so removed from the library.
    std::size_t removed = 0;
    bool operator==(const ScanReport &) const = default;
};

/// What a scan is doing, for a progress line.
struct Looking {
    std::size_t count = 0;
};
struct Probing {
    std::size_t done = 0;
    std::size_t total = 0;
    QString path;
};
using Progress = std::variant<Looking, Probing>;

/// How near two modification times on the NAS count as the same: machines
/// sharing a catalog see the same file through their own mounts, which
/// needn't agree to the nanosecond.
inline constexpr std::uint64_t NasTimeSlackNs = 2'000'000'000;

/// The video files under `folders`. An original with an editing copy beside it
/// (`clip.MP4` and `clip.MP4.mov`) is left out: the copy is the one to edit.
QStringList find(const QStringList &folders, const Cancel &cancel);

/// Scans `folders` (which should include the NAS footage root while it's
/// mounted, and the local root).
Result<ScanReport> scan(const QStringList &folders, const Roots &roots, Library &library,
    const Cancel &cancel, const std::function<void(const Progress &)> &progress);

/// Notes a clip's local copy, preview and proxy as they are on disk now.
void place(Clip &clip, const Roots &roots);

/// When it was recorded, by the camera's clock: from the file name (DJI's
/// `YYYYMMDDHHMMSS`, or `YYYYMMDD_HHMMSS`), else the container's creation
/// time, else the file's modification time (in the local zone); and which.
std::pair<std::optional<QString>, QString> recorded(
    const QString &path, const std::optional<MediaInfo> &info, std::int64_t modifiedNs);

} // namespace scan

} // namespace ghostrun::library
