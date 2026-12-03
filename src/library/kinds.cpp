#include "library/kinds.h"

#include "base/toml.h"
#include "ingest/paths.h"
#include "kinds_builtin.h"
#include "timer/board.h"

#include <QDir>
#include <QFile>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace ghostrun::library::kinds {

namespace paths = ingest::paths;
using videos::Card;
using videos::CardKind;
using videos::Item;

namespace {

// ---- Reading a kind as serde would ----

Result<std::optional<QString>> optString(const Json &t, const char *key)
{
    const Json *v = t.get(QLatin1StringView(key));
    if (v == nullptr) {
        return std::optional<QString>();
    }
    if (!v->string()) {
        return fail(QStringLiteral("invalid type for `%1`: expected a string").arg(QLatin1StringView(key)));
    }
    return v->string();
}

Result<QString> requiredString(const Json &t, const char *key)
{
    GR_LET(v, optString(t, key));
    if (!v) {
        return fail(QStringLiteral("missing field `%1`").arg(QLatin1StringView(key)));
    }
    return *v;
}

Result<double> number(const Json &t, const char *key, double fallback)
{
    const Json *v = t.get(QLatin1StringView(key));
    if (v == nullptr) {
        return fallback;
    }
    if (!v->number()) {
        return fail(QStringLiteral("invalid type for `%1`: expected f64").arg(QLatin1StringView(key)));
    }
    return *v->number();
}

/// A lower-case enum field, one of `names` (its index), else `fallback`
/// (or an error when it's required).
Result<std::size_t> variant(const Json &t, const char *key, std::initializer_list<const char *> names,
    std::optional<std::size_t> fallback)
{
    GR_LET(v, optString(t, key));
    if (!v) {
        if (!fallback) {
            return fail(QStringLiteral("missing field `%1`").arg(QLatin1StringView(key)));
        }
        return *fallback;
    }
    std::size_t i = 0;
    QStringList expected;
    for (const char *name : names) {
        if (*v == QLatin1StringView(name)) {
            return i;
        }
        expected << QStringLiteral("`%1`").arg(QLatin1StringView(name));
        ++i;
    }
    return fail(QStringLiteral("unknown variant `%1`, expected one of %2")
            .arg(*v, expected.join(QStringLiteral(", "))));
}

Result<Timer> timerOf(const Json &t)
{
    GR_LET(i, variant(t, "timer", {"on", "off", "optional"}, 2));
    return static_cast<Timer>(i);
}

Result<Section> section(const Json &t)
{
    if (t.object() == nullptr) {
        return fail(QStringLiteral("invalid type: expected a section table"));
    }
    GR_LET(type, variant(t, "type", {"title", "end", "chart", "runs", "clips"}, std::nullopt));
    if (type < 3) {
        CardSection c;
        c.kind = std::array {CardKind::Title, CardKind::End, CardKind::Chart}[type];
        GR_LET(text, optString(t, "text"));
        GR_LET(subtitle, optString(t, "subtitle"));
        GR_LET(seconds, number(t, "seconds", 3.0));
        c.text = text.value_or(QString());
        c.subtitle = subtitle.value_or(QString());
        c.seconds = seconds;
        return Section(c);
    }
    if (type == 3) {
        RunsSection r;
        GR_LET(pick, variant(t, "pick", {"all", "progression"}, 0));
        GR_LET(part, variant(t, "part", {"whole", "timed"}, 0));
        GR_LET(leadIn, number(t, "lead_in", 0.0));
        GR_LET(leadOut, number(t, "lead_out", 0.0));
        GR_LET(timer, timerOf(t));
        r.pick = static_cast<Pick>(pick);
        r.part = static_cast<Part>(part);
        r.leadIn = leadIn;
        r.leadOut = leadOut;
        r.timer = timer;
        return Section(r);
    }
    ClipsSection c;
    GR_LET(timer, timerOf(t));
    GR_LET(caption, optString(t, "caption"));
    GR_LET(rideTitle, optString(t, "ride_title"));
    GR_LET(rideSubtitle, optString(t, "ride_subtitle"));
    GR_LET(rideSeconds, number(t, "ride_seconds", 3.0));
    c.timer = timer;
    c.caption = caption.value_or(QString());
    c.rideTitle = rideTitle.value_or(QString());
    c.rideSubtitle = rideSubtitle.value_or(QString());
    c.rideSeconds = rideSeconds;
    return Section(c);
}

// ---- Planning ----

/// A clip's file name as runs know it: lower case, an editing copy's as its original's.
QString runName(const QString &path)
{
    QString name = paths::fileName(path).value_or(QString()).toLower();
    if (name.endsWith(QLatin1String(".mov"))) {
        QString original = name.chopped(4);
        if (original.contains(QLatin1Char('.'))) {
            return original;
        }
    }
    return name;
}

/// A clip's day, from its recording time: `2026-11-24`.
QString dayOf(const Clip &clip)
{
    if (!clip.recorded || clip.recorded->size() < 10) {
        return {};
    }
    return clip.recorded->left(10);
}

using Vars = std::map<QString, QString>;

/// `text` with each `{name}` replaced; unknown names are left as they are.
QString fill(const QString &text, const Vars &vars)
{
    QString out = text;
    for (const auto &[k, v] : vars) {
        out.replace(QLatin1Char('{') + k + QLatin1Char('}'), v);
    }
    return out;
}

/// A filled-in caption with the parts that came out empty dropped.
QString captionText(const QString &filled)
{
    QStringList parts;
    for (const QString &p : filled.split(QStringLiteral(" · "))) {
        if (const QString t = p.trimmed(); !t.isEmpty()) {
            parts << t;
        }
    }
    return parts.join(QStringLiteral(" · "));
}

QString counted(std::size_t n, const char *one, const char *many)
{
    return QStringLiteral("%1 %2").arg(n).arg(QLatin1StringView(n == 1 ? one : many));
}

/// Rust's `x.round() as i64`.
std::int64_t rounded(double x)
{
    return static_cast<std::int64_t>(std::round(x));
}

/// A run's clip, as the section wants it.
Result<Item> runItem(const timer::RunRecord &run, const RunsSection &section, const std::vector<Clip> &clips)
{
    const QString name = runName(run.filename);
    const Clip *clip = nullptr;
    if (run.sourcePath) {
        const auto it = std::ranges::find_if(
            clips, [&](const Clip &c) { return paths::same(*run.sourcePath, c.path); });
        clip = it == clips.end() ? nullptr : &*it;
    }
    if (clip == nullptr) {
        const auto it = std::ranges::find_if(clips, [&](const Clip &c) { return runName(c.path) == name; });
        clip = it == clips.end() ? nullptr : &*it;
    }
    if (clip == nullptr) {
        return fail(QStringLiteral("%1, run %2's clip, isn't in the Library").arg(run.filename, run.id));
    }
    Item item = Item::whole(*clip);
    if (section.part == Part::Timed) {
        const double fps = clip->info ? clip->info->fps() : run.sourceFps;
        const auto s = run.markerFrames.find(QStringLiteral("Start"));
        const std::int64_t start = s == run.markerFrames.end() ? 0 : s->second;
        std::int64_t finish = start;
        if (!run.markerFrames.empty()) {
            finish = std::ranges::max(run.markerFrames | std::views::values);
        }
        const std::int64_t first = std::max<std::int64_t>(start - rounded(section.leadIn * fps), 0);
        std::int64_t last = finish + rounded(section.leadOut * fps);
        if (item.frames > 0) {
            last = std::min(last, item.frames);
        }
        item.firstFrame = first;
        item.frames = std::max<std::int64_t>(last - first, 1);
    }
    if (section.timer == Timer::On) {
        item.timer = run.id;
    }
    return item;
}

Item cardItem(CardKind kind, const QString &text, const QString &subtitle, double seconds,
    std::optional<QString> course = std::nullopt)
{
    return Item::ofCard(Card {kind, text, subtitle, seconds, std::move(course)});
}

Result<Plan> planClips(const Kind &kind, const QString &input, const Sources &sources)
{
    const auto &[db, clips, catalog, strava] = sources;
    const auto allRides = catalog.rides(clips);
    const features::Feature *feature = nullptr;
    if (kind.input == Input::Feature) {
        const auto f = std::ranges::find_if(
            catalog.features, [&](const features::Feature &x) { return QString::number(x.id) == input; });
        if (f == catalog.features.end()) {
            return fail(QStringLiteral("that feature isn't in the catalog any more"));
        }
        feature = &*f;
    }
    QString name;
    QSet<QString> wanted;
    switch (kind.input) {
    case Input::Tag: {
        // "gear: Fox helmet" is called "Fox helmet".
        const qsizetype colon = input.indexOf(QLatin1Char(':'));
        name = (colon < 0 ? input : input.mid(colon + 1)).trimmed();
        for (auto it = catalog.tags.begin(); it != catalog.tags.end(); ++it) {
            if (it->contains(input)) {
                wanted.insert(it.key());
            }
        }
        break;
    }
    case Input::Collection: {
        const auto c = std::ranges::find_if(catalog.collections,
            [&](const organise::Collection &x) { return QString::number(x.id) == input; });
        if (c == catalog.collections.end()) {
            return fail(QStringLiteral("that collection isn't in the catalog any more"));
        }
        name = c->name;
        wanted = c->clips;
        break;
    }
    case Input::Ride: {
        const auto r = std::ranges::find_if(allRides, [&](const organise::Ride &x) { return x.id == input; });
        if (r == allRides.end()) {
            return fail(QStringLiteral("that ride isn't in the Library any more"));
        }
        name = r->title();
        wanted = QSet<QString>(r->clips.begin(), r->clips.end());
        break;
    }
    case Input::Feature:
        name = feature->name;
        for (const auto &a : feature->attempts) {
            wanted.insert(a.clip);
        }
        break;
    case Input::Run:
    case Input::Course:
        return fail(QStringLiteral("planned from runs"));
    }
    std::vector<const Clip *> chosen;
    for (const Clip &c : clips) {
        const QString k = organise::key(c);
        const auto flag = catalog.flags.find(k);
        if (wanted.contains(k) && !(flag != catalog.flags.end() && *flag == organise::Flag::Reject)) {
            chosen.push_back(&c);
        }
    }
    std::ranges::stable_sort(chosen, [](const Clip *a, const Clip *b) {
        if (a->recorded != b->recorded) {
            return a->recorded < b->recorded;
        }
        return paths::compare(a->path, b->path) < 0;
    });
    if (chosen.empty()) {
        return fail(QStringLiteral("%1 has no clips in the Library").arg(name));
    }
    // Stored runs, by the clip name they were timed from.
    std::map<QString, const timer::RunRecord *> runs;
    for (const timer::RunRecord &r : db.runs) {
        if (r.committed && !r.ignored) {
            runs[runName(r.filename)] = &r;
        }
    }
    std::map<QString, double> laps;
    for (const timer::Course &c : db.courses) {
        for (const auto &row : timer::courseBoard(c, db.runs).rows) {
            if (row.lapSeconds) {
                laps[row.runId] = *row.lapSeconds;
            }
        }
    }
    const auto runOf = [&](const Clip &c) -> const timer::RunRecord * {
        const auto it = runs.find(runName(c.path));
        return it == runs.end() ? nullptr : it->second;
    };
    const auto outcomeOf = [&](const Clip &c) {
        const auto *a = feature != nullptr ? feature->attempt(organise::key(c)) : nullptr;
        return a != nullptr ? a->outcome : features::Outcome::Unknown;
    };
    QStringList days;
    for (const Clip *c : chosen) {
        const QString d = dayOf(*c);
        if (days.isEmpty() || days.last() != d) {
            days << d;
        }
    }
    std::optional<std::size_t> firstLanded;
    std::size_t landed = 0;
    for (std::size_t i = 0; i < chosen.size(); ++i) {
        if (outcomeOf(*chosen[i]) == features::Outcome::Landed) {
            ++landed;
            if (!firstLanded) {
                firstLanded = i + 1;
            }
        }
    }
    Vars vars;
    vars[QStringLiteral("name")] = name;
    const char *named = kind.input == Input::Tag ? "tag"
        : kind.input == Input::Collection        ? "collection"
        : kind.input == Input::Ride              ? "ride"
                                                 : "feature";
    vars[QString::fromLatin1(named)] = name;
    vars[QStringLiteral("clips")] = QString::number(chosen.size());
    vars[QStringLiteral("attempts")] = QString::number(chosen.size());
    vars[QStringLiteral("days")] = QString::number(days.size());
    vars[QStringLiteral("clips_text")] = counted(chosen.size(), "clip", "clips");
    vars[QStringLiteral("attempts_text")] = counted(chosen.size(), "attempt", "attempts");
    vars[QStringLiteral("days_text")] = counted(static_cast<std::size_t>(days.size()), "day", "days");
    vars[QStringLiteral("date")] = dayOf(*chosen.front());
    vars[QStringLiteral("first_date")] = dayOf(*chosen.front());
    vars[QStringLiteral("latest_date")] = dayOf(*chosen.back());
    vars[QStringLiteral("landed")] = QString::number(landed);
    vars[QStringLiteral("result")] = firstLanded ? QStringLiteral("Landed on attempt %1").arg(*firstLanded)
                                                 : QStringLiteral("Not landed yet");

    std::vector<Item> items;
    for (const Section &s : kind.sections) {
        if (const auto *c = std::get_if<CardSection>(&s)) {
            if (c->kind == CardKind::Chart) {
                return fail(QStringLiteral("%1: a chart needs a course").arg(kind.id));
            }
            items.push_back(cardItem(c->kind, fill(c->text, vars), fill(c->subtitle, vars), c->seconds));
            continue;
        }
        if (std::holds_alternative<RunsSection>(s)) {
            return fail(QStringLiteral("%1: \"runs\" is for a run or a course; use \"clips\"").arg(kind.id));
        }
        const auto &section = std::get<ClipsSection>(s);
        std::optional<QString> lastRide;
        for (std::size_t i = 0; i < chosen.size(); ++i) {
            const Clip &clip = *chosen[i];
            const QString k = organise::key(clip);
            const auto ride = std::ranges::find_if(
                allRides, [&](const organise::Ride &r) { return r.clips.contains(k); });
            const organise::Ride *r = ride == allRides.end() ? nullptr : &*ride;
            const timer::RunRecord *run = runOf(clip);
            Vars v = vars;
            v[QStringLiteral("attempt")] = QString::number(i + 1);
            const QString day = dayOf(clip);
            v[QStringLiteral("date")] = day;
            v[QStringLiteral("day")] = QString::number(std::max<qsizetype>(days.indexOf(day), 0) + 1);
            v[QStringLiteral("outcome")] = features::label(outcomeOf(clip));
            std::optional<strava::Span> span;
            if (strava != nullptr) {
                const double fps = clip.info ? std::max(clip.info->fps(), 1.0) : 30.0;
                span = strava->clipSpan(clip, 0.0, static_cast<double>(videos::frames(clip)) / fps);
            }
            const auto stat = [&](std::optional<double> strava::Span::*field, int digits, const char *unit) {
                if (!span || !(*span.*field)) {
                    return QString();
                }
                return fixedDouble(*(*span.*field), digits) + QLatin1StringView(unit);
            };
            v[QStringLiteral("distance")] = stat(&strava::Span::distanceKm, 1, " km in");
            v[QStringLiteral("top_speed")] = stat(&strava::Span::topKmh, 0, " km/h top");
            v[QStringLiteral("speed")] = stat(&strava::Span::averageKmh, 0, " km/h");
            v[QStringLiteral("hr")] = stat(&strava::Span::averageBpm, 0, " bpm");
            v[QStringLiteral("climb")] = stat(&strava::Span::climbM, 0, " m up");
            v[QStringLiteral("ride")] = r != nullptr ? r->title() : QString();
            QString courseName;
            if (run != nullptr) {
                if (const auto course = db.courseById(run->courseId)) {
                    courseName = (*course)->name;
                }
            }
            v[QStringLiteral("course")] = courseName;
            QString lap;
            if (run != nullptr) {
                if (const auto l = laps.find(run->id); l != laps.end()) {
                    lap = lapText(l->second);
                }
            }
            v[QStringLiteral("lap")] = lap;
            if (!section.rideTitle.isEmpty() && r != nullptr && lastRide != r->id) {
                lastRide = r->id;
                items.push_back(cardItem(CardKind::Title, fill(section.rideTitle, v),
                    fill(section.rideSubtitle, v), section.rideSeconds));
            }
            const QString caption = captionText(fill(section.caption, v));
            Item item = Item::whole(clip);
            if (run != nullptr && section.timer == Timer::On) {
                item.timer = run->id;
            }
            if (!caption.isEmpty()) {
                item.caption = caption;
            }
            items.push_back(std::move(item));
        }
    }
    return Plan {fill(kind.title, vars), std::move(items)};
}

} // namespace

