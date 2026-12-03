#include "library/organise.h"

#include "library/strava.h"

#include <QLocale>
#include <algorithm>
#include <map>
#include <tuple>

namespace ghostrun::library::organise {

namespace {

const char *text(Flag f)
{
    return f == Flag::Pick ? "pick" : "reject";
}

std::optional<Flag> parse(const QString &text)
{
    if (text == QLatin1String("pick")) {
        return Flag::Pick;
    }
    if (text == QLatin1String("reject")) {
        return Flag::Reject;
    }
    return std::nullopt;
}

double seconds(const Clip &clip)
{
    if (!clip.info) {
        return 0.0;
    }
    if (clip.info->durationSeconds) {
        return *clip.info->durationSeconds;
    }
    if (clip.info->frames) {
        return static_cast<double>(*clip.info->frames) / std::max(clip.info->fps(), 1.0);
    }
    return 0.0;
}

Result<QString> named(const QString &name)
{
    QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        return fail(QStringLiteral("a collection needs a name"));
    }
    return trimmed;
}

/// Runs `sql` with `$1` each clip (and `$2` `extra`) in one transaction.
Result<void> eachClip(
    Library &library, const QStringList &clips, const QString &sql, const std::vector<Param> &extra = {})
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        for (const QString &clip : clips) {
            std::vector<Param> params {clip};
            params.insert(params.end(), extra.begin(), extra.end());
            GR_TRY(db.execute(sql, params));
        }
        return {};
    });
}

} // namespace

QString key(const Clip &clip)
{
    return QStringLiteral("%1.%2").arg(clip.name().toLower()).arg(clip.size);
}

QString Ride::title() const
{
    if (name) {
        return *name;
    }
    return QLocale::c().toString(start, QStringLiteral("ddd d MMM yyyy, HH:mm"));
}

std::vector<std::pair<QString, std::size_t>> Catalog::allTags() const
{
    std::map<QString, std::size_t> counts;
    for (const auto &clipTags : tags) {
        for (const QString &t : clipTags) {
            ++counts[t];
        }
    }
    std::vector<std::pair<QString, std::size_t>> all(counts.begin(), counts.end());
    std::ranges::stable_sort(
        all, [](const auto &a, const auto &b) { return a.first.toLower() < b.first.toLower(); });
    return all;
}

std::vector<Ride> Catalog::rides(const std::vector<Clip> &clips) const
{
    auto out = organise::rides(clips, rideNames);
    for (Ride &ride : out) {
        if (ride.name) {
            continue;
        }
        for (const QString &k : ride.clips) {
            if (const auto it = activityNames.find(k); it != activityNames.end()) {
                ride.name = *it;
                break;
            }
        }
    }
    return out;
}

const std::set<QString> *Catalog::tagsOf(const QString &key) const
{
    const auto it = tags.find(key);
    return it == tags.end() || it->empty() ? nullptr : &*it;
}

std::vector<Ride> rides(const std::vector<Clip> &clips, const QHash<QString, QString> &names)
{
    std::vector<std::tuple<QDateTime, QDateTime, QString>> timed;
    for (const Clip &c : clips) {
        const auto start = strava::recorded(c);
        if (!start) {
            continue;
        }
        timed.emplace_back(*start, start->addMSecs(static_cast<std::int64_t>(seconds(c) * 1000.0)), key(c));
    }
    std::ranges::sort(timed);
    std::vector<Ride> out;
    for (const auto &[start, end, k] : timed) {
        if (!out.empty() && out.back().end.msecsTo(start) <= RideGapSeconds * 1000) {
            Ride &ride = out.back();
            ride.end = std::max(ride.end, end);
            ride.clips << k;
        } else {
            out.push_back(Ride {k, start, end, {k}, std::nullopt});
        }
    }
    for (Ride &ride : out) {
        for (const QString &k : ride.clips) {
            if (const auto it = names.find(k); it != names.end()) {
                ride.name = *it;
                break;
            }
        }
    }
    std::ranges::reverse(out);
    return out;
}

