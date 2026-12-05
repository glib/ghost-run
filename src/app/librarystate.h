#pragma once

// What the Library page knows and how it shows it (was the logic half of
// crates/app/src/library_page.rs): the views the panel offers, each clip's
// stored run, and each table cell's text, tooltip and order. No widgets: the
// page (librarypage.cpp) keeps a `State` and asks these functions.

#include "library/backup.h"
#include "library/footage.h"
#include "library/organise.h"
#include "library/scan.h"
#include "library/store.h"
#include "library/videos.h"
#include "timer/database.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace ghostrun::app::librarypage {

/// A stored run, as the Library shows it beside its clip.
struct RunInfo {
    QString id;
    QString courseId;
    QString course;
    std::optional<double> lap;
    /// Its place on the course's board (counted runs only).
    std::optional<std::size_t> rank;
    bool ignored = false;

    bool operator==(const RunInfo &) const = default;
};

/// Which clips the table shows.
struct View {
    enum class Kind : std::uint8_t {
        All,
        /// No stored run yet (drafts included).
        Untimed,
        /// No verified original on the NAS.
        NotOnNas,
        /// NAS clips with a local copy (or a proxy) here.
        Local,
        /// Clips with markers placed but not committed.
        Drafts,
        Picks,
        Rejected,
        /// In no video.
        Unused,
        /// In a video not published yet.
        InVideo,
        /// In a published video's final cut.
        Released,
        /// A course, by its id (`text`).
        Course,
        /// A ride, by its id (`text`, `organise::Ride::id`).
        Ride,
        /// A collection, by its id (`id`).
        Collection,
        /// A tag (`text`).
        Tag,
        /// A feature's attempts, by its id (`id`).
        Feature,
    };
    Kind kind = Kind::All;
    QString text;
    std::int64_t id = 0;

    static View of(Kind kind) { return {kind, {}, 0}; }
    static View course(QString id) { return {Kind::Course, std::move(id), 0}; }
    static View ride(QString id) { return {Kind::Ride, std::move(id), 0}; }
    static View collection(std::int64_t id) { return {Kind::Collection, {}, id}; }
    static View tag(QString tag) { return {Kind::Tag, std::move(tag), 0}; }
    static View feature(std::int64_t id) { return {Kind::Feature, {}, id}; }

    /// A course, ride, collection or feature: something the panel renames.
    [[nodiscard]] bool renamable() const;
    bool operator==(const View &) const = default;
};

/// The panel row's key for a view: "all", "untimed"… "course:<id>".
QString viewKey(const View &view);
/// The view for a panel row's key (else All clips).
View viewNamed(const QString &key);

/// Everything the page shows, as of the last scan and the last read of the
/// run database and catalog.
struct State {
    /// The folders the last scan covered.
    QStringList scanned;
    std::vector<library::Clip> clips;
    /// Lower-case clip file name (`runKey`) → its run.
    QHash<QString, RunInfo> runs;
    /// The database's courses: id, name.
    std::vector<std::pair<QString, QString>> courses;
    View view;
    std::optional<QString> runsError;
    /// Why the catalog is read-only (a shared one out of reach), or couldn't
    /// be opened.
    std::optional<QString> catalogOffline;
    /// Clips with markers placed but not committed.
    QHash<QString, library::Draft> drafted;
    QSet<QString> selected;
    /// Proxies being made now, and waiting to be.
    QSet<QString> making;
    QSet<QString> queued;
    bool busy = false;
    /// The filter: only clips without a proxy.
    bool onlyMissing = false;
    /// Whether each clip's original is on the NAS (from the import journal).
    QHash<QString, library::backup::Backup> backups;
    /// The NAS footage root and local root as of the last scan.
    library::Roots roots;
    /// What the local copies of NAS clips take, in bytes.
    std::uint64_t localBytes = 0;
    /// The names of the proxies on the NAS (`proxy::sharedName`), as of the
    /// last time the clips were read: another machine may have made them.
    QSet<QString> nasProxies;
    /// Tags, flags, collections, ride names, features.
    library::organise::Catalog catalog;
    /// Clip key → the kinds of video it's in.
    QHash<QString, library::videos::Used> uses;
    std::vector<library::organise::Ride> rides;
    /// Untimed clips whose Strava track passes a course's start: the
    /// course's name and how far into the clip.
    QHash<QString, std::pair<QString, double>> stravaHints;

    [[nodiscard]] const RunInfo *runOf(const QString &clip) const;
};

/// "clip" or "clips".
QString plural(std::size_t n, const QString &one, const QString &many);
/// `1:05`, or `1:02:05` past an hour.
QString duration(double seconds);
/// Bytes as GB, one decimal.
QString gb(std::uint64_t bytes);
/// `2026-08-26T20:00:00.123Z` → `2026-08-26 20:00`.
QString shortTime(const QString &stamp);
/// The scan's one-line summary: "3 clips found, 1 new or changed."
QString scanSummary(const library::scan::ScanReport &r);

