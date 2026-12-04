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
#include "ingest/model.h"
#include "library/footage.h"
#include "library/organise.h"
#include "library/relink.h"
#include "library/store.h"
#include "library/videos.h"
#include "timer/database.h"

#include <QDate>
#include <QHash>
#include <QString>
#include <QStringList>
#include <functional>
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
/// Links the timeline open in Resolve as a video (`linkFound`).
Result<std::pair<std::int64_t, QString>> linkTimeline(const resolve::Bridge &bridge);

/// A Resolve project's files, matched to the Library: what bringing its
/// footage back would do.
struct Found {
    QString project;
    std::optional<QString> timeline;
    /// The whole project, not just the timeline.
    bool whole = false;
    library::relink::Plan plan;
    /// Free space where local copies go.
    std::optional<std::uint64_t> free;
    /// Open the project and timeline in Resolve (starting it if need be)
    /// instead of working on the one open.
    bool open = false;
};
/// The files the project open in Resolve uses (its open timeline's, or
/// the whole project's), matched to the Library.
Result<Found> findFootage(const resolve::Bridge &bridge, const library::Roots &roots, bool whole);
/// What bringing the footage back will do, in a few sentences.
QString planText(const Found &found);
/// The bring-back dialog's heading.
QString planHeading(const Found &found);
/// Says each step of a long job.
using Progress = std::function<void(const QString &)>;
/// Opens `project` (at `timeline`) in Resolve, starting it if need be.
Result<void> openInResolve(const resolve::Bridge &bridge, const QString &project,
    const std::optional<QString> &timeline, const Progress &progress);
/// Copies the plan's NAS clips here (or, with `proxies`, only the proxies of
/// those the project names at their fixed local paths: decision 0009),
/// points Resolve at each clip's file (or links its proxy) and links the
/// open timeline as a video: the video, if one was linked, and a sentence.
Result<std::pair<std::optional<std::int64_t>, QString>> bringBack(const resolve::Bridge &bridge,
    const library::Roots &roots, const Found &found, bool proxies, const ingest::Cancel &cancel,
    const Progress &progress);

} // namespace ghostrun::app::videospage
