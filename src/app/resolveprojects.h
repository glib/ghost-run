#pragma once

// Resolve's projects for the app (was crates/app/src/resolve_projects.rs,
// decision 0008): read from Resolve's own database (`library::resolvedb`)
// on the shared catalog's server, so removing local copies never takes away
// footage a project still being edited uses, and so the Videos page can
// list every project and timeline with how much of its footage is here and
// keep the videos linked to timelines up to date with what they use.

#include "base/error.h"
#include "library/footage.h"
#include "library/resolve_db.h"
#include "library/store.h"

#include <QString>
#include <QStringList>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace ghostrun::app::resolveprojects {

/// A project saved within this long counts as being edited: removing local
/// copies leaves its footage alone.
inline constexpr std::int64_t EditingDays = 60;

/// Why Resolve's projects can't be listed when no shared catalog is set up.
QString notSetUp();
/// When a project or timeline was last saved, for a list row: `2026-11-24`.
QString when(std::optional<std::int64_t> secs);

/// Every project in Resolve's database, or why not. None: no shared catalog
/// is set up, so there's nowhere to read them from.
Result<std::optional<std::vector<library::resolvedb::Project>>> load(const std::optional<QString> &database);

/// A timeline as the Videos page lists it.
struct Row {
    QString project;
    QString timeline;
    std::optional<std::int64_t> modified;
    library::resolvedb::Footage footage;
    /// The video linked to it, if any.
    std::optional<std::int64_t> video;
    /// The files it uses that aren't here (a dozen at most), each with what
    /// Ghost Run knows of it.
    QStringList away;
};

/// What the Videos page shows of Resolve.
struct Loaded {
    std::vector<library::resolvedb::Project> projects;
    /// Timelines with files, newest first.
    std::vector<Row> rows;
    /// Videos whose usage was brought up to date from their timeline.
    std::size_t updated = 0;
};

/// Lists `projects`' timelines (those with files) with their footage, and
/// records what each linked video's timeline uses now. `exists` says whether
/// a path is a file (the file system, but not in tests).
Result<Loaded> rowsOf(library::Library &library, std::vector<library::resolvedb::Project> projects,
    const library::Roots &roots, const std::function<bool(const QString &)> &exists);
/// Reads Resolve's projects and lists them (`rowsOf`). None: no shared
/// catalog is set up.
Result<std::optional<Loaded>> rows(const std::optional<QString> &database, const library::Roots &roots);

/// Takes out of `clips` the ones a Resolve project saved in the last
/// `EditingDays` uses (published videos' timelines aside), and says which
/// and why. Without a shared catalog there's nothing to check: all pass.
std::pair<std::vector<library::Clip>, QString> guard(
    std::vector<library::Clip> clips, const library::Roots &roots);

/// `guard`'s second half: keeps out the clips `used` names (clip key →
/// projects).
std::pair<std::vector<library::Clip>, QString> keepUsed(
    std::vector<library::Clip> clips, const std::map<QString, QStringList> &used);

} // namespace ghostrun::app::resolveprojects