/// The name a stored run would know the clip by: an editing copy
/// (`clip.MP4.mov`) is the original (`clip.MP4`), lower case.
QString runKey(const QString &path);
/// Each run by the name its clip would have, with its course, lap and place
/// on the course's board.
QHash<QString, RunInfo> runsByClip(const timer::TimerDatabase &db);
/// "2:31.400 · best", "2:31.400 · #3", or just the lap for an unranked run.
QString lapText(const RunInfo &r);
/// "3 clips ticked · 2 timed" for the bar over the table.
QString tickedText(std::size_t clips, std::size_t runs);
/// The run ids of the ticked clips that have runs, sorted, once each.
QStringList tickedRuns(const State &s);

/// Whether a NAS clip has anything on this machine: its local copy, or its
/// proxy alone (decision 0009).
bool here(const library::Clip &clip);
/// Whether the clip's original is safe: on the NAS, or verified there.
bool safe(const State &s, const QString &clip);
/// Whether the NAS has a proxy of this NAS clip (made on any machine).
bool nasProxy(const State &s, const library::Clip &clip);
/// Whether a clip with this run (or none) shows in `view`, for the views the
/// run decides. `safe`: its original is verified on the NAS. `local`: it's a
/// NAS clip with a local copy or a proxy here.
bool shownIn(const View &view, const RunInfo *run, bool safe, bool local);
/// Whether `clip` shows in `view`.
bool shows(const State &s, const View &view, const library::Clip &clip);

/// The table's columns, in order: title, width, and which cell (`cell`).
struct Column {
    const char *title;
    int width;
    int cell;
    /// Hidden until shown from the header's menu.
    bool hidden = false;
};
inline constexpr std::array<Column, 10> Columns {{
    {"Clip", 300, 0},
    {"Tags", 180, 9},
    {"Course", 150, 5},
    {"Lap", 110, 6},
    {"Recorded", 175, 1, true},
    {"Length", 70, 2},
    {"Proxy", 90, 4},
    {"Stored", 120, 8},
    {"Video", 190, 3, true},
    {"Folder", 200, 7, true},
}};
/// The cells: what `cell` takes.
enum Cell : std::uint8_t {
    CellClip = 0,
    CellRecorded = 1,
    CellLength = 2,
    CellVideo = 3,
    CellProxy = 4,
    CellCourse = 5,
    CellLap = 6,
    CellFolder = 7,
    CellStored = 8,
    CellTags = 9,
};

/// A cell's text and tooltip.
struct Text {
    QString text;
    std::optional<QString> tip;
    bool operator==(const Text &) const = default;
};
/// A clip's first line: its ride's name and the time, else when it was
/// recorded ("Tue 24 Nov 2026, 09:30"), else its file name.
QString clipTitle(const State &s, const library::Clip &clip);
Text cell(const State &s, const library::Clip &clip, int cell);
/// The Tags cell: the flag, then the tags.
Text tagsText(const State &s, const library::Clip &clip);
/// A draft's Course cell: its course and, for auto-placed markers, how many
/// are worth checking by eye.
Text draftText(const State &s, const library::Draft &d);
/// The Stored cell for a clip whose original is on the NAS.
Text nasText(const State &s, const library::Clip &clip);
/// The Stored cell otherwise: whether the original is verified on the NAS.
Text backupText(const library::backup::Backup *backup);
/// How the Stored cell is coloured.
enum class Tone : std::uint8_t { None, Good, Warning, Bad };
Tone storedTone(const State &s, const library::Clip &clip);
Tone proxyTone(const library::Clip &clip);

/// Text ignoring case, with empty text after the rest.
std::weak_ordering textOrder(const QString &a, const QString &b);
/// Numbers, with none after the rest.
std::partial_ordering numberOrder(std::optional<double> a, std::optional<double> b);
/// How cell `cell` orders two clips: by what it shows, numbers as numbers,
/// empty cells last, then by path so the order is stable. True if `a` comes
/// first.
bool lessThan(const State &s, const library::Clip &a, const library::Clip &b, int cell);

/// The clips "Make proxies" works on: the ticked ones, or else every readable
/// clip without a good proxy that's on this machine. A NAS clip's goes beside
/// where its local copy goes (decision 0009), so without a local copy only a
/// ticked one gets one (from the NAS's, or made).
std::vector<library::Clip> proxyQueue(const State &s);
/// What the proxies would take and how long the footage is: the Make proxies
/// question.
QString proxiesQuestion(const std::vector<library::Clip> &queue);

/// The panel's rows: views, then Collections, Features, Tags, Courses and
/// Rides, each with how many clips it shows. A row with an empty key is a
/// section heading.
struct PanelRow {
    QString key;
    QString title;
    std::size_t count = 0;
};
std::vector<PanelRow> panelRows(const State &s);
/// After the catalog or run database changed: All clips if the view's
/// course, ride, collection, tag or feature is gone.
void keepView(State &s);

/// The tags typed in a box: comma separated, trimmed, no duplicates
/// (ignoring case).
QStringList newTags(const QString &text);
/// How many of the ticked clips have each tag in use.
struct TagState {
    QString tag;
    bool all = false;
    bool some = false;
    bool operator==(const TagState &) const = default;
};
std::vector<TagState> tagStates(const State &s, const QStringList &keys);

} // namespace ghostrun::app::librarypage
