#include "library/strava.h"

#include "library/auto.h"

#include <QTimeZone>
#include <algorithm>
#include <cmath>
#include <compare>
#include <numbers>

namespace ghostrun::library::strava {

namespace {

QString formatTime(const Time &t)
{
    return t.toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss"));
}

/// chrono's `NaiveDateTime::parse_from_str(text, "%Y-%m-%d<sep>%H:%M:%S")`.
std::optional<Time> naive(QStringView text, QChar separator)
{
    if (text.size() != 19 || text[10] != separator) {
        return std::nullopt;
    }
    const QDate date = QDate::fromString(text.left(10), u"yyyy-MM-dd");
    const QTime time = QTime::fromString(text.mid(11), u"HH:mm:ss");
    if (!date.isValid() || !time.isValid()) {
        return std::nullopt;
    }
    return QDateTime(date, time, QTimeZone::UTC);
}

double secondsBetween(const Time &from, const Time &to)
{
    return static_cast<double>(from.msecsTo(to)) / 1000.0;
}

/// chrono's `Duration::milliseconds((seconds * 1000.0) as i64)`.
Time plusSeconds(const Time &t, double seconds)
{
    return t.addMSecs(static_cast<std::int64_t>(seconds * 1000.0));
}

std::vector<double> numbersIn(const Json &v)
{
    std::vector<double> out;
    if (const auto *a = v.array()) {
        for (const Json &n : *a) {
            if (const auto d = n.number()) {
                out.push_back(*d);
            }
        }
    }
    return out;
}

Json toArray(const std::vector<double> &v)
{
    Json::Array out;
    out.reserve(v.size());
    for (const double d : v) {
        out.emplace_back(d);
    }
    return out;
}

/// serde's `Vec<f64>`: every element a number.
Result<std::vector<double>> strictNumbers(const Json &v, const char *field)
{
    const auto *a = v.array();
    if (a == nullptr) {
        return fail(
            QStringLiteral("invalid type for `%1`: expected a sequence").arg(QLatin1StringView(field)));
    }
    std::vector<double> out;
    for (const Json &n : *a) {
        const auto d = n.number();
        if (!d) {
            return fail(QStringLiteral("invalid type in `%1`: expected f64").arg(QLatin1StringView(field)));
        }
        out.push_back(*d);
    }
    return out;
}

double mean(const std::vector<double> &v)
{
    double sum = 0;
    for (const double d : v) {
        sum += d;
    }
    return sum / static_cast<double>(v.size());
}

} // namespace

bool Activity::covers(const Time &t) const
{
    const Time from = startLocal.addSecs(-SlackSeconds);
    const Time to = startLocal.addSecs(elapsedSeconds + SlackSeconds);
    return from <= t && t <= to;
}

Streams Streams::fromStrava(const Json &v)
{
    Streams s;
    s.time = numbersIn(v["time"]["data"]);
    if (const auto *a = v["latlng"]["data"].array()) {
        for (const Json &p : *a) {
            const auto *pair = p.array();
            const auto lat = pair != nullptr && !pair->empty() ? (*pair)[0].number() : std::nullopt;
            const auto lng = pair != nullptr && pair->size() > 1 ? (*pair)[1].number() : std::nullopt;
            if (lat && lng) {
                s.latlng.emplace_back(*lat, *lng);
            }
        }
    }
    s.velocity = numbersIn(v["velocity_smooth"]["data"]);
    s.heartrate = numbersIn(v["heartrate"]["data"]);
    s.altitude = numbersIn(v["altitude"]["data"]);
    s.distance = numbersIn(v["distance"]["data"]);
    return s;
}

QByteArray Streams::toJson() const
{
    Json::Array points;
    for (const auto &[lat, lng] : latlng) {
        points.emplace_back(Json::Array {lat, lng});
    }
    return Json(Json::Object {
                    {QStringLiteral("time"), toArray(time)},
                    {QStringLiteral("latlng"), Json(std::move(points))},
                    {QStringLiteral("velocity"), toArray(velocity)},
                    {QStringLiteral("heartrate"), toArray(heartrate)},
                    {QStringLiteral("altitude"), toArray(altitude)},
                    {QStringLiteral("distance"), toArray(distance)},
                })
        .compact();
}

Result<Streams> Streams::fromJson(const QByteArray &text)
{
    QString error;
    const auto json = Json::parse(text, &error);
    if (!json) {
        return fail(error);
    }
    if (json->object() == nullptr) {
        return fail(QStringLiteral("invalid type: expected struct Streams"));
    }
    Streams s;
    const Json *time = json->get(u"time");
    if (time == nullptr) {
        return fail(QStringLiteral("missing field `time`"));
    }
    GR_LET(t, strictNumbers(*time, "time"));
    s.time = std::move(t);
    for (auto [key, out] : {std::pair {"velocity", &s.velocity}, std::pair {"heartrate", &s.heartrate},
             std::pair {"altitude", &s.altitude}, std::pair {"distance", &s.distance}}) {
        if (const Json *v = json->get(QLatin1StringView(key))) {
            GR_LET(n, strictNumbers(*v, key));
            *out = std::move(n);
        }
    }
    if (const Json *v = json->get(u"latlng")) {
        const auto *a = v->array();
        if (a == nullptr) {
            return fail(QStringLiteral("invalid type for `latlng`: expected a sequence"));
        }
        for (const Json &p : *a) {
            const auto *pair = p.array();
            if (pair == nullptr || pair->size() != 2 || !(*pair)[0].number() || !(*pair)[1].number()) {
                return fail(QStringLiteral("invalid `latlng`: expected a tuple of 2 numbers"));
            }
            s.latlng.emplace_back(*(*pair)[0].number(), *(*pair)[1].number());
        }
    }
    return s;
}

std::pair<std::size_t, std::size_t> Streams::range(double from, double to) const
{
    const auto a = static_cast<std::size_t>(std::ranges::lower_bound(time, from) - time.begin());
    const auto b = static_cast<std::size_t>(std::ranges::upper_bound(time, to) - time.begin());
    return {a, std::max(a, b)};
}

std::optional<std::pair<double, double>> Streams::position(double t) const
{
    if (time.empty()) {
        return std::nullopt;
    }
    const auto i = std::min(
        static_cast<std::size_t>(std::ranges::lower_bound(time, t) - time.begin()), time.size() - 1);
    if (i >= latlng.size()) {
        return std::nullopt;
    }
    return latlng[i];
}

std::optional<Span> Streams::span(double from, double to) const
{
    const auto [a, b] = range(from, to);
    if (a == b) {
        return std::nullopt;
    }
    const auto slice = [&](const std::vector<double> &v) -> std::optional<std::vector<double>> {
        if (b > v.size()) {
            return std::nullopt;
        }
        return std::vector<double>(
            v.begin() + static_cast<std::ptrdiff_t>(a), v.begin() + static_cast<std::ptrdiff_t>(b));
    };
    Span out;
    if (a < distance.size()) {
        out.distanceKm = distance[a] / 1000.0;
    }
    if (const auto speed = slice(velocity)) {
        double top = 0.0;
        for (const double v : *speed) {
            top = std::fmax(top, v);
        }
        out.topKmh = top * 3.6;
        out.averageKmh = mean(*speed) * 3.6;
    }
    if (const auto hr = slice(heartrate)) {
        out.averageBpm = mean(*hr);
    }
    if (const auto alt = slice(altitude)) {
        double climb = 0.0;
        for (std::size_t i = 1; i < alt->size(); ++i) {
            climb += std::fmax((*alt)[i] - (*alt)[i - 1], 0.0);
        }
        out.climbM = climb;
    }
    return out;
}

std::optional<Time> localTime(const QString &text)
{
    if (text.size() < 19) {
        return std::nullopt;
    }
    return naive(QStringView(text).left(19), QLatin1Char('T'));
}

std::optional<Time> recorded(const Clip &clip)
{
    if (!clip.recorded) {
        return std::nullopt;
    }
    return naive(*clip.recorded, QLatin1Char(' '));
}

const Activity *Index::activityAt(const Time &t) const
{
    const auto it = std::ranges::find_if(activities, [&](const Activity &a) { return a.covers(t); });
    return it == activities.end() ? nullptr : &*it;
}

std::optional<std::pair<const Activity *, double>> Index::locate(const Time &t) const
{
    const Activity *a = activityAt(t);
    if (a == nullptr) {
        return std::nullopt;
    }
    const auto offset = offsets.find(a->id);
    return std::pair(a, secondsBetween(a->startLocal, t) - (offset == offsets.end() ? 0.0 : offset->second));
}

std::optional<Span> Index::clipSpan(const Clip &clip, double from, double to) const
{
    const auto t = recorded(clip);
    if (!t) {
        return std::nullopt;
    }
    const auto located = locate(*t);
    if (!located) {
        return std::nullopt;
    }
    const auto s = streams.find(located->first->id);
    if (s == streams.end()) {
        return std::nullopt;
    }
    return s->second.span(located->second + from, located->second + to);
}

void Index::correctClocks(const std::vector<std::pair<Time, std::int64_t>> &runs)
{
    std::map<std::int64_t, std::vector<double>> found;
    for (const auto &[start, segment] : runs) {
        const Activity *a = activityAt(start);
        if (a == nullptr) {
            continue;
        }
        std::optional<double> best;
        for (const Effort &e : efforts) {
            if (e.activity != a->id || e.segment != segment) {
                continue;
            }
            const double d = secondsBetween(e.startLocal, start);
            if (std::abs(d) < static_cast<double>(SlackSeconds)
                && (!best || std::is_lt(std::strong_order(std::abs(d), std::abs(*best))))) {
                best = d;
            }
        }
        if (best) {
            found[a->id].push_back(*best);
        }
    }
    for (auto &[id, ds] : found) {
        std::ranges::sort(ds, [](double x, double y) { return std::is_lt(std::strong_order(x, y)); });
        offsets[id] = ds[ds.size() / 2];
    }
}

std::optional<std::int64_t> Index::segmentFor(const std::vector<std::pair<Time, Time>> &windows) const
{
    std::map<std::int64_t, std::size_t> counts;
    for (const auto &[start, finish] : windows) {
        std::vector<std::int64_t> seen;
        const std::int64_t run = start.msecsTo(finish);
        for (const Effort &e : efforts) {
            const Time end = plusSeconds(e.startLocal, e.elapsedSeconds);
            const std::int64_t overlap = std::max(start, e.startLocal).msecsTo(std::min(finish, end));
            const double ratio
                = e.elapsedSeconds * 1000.0 / static_cast<double>(std::max<std::int64_t>(run, 1));
            if (overlap * 2 > run && ratio >= 0.5 && ratio <= 2.0
                && std::ranges::find(seen, e.segment) == seen.end()) {
                seen.push_back(e.segment);
                ++counts[e.segment];
            }
        }
    }
    // The most windows; the lowest id of those.
    std::optional<std::pair<std::int64_t, std::size_t>> best;
    for (const auto &[id, n] : counts) {
        if (!best || n > best->second) {
            best = std::pair(id, n);
        }
    }
    return best ? std::optional<std::int64_t>(best->first) : std::nullopt;
}

std::vector<const Effort *> Index::effortsOn(std::int64_t segment) const
{
    std::vector<const Effort *> out;
    for (const Effort &e : efforts) {
        if (e.segment == segment) {
            out.push_back(&e);
        }
    }
    std::ranges::stable_sort(
        out, [](const Effort *a, const Effort *b) { return a->startLocal < b->startLocal; });
    return out;
}

std::optional<std::pair<QString, double>> Courses::near(const Index &index, const Clip &clip) const
{
    const auto t = recorded(clip);
    const auto located = t ? index.locate(*t) : std::nullopt;
    if (!located) {
        return std::nullopt;
    }
    const auto s = index.streams.find(located->first->id);
    if (s == index.streams.end() || !clip.info) {
        return std::nullopt;
    }
    const Streams &streams = s->second;
    const MediaInfo &info = *clip.info;
    std::optional<double> length = info.durationSeconds;
    if (!length && info.frames) {
        length = static_cast<double>(*info.frames) / std::max(info.fps(), 1.0);
    }
    if (!length) {
        return std::nullopt;
    }
    const double t0 = located->second;
    const auto [from, to] = streams.range(t0, t0 + *length);
    for (std::size_t i = from; i < to; ++i) {
        if (i >= streams.latlng.size()) {
            break;
        }
        const auto p = streams.latlng[i];
        std::optional<std::pair<QString, double>> closest;
        for (const auto &[course, start] : starts) {
            const double m = metres(p, start);
            if (m <= NearMetres && (!closest || std::is_lt(std::strong_order(m, closest->second)))) {
                closest = std::pair(course, m);
            }
        }
        if (closest) {
            return std::pair(closest->first, streams.time[i] - t0);
        }
    }
    return std::nullopt;
}

std::optional<std::pair<QString, std::vector<const Effort *>>> Courses::segment(
    const Index &index, const QString &course) const
{
    const auto it = segments.find(course);
    if (it == segments.end()) {
        return std::nullopt;
    }
    auto efforts = index.effortsOn(it->second);
    if (efforts.empty()) {
        return std::nullopt;
    }
    QString name = efforts.front()->name;
    return std::pair(std::move(name), std::move(efforts));
}

Courses learn(Index &index, const timer::TimerDatabase &db, const std::vector<Clip> &clips)
{
    // Each run: course, and its Start and Finish by the camera's clock.
    std::vector<std::tuple<QString, Time, Time>> runs;
    for (const timer::RunRecord &run : db.runs) {
        if (!run.committed || run.ignored) {
            continue;
        }
        const auto clip = automarkers::runClip(run, clips);
        const auto t0 = clip ? recorded(*clip) : std::nullopt;
        if (!t0) {
            continue;
        }
        const double fps = std::max(clip->info ? clip->info->fps() : run.sourceFps, 1.0);
        const auto at = [&](const char *marker) -> std::optional<Time> {
            const auto f = run.markerFrames.find(QString::fromLatin1(marker));
            if (f == run.markerFrames.end()) {
                return std::nullopt;
            }
            return plusSeconds(*t0, static_cast<double>(f->second) / fps);
        };
        const auto start = at("Start");
        const auto finish = at("Finish");
        if (start && finish) {
            runs.emplace_back(run.courseId, *start, *finish);
        }
    }
    Courses courses;
    std::map<QString, std::vector<std::pair<Time, Time>>> byCourse;
    for (const auto &[course, start, finish] : runs) {
        byCourse[course].emplace_back(start, finish);
    }
    for (const auto &[course, windows] : byCourse) {
        if (const auto segment = index.segmentFor(windows)) {
            courses.segments[course] = *segment;
        }
    }
    std::vector<std::pair<Time, std::int64_t>> timed;
    for (const auto &[course, start, finish] : runs) {
        if (const auto s = courses.segments.find(course); s != courses.segments.end()) {
            timed.emplace_back(start, s->second);
        }
    }
    index.correctClocks(timed);
    std::map<QString, std::vector<std::pair<double, double>>> points;
    for (const auto &[course, start, finish] : runs) {
        const auto located = index.locate(start);
        if (!located) {
            continue;
        }
        const auto s = index.streams.find(located->first->id);
        if (s == index.streams.end()) {
            continue;
        }
        if (const auto p = s->second.position(located->second)) {
            points[course].push_back(*p);
        }
    }
    for (auto &[course, ps] : points) {
        const std::size_t mid = ps.size() / 2;
        std::ranges::stable_sort(
            ps, [](const auto &a, const auto &b) { return std::is_lt(std::strong_order(a.first, b.first)); });
        const double lat = ps[mid].first;
        std::ranges::stable_sort(ps,
            [](const auto &a, const auto &b) { return std::is_lt(std::strong_order(a.second, b.second)); });
        courses.starts[course] = {lat, ps[mid].second};
    }
    return courses;
}

double metres(std::pair<double, double> a, std::pair<double, double> b)
{
    constexpr double R = 6'371'000.0;
    const auto radians = [](double d) { return d * std::numbers::pi / 180.0; };
    const double p1 = radians(a.first);
    const double p2 = radians(b.first);
    const double dp = p2 - p1;
    const double dl = radians(b.second - a.second);
    const double h
        = std::pow(std::sin(dp / 2.0), 2) + std::cos(p1) * std::cos(p2) * std::pow(std::sin(dl / 2.0), 2);
    return 2.0 * R * std::asin(std::sqrt(h));
}

// ---- The catalog ----

Result<std::vector<Activity>> activities(Library &library)
{
    std::vector<Activity> out;
    GR_LET(rows,
        library.db().query(
            QStringLiteral("SELECT id, name, sport, start_local, elapsed_seconds, distance_m, climb_m\n"
                           "             FROM strava_activities ORDER BY start_local")));
    for (const Row &r : rows) {
        GR_LET(start, r.text(3));
        if (const auto startLocal = localTime(start)) {
            Activity a;
            GR_LET(id, r.integer(0));
            GR_LET(name, r.text(1));
            GR_LET(sport, r.text(2));
            GR_LET(elapsed, r.integer(4));
            GR_LET(distance, r.real(5));
            GR_LET(climb, r.real(6));
            out.push_back(Activity {id, name, sport, *startLocal, elapsed, distance, climb});
        }
    }
    return out;
}

Result<void> setActivity(Library &library, const Activity &a)
{
    GR_TRY(library.db().execute(
        QStringLiteral(
            "INSERT INTO strava_activities\n"
            "               (id, name, sport, start_local, elapsed_seconds, distance_m, climb_m)\n"
            "             VALUES ($1, $2, $3, $4, $5, $6, $7)\n"
            "             ON CONFLICT (id) DO UPDATE SET name = excluded.name, sport = excluded.sport,\n"
            "               start_local = excluded.start_local, elapsed_seconds = excluded.elapsed_seconds,\n"
            "               distance_m = excluded.distance_m, climb_m = excluded.climb_m"),
        {a.id, a.name, a.sport, formatTime(a.startLocal), a.elapsedSeconds, a.distanceM, a.climbM}));
    return {};
}

Result<std::vector<std::int64_t>> detailed(Library &library)
{
    std::vector<std::int64_t> out;
    GR_LET(rows, library.db().query(QStringLiteral("SELECT activity FROM strava_streams")));
    for (const Row &r : rows) {
        GR_LET(id, r.integer(0));
        out.push_back(id);
    }
    return out;
}

Result<void> setDetail(
    Library &library, std::int64_t activity, const Streams &streams, const std::vector<Effort> &efforts)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        GR_TRY(db.execute(
            QStringLiteral(
                "INSERT INTO strava_streams (activity, streams) VALUES ($1, $2)\n"
                "                 ON CONFLICT (activity) DO UPDATE SET streams = excluded.streams"),
            {activity, QString::fromUtf8(streams.toJson())}));
        GR_TRY(db.execute(QStringLiteral("DELETE FROM strava_efforts WHERE activity = $1"), {activity}));
        for (const Effort &e : efforts) {
            GR_TRY(db.execute(
                QStringLiteral(
                    "INSERT INTO strava_efforts\n"
                    "                       (activity, segment, name, start_local, elapsed_seconds)\n"
                    "                     VALUES ($1, $2, $3, $4, $5)"),
                {e.activity, e.segment, e.name, formatTime(e.startLocal), e.elapsedSeconds}));
        }
        return {};
    });
}

