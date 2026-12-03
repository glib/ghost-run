#pragma once

// Bringing back the footage of a Resolve project whose files have gone (was
// crates/library/src/relink.rs, decision 0005): each file the project uses
// is matched to a catalogued clip (`find`); a NAS clip is then copied here
// and Resolve pointed at the copy, a clip still on this machine at the clip
// itself (`plan`).

#include "library/footage.h"
#include "library/store.h"

#include <QString>
#include <expected>
#include <optional>
#include <vector>

namespace ghostrun::library::relink {

/// A file a Resolve project uses, as the bridge's `list_media` reports it.
struct PoolFile {
    QString path;
    /// Its length in frames, as Resolve remembers it.
    std::optional<std::int64_t> frames;
    /// Its start timecode, as Resolve remembers it.
    std::optional<QString> timecode;
    /// Whether Resolve's side can open the file now.
    bool online = false;
    bool operator==(const PoolFile &) const = default;
};

/// A file's name as the camera wrote it, in lower case: an editing copy's
/// as its original's, and imports' `~hh` (and old `f-`) escapes undone.
QString cameraName(const QString &path);

/// The catalogued clip a project's file is: by path, local copy, the same
/// file under another spelling, else camera name narrowed by length and
/// timecode. The error says why none, in a few words.
std::expected<const Clip *, QString> find(
    const std::vector<Clip> &clips, const Roots &roots, const PoolFile &file);

/// What to do for one of a project's files that can't be opened.
struct Step {
    /// The file the project names now.
    QString old;
    Clip clip;
    /// Whether the clip has to be copied down from the NAS first.
    bool copy = false;

    /// The file to point Resolve at: a NAS clip's local copy, else the clip.
    [[nodiscard]] QString target(const Roots &roots) const;
    /// Where the clip's proxy goes on this machine.
    [[nodiscard]] std::optional<QString> proxy(const Roots &roots) const;
    /// Whether the project names the clip's fixed local path already.
    [[nodiscard]] bool atFixedPath(const Roots &roots) const;
};

/// What bringing a project's footage back would do.
struct Plan {
    std::vector<Step> steps;
    /// Files Resolve can open already.
    std::size_t online = 0;
    /// Each file not found, and why.
    std::vector<std::pair<QString, QString>> missing;

    /// The clips to copy down from the NAS.
    [[nodiscard]] std::vector<Clip> toCopy() const;
    /// About how much room the copies and their proxies take.
    [[nodiscard]] std::uint64_t bytes() const;
    /// The steps a proxy alone can serve (decision 0009).
    [[nodiscard]] std::vector<const Step *> proxySteps(const Roots &roots) const;
    /// About how much room the proxies not here yet take.
    [[nodiscard]] std::uint64_t proxyBytes(const Roots &roots) const;
    /// Whether every file Resolve can't open has its proxy here already.
    [[nodiscard]] bool proxiesReady(const Roots &roots) const;
};

/// About the room a clip's local copy and proxy take.
std::uint64_t copyBytes(const Clip &clip);
/// About the room a clip's proxy takes (ProRes 422 Proxy, about 540 lines).
std::uint64_t proxyBytes(const Clip &clip);
/// For each file a project uses that can't be opened now: the clip it is and
/// whether it must be copied here first.
Plan plan(const std::vector<Clip> &clips, const Roots &roots, const std::vector<PoolFile> &files);
/// Free bytes on the filesystem holding `path` (or its nearest existing parent).
std::optional<std::uint64_t> freeBytes(const QString &path);

} // namespace ghostrun::library::relink
