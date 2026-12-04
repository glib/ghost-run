#pragma once

// What the Videos page shows and does, without widgets (was in
// crates/app/src/videos_page.rs): its rows' words, the choices the New video
// dialog offers, and the work on Resolve's timelines its buttons start:
// reading a video's timeline back, linking the open timeline as a video and
// finding the clips whose local copies can go once a video is published.
// The bridge calls block: the page runs them off the UI thread.

#include "app/librarystate.h"
#include "app/resolvebridge.h"
#include "base/error.h"
#include "library/footage.h"
#include "library/organise.h"
#include "library/store.h"
#include "library/videos.h"
#include "timer/database.h"

#include <QDate>
#include <QHash>
#include <QString>
#include <QStringList>
#include <optional>
#include <vector>

namespace ghostrun::app::videospage {

/// Each counted run (committed, not ignored) by its clip's name (`runKey`).
QHash<QString, librarypage::RunInfo> countedRuns(const timer::TimerDatabase &db);

/// Whether a list row's texts match the search box (lower case; empty matches all).
bool matches(const QString &search, const QStringList &texts);
/// A video's line under its title in the list: "Ridge laps · Planned · 3 clips".
QString listLine(const library::videos::Video &video, const QHash<QString, QString> &kinds);
/// An item's line: when it was recorded, its length, and its run's course.
QString itemText(
    const library::videos::Item &item, const library::Clip *clip, const librarypage::RunInfo *run);
/// A card's line: its words, its smaller line, how long it shows.
QString cardText(const library::videos::Card &card);
/// What the In Resolve row says: its project and timeline and how many
/// clips it uses, or that it isn't built yet.
QString resolveText(const library::videos::Video &video, std::size_t used, bool readBack);
/// ", and x.mp4, which isn't in it" or ", and 3 files that aren't in it (x.mp4…)".
QString missingText(const QStringList &missing);
/// Whether `text` is a date written YYYY-MM-DD.
bool isDate(const QString &text);
/// `video` set to `status`; Published dates it `today` if it has no date.
library::videos::Video withStatus(
    library::videos::Video video, library::videos::Status status, const QDate &today);

/// One of the New video dialog's choices: what it's known by, and its words.
struct Choice {
    QString id;
    QString text;
    bool operator==(const Choice &) const = default;
};
/// Counted runs, newest first: "Ridge · 2026-11-24 · 1:23.4".
std::vector<Choice> runChoices(const timer::TimerDatabase &db);
/// Courses with counted runs: "Ridge (3 runs)".
std::vector<Choice> courseChoices(const timer::TimerDatabase &db);
std::vector<Choice> tagChoices(const library::organise::Catalog &catalog);
std::vector<Choice> collectionChoices(const library::organise::Catalog &catalog);
std::vector<Choice> rideChoices(
    const library::organise::Catalog &catalog, const std::vector<library::Clip> &clips);
std::vector<Choice> featureChoices(const library::organise::Catalog &catalog);

/// The clips on a timeline, as the bridge read it.
struct Read {
    QString project;
    QString timeline;
    std::vector<library::videos::OnTimeline> found;
};
/// What's on `timeline` in `project` (the open ones when none).
Result<Read> readTimeline(const resolve::Bridge &bridge, const std::optional<QString> &project,
    const std::optional<QString> &timeline);
/// Reads video `id`'s timeline and records what it uses; what it found.
Result<QString> recordTimeline(const resolve::Bridge &bridge, std::int64_t id);
/// Links `timeline` in `project` as a video (the one already linked to it,
/// else a new one), with its clips as its items if it has none, and records
/// what it uses: the video's id and what was linked.
Result<std::pair<std::int64_t, QString>> linkFound(library::Library &library, const QString &project,
    const QString &timeline, const std::vector<library::videos::OnTimeline> &found);
/// Video `id`'s clips on the NAS with a local copy here that no other
/// unpublished video needs.
Result<std::vector<library::Clip>> freeableClips(
    library::Library &library, std::int64_t id, const library::Roots &roots);
/// What asking to remove `clips`' local copies says (after `note`, if any).
QString freeText(std::size_t clips, std::uint64_t bytes, const QString &note);

} // namespace ghostrun::app::videospage