bool fromRuns(Input input)
{
    return input == Input::Run || input == Input::Course;
}

Result<Kind> parse(const QByteArray &text)
{
    GR_LET(t, tomlToJson(text));
    Kind k;
    GR_LET(id, requiredString(t, "id"));
    GR_LET(name, requiredString(t, "name"));
    GR_LET(description, optString(t, "description"));
    GR_LET(
        input, variant(t, "input", {"run", "course", "tag", "collection", "ride", "feature"}, std::nullopt));
    GR_LET(title, requiredString(t, "title"));
    k.id = id;
    k.name = name;
    k.description = description.value_or(QString());
    k.input = static_cast<Input>(input);
    k.title = title;
    const Json *sections = t.get(u"section");
    if (sections == nullptr) {
        return fail(QStringLiteral("missing field `section`"));
    }
    if (sections->array() == nullptr) {
        return fail(QStringLiteral("invalid type for `section`: expected a sequence"));
    }
    for (const Json &s : *sections->array()) {
        GR_LET(read, section(s));
        k.sections.push_back(std::move(read));
    }
    if (k.id.trimmed().isEmpty()) {
        return fail(QStringLiteral("a kind needs an id"));
    }
    if (k.sections.empty()) {
        return fail(QStringLiteral("%1 has no sections").arg(k.id));
    }
    return k;
}

