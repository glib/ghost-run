#pragma once

// Video kinds (was crates/library/src/kinds.rs, decision 0005): a kind is a
// TOML template saying what a video is made from (one run, the runs on a
// course, or the clips with a tag, in a collection, a ride or a feature's
// attempts) and its sections in order. `plan` turns a kind and its input
// into a video's title and items. Ghost Run carries neutral examples
// (`kinds/` in the repo, built in); a folder of your own replaces them by id
// or adds more (`all`).

#include "base/error.h"
#include "library/organise.h"
#include "library/store.h"
#include "library/strava.h"
#include "library/videos.h"
#include "timer/database.h"
#include "timer/tracks.h"

#include <QString>
#include <QStringList>
#include <optional>
#include <variant>
#include <vector>

namespace ghostrun::library::kinds {

/// What a kind is made from.
enum class Input : std::uint8_t {
    /// One run, by its id.
    Run,
    /// A course's runs, by the course's id.
    Course,
    /// The clips with a tag.
    Tag,
    /// A collection's clips, by its id.
    Collection,
    /// A ride's clips, by its id.
    Ride,
    /// A feature's attempts, by its id.
    Feature,
};
/// Whether it's made from runs in the run database, not the catalog.
bool fromRuns(Input input);

/// Which of the input's runs.
enum class Pick : std::uint8_t {
    /// The run given, or every counted run on the course in the order ridden.
    All,
    /// The first counted run, each new personal best, the latest.
    Progression,
};
enum class Part : std::uint8_t {
    Whole,
    /// From the Start marker less `leadIn` seconds to Finish plus `leadOut`.
    Timed,
};
enum class Timer : std::uint8_t {
    On,
    Off,
    /// Off to start with; switched on per clip.
    Optional,
};

struct CardSection {
    videos::CardKind kind = videos::CardKind::Title;
    QString text;
    QString subtitle;
    double seconds = 3.0;
    bool operator==(const CardSection &) const = default;
};
struct RunsSection {
    Pick pick = Pick::All;
    Part part = Part::Whole;
    double leadIn = 0;
    double leadOut = 0;
    Timer timer = Timer::Optional;
    bool operator==(const RunsSection &) const = default;
};
/// The input's clips, in the order recorded, rejects left out.
struct ClipsSection {
    /// For clips that are stored runs.
    Timer timer = Timer::Optional;
    /// Shown low on each clip; empty for none. Parts that come out empty
    /// between " · " are dropped.
    QString caption;
    /// A title card before each ride's clips; empty for none.
    QString rideTitle;
    QString rideSubtitle;
    double rideSeconds = 3.0;
    bool operator==(const ClipsSection &) const = default;
};
using Section = std::variant<CardSection, RunsSection, ClipsSection>;

struct Kind {
    QString id;
    QString name;
    QString description;
    Input input = Input::Run;
    /// The video's title.
    QString title;
    std::vector<Section> sections;
    bool operator==(const Kind &) const = default;
};

Result<Kind> parse(const QByteArray &text);
/// The kinds Ghost Run carries.
std::vector<Kind> builtIn();
/// The built-in kinds with `folder`'s `*.toml` replacing them by id or added
/// after; and a line for each file that couldn't be read.
std::pair<std::vector<Kind>, QStringList> all(const std::optional<QString> &folder);

/// A kind's video: its title and items.
struct Plan {
    QString title;
    std::vector<videos::Item> items;
    bool operator==(const Plan &) const = default;
};

/// What kinds are made from.
struct Sources {
    const timer::TimerDatabase &db;
    const std::vector<Clip> &clips;
    const organise::Catalog &catalog;
    /// Strava's activities, for captions' stats.
    const strava::Index *strava = nullptr;
};

/// The video `kind` makes of `input` (the id of a run, course, collection,
/// ride or feature, or a tag).
Result<Plan> plan(const Kind &kind, const QString &input, const Sources &sources);
/// The first point, each new best, and the last: run ids in the order ridden.
QStringList progression(const std::vector<timer::tracks::Point> &history);
/// A lap to a tenth: `1:23.4`.
QString lapText(double seconds);

} // namespace ghostrun::library::kinds
