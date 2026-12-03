#include "library/features.h"

#include "library/store.h"

#include <algorithm>

namespace ghostrun::library::features {

namespace {

const char *text(Outcome o)
{
    switch (o) {
    case Outcome::Landed:
        return "landed";
    case Outcome::Crashed:
        return "crashed";
    case Outcome::Unknown:
        break;
    }
    return "";
}

Outcome parse(const QString &text)
{
    if (text == QLatin1String("landed")) {
        return Outcome::Landed;
    }
    return text == QLatin1String("crashed") ? Outcome::Crashed : Outcome::Unknown;
}

Result<QString> named(const QString &name)
{
    QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        return fail(QStringLiteral("a feature needs a name"));
    }
    return trimmed;
}

} // namespace

QString label(Outcome outcome)
{
    switch (outcome) {
    case Outcome::Landed:
        return QStringLiteral("Landed");
    case Outcome::Crashed:
        return QStringLiteral("Crashed");
    case Outcome::Unknown:
        break;
    }
    return {};
}

const Attempt *Feature::attempt(const QString &clip) const
{
    const auto it = std::ranges::find_if(attempts, [&](const Attempt &a) { return a.clip == clip; });
    return it == attempts.end() ? nullptr : &*it;
}

Result<std::vector<Feature>> features(Library &library)
{
    Db &db = library.db();
    std::vector<Feature> out;
    GR_LET(rows, db.query(QStringLiteral("SELECT id, name FROM features ORDER BY lower(name), name")));
    for (const Row &r : rows) {
        GR_LET(id, r.integer(0));
        GR_LET(name, r.text(1));
        out.push_back(Feature {id, name, {}});
    }
    GR_LET(attempts,
        db.query(QStringLiteral("SELECT clip, feature, outcome FROM feature_attempts ORDER BY clip")));
    for (const Row &r : attempts) {
        GR_LET(feature, r.integer(1));
        const auto f = std::ranges::find_if(out, [&](const Feature &x) { return x.id == feature; });
        if (f != out.end()) {
            GR_LET(clip, r.text(0));
            GR_LET(outcome, r.text(2));
            f->attempts.push_back(Attempt {clip, parse(outcome)});
        }
    }
    return out;
}

Result<std::int64_t> feature(Library &library, const QString &name)
{
    GR_LET(trimmed, named(name));
    Db &db = library.db();
    GR_LET(found,
        db.queryOpt(
            QStringLiteral("SELECT id FROM features WHERE lower(name) = lower($1) ORDER BY id"), {trimmed}));
    if (found) {
        return found->integer(0);
    }
    GR_LET(
        id, db.queryOne(QStringLiteral("INSERT INTO features (name) VALUES ($1) RETURNING id"), {trimmed}));
    return std::get<std::int64_t>(id);
}

Result<void> setAttempts(Library &library, std::int64_t feature, const QStringList &clips, Outcome outcome)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        for (const QString &clip : clips) {
            GR_TRY(db.execute(
                QStringLiteral(
                    "INSERT INTO feature_attempts (clip, feature, outcome) VALUES ($1, $2, $3)\n"
                    "                     ON CONFLICT (clip) DO UPDATE SET feature = excluded.feature,\n"
                    "                       outcome = excluded.outcome"),
                {clip, feature, text(outcome)}));
        }
        return {};
    });
}

Result<void> removeAttempts(Library &library, const QStringList &clips)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        for (const QString &clip : clips) {
            GR_TRY(db.execute(QStringLiteral("DELETE FROM feature_attempts WHERE clip = $1"), {clip}));
        }
        return {};
    });
}

Result<void> renameFeature(Library &library, std::int64_t id, const QString &name)
{
    GR_LET(trimmed, named(name));
    GR_TRY(
        library.db().execute(QStringLiteral("UPDATE features SET name = $2 WHERE id = $1"), {id, trimmed}));
    return {};
}

Result<void> deleteFeature(Library &library, std::int64_t id)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        GR_TRY(db.execute(QStringLiteral("DELETE FROM feature_attempts WHERE feature = $1"), {id}));
        GR_TRY(db.execute(QStringLiteral("DELETE FROM features WHERE id = $1"), {id}));
        return {};
    });
}

} // namespace ghostrun::library::features