std::vector<Kind> builtIn()
{
    std::vector<Kind> out;
    for (const char *text : BuiltIn) {
        auto k = parse(QByteArray(text));
        if (!k) {
            qFatal("the built-in kinds parse: %s", qPrintable(k.error().message));
        }
        out.push_back(std::move(*k));
    }
    return out;
}

std::pair<std::vector<Kind>, QStringList> all(const std::optional<QString> &folder)
{
    std::vector<Kind> kinds = builtIn();
    QStringList errors;
    if (!folder) {
        return {kinds, errors};
    }
    const QDir dir(*folder);
    if (!dir.exists() || !dir.isReadable()) {
        errors << QStringLiteral("%1: %2").arg(*folder, osError(dir.exists() ? EACCES : ENOENT).message);
        return {kinds, errors};
    }
    QStringList files;
    for (const QString &name : dir.entryList(QDir::Files | QDir::Hidden | QDir::System)) {
        const QString path = paths::join(*folder, name);
        if (paths::extension(path) == QLatin1String("toml")) {
            files << path;
        }
    }
    std::ranges::sort(files, [](const QString &a, const QString &b) { return paths::compare(a, b) < 0; });
    for (const QString &file : files) {
        QFile f(file);
        Result<Kind> read = f.open(QIODevice::ReadOnly) ? parse(f.readAll()) : fail(f.errorString());
        if (read) {
            const auto slot = std::ranges::find_if(kinds, [&](const Kind &k) { return k.id == read->id; });
            if (slot != kinds.end()) {
                *slot = std::move(*read);
            } else {
                kinds.push_back(std::move(*read));
            }
        } else {
            errors << QStringLiteral("%1: %2").arg(
                paths::fileName(file).value_or(QString()), read.error().message);
        }
    }
    return {kinds, errors};
}