Result<Catalog> catalog(Library &library)
{
    Db &db = library.db();
    Catalog c;
    GR_LET(tagRows, db.query(QStringLiteral("SELECT clip, tag FROM clip_tags")));
    for (const Row &r : tagRows) {
        GR_LET(clip, r.text(0));
        GR_LET(tag, r.text(1));
        c.tags[clip].insert(tag);
    }
    GR_LET(flagRows, db.query(QStringLiteral("SELECT clip, flag FROM clip_flags")));
    for (const Row &r : flagRows) {
        GR_LET(flag, r.text(1));
        if (const auto f = parse(flag)) {
            GR_LET(clip, r.text(0));
            c.flags.insert(clip, *f);
        }
    }
    std::map<std::int64_t, QSet<QString>> members;
    GR_LET(memberRows, db.query(QStringLiteral("SELECT collection, clip FROM collection_clips")));
    for (const Row &r : memberRows) {
        GR_LET(id, r.integer(0));
        GR_LET(clip, r.text(1));
        members[id].insert(clip);
    }
    GR_LET(
        collections, db.query(QStringLiteral("SELECT id, name FROM collections ORDER BY lower(name), name")));
    for (const Row &r : collections) {
        GR_LET(id, r.integer(0));
        GR_LET(name, r.text(1));
        QSet<QString> clips;
        if (const auto it = members.find(id); it != members.end()) {
            clips = std::move(it->second);
            members.erase(it);
        }
        c.collections.push_back(Collection {id, name, std::move(clips)});
    }
    GR_LET(rideRows, db.query(QStringLiteral("SELECT clip, name FROM ride_names")));
    for (const Row &r : rideRows) {
        GR_LET(clip, r.text(0));
        GR_LET(name, r.text(1));
        c.rideNames.insert(clip, name);
    }
    GR_LET(listed, features::features(library));
    c.features = std::move(listed);
    GR_LET(activities, strava::activities(library));
    if (!activities.empty()) {
        GR_LET(clips, library.clips());
        for (const Clip &clip : clips) {
            const auto t = strava::recorded(clip);
            if (!t) {
                continue;
            }
            const auto a
                = std::ranges::find_if(activities, [&](const strava::Activity &x) { return x.covers(*t); });
            if (a != activities.end()) {
                c.activityNames.insert(key(clip), a->name);
            }
        }
    }
    return c;
}

Result<void> setFlag(Library &library, const QStringList &clips, std::optional<Flag> flag)
{
    if (flag) {
        return eachClip(library, clips,
            QStringLiteral("INSERT INTO clip_flags (clip, flag) VALUES ($1, $2)\n"
                           "                         ON CONFLICT (clip) DO UPDATE SET flag = excluded.flag"),
            {text(*flag)});
    }
    return eachClip(library, clips, QStringLiteral("DELETE FROM clip_flags WHERE clip = $1"));
}

Result<void> addTag(Library &library, const QStringList &clips, const QString &tag)
{
    const QString trimmed = tag.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    return eachClip(library, clips,
        QStringLiteral("INSERT INTO clip_tags (clip, tag) VALUES ($1, $2) ON CONFLICT DO NOTHING"),
        {trimmed});
}

Result<void> removeTag(Library &library, const QStringList &clips, const QString &tag)
{
    return eachClip(
        library, clips, QStringLiteral("DELETE FROM clip_tags WHERE clip = $1 AND tag = $2"), {tag});
}

Result<std::int64_t> collection(Library &library, const QString &name)
{
    GR_LET(trimmed, named(name));
    Db &db = library.db();
    GR_LET(found,
        db.queryOpt(QStringLiteral("SELECT id FROM collections WHERE lower(name) = lower($1) ORDER BY id"),
            {trimmed}));
    if (found) {
        return found->integer(0);
    }
    GR_LET(id,
        db.queryOne(QStringLiteral("INSERT INTO collections (name) VALUES ($1) RETURNING id"), {trimmed}));
    return std::get<std::int64_t>(id);
}

Result<void> renameCollection(Library &library, std::int64_t id, const QString &name)
{
    GR_LET(trimmed, named(name));
    GR_TRY(library.db().execute(
        QStringLiteral("UPDATE collections SET name = $2 WHERE id = $1"), {id, trimmed}));
    return {};
}

Result<void> deleteCollection(Library &library, std::int64_t id)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        GR_TRY(db.execute(QStringLiteral("DELETE FROM collection_clips WHERE collection = $1"), {id}));
        GR_TRY(db.execute(QStringLiteral("DELETE FROM collections WHERE id = $1"), {id}));
        return {};
    });
}

Result<void> addToCollection(Library &library, std::int64_t id, const QStringList &clips)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        for (const QString &clip : clips) {
            GR_TRY(
                db.execute(QStringLiteral("INSERT INTO collection_clips (collection, clip) VALUES ($1, $2)\n"
                                          "                     ON CONFLICT DO NOTHING"),
                    {id, clip}));
        }
        return {};
    });
}

Result<void> removeFromCollection(Library &library, std::int64_t id, const QStringList &clips)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        for (const QString &clip : clips) {
            GR_TRY(
                db.execute(QStringLiteral("DELETE FROM collection_clips WHERE collection = $1 AND clip = $2"),
                    {id, clip}));
        }
        return {};
    });
}

Result<void> nameRide(Library &library, const Ride &ride, const QString &name)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        for (const QString &clip : ride.clips) {
            GR_TRY(db.execute(QStringLiteral("DELETE FROM ride_names WHERE clip = $1"), {clip}));
        }
        if (!name.trimmed().isEmpty()) {
            GR_TRY(db.execute(QStringLiteral("INSERT INTO ride_names (clip, name) VALUES ($1, $2)"),
                {ride.clips[0], name.trimmed()}));
        }
        return {};
    });
}

} // namespace ghostrun::library::organise
