#pragma once

// DaVinci Resolve's projects, read straight from its project database (was
// crates/library/src/resolve_db.rs, decision 0008): Resolve keeps its
// project library in Postgres on resolve-db, the server the shared catalog
// is on, so Ghost Run can list every project, its timelines and the files
// each uses without Resolve running, and say which it has the footage for.
//
// Read only, always: the `ghost_run` role has `SELECT` on Resolve's database
// and nothing more, and the session is read-only too. Resolve doesn't
// document the schema; what's read (see resolve_db.rs) is the part community
// tools have worked out, corrected against the owner's own database:
// timeline → media pool item → bin → pool → project, and timeline →
// sequence → tracks (`Type` 0 video, 1 audio) → items (`MediaFilePath`,
// `In`, `Duration`). Everything is cast to text in SQL and parsed here.

#include "base/error.h"
#include "library/footage.h"
#include "library/shared.h"
#include "library/store.h"
#include "library/videos.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace ghostrun::library::resolvedb {

struct TimelineItem {
    QString path;
    /// On a video track (else audio).
    bool video = false;
    /// The first frame of the file used.
    std::int64_t firstFrame = 0;
    std::int64_t frames = 0;
    bool operator==(const TimelineItem &) const = default;
};

/// One of a project's timelines.
struct Timeline {
    QString name;
    std::optional<std::int64_t> modified;
    /// Its items with a file, video tracks first, in track and record order.
    std::vector<TimelineItem> items;

    /// Each file it uses, once, in the order first used.
    [[nodiscard]] QStringList files() const;
    /// Its video items, as the bridge's `read_timeline` gives them.
    [[nodiscard]] std::vector<videos::OnTimeline> onTimeline() const;
    bool operator==(const Timeline &) const = default;
};

/// A Resolve project.
struct Project {
    QString name;
    /// When Resolve last saved it, in seconds since the Unix epoch.
    std::optional<std::int64_t> modified;
    std::vector<Timeline> timelines;
    bool operator==(const Project &) const = default;
};

/// The databases on the server that look like Resolve's (they have
/// `SM_Project`) and that `cfg`'s user may read; `cfg.database` is where to
/// connect first (the shared catalog's).
Result<QStringList> databases(const shared::Config &cfg);
/// Resolve's database to read: `wanted` if set, else the only one found.
Result<shared::Config> pick(const shared::Config &cfg, const std::optional<QString> &wanted);

/// The tables and columns `read` needs.
struct Needed {
    const char *table;
    std::vector<const char *> columns;
};
const std::vector<Needed> &needed();

/// Every project in Resolve's database `cfg`, newest first, with its
/// timelines (newest first) and the files they use.
Result<std::vector<Project>> read(const shared::Config &cfg);

/// Finds the catalogued clip for a file a timeline names, quickly enough to
/// do for every timeline: by its path, its local copy's path, the original of
/// a local copy, else a camera name only one clip has. (No file system
/// lookups: `relink::find` is the careful version.)
class Matcher {
public:
    Matcher(const std::vector<Clip> &clips, const Roots &roots);
    [[nodiscard]] const Clip *find(const QString &path) const;
    [[nodiscard]] const Roots &roots() const { return m_roots; }

private:
    const Roots &m_roots;
    QHash<QString, const Clip *> m_byPath;
    QHash<QString, const Clip *> m_byCopy;
    QHash<QString, std::vector<const Clip *>> m_byName;
};

/// How much of a timeline's footage this machine has.
struct Footage {
    /// Files it uses (Ghost Run's overlays and captions left out).
    std::size_t files = 0;
    /// Of those, the ones here as the timeline names them.
    std::size_t here = 0;
    /// Catalogued clips not here: on the NAS, to copy down.
    std::size_t onNas = 0;
    /// Catalogued, here, but not where the timeline looks (to relink).
    std::size_t elsewhere = 0;
    /// Neither here nor in the catalog.
    std::size_t unknown = 0;

    /// Ready to open: every file is where the timeline looks for it.
    [[nodiscard]] bool ready() const { return here == files; }
    /// A few words for a list row.
    [[nodiscard]] QString text() const;
    bool operator==(const Footage &) const = default;
};

/// How much of `timeline`'s footage is here; `exists` says whether a path is
/// a file (the file system, but not in tests).
Footage footage(
    const Timeline &timeline, const Matcher &m, const std::function<bool(const QString &)> &exists);
/// The clips (by `organise::key`) a timeline uses.
QSet<QString> clipKeys(const Timeline &timeline, const Matcher &m);
/// The clips any timeline uses whose project Resolve saved at or after
/// `since` (seconds), with the project names; `skip` names (project,
/// timeline) pairs to leave out (published videos').
std::map<QString, QStringList> inUse(const std::vector<Project> &projects, const Matcher &m,
    std::int64_t since, const std::set<std::pair<QString, QString>> &skip);

} // namespace ghostrun::library::resolvedb