Result<Plan> plan(const Kind &kind, const QString &input, const Sources &sources)
{
    if (!fromRuns(kind.input)) {
        return planClips(kind, input, sources);
    }
    const auto &db = sources.db;
    const auto &clips = sources.clips;
    QString courseId;
    const timer::RunRecord *given = nullptr;
    if (kind.input == Input::Run) {
        const auto run
            = std::ranges::find_if(db.runs, [&](const timer::RunRecord &r) { return r.id == input; });
        if (run == db.runs.end()) {
            return fail(QStringLiteral("run %1 isn't in the run database").arg(input));
        }
        courseId = run->courseId;
        given = &*run;
    } else {
        courseId = input;
    }
    GR_LET(found,
        withContext(
            db.courseById(courseId), QStringLiteral("course %1 isn't in the run database").arg(courseId)));
    const timer::Course &course = *found;
    const auto board = timer::courseBoard(course, db.runs);
    std::map<QString, double> laps;
    for (const auto &row : board.rows) {
        if (row.lapSeconds) {
            laps.emplace(row.runId, *row.lapSeconds);
        }
    }
    const auto history = timer::tracks::history(board, db.runs);
    std::map<QString, const timer::RunRecord *> byId;
    for (const timer::RunRecord &r : db.runs) {
        byId.insert_or_assign(r.id, &r);
    }
    const auto lookup = [&](const QString &id) -> const timer::RunRecord * {
        const auto it = byId.find(id);
        return it == byId.end() ? nullptr : it->second;
    };
    std::vector<const timer::RunRecord *> countedRuns;
    for (const auto &row : board.rows) {
        if (row.status == timer::RunStatus::Counted) {
            if (const auto *r = lookup(row.runId)) {
                countedRuns.push_back(r);
            }
        }
    }
    const auto pick = [&](Pick p) {
        std::vector<const timer::RunRecord *> out;
        if (given != nullptr) {
            out.push_back(given);
        } else if (p == Pick::All) {
            for (const auto &pt : history) {
                if (const auto *r = lookup(pt.runId)) {
                    out.push_back(r);
                }
            }
        } else {
            for (const QString &id : progression(history)) {
                if (const auto *r = lookup(id)) {
                    out.push_back(r);
                }
            }
        }
        return out;
    };
    // What the text can say, from the runs the video shows.
    std::vector<const timer::RunRecord *> shown;
    for (const Section &s : kind.sections) {
        if (const auto *r = std::get_if<RunsSection>(&s)) {
            shown = pick(r->pick);
            break;
        }
    }
    double best = std::numeric_limits<double>::infinity();
    for (const auto *r : countedRuns) {
        if (const auto l = laps.find(r->id); l != laps.end()) {
            best = std::fmin(best, l->second);
        }
    }
    std::optional<double> firstLap;
    if (!shown.empty()) {
        if (const auto l = laps.find(shown.front()->id); l != laps.end()) {
            firstLap = l->second;
        }
    }
    Vars vars;
    vars[QStringLiteral("course")] = course.name;
    vars[QStringLiteral("runs")] = QString::number(shown.size());
    vars[QStringLiteral("date")] = given != nullptr ? given->date : QString();
    QString lap;
    if (given != nullptr) {
        if (const auto l = laps.find(given->id); l != laps.end()) {
            lap = lapText(l->second);
        }
    }
    vars[QStringLiteral("lap")] = lap;
    vars[QStringLiteral("best")] = std::isfinite(best) ? lapText(best) : QString();
    vars[QStringLiteral("first_date")] = shown.empty() ? QString() : shown.front()->date;
    vars[QStringLiteral("latest_date")] = shown.empty() ? QString() : shown.back()->date;
    vars[QStringLiteral("faster")] = firstLap && std::isfinite(best) && *firstLap > best
        ? fixedDouble(*firstLap - best, 1) + QStringLiteral(" s")
        : QStringLiteral("0.0 s");

    std::vector<Item> items;
    for (const Section &s : kind.sections) {
        if (const auto *c = std::get_if<CardSection>(&s)) {
            items.push_back(cardItem(c->kind, fill(c->text, vars), fill(c->subtitle, vars), c->seconds,
                c->kind == CardKind::Chart ? std::optional<QString>(course.id) : std::nullopt));
            continue;
        }
        RunsSection section;
        std::vector<const timer::RunRecord *> runs;
        if (const auto *r = std::get_if<RunsSection>(&s)) {
            section = *r;
            runs = pick(r->pick);
        } else {
            section.timer = std::get<ClipsSection>(s).timer;
            runs = pick(Pick::All);
        }
        if (runs.empty()) {
            return fail(QStringLiteral("%1 has no counted runs to show").arg(course.name));
        }
        for (const auto *run : runs) {
            GR_LET(item, runItem(*run, section, clips));
            items.push_back(std::move(item));
        }
    }
    return Plan {fill(kind.title, vars), std::move(items)};
}

QStringList progression(const std::vector<timer::tracks::Point> &history)
{
    QStringList out;
    for (std::size_t i = 0; i < history.size(); ++i) {
        const auto &p = history[i];
        if ((i == 0 || p.newBest || i + 1 == history.size()) && !out.contains(p.runId)) {
            out << p.runId;
        }
    }
    return out;
}

QString lapText(double seconds)
{
    const std::int64_t tenths = rounded(seconds * 10.0);
    return QStringLiteral("%1:%2.%3")
        .arg(tenths / 600)
        .arg(tenths / 10 % 60, 2, 10, QLatin1Char('0'))
        .arg(tenths % 10);
}

} // namespace ghostrun::library::kinds