Result<std::optional<Streams>> streams(Library &library, std::int64_t activity)
{
    GR_LET(row,
        library.db().queryOpt(
            QStringLiteral("SELECT streams FROM strava_streams WHERE activity = $1"), {activity}));
    if (!row) {
        return std::optional<Streams>();
    }
    GR_LET(json, row->text(0));
    GR_LET(s, Streams::fromJson(json.toUtf8()));
    return std::optional<Streams>(std::move(s));
}

Result<Index> index(Library &library)
{
    Index out;
    GR_LET(listed, activities(library));
    out.activities = std::move(listed);
    GR_LET(rows, library.db().query(QStringLiteral("SELECT activity, streams FROM strava_streams")));
    for (const Row &r : rows) {
        GR_LET(json, r.text(1));
        if (auto s = Streams::fromJson(json.toUtf8())) {
            GR_LET(id, r.integer(0));
            out.streams[id] = std::move(*s);
        }
    }
    GR_LET(efforts,
        library.db().query(QStringLiteral(
            "SELECT activity, segment, name, start_local, elapsed_seconds FROM strava_efforts")));
    for (const Row &r : efforts) {
        GR_LET(start, r.text(3));
        if (const auto startLocal = localTime(start)) {
            GR_LET(activity, r.integer(0));
            GR_LET(segment, r.integer(1));
            GR_LET(name, r.text(2));
            GR_LET(elapsed, r.real(4));
            out.efforts.push_back(Effort {activity, segment, name, *startLocal, elapsed});
        }
    }
    return out;
}

Result<void> clear(Library &library)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        for (const char *table : {"strava_activities", "strava_streams", "strava_efforts"}) {
            GR_TRY(db.execute(QStringLiteral("DELETE FROM %1").arg(QLatin1StringView(table))));
        }
        return {};
    });
}

} // namespace ghostrun::library::strava
