#include "library/resolve_db.h"

#include "ingest/paths.h"
#include "library/organise.h"
#include "library/relink.h"
#include "library/settings.h"

#include <algorithm>
#include <cmath>

namespace ghostrun::library::resolvedb {

namespace paths = ingest::paths;

namespace {

shared::Config withDatabase(const shared::Config &cfg, const QString &name)
{
    shared::Config c = cfg;
    c.database = name;
    return c;
}

Result<pg::Connection> connect(const shared::Config &cfg)
{
    pg::Params params = cfg.params();
    params.applicationName = QStringLiteral("ghost-run (read only)");
    auto conn = withContext(
        pg::Connection::connect(params), QStringLiteral("connecting to %1").arg(cfg.describe()));
    if (!conn) {
        return conn;
    }
    // Belt and braces: the role can only read, and so can this session.
    GR_TRY(conn->batch(QStringLiteral("SET SESSION CHARACTERISTICS AS TRANSACTION READ ONLY")));
    return conn;
}

Result<bool> hasTable(const pg::Connection &conn, const QString &table)
{
    GR_LET(r, conn.exec(QStringLiteral("SELECT to_regclass(quote_ident($1)) IS NOT NULL"), {table}));
    return !r.rows.empty() && r.rows.front().front() == pg::Value(std::int64_t {1});
}

Result<QSet<QString>> columns(const pg::Connection &conn, const QString &table)
{
    GR_LET(r,
        conn.exec(QStringLiteral("SELECT column_name::text FROM information_schema.columns\n"
                                 "WHERE table_schema = current_schema() AND table_name = $1"),
            {table}));
    QSet<QString> out;
    for (const auto &row : r.rows) {
        if (const auto *t = std::get_if<QString>(&row.front())) {
            out.insert(*t);
        }
    }
    return out;
}

/// What's missing of `needed()`, as `table.column` (empty: all there).
Result<QStringList> missing(const pg::Connection &conn)
{
    QStringList out;
    for (const Needed &n : needed()) {
        const QString table = QString::fromLatin1(n.table);
        GR_LET(have, columns(conn, table));
        if (have.isEmpty()) {
            out << table;
            continue;
        }
        for (const char *c : n.columns) {
            if (!have.contains(QString::fromLatin1(c))) {
                out << QStringLiteral("%1.%2").arg(table, QLatin1StringView(c));
            }
        }
    }
    return out;
}

/// A number Resolve wrote as text (`"262"`, `"262.0"`).
std::optional<std::int64_t> number(const std::optional<QString> &text)
{
    if (!text) {
        return std::nullopt;
    }
    const QString s = text->trimmed();
    bool ok = false;
    const qlonglong n = s.toLongLong(&ok);
    if (ok) {
        return n;
    }
    const double f = s.toDouble(&ok);
    if (ok && std::isfinite(f)) {
        return static_cast<std::int64_t>(std::round(f));
    }
    return std::nullopt;
}

/// Newest first, then by name.
template<class T> bool newer(const T &a, const T &b)
{
    if (a.modified != b.modified) {
        return a.modified > b.modified;
    }
    return a.name < b.name;
}

/// Whether Ghost Run made the file (an overlay, a caption, a card).
bool ours(const QString &path)
{
    return relink::cameraName(path).endsWith(QLatin1String(".overlay.mov"))
        || paths::startsWith(path, dataDir());
}

} // namespace

QStringList Timeline::files() const
{
    QStringList out;
    QSet<QString> seen;
    for (const TimelineItem &i : items) {
        if (!seen.contains(i.path)) {
            seen.insert(i.path);
            out << i.path;
        }
    }
    return out;
}

std::vector<videos::OnTimeline> Timeline::onTimeline() const
{
    std::vector<videos::OnTimeline> out;
    for (const TimelineItem &i : items) {
        if (i.video) {
            out.push_back({i.path, i.firstFrame, i.frames});
        }
    }
    return out;
}

Result<QStringList> databases(const shared::Config &cfg)
{
    GR_LET(conn, connect(cfg));
    GR_LET(r,
        conn.exec(QStringLiteral("SELECT datname FROM pg_database\n"
                                 "WHERE NOT datistemplate AND datallowconn\n"
                                 "  AND has_database_privilege(datname, 'CONNECT')\n"
                                 "ORDER BY datname")));
    QStringList found;
    for (const auto &row : r.rows) {
        const auto *name = std::get_if<QString>(&row.front());
        if (name == nullptr || *name == cfg.database) {
            continue;
        }
        auto other = connect(withDatabase(cfg, *name));
        if (!other) {
            continue;
        }
        if (hasTable(*other, QStringLiteral("SM_Project")).value_or(false)) {
            found << *name;
        }
    }
    return found;
}

Result<shared::Config> pick(const shared::Config &cfg, const std::optional<QString> &wanted)
{
    if (wanted && !wanted->trimmed().isEmpty()) {
        return withDatabase(cfg, wanted->trimmed());
    }
    GR_LET(found, databases(cfg));
    if (found.size() == 1) {
        return withDatabase(cfg, found.front());
    }
    if (found.isEmpty()) {
        return fail(QStringLiteral("no Resolve project database on %1 that Ghost Run may read: run "
                                   "scripts/catalog-db-setup.sh --resolve on the server")
                .arg(cfg.host));
    }
    return fail(QStringLiteral("several Resolve databases on %1 (%2): pick one in Settings → DaVinci Resolve")
            .arg(cfg.host, found.join(QStringLiteral(", "))));
}

const std::vector<Needed> &needed()
{
    static const std::vector<Needed> n {
        {"SM_Project", {"SM_Project_id", "ProjectName", "LastModTimeInSecs", "MediaPool"}},
        {"Sm2Timeline", {"Sm2Timeline_id", "Name", "SM_Project_id", "ModTimeInSecs", "Sm2MpMedia_id"}},
        {"Sm2MpMedia", {"Sm2MpMedia_id", "Sm2MpFolder_id"}},
        {"Sm2MpFolder", {"Sm2MpFolder_id", "Sm2MediaPool_id", "MediaPool"}},
        {"Sm2MediaPool", {"Sm2MediaPool_id", "SM_Project_id"}},
        {"Sm2Sequence", {"Sm2Sequence_id", "Sm2Timeline_id"}},
        {"Sm2TiTrack", {"Sm2TiTrack_id", "Type", "Sequence"}},
        {"Sm2TiItem", {"Sm2TiTrack_id", "MediaFilePath", "In", "Duration", "Start"}},
    };
    return n;
}

Result<std::vector<Project>> read(const shared::Config &cfg)
{
    GR_LET(conn, connect(cfg));
    GR_LET(gone, missing(conn));
    if (!gone.isEmpty()) {
        return fail(
            QStringLiteral("Resolve's database isn't laid out as Ghost Run expects (a newer Resolve?): no %1")
                .arg(gone.join(QStringLiteral(", "))));
    }
    GR_LET(r, conn.exec(QStringLiteral(R"SQL(WITH timeline AS (
  SELECT t.*, coalesce(t."SM_Project_id", mp."SM_Project_id",
              (SELECT pp."SM_Project_id" FROM "SM_Project" pp
               WHERE pp."MediaPool" = coalesce(f."Sm2MediaPool_id", f."MediaPool")
               LIMIT 1)) AS project
  FROM "Sm2Timeline" t
  LEFT JOIN "Sm2MpMedia" m ON m."Sm2MpMedia_id" = t."Sm2MpMedia_id"
  LEFT JOIN "Sm2MpFolder" f ON f."Sm2MpFolder_id" = m."Sm2MpFolder_id"
  LEFT JOIN "Sm2MediaPool" mp
       ON mp."Sm2MediaPool_id" = coalesce(f."Sm2MediaPool_id", f."MediaPool")
)
SELECT p."SM_Project_id"::text, p."ProjectName"::text, p."LastModTimeInSecs"::text,
       t."Sm2Timeline_id"::text, t."Name"::text, t."ModTimeInSecs"::text,
       tr."Type"::text, i."MediaFilePath"::text, i."In"::text,
       i."Duration"::text, i."Start"::text
FROM "SM_Project" p
LEFT JOIN timeline t ON t.project = p."SM_Project_id"
LEFT JOIN "Sm2Sequence" s ON s."Sm2Timeline_id" = t."Sm2Timeline_id"
LEFT JOIN "Sm2TiTrack" tr ON tr."Sequence" = s."Sm2Sequence_id"
LEFT JOIN "Sm2TiItem" i ON i."Sm2TiTrack_id" = tr."Sm2TiTrack_id"
     AND coalesce(i."MediaFilePath", '') <> '')SQL")));
    std::vector<Project> projects;
    QHash<QString, std::size_t> projectAt;
    QHash<QString, std::pair<std::size_t, std::size_t>> timelineAt;
    // Each timeline's items, with (audio, record start) to sort them by.
    struct Sortable {
        bool audio;
        std::int64_t start;
        TimelineItem item;
    };
    std::map<std::pair<std::size_t, std::size_t>, std::vector<Sortable>> order;
    for (const auto &row : r.rows) {
        const auto get = [&](std::size_t i) -> std::optional<QString> {
            if (const auto *t = std::get_if<QString>(&row[i])) {
                return *t;
            }
            return std::nullopt;
        };
        const auto pid = get(0);
        if (!pid) {
            continue;
        }
        if (!projectAt.contains(*pid)) {
            projects.push_back({get(1).value_or(QString()), number(get(2)), {}});
            projectAt.insert(*pid, projects.size() - 1);
        }
        const std::size_t p = projectAt.value(*pid);
        const auto tid = get(3);
        if (!tid) {
            continue;
        }
        if (!timelineAt.contains(*tid)) {
            projects[p].timelines.push_back({get(4).value_or(QString()), number(get(5)), {}});
            timelineAt.insert(*tid, {p, projects[p].timelines.size() - 1});
        }
        const auto at = timelineAt.value(*tid);
        const auto path = get(7);
        if (!path) {
            continue;
        }
        const bool video = number(get(6)) == 0;
        order[at].push_back({!video, number(get(10)).value_or(0),
            {*path, video, number(get(8)).value_or(0), number(get(9)).value_or(0)}});
    }
    for (auto &[at, items] : order) {
        std::ranges::stable_sort(items, [](const Sortable &a, const Sortable &b) {
            return std::pair(a.audio, a.start) < std::pair(b.audio, b.start);
        });
        auto &out = projects[at.first].timelines[at.second].items;
        for (auto &s : items) {
            out.push_back(std::move(s.item));
        }
    }
    for (Project &p : projects) {
        std::ranges::stable_sort(p.timelines, newer<Timeline>);
    }
    std::ranges::stable_sort(projects, newer<Project>);
    return projects;
}

Matcher::Matcher(const std::vector<Clip> &clips, const Roots &roots)
    : m_roots(roots)
{
    for (const Clip &c : clips) {
        m_byPath.insert(c.path, &c);
        if (c.local) {
            m_byCopy.insert(*c.local, &c);
        }
        if (const auto copy = roots.localCopy(c.path)) {
            m_byCopy.insert(*copy, &c);
        }
        m_byName[relink::cameraName(c.path)].push_back(&c);
    }
}

const Clip *Matcher::find(const QString &path) const
{
    if (const auto *c = m_byPath.value(path, nullptr)) {
        return c;
    }
    if (const auto *c = m_byCopy.value(path, nullptr)) {
        return c;
    }
    if (const auto original = m_roots.originalOf(path)) {
        if (const auto *c = m_byPath.value(*original, nullptr)) {
            return c;
        }
    }
    const auto it = m_byName.find(relink::cameraName(path));
    if (it != m_byName.end() && it->size() == 1) {
        return it->front();
    }
    return nullptr;
}

QString Footage::text() const
{
    if (files == 0) {
        return QStringLiteral("no footage");
    }
    if (ready()) {
        return QStringLiteral("footage here");
    }
    QStringList parts;
    if (onNas > 0) {
        parts << QStringLiteral("%1 on the NAS").arg(onNas);
    }
    if (elsewhere > 0) {
        parts << QStringLiteral("%1 to relink").arg(elsewhere);
    }
    if (unknown > 0) {
        parts << QStringLiteral("%1 missing").arg(unknown);
    }
    return parts.join(QStringLiteral(" · "));
}

Footage footage(
    const Timeline &timeline, const Matcher &m, const std::function<bool(const QString &)> &exists)
{
    Footage f;
    for (const QString &path : timeline.files()) {
        if (ours(path)) {
            continue;
        }
        ++f.files;
        if (exists(path)) {
            ++f.here;
            continue;
        }
        const Clip *c = m.find(path);
        if (c == nullptr) {
            ++f.unknown;
            continue;
        }
        std::optional<QString> local = m.roots().localCopy(c->path);
        if (!local) {
            local = c->local;
        }
        const bool copyHere = local && exists(*local);
        if (m.roots().onNas(c->path) && !copyHere) {
            ++f.onNas;
        } else {
            ++f.elsewhere;
        }
    }
    return f;
}

QSet<QString> clipKeys(const Timeline &timeline, const Matcher &m)
{
    QSet<QString> out;
    for (const QString &p : timeline.files()) {
        if (const Clip *c = m.find(p)) {
            out.insert(organise::key(*c));
        }
    }
    return out;
}

std::map<QString, QStringList> inUse(const std::vector<Project> &projects, const Matcher &m,
    std::int64_t since, const std::set<std::pair<QString, QString>> &skip)
{
    std::map<QString, QStringList> out;
    for (const Project &p : projects) {
        if (p.modified.value_or(std::numeric_limits<std::int64_t>::max()) < since) {
            continue;
        }
        for (const Timeline &t : p.timelines) {
            if (skip.contains({p.name, t.name})) {
                continue;
            }
            for (const QString &key : clipKeys(t, m)) {
                QStringList &names = out[key];
                if (!names.contains(p.name)) {
                    names << p.name;
                }
            }
        }
    }
    return out;
}

} // namespace ghostrun::library::resolvedb
