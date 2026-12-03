#pragma once

// Resolve's projects for the app (was crates/app/src/resolve_projects.rs,
// decision 0008): read from Resolve's own database (`library::resolvedb`)
// on the shared catalog's server, so removing local copies never takes away
// footage a project still being edited uses. The Videos page's list of
// projects and timelines comes with step 14.

#include "base/error.h"
#include "library/footage.h"
#include "library/resolve_db.h"
#include "library/store.h"

#include <QString>
#include <QStringList>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace ghostrun::app::resolveprojects {

/// A project saved within this long counts as being edited: removing local
/// copies leaves its footage alone.
inline constexpr std::int64_t EditingDays = 60;

/// Every project in Resolve's database, or why not. None: no shared catalog
/// is set up, so there's nowhere to read them from.
Result<std::optional<std::vector<library::resolvedb::Project>>> load(const std::optional<QString> &database);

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
