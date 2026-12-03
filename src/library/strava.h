#pragma once

// Strava (was crates/library/src/strava.rs, decision 0005): matching a
// clip's recording time to an activity's per-second streams says where and
// how fast it was filmed. This is the catalog's half: activities, streams
// and segment efforts as stored, what they say about clips and courses.
// Signing in and syncing come with step 8 (#109).
//
// Times are the clock where the ride was (what cameras record), kept as
// QDateTimes in UTC with no zone meant, like chrono's NaiveDateTime.

#include "base/error.h"
#include "library/store.h"
#include "timer/database.h"

#include <QDateTime>
#include <QHash>
#include <QString>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace ghostrun::library::strava {

/// How far a clip may start outside an activity and still be matched to it.
inline constexpr std::int64_t SlackSeconds = 120;
/// How close a clip must pass a course's start for the course to be suggested.
inline constexpr double NearMetres = 40.0;

using Time = QDateTime;

struct Activity {
    std::int64_t id = 0;
    QString name;
    QString sport;
    /// Its start on the clock where it was ridden.
    Time startLocal;
    std::int64_t elapsedSeconds = 0;
    double distanceM = 0;
    double climbM = 0;

    /// Whether a clip recorded at `t` was filmed in it (with `SlackSeconds` either side).
    [[nodiscard]] bool covers(const Time &t) const;
    bool operator==(const Activity &) const = default;
};

/// A clip's share of an activity.
struct Span {
    /// km ridden before the clip starts.
    std::optional<double> distanceKm;
    std::optional<double> topKmh;
    std::optional<double> averageKmh;
    std::optional<double> averageBpm;
    /// m climbed during the clip.
    std::optional<double> climbM;
    bool operator==(const Span &) const = default;
};

/// An activity's per-second record. `time` is seconds from its start; the
/// others line up with it and are empty when the activity has none.
struct Streams {
    std::vector<double> time;
    std::vector<std::pair<double, double>> latlng;
    /// m/s.
    std::vector<double> velocity;
    std::vector<double> heartrate;
    /// m.
    std::vector<double> altitude;
    /// m from the start.
    std::vector<double> distance;

    /// Strava's `key_by_type` streams reply.
    static Streams fromStrava(const Json &v);
    /// The catalog's JSON (serde's of the Rust struct), and reading it back.
    [[nodiscard]] QByteArray toJson() const;
    static Result<Streams> fromJson(const QByteArray &text);

    /// The samples from `from` to `to` seconds into the activity.
    [[nodiscard]] std::pair<std::size_t, std::size_t> range(double from, double to) const;
    /// Where the rider was `t` seconds in (the nearest sample).
    [[nodiscard]] std::optional<std::pair<double, double>> position(double t) const;
    /// The stats for `from` to `to` seconds in.
    [[nodiscard]] std::optional<Span> span(double from, double to) const;
    bool operator==(const Streams &) const = default;
};

/// A segment effort in an activity.
struct Effort {
    std::int64_t activity = 0;
    std::int64_t segment = 0;
    QString name;
    Time startLocal;
    double elapsedSeconds = 0;
    bool operator==(const Effort &) const = default;
};

/// `2026-11-24T09:28:00Z` (Strava's local times carry a Z they don't mean).
std::optional<Time> localTime(const QString &text);
/// When a clip's recording started, by the camera's clock.
std::optional<Time> recorded(const Clip &clip);

/// Everything synced, read at once.
struct Index {
    std::vector<Activity> activities;
    std::map<std::int64_t, Streams> streams;
    std::vector<Effort> efforts;
    /// Activity → how far the camera's clock was off, in seconds (positive: the camera ahead).
    std::map<std::int64_t, double> offsets;

    /// The activity a clip recorded at `t` was filmed in.
    [[nodiscard]] const Activity *activityAt(const Time &t) const;
    /// Where in its activity a moment by the camera's clock falls.
    [[nodiscard]] std::optional<std::pair<const Activity *, double>> locate(const Time &t) const;
    /// A clip's stats: the part of its activity from `from` to `to` seconds into the clip.
    [[nodiscard]] std::optional<Span> clipSpan(const Clip &clip, double from, double to) const;
    /// Each activity's camera clock offset from runs (camera Start, course segment).
    void correctClocks(const std::vector<std::pair<Time, std::int64_t>> &runs);
    /// The segment most of `windows` overlap with an effort on.
    [[nodiscard]] std::optional<std::int64_t> segmentFor(
        const std::vector<std::pair<Time, Time>> &windows) const;
    /// A segment's efforts, oldest first.
    [[nodiscard]] std::vector<const Effort *> effortsOn(std::int64_t segment) const;
};

/// What timed runs tell about courses through Strava.
struct Courses {
    /// Course id → the Strava segment its runs are efforts on.
    std::map<QString, std::int64_t> segments;
    /// Course id → where its runs start (the median of their positions).
    std::map<QString, std::pair<double, double>> starts;

    /// The course whose start a clip passes within `NearMetres` of, and how
    /// many seconds into the clip; the first passed if several.
    [[nodiscard]] std::optional<std::pair<QString, double>> near(const Index &index, const Clip &clip) const;
    /// A course's segment name and its efforts, oldest first.
    [[nodiscard]] std::optional<std::pair<QString, std::vector<const Effort *>>> segment(
        const Index &index, const QString &course) const;
    bool operator==(const Courses &) const = default;
};

/// Learns each course's segment and start from its stored runs, and (into
/// `index`) each activity's camera clock offset.
Courses learn(Index &index, const timer::TimerDatabase &db, const std::vector<Clip> &clips);
/// Metres between two points.
double metres(std::pair<double, double> a, std::pair<double, double> b);

// ---- The catalog ----

Result<std::vector<Activity>> activities(Library &library);
Result<void> setActivity(Library &library, const Activity &a);
/// Activities whose streams and efforts have been read.
Result<std::vector<std::int64_t>> detailed(Library &library);
Result<void> setDetail(
    Library &library, std::int64_t activity, const Streams &streams, const std::vector<Effort> &efforts);
Result<std::optional<Streams>> streams(Library &library, std::int64_t activity);
/// Everything synced.
Result<Index> index(Library &library);
/// Forgets everything synced from Strava.
Result<void> clear(Library &library);

} // namespace ghostrun::library::strava
