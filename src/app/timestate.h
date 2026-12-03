#pragma once

// The Time page's logic with no widgets (was crates/app/src/time_page.rs):
// the clip open, the frame shown, the course and its markers, and what the
// page says about them: each marker's row, the timing against the course's
// best, the buttons' words, and how an auto-markers job or a commit went.

#include "library/auto.h"
#include "library/probe.h"
#include "library/store.h"
#include "timer/database.h"
#include "timer/models.h"
#include "timer/preview.h"

#include <QString>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace ghostrun::app::timepage {

/// Frames are decoded at most this tall: plenty to place a marker by.
inline constexpr std::uint32_t ViewHeight = 720;
/// Decoded frames kept, so stepping back and forth is instant.
inline constexpr std::size_t Cache = 60;

/// The clip being timed.
struct Open {
    library::Clip clip;
    /// The original's, for timing.
    library::MediaInfo info;
    /// What frames are read from: the proxy if there is one, else the original.
    QString view;
    library::MediaInfo viewInfo;
    std::int64_t frames = 1;
};

struct State {
    std::optional<Open> open;
    /// The frame shown (-1 before the first is asked for).
    std::int64_t position = -1;
    std::optional<timer::TimerDatabase> db;
    std::optional<QString> course;
    timer::MarkerFrames markers;
    std::map<QString, double> confidence;
    /// `hand`, or `auto` while every marker is still the auto-markers'.
    QString source = QStringLiteral("hand");
    /// The clip's stored run, if it has one.
    std::optional<QString> runId;
    /// The markers differ from the stored run (or there is none yet).
    bool unsaved = false;
    /// The chosen course's reference for auto-markers.
    std::optional<library::automarkers::Reference> reference;
    /// An auto-markers job is running.
    bool autoBusy = false;
    /// The clip waiting for its preview before it opens.
    std::optional<QString> waiting;
};

/// A move through the clip.
struct Step {
    enum class Kind : std::uint8_t { First, Last, By };
    Kind kind = Kind::By;
    /// For `By`: frames, or seconds if `seconds`.
    std::int64_t by = 0;
    bool seconds = false;

    static Step first() { return {Kind::First, 0, false}; }
    static Step last() { return {Kind::Last, 0, false}; }
    static Step frames(std::int64_t n) { return {Kind::By, n, false}; }
    static Step secondsBy(std::int64_t n) { return {Kind::By, n, true}; }
};

/// The frame `step` goes to from `position` (not yet clamped to the clip).
std::int64_t target(const Step &step, std::int64_t position, std::int64_t frames, double fps);

/// `M:SS.mmm`.
QString clock(double seconds);
/// 1st, 2nd, 3rd, 4th, 11th…
QString ordinal(std::size_t n);

/// The chosen course, if it's in the database.
const timer::Course *course(const State &state);
/// The markers' timing so far, once a clip and a course are chosen.
std::optional<timer::Preview> currentPreview(const State &state);
/// The course to show after the database (re)loads: the one chosen if it's
/// still there, else the one timed most recently, else the first.
std::optional<QString> keepCourse(const timer::TimerDatabase *db, const std::optional<QString> &chosen);
/// "Name (3 sectors)".
QString courseLabel(const timer::Course &course);

/// Takes in a just-opened clip with its draft (carried on with) or stored
/// run (its markers loaded); a new clip keeps the course chosen last.
/// Returns the frame to show first: Start if it's placed.
std::int64_t opened(
    State &state, Open open, const std::optional<library::Draft> &draft, const timer::RunRecord *run);
/// What the status line says once a clip is open.
QString openedStatus(const State &state, bool fromDraft);

/// A marker's row: "frame 120 · 0:04.000 · auto, 25% sure: check it", and
/// whether it's worth checking.
struct MarkerText {
    QString subtitle;
    bool check = false;
};
MarkerText markerText(const State &state, const QString &name);

/// A line of the timing grid.
struct TimingRow {
    QString name;
    QString time;
    QString delta;
    std::optional<double> deltaValue;
    bool fastest = false;
};
/// The sectors (only if there's more than one) and the lap.
std::vector<TimingRow> timingRows(const timer::Preview &preview);
/// "Would be 3rd of 7 on this course." and friends.
QString verdict(const timer::Preview &preview);

/// The big button's words: "Set S1 here" or "All markers set".
QString nextLabel(const std::optional<timer::Preview> &preview);
QString commitLabel(const State &state);
QString commitTip(const State &state);
bool canCommit(const State &state, const std::optional<timer::Preview> &preview);
QString discardLabel(const State &state);
/// Which run auto-markers place from.
QString referenceText(const State &state);
/// This clip's committed run could be the course's reference.
bool canUseAsReference(const State &state);

/// Places (or clears) a marker by hand.
void setMarker(State &state, const QString &name, std::optional<std::int64_t> frame);
/// Chooses another course, keeping the markers that belong on it. False if
/// it was chosen already.
bool changeCourse(State &state, const QString &id);
/// The draft to keep in the library: none once the markers are committed.
std::optional<library::Draft> draftToKeep(const State &state);

/// What an auto-markers job came to.
struct AutoOutcome {
    /// The placement to use, if any.
    std::optional<library::automarkers::Placement> use;
    /// Said before the placement's own words ("Looks like Upper (next…). "),
    /// or the whole status if there's nothing to use.
    QString note;
};
/// Markers placed from the chosen course's reference.
AutoOutcome placed(const Result<library::automarkers::Placement> &result);
/// The clip matched against every course: the best, unless none matched well.
AutoOutcome matched(const Result<std::vector<library::automarkers::Placement>> &result,
    const std::map<QString, QString> &courseNames);
/// Takes in a placement; returns the frame to show (Start), if placed.
std::optional<std::int64_t> usePlacement(State &state, const library::automarkers::Placement &placement);
/// "Placed from run_…: match good (0.12). Check S2 by eye, then commit."
QString placedStatus(const QString &note, const library::automarkers::Placement &placement);

/// "Saved as run_…: lap 1:02.345, −0.500 on the best. …"
QString commitStatus(const QString &id, const std::optional<timer::Preview> &preview);

} // namespace ghostrun::app::timepage
