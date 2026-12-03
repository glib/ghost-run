#include "library/shared.h"

#include "base/json.h"
#include "ingest/paths.h"
#include "ingest/settings.h"
#include "library/machine.h"
#include "library/settings.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <cerrno>
#include <fcntl.h>
#include <mutex>
#include <sqlite3.h>
#include <thread>
#include <unistd.h>

namespace ghostrun::library::shared {

namespace paths = ingest::paths;
using Clock = std::chrono::steady_clock;

namespace {

/// Idle connections, by `Config::key`.
pg::Pool &pool()
{
    static pg::Pool p;
    return p;
}

/// The last failure to connect: the config's key, when, and why.
struct Down {
    QString key;
    Clock::time_point when;
    QString why;
};
std::mutex downMutex;
std::optional<Down> down;

/// An arbitrary number, held while one machine makes or fills the schema.
constexpr std::int64_t SchemaLock = 0x6768'6f73'7472;

/// Tables with a generated id, whose sequence follows copied-in rows.
constexpr std::array Serial {"collections", "videos", "features"};

const char *const PostgresTables = R"SQL(
CREATE TABLE IF NOT EXISTS clips (
  path TEXT PRIMARY KEY,
  size BIGINT NOT NULL,
  modified_ns BIGINT NOT NULL,
  recorded TEXT,
  recorded_source TEXT NOT NULL,
  info TEXT,
  probe_error TEXT,
  machine TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS drafts (
  path TEXT PRIMARY KEY,
  course_id TEXT NOT NULL,
  frames TEXT NOT NULL,
  confidence TEXT NOT NULL,
  source TEXT NOT NULL,
  updated_ms BIGINT NOT NULL
);
CREATE TABLE IF NOT EXISTS course_targets (
  course_id TEXT PRIMARY KEY,
  seconds DOUBLE PRECISION NOT NULL
);
CREATE TABLE IF NOT EXISTS course_references (
  course_id TEXT PRIMARY KEY,
  run_id TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS clip_tags (
  clip TEXT NOT NULL,
  tag TEXT NOT NULL,
  PRIMARY KEY (clip, tag)
);
CREATE TABLE IF NOT EXISTS clip_flags (
  clip TEXT PRIMARY KEY,
  flag TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS collections (
  id BIGSERIAL PRIMARY KEY,
  name TEXT NOT NULL UNIQUE
);
CREATE TABLE IF NOT EXISTS collection_clips (
  collection BIGINT NOT NULL REFERENCES collections(id) ON DELETE CASCADE,
  clip TEXT NOT NULL,
  PRIMARY KEY (collection, clip)
);
CREATE TABLE IF NOT EXISTS ride_names (
  clip TEXT PRIMARY KEY,
  name TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS videos (
  id BIGSERIAL PRIMARY KEY,
  title TEXT NOT NULL,
  kind TEXT NOT NULL DEFAULT 'clips',
  status TEXT NOT NULL DEFAULT 'planned',
  project TEXT,
  timeline TEXT,
  link TEXT,
  published TEXT,
  created_ms BIGINT NOT NULL
);
CREATE TABLE IF NOT EXISTS video_items (
  video BIGINT NOT NULL,
  position BIGINT NOT NULL,
  clip TEXT NOT NULL,
  path TEXT NOT NULL,
  first_frame BIGINT NOT NULL,
  frames BIGINT NOT NULL,
  timer TEXT,
  card TEXT,
  caption TEXT,
  PRIMARY KEY (video, position)
);
CREATE TABLE IF NOT EXISTS video_usage (
  video BIGINT NOT NULL,
  source TEXT NOT NULL,
  clip TEXT NOT NULL,
  first_frame BIGINT NOT NULL,
  frames BIGINT NOT NULL
);
CREATE TABLE IF NOT EXISTS features (
  id BIGSERIAL PRIMARY KEY,
  name TEXT NOT NULL UNIQUE
);
CREATE TABLE IF NOT EXISTS feature_attempts (
  clip TEXT PRIMARY KEY,
  feature BIGINT NOT NULL REFERENCES features(id) ON DELETE CASCADE,
  outcome TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS strava_activities (
  id BIGINT PRIMARY KEY,
  name TEXT NOT NULL,
  sport TEXT NOT NULL,
  start_local TEXT NOT NULL,
  elapsed_seconds BIGINT NOT NULL,
  distance_m DOUBLE PRECISION NOT NULL,
  climb_m DOUBLE PRECISION NOT NULL
);
CREATE TABLE IF NOT EXISTS strava_streams (
  activity BIGINT PRIMARY KEY,
  streams TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS strava_efforts (
  activity BIGINT NOT NULL,
  segment BIGINT NOT NULL,
  name TEXT NOT NULL,
  start_local TEXT NOT NULL,
  elapsed_seconds DOUBLE PRECISION NOT NULL
);
CREATE TABLE IF NOT EXISTS machine_roots (
  machine TEXT PRIMARY KEY,
  local_root TEXT NOT NULL
);
CREATE SEQUENCE IF NOT EXISTS ghost_run_changes;
CREATE OR REPLACE FUNCTION ghost_run_changed() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
  PERFORM nextval('ghost_run_changes');
  RETURN NULL;
END
$$;
)SQL";

Result<void> check(const Config &cfg)
{
    if (cfg.host.trimmed().isEmpty()) {
        return fail(QStringLiteral("the server needs a name or address"));
    }
    if (cfg.database.trimmed().isEmpty()) {
        return fail(QStringLiteral("the database needs a name"));
    }
    if (cfg.user.trimmed().isEmpty()) {
        return fail(QStringLiteral("the user needs a name"));
    }
    return {};
}

Result<void> checkNotNewer(std::uint32_t v)
{
    if (v > Schema) {
        return fail(
            QStringLiteral("the shared catalog is from a newer Ghost Run (schema %1): update Ghost Run here")
                .arg(v));
    }
    return {};
}

/// A new connection, its schema made or checked.
Result<pg::Connection> connect(const Config &cfg)
{
    GR_TRY(check(cfg));
    auto conn = withContext(
        pg::Connection::connect(cfg.params()), QStringLiteral("connecting to %1").arg(cfg.describe()));
    if (!conn) {
        return std::unexpected(conn.error());
    }
    GR_TRY(ensureSchema(*conn));
    return std::move(*conn);
}

/// A connection from the pool, else a new one, unless connecting failed
/// within `RetryAfter`.
Result<pg::Connection> client(const Config &cfg)
{
    const QString key = cfg.key();
    {
        auto &p = pool();
        const std::scoped_lock lock(p.mutex);
        while (true) {
            const auto it = std::ranges::find_if(p.idle, [&](const auto &e) { return e.first == key; });
            if (it == p.idle.end()) {
                break;
            }
            pg::Connection conn = std::move(it->second);
            p.idle.erase(it);
            if (conn.isValid(std::chrono::seconds(2))) {
                return conn;
            }
        }
    }
    {
        const std::scoped_lock lock(downMutex);
        if (down && down->key == key && Clock::now() - down->when < RetryAfter) {
            return fail(down->why);
        }
    }
    auto conn = connect(cfg);
    const std::scoped_lock lock(downMutex);
    if (conn) {
        down.reset();
    } else {
        down = Down {key, Clock::now(), conn.error().message};
    }
    return conn;
}

Db db(const Config &cfg, pg::Connection conn)
{
    return Db::postgres(std::move(conn), &pool(), cfg.key());
}

/// When this machine's copy was made, as `Sat 28 Nov, 14:05`.
QString copiedWhen(const QString &path)
{
    const QFileInfo info(path);
    if (!info.exists()) {
        return QStringLiteral("a while ago");
    }
    return QLocale::c().toString(info.lastModified().toLocalTime(), QStringLiteral("ddd d MMM, HH:mm"));
}

Result<std::int64_t> count(Db &d, const char *sql)
{
    GR_LET(v, d.queryOne(QString::fromLatin1(sql)));
    if (const auto *n = std::get_if<std::int64_t>(&v)) {
        return *n;
    }
    return fail(QStringLiteral("a count wasn't a number"));
}

Result<Summary> summaryOf(Db &d)
{
    Summary s;
    GR_LET(clips, count(d, "SELECT COUNT(*) FROM clips"));
    GR_LET(drafts, count(d, "SELECT COUNT(*) FROM drafts"));
    GR_LET(tagged, count(d, "SELECT COUNT(DISTINCT clip) FROM clip_tags"));
    GR_LET(videos, count(d, "SELECT COUNT(*) FROM videos"));
    s.clips = clips;
    s.drafts = drafts;
    s.tagged = tagged;
    s.videos = videos;
    return s;
}

/// Copies every shared table from `from` to `to` (inside the caller's
/// transactions).
Result<std::size_t> copyTables(Db &from, Db &to)
{
    std::size_t rows = 0;
    for (const Table &t : tables()) {
        QStringList columns;
        QStringList marks;
        for (const char *c : t.columns) {
            columns << QString::fromLatin1(c);
            marks << QStringLiteral("$%1").arg(marks.size() + 1);
        }
        const QString list = columns.join(QStringLiteral(", "));
        const QString insert = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                   .arg(QLatin1StringView(t.name), list, marks.join(QStringLiteral(", ")));
        GR_LET(found, from.query(QStringLiteral("SELECT %1 FROM %2").arg(list, QLatin1StringView(t.name))));
        for (const Row &row : found) {
            std::vector<Param> params;
            params.reserve(t.columns.size());
            for (std::size_t i = 0; i < t.columns.size(); ++i) {
                GR_LET(v, row.value(i));
                params.emplace_back(v);
            }
            GR_TRY(withContext(
                to.execute(insert, params), QStringLiteral("copying %1").arg(QLatin1StringView(t.name))));
            ++rows;
        }
    }
    return rows;
}

/// Fills the empty shared catalog from this machine's own (`path`, migrated
/// and its NAS clips rekeyed first). Refused if another machine got there
/// first.
Result<std::size_t> copyIn(const Config &cfg, const QString &path, const std::optional<QString> &nas)
{
    GR_LET(own, Library::openIn(path, nas));
    GR_LET(conn, connect(cfg));
    Db shared = db(cfg, std::move(conn));
    std::size_t rows = 0;
    GR_TRY(shared.transaction([&]() -> Result<void> {
        GR_TRY(shared.query(QStringLiteral("SELECT pg_advisory_xact_lock($1)"), {SchemaLock}));
        GR_LET(filled,
            shared.queryOpt(QStringLiteral("SELECT value FROM ghost_run_meta WHERE key = 'filled_by'")));
        GR_LET(summary, summaryOf(shared));
        if (filled || !summary.isEmpty()) {
            return fail(
                QStringLiteral("another machine has filled the shared catalog already: use it instead"));
        }
        GR_LET(copied, copyTables(own.db(), shared));
        rows = copied;
        for (const char *table : Serial) {
            GR_TRY(shared.query(QStringLiteral("SELECT setval(pg_get_serial_sequence('%1', 'id'),\n"
                                               "  COALESCE((SELECT MAX(id) FROM %1), 0) + 1, false)")
                    .arg(QLatin1StringView(table))));
        }
        const QString now = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        for (const auto &[key, value] : {std::pair(QStringLiteral("filled_by"), machine::name()),
                 std::pair(QStringLiteral("filled_at"), now)}) {
            GR_TRY(shared.execute(
                QStringLiteral("INSERT INTO ghost_run_meta (key, value) VALUES ($1, $2)"), {key, value}));
        }
        return {};
    }));
    return rows;
}

/// The change count this machine's copy was made at, per config.
std::mutex copiedMutex;
std::optional<std::pair<QString, std::int64_t>> copiedAt;
/// One copy at a time.
std::mutex copying;

/// Removes a SQLite file and its journals.
void removeSqlite(const QString &path)
{
    for (const char *suffix : {"", "-wal", "-shm", "-journal"}) {
        QFile::remove(path + QLatin1StringView(suffix));
    }
}

/// How long writing the copy waits for the app's own writes to `path`.
constexpr std::chrono::seconds WriteWait {30};

QString sqliteError(sqlite3 *db)
{
    return QString::fromUtf8(sqlite3_errmsg(db));
}

Result<std::int64_t> pageSize(sqlite::Database &db)
{
    GR_LET(v, db.queryValue(QStringLiteral("PRAGMA page_size")));
    if (v) {
        if (const auto *n = std::get_if<std::int64_t>(&*v)) {
            return *n;
        }
    }
    return fail(QStringLiteral("no page size"));
}

/// Replaces everything in the SQLite database `to` with `from`'s, in one
/// write transaction (SQLite's online backup). Other connections to `to`
/// may stay open: they wait for it like for any write, and see the new
/// contents after. Never renames or removes `to` or its journals.
Result<void> writeOver(const QString &from, const QString &to)
{
    GR_LET(dst, sqlite::Database::open(to));
    GR_TRY(dst.setBusyTimeout(static_cast<int>(std::chrono::milliseconds(WriteWait).count())));
    {
        // A backup into a WAL database needs the same page size.
        GR_LET(src, sqlite::Database::open(from));
        GR_LET(want, pageSize(dst));
        GR_LET(have, pageSize(src));
        if (have != want) {
            GR_TRY(src.exec(QStringLiteral("PRAGMA page_size = %1; VACUUM;").arg(want)));
        }
    }
    GR_LET(src, sqlite::Database::open(from, sqlite::Database::Mode::ReadOnly));
    sqlite3_backup *backup = sqlite3_backup_init(dst.handle(), "main", src.handle(), "main");
    if (backup == nullptr) {
        return fail(sqliteError(dst.handle()));
    }
    const auto until = Clock::now() + WriteWait;
    while (true) {
        const int rc = sqlite3_backup_step(backup, -1);
        if (rc == SQLITE_DONE) {
            break;
        }
        if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
            if (Clock::now() >= until) {
                sqlite3_backup_finish(backup);
                return fail(QStringLiteral("it stayed busy for %1 s (is a scan writing to it?)")
                        .arg(WriteWait.count()));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } else if (rc != SQLITE_OK) {
            sqlite3_backup_finish(backup);
            return fail(sqliteError(dst.handle()));
        }
    }
    if (sqlite3_backup_finish(backup) != SQLITE_OK) {
        return fail(sqliteError(dst.handle()));
    }
    return {};
}

/// Keeps a copy of the SQLite database `path` at `to` (`VACUUM INTO`, one
/// read transaction: the app's connections to `path` may stay open).
Result<void> keepCopyOf(const QString &path, const QString &to)
{
    GR_LET(conn, sqlite::Database::open(path, sqlite::Database::Mode::ReadOnly));
    GR_TRY(conn.setBusyTimeout(static_cast<int>(std::chrono::milliseconds(WriteWait).count())));
    return withContext(conn.execute(QStringLiteral("VACUUM INTO ?1"), {to}).transform([](auto) { }),
        QStringLiteral("copying %1 to %2").arg(path, to));
}

} // namespace

// ---- Config ----

Result<std::optional<Config>> Config::load()
{
    return loadFrom(configPath());
}

Result<std::optional<Config>> Config::loadFrom(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (!f.exists()) {
            return std::optional<Config>();
        }
        return fail(QStringLiteral("reading %1: %2").arg(path, f.errorString()));
    }
    const QString what = QStringLiteral("reading %1").arg(path);
    QString error;
    const auto json = Json::parse(f.readAll(), &error);
    if (!json || json->object() == nullptr) {
        return fail(
            QStringLiteral("%1: %2").arg(what, error.isEmpty() ? QStringLiteral("not an object") : error));
    }
    Config c;
    const auto text = [&](const char *key, QString &into) -> Result<void> {
        const Json *v = json->get(QLatin1StringView(key));
        if (v == nullptr) {
            return fail(QStringLiteral("%1: missing field `%2`").arg(what, QLatin1StringView(key)));
        }
        if (!v->string()) {
            return fail(QStringLiteral("%1: `%2` isn't text").arg(what, QLatin1StringView(key)));
        }
        into = *v->string();
        return {};
    };
    GR_TRY(text("host", c.host));
    GR_TRY(text("database", c.database));
    GR_TRY(text("user", c.user));
    GR_TRY(text("password", c.password));
    const Json *port = json->get(u"port");
    if (port == nullptr || !port->u64() || *port->u64() > 65535) {
        return fail(QStringLiteral("%1: `port` isn't a port number").arg(what));
    }
    c.port = static_cast<std::uint16_t>(*port->u64());
    return std::optional<Config>(std::move(c));
}

Result<void> Config::saveTo(const QString &path) const
{
    if (const auto dir = paths::parent(path); dir && !dir->isEmpty() && !QDir().mkpath(*dir)) {
        return fail(QStringLiteral("creating %1").arg(*dir));
    }
    const QString tmp = path.endsWith(QLatin1String(".json")) ? path.chopped(5) + QStringLiteral(".json.tmp")
                                                              : path + QStringLiteral(".json.tmp");
    QFile::remove(tmp);
    const Json json(Json::Object {{QStringLiteral("host"), host},
        {QStringLiteral("port"), Json(static_cast<std::uint64_t>(port))},
        {QStringLiteral("database"), database}, {QStringLiteral("user"), user},
        {QStringLiteral("password"), password}});
    const QByteArray bytes = json.pretty();
    const int fd = ::open(QFile::encodeName(tmp).constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        return std::unexpected(context(osError(errno), QStringLiteral("writing %1").arg(tmp)));
    }
    bool ok = ::write(fd, bytes.constData(), static_cast<std::size_t>(bytes.size())) == bytes.size();
    ok = ::fsync(fd) == 0 && ok;
    const int err = errno;
    ::close(fd);
    if (!ok) {
        return std::unexpected(context(osError(err), QStringLiteral("writing %1").arg(tmp)));
    }
    if (::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(path).constData()) != 0) {
        return std::unexpected(context(osError(errno), QStringLiteral("writing %1").arg(path)));
    }
    return {};
}

QString Config::describe() const
{
    return QStringLiteral("%1 on %2").arg(database, host);
}

QString Config::key() const
{
    return QStringLiteral("%1@%2:%3/%4").arg(user, host).arg(port).arg(database);
}

pg::Params Config::params() const
{
    return pg::Params {host, port, database, user, password, ConnectTimeout, QStringLiteral("ghost-run")};
}

QString configPath()
{
    return paths::join(dataDir(), QStringLiteral("shared-catalog.json"));
}

QString nasConfigPath(const QString &nas)
{
    return paths::join(paths::join(nas, QStringLiteral(".ghost-run")), QStringLiteral("shared-catalog.json"));
}

std::optional<Config> onNas(const QString &nas)
{
    auto c = Config::loadFrom(nasConfigPath(nas));
    return c ? *c : std::nullopt;
}

Result<bool> saveOnNas(const Config &cfg, const QString &nas)
{
    const QDir dir(nas);
    const bool mounted = dir.exists()
        && !dir.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty();
    if (!mounted || onNas(nas) == cfg) {
        return false;
    }
    GR_TRY(cfg.saveTo(nasConfigPath(nas)));
    return true;
}

// ---- Opening ----

} // namespace ghostrun::library::shared

namespace ghostrun::library {

Result<Library> Library::openDefault()
{
    const QString dir = dataDir();
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("creating %1").arg(dir));
    }
    std::optional<QString> nas;
    if (const auto s = ingest::Settings::load(); s && s->archive) {
        nas = s->archive->path;
    }
    const QString path = ingest::paths::join(dir, QStringLiteral("library.sqlite3"));
    GR_LET(cfg, shared::Config::load());
    if (cfg) {
        return shared::open(*cfg, path, nas);
    }
    return openIn(path, nas);
}

} // namespace ghostrun::library

namespace ghostrun::library::shared {

Result<Library> open(const Config &cfg, const QString &path, const std::optional<QString> &nas)
{
    return openAs(cfg, path, nas, machine::name());
}

Result<Library> openAs(
    const Config &cfg, const QString &path, const std::optional<QString> &nas, const QString &machine)
{
    const QString machineFile = machinePath(path);
    auto conn = client(cfg);
    if (conn) {
        return Library::assemble(db(cfg, std::move(*conn)), machineFile, nas, machine);
    }
    if (!QFileInfo(path).isFile()) {
        return fail(
            QStringLiteral("Can't reach the shared catalog (%1), and this machine has no copy of it yet: %2")
                .arg(cfg.describe(), conn.error().message));
    }
    const QString why = QStringLiteral("Can't reach the shared catalog (%1): showing this machine's copy "
                                       "from %2, read-only until it's back.")
                            .arg(cfg.describe(), copiedWhen(path));
    GR_LET(copy, Db::sqliteReadOnly(path, why));
    return Library::assemble(std::move(copy), machineFile, nas, machine);
}

const std::vector<Table> &tables()
{
    static const std::vector<Table> t {
        {"clips",
            {"path", "size", "modified_ns", "recorded", "recorded_source", "info", "probe_error", "machine"}},
        {"drafts", {"path", "course_id", "frames", "confidence", "source", "updated_ms"}},
        {"course_targets", {"course_id", "seconds"}},
        {"course_references", {"course_id", "run_id"}},
        {"clip_tags", {"clip", "tag"}},
        {"clip_flags", {"clip", "flag"}},
        {"collections", {"id", "name"}},
        {"collection_clips", {"collection", "clip"}},
        {"ride_names", {"clip", "name"}},
        {"videos",
            {"id", "title", "kind", "status", "project", "timeline", "link", "published", "created_ms"}},
        {"video_items",
            {"video", "position", "clip", "path", "first_frame", "frames", "timer", "card", "caption"}},
        {"video_usage", {"video", "source", "clip", "first_frame", "frames"}},
        {"features", {"id", "name"}},
        {"feature_attempts", {"clip", "feature", "outcome"}},
        {"strava_activities",
            {"id", "name", "sport", "start_local", "elapsed_seconds", "distance_m", "climb_m"}},
        {"strava_streams", {"activity", "streams"}},
        {"strava_efforts", {"activity", "segment", "name", "start_local", "elapsed_seconds"}},
        {"machine_roots", {"machine", "local_root"}},
    };
    return t;
}

// ---- The schema ----

Result<std::optional<std::uint32_t>> schemaOf(const pg::Connection &conn)
{
    GR_LET(r, conn.exec(QStringLiteral("SELECT value FROM ghost_run_meta WHERE key = 'schema'")));
    if (r.rows.empty()) {
        return std::optional<std::uint32_t>();
    }
    const auto *v = std::get_if<QString>(r.rows.front().data());
    bool ok = false;
    const uint n = v != nullptr ? v->toUInt(&ok) : 0;
    if (!ok) {
        return fail(
            QStringLiteral("the shared catalog's schema is \"%1\"").arg(v != nullptr ? *v : QString()));
    }
    return std::optional<std::uint32_t>(n);
}

namespace {

/// The schema, or none when `ghost_run_meta` isn't there yet.
Result<std::optional<std::uint32_t>> schemaIfAny(const pg::Connection &conn)
{
    GR_LET(r, conn.exec(QStringLiteral("SELECT to_regclass('ghost_run_meta') IS NOT NULL")));
    if (r.rows.empty() || r.rows.front().front() != pg::Value(std::int64_t {1})) {
        return std::optional<std::uint32_t>();
    }
    return schemaOf(conn);
}

} // namespace

Result<void> ensureSchema(const pg::Connection &conn)
{
    // Already there: the usual case, with no lock taken.
    GR_LET(have, schemaIfAny(conn));
    if (have) {
        GR_TRY(checkNotNewer(*have));
        if (*have == Schema) {
            return {};
        }
    }
    // Everything, `ghost_run_meta` included, under one lock: several pages
    // open the library on their own threads at start, and two sessions'
    // `CREATE TABLE IF NOT EXISTS` at once trip Postgres's unique index on
    // type names (#75). The second waits here, then finds it done.
    GR_TRY(conn.batch(QStringLiteral("BEGIN")));
    const auto body = [&]() -> Result<void> {
        GR_TRY(conn.exec(QStringLiteral("SELECT pg_advisory_xact_lock($1)"), {SchemaLock}));
        GR_TRY(conn.batch(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS ghost_run_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)")));
        GR_LET(v, schemaOf(conn));
        if (v) {
            GR_TRY(checkNotNewer(*v));
            if (*v == Schema) {
                return {};
            }
        }
        GR_TRY(conn.batch(QString::fromUtf8(PostgresTables)));
        for (const Table &t : tables()) {
            // Row triggers, so an upsert that changes nothing isn't a change.
            GR_TRY(conn.batch(
                QStringLiteral("DROP TRIGGER IF EXISTS ghost_run_changed ON %1;\n"
                               "CREATE TRIGGER ghost_run_changed AFTER INSERT OR UPDATE OR DELETE ON %1\n"
                               "  FOR EACH ROW EXECUTE PROCEDURE ghost_run_changed();")
                    .arg(QLatin1StringView(t.name))));
        }
        GR_TRY(conn.exec(QStringLiteral("INSERT INTO ghost_run_meta (key, value) VALUES ('schema', $1)\n"
                                        "ON CONFLICT (key) DO UPDATE SET value = excluded.value"),
            {QString::number(Schema)}));
        return {};
    };
    if (auto r = body(); !r) {
        (void)conn.batch(QStringLiteral("ROLLBACK"));
        return r;
    }
    return conn.batch(QStringLiteral("COMMIT"));
}

// ---- Summaries ----

QString Summary::text() const
{
    return QStringLiteral("%1 clips, %2 drafts, %3 tagged, %4 videos")
        .arg(clips)
        .arg(drafts)
        .arg(tagged)
        .arg(videos);
}

Result<std::optional<Summary>> remote(const Config &cfg)
{
    GR_LET(conn, connect(cfg));
    GR_LET(filled,
        conn.exec(QStringLiteral("SELECT a.value, b.value FROM ghost_run_meta a, ghost_run_meta b\n"
                                 "WHERE a.key = 'filled_by' AND b.key = 'filled_at'")));
    Db d = db(cfg, std::move(conn));
    GR_LET(summary, summaryOf(d));
    if (!filled.rows.empty()) {
        const auto &r = filled.rows.front();
        const auto *by = std::get_if<QString>(&r[0]);
        const auto *at = std::get_if<QString>(&r[1]);
        summary.filledBy = std::pair(by != nullptr ? *by : QString(), at != nullptr ? *at : QString());
        return std::optional(summary);
    }
    if (summary.isEmpty()) {
        return std::optional<Summary>();
    }
    return std::optional(summary);
}

Result<Summary> local(const QString &path, const std::optional<QString> &nas)
{
    if (!QFileInfo(path).isFile()) {
        return Summary();
    }
    GR_LET(lib, Library::openIn(path, nas));
    return summaryOf(lib.db());
}

// ---- This machine's copy ----

Result<bool> refreshCopy(const Config &cfg, const QString &path, bool force)
{
    const std::scoped_lock one(copying);
    GR_LET(conn, client(cfg));
    Db shared = db(cfg, std::move(conn));
    GR_TRY(shared.batch(QStringLiteral("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY")));
    const auto body = [&]() -> Result<bool> {
        GR_LET(changesValue,
            shared.queryOne(QStringLiteral(
                "SELECT CASE WHEN is_called THEN last_value ELSE 0 END FROM ghost_run_changes")));
        const auto *changes = std::get_if<std::int64_t>(&changesValue);
        if (changes == nullptr) {
            return fail(QStringLiteral("the change count wasn't a number"));
        }
        const QString key = cfg.key();
        {
            const std::scoped_lock lock(copiedMutex);
            if (!force && QFileInfo(path).isFile() && copiedAt == std::pair(key, *changes)) {
                return false;
            }
        }
        const auto dir = paths::parent(path);
        if (!dir) {
            return fail(QStringLiteral("the library has no folder"));
        }
        const QString tmp = paths::join(*dir, QStringLiteral(".library-copy-%1.sqlite3").arg(::getpid()));
        const QString tmpMachine = machinePath(tmp);
        removeSqlite(tmp);
        removeSqlite(tmpMachine);
        {
            // An empty library of this schema, made the way any library is.
            GR_TRY(Library::openWith(tmp, tmpMachine, std::nullopt, machine::name()));
        }
        removeSqlite(tmpMachine);
        {
            GR_LET(copy, Db::sqlite(tmp));
            GR_TRY(copy.batch(QStringLiteral("PRAGMA journal_mode=DELETE")));
            GR_TRY(copy.transaction([&]() -> Result<void> {
                GR_TRY(copyTables(shared, copy));
                return {};
            }));
        }
        auto written = writeOver(tmp, path);
        removeSqlite(tmp);
        GR_TRY(withContext(written, QStringLiteral("writing the copy into %1").arg(path)));
        const std::scoped_lock lock(copiedMutex);
        copiedAt = std::pair(key, *changes);
        return true;
    };
    auto result = body();
    (void)shared.batch(QStringLiteral("COMMIT"));
    return result;
}

// ---- Starting and stopping ----

Result<Started> start(const Config &cfg, const QString &path, const std::optional<QString> &nas, bool copyIn,
    const QString &configFile)
{
    GR_LET(filled, remote(cfg));
    Started started;
    const bool here = QFileInfo(path).isFile();
    if (copyIn) {
        if (filled) {
            return fail(QStringLiteral("the shared catalog has been filled already: use it instead"));
        }
        started.copiedIn = true;
        if (here) {
            GR_LET(rows, shared::copyIn(cfg, path, nas));
            started.rows = rows;
        }
    } else {
        if (!filled) {
            return fail(
                QStringLiteral("the shared catalog is empty: fill it from this machine's catalog instead"));
        }
        if (here) {
            const QString today = QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"));
            const QString dir = paths::parent(path).value_or(QString());
            QString aside = paths::join(dir, QStringLiteral("library-before-shared-%1.sqlite3").arg(today));
            for (int n = 2; QFileInfo::exists(aside); ++n) {
                aside = paths::join(
                    dir, QStringLiteral("library-before-shared-%1-%2.sqlite3").arg(today).arg(n));
            }
            GR_TRY(keepCopyOf(path, aside));
            started.aside = aside;
        }
    }
    retryNow();
    GR_TRY(cfg.saveTo(configFile));
    if (auto r = refreshCopy(cfg, path, true); !r) {
        qWarning("Shared catalog: this machine's copy wasn't made yet: %s", qPrintable(r.error().message));
    }
    return started;
}

Result<bool> stop(const Config &cfg, const QString &path, const QString &configFile)
{
    const bool fresh = refreshCopy(cfg, path, false).has_value();
    if (!QFile::remove(configFile) && QFileInfo::exists(configFile)) {
        return fail(QStringLiteral("removing %1").arg(configFile));
    }
    return fresh;
}

Result<void> reachable(const Config &cfg)
{
    GR_LET(conn, client(cfg));
    const Db d = db(cfg, std::move(conn));
    return {};
}

Result<void> tryConnect(const Config &cfg)
{
    GR_TRY(connect(cfg));
    return {};
}

void retryNow()
{
    const std::scoped_lock lock(downMutex);
    down.reset();
}

} // namespace ghostrun::library::shared
