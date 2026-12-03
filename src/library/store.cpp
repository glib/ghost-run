#include "library/store.h"

#include "ingest/paths.h"
#include "library/machine.h"

#include <QDateTime>
#include <QDir>
#include <QList>

namespace ghostrun::library {

namespace paths = ingest::paths;

namespace {

const QString StateColumns = QStringLiteral("path, proxy_state, proxy_path, proxy_error, local, preview");
const QString ClipColumns
    = QStringLiteral("path, size, modified_ns, recorded, recorded_source, info, probe_error");
const QString RenderColumns
    = QStringLiteral("run_id, clip, overlay, first_frame, timecode, fingerprint, rendered_ms");

/// This machine's part of a clip.
struct State {
    ProxyState proxy;
    std::optional<QString> local;
    std::optional<QString> preview;
};

Result<std::pair<QString, State>> stateRow(const Row &r)
{
    GR_LET(path, r.text(0));
    GR_LET(state, r.text(1));
    GR_LET(proxyPath, r.optText(2));
    GR_LET(proxyError, r.optText(3));
    GR_LET(local, r.optText(4));
    GR_LET(preview, r.optText(5));
    State s;
    if (state == QLatin1String("ready") && proxyPath) {
        s.proxy = ProxyState::ready(*proxyPath);
    } else if (state == QLatin1String("failed")) {
        s.proxy = ProxyState::failed(proxyError.value_or(QString()));
    }
    s.local = local;
    s.preview = preview;
    return std::pair {path, s};
}

Result<Rendered> renderedRow(const Row &r)
{
    Rendered out;
    GR_LET(runId, r.text(0));
    GR_LET(clip, r.text(1));
    GR_LET(overlay, r.text(2));
    GR_LET(firstFrame, r.integer(3));
    GR_LET(timecode, r.text(4));
    GR_LET(fingerprint, r.text(5));
    GR_LET(renderedMs, r.integer(6));
    return Rendered {runId, clip, overlay, firstFrame, timecode, fingerprint, renderedMs};
}

/// serde_json's text for a `BTreeMap<String, _>`: keys in byte order.
template<class V> QString mapJson(const std::map<QString, V> &map)
{
    Json::Object out;
    for (const auto &[k, v] : map) {
        out.emplace_back(k, v);
    }
    return QString::fromUtf8(Json(std::move(out)).sorted().compact());
}

/// `serde_json::from_str(..).unwrap_or_default()` for a `BTreeMap<String, i64>`.
std::map<QString, std::int64_t> framesFromJson(const QString &text)
{
    std::map<QString, std::int64_t> out;
    const auto json = Json::parse(text.toUtf8());
    if (!json || json->object() == nullptr) {
        return {};
    }
    for (const auto &[k, v] : *json->object()) {
        const auto n = v.i64();
        if (!n) {
            return {};
        }
        out[k] = *n;
    }
    return out;
}

/// The same for a `BTreeMap<String, f64>`.
std::map<QString, double> confidenceFromJson(const QString &text)
{
    std::map<QString, double> out;
    const auto json = Json::parse(text.toUtf8());
    if (!json || json->object() == nullptr) {
        return {};
    }
    for (const auto &[k, v] : *json->object()) {
        const auto n = v.number();
        if (!n) {
            return {};
        }
        out[k] = *n;
    }
    return out;
}

/// A draft from its row's columns `from`.. (course, frames, confidence, source).
Result<Draft> draftRow(const Row &r, std::size_t from)
{
    GR_LET(course, r.text(from));
    GR_LET(frames, r.text(from + 1));
    GR_LET(confidence, r.text(from + 2));
    GR_LET(source, r.text(from + 3));
    return Draft {course, framesFromJson(frames), confidenceFromJson(confidence), source};
}

Result<std::uint32_t> userVersion(sqlite::Database &db)
{
    GR_LET(v, db.queryValue(QStringLiteral("PRAGMA user_version")));
    const auto *n = v ? std::get_if<std::int64_t>(&*v) : nullptr;
    return n != nullptr ? static_cast<std::uint32_t>(*n) : 0;
}

Result<void> setUserVersion(sqlite::Database &db, std::uint32_t version)
{
    return db.exec(QStringLiteral("PRAGMA user_version = %1").arg(version));
}

Result<bool> hasColumn(sqlite::Database &db, const char *table, const char *column)
{
    GR_LET(v,
        db.queryValue(QStringLiteral("SELECT 1 FROM pragma_table_info('%1') WHERE name = '%2'")
                .arg(QLatin1StringView(table), QLatin1StringView(column))));
    return v.has_value();
}

Result<void> createMachineTables(Db &local)
{
    GR_LET(conn, local.sqliteConn());
    GR_LET(version, userVersion(*conn));
    if (version > MachineVersion) {
        return fail(QStringLiteral(
            "this machine's library file is from a newer Ghost Run: update Ghost Run to open it"));
    }
    GR_TRY(conn->exec(QStringLiteral(R"(CREATE TABLE IF NOT EXISTS clip_state (
           path TEXT PRIMARY KEY,
           proxy_state TEXT NOT NULL DEFAULT '',
           proxy_path TEXT,
           proxy_error TEXT,
           local TEXT,
           preview TEXT
         );
         CREATE TABLE IF NOT EXISTS renders (
           run_id TEXT PRIMARY KEY,
           clip TEXT NOT NULL,
           overlay TEXT NOT NULL,
           first_frame INTEGER NOT NULL,
           timecode TEXT NOT NULL,
           fingerprint TEXT NOT NULL,
           rendered_ms INTEGER NOT NULL
         );)")));
    return setUserVersion(*conn, MachineVersion);
}

/// 13: where each machine sharing the catalog keeps its local copies.
Result<void> createMachineRoots(sqlite::Database &db)
{
    GR_TRY(db.exec(QStringLiteral(R"(CREATE TABLE IF NOT EXISTS machine_roots (
           machine TEXT PRIMARY KEY,
           local_root TEXT NOT NULL
         );)")));
    return setUserVersion(db, Version);
}

/// Schema 12: clips' local copy, preview and proxy and the renders go to the
/// machine file (copied first, so an interrupted move is just done again),
/// and every clip is this machine's until `rekey` finds it's under the root.
Result<void> moveMachinePart(Db &db, Db &local, const QString &machine)
{
    GR_LET(states, db.query(QStringLiteral("SELECT ") + StateColumns + QStringLiteral(" FROM clips")));
    GR_LET(renders, db.query(QStringLiteral("SELECT ") + RenderColumns + QStringLiteral(" FROM renders")));
    const auto params = [](const Row &r) -> Result<std::vector<Param>> {
        std::vector<Param> out;
        for (std::size_t i = 0; i < r.size(); ++i) {
            GR_LET(v, r.value(i));
            out.emplace_back(v);
        }
        return out;
    };
    GR_TRY(local.transaction([&]() -> Result<void> {
        for (const Row &r : states) {
            GR_LET(p, params(r));
            GR_TRY(local.execute(QStringLiteral("INSERT INTO clip_state VALUES ($1, $2, $3, $4, $5, $6) "
                                                "ON CONFLICT (path) DO NOTHING"),
                p));
        }
        for (const Row &r : renders) {
            GR_LET(p, params(r));
            GR_TRY(local.execute(QStringLiteral("INSERT INTO renders VALUES ($1, $2, $3, $4, $5, $6, $7) "
                                                "ON CONFLICT (run_id) DO NOTHING"),
                p));
        }
        return {};
    }));
    return db.transaction([&]() -> Result<void> {
        GR_LET(conn, db.sqliteConn());
        GR_TRY(conn->exec(QStringLiteral(R"(ALTER TABLE clips DROP COLUMN proxy_state;
             ALTER TABLE clips DROP COLUMN proxy_path;
             ALTER TABLE clips DROP COLUMN proxy_error;
             ALTER TABLE clips DROP COLUMN local;
             ALTER TABLE clips DROP COLUMN preview;
             ALTER TABLE clips ADD COLUMN machine TEXT NOT NULL DEFAULT '';
             DROP TABLE renders;)")));
        GR_TRY(db.execute(QStringLiteral("UPDATE clips SET machine = $1"), {machine}));
        return setUserVersion(*conn, Version);
    });
}

/// SQLite's `substr` and the like count characters, not UTF-16 units.
std::int64_t chars(const QString &text)
{
    return static_cast<std::int64_t>(text.toUcs4().size());
}

} // namespace

// ---- Clips ----

QString Clip::framesFrom() const
{
    if (proxy.kind == ProxyState::Kind::Ready) {
        return proxy.text;
    }
    if (preview) {
        return *preview;
    }
    return local.value_or(path);
}

QString Clip::editable() const
{
    return local.value_or(path);
}

QString Clip::name() const
{
    return paths::fileName(path).value_or(QString());
}

std::size_t Draft::toCheck() const
{
    return static_cast<std::size_t>(
        std::ranges::count_if(confidence, [](const auto &c) { return c.second < CheckBelow; }));
}

QString machinePath(const QString &library)
{
    // `with_extension("machine.sqlite3")`.
    const QString name = paths::fileName(library).value_or(QString());
    return paths::withFileName(
        library, paths::stem(name).value_or(name) + QStringLiteral(".machine.sqlite3"));
}

// ---- Opening ----

Library::Library(Db db, Db local, std::optional<QString> nas, QString machine)
    : m_db(std::move(db))
    , m_local(std::move(local))
    , m_nas(std::move(nas))
    , m_machine(std::move(machine))
{
}

Result<Library> Library::open(const QString &path)
{
    return openIn(path, std::nullopt);
}

Result<Library> Library::openIn(const QString &path, const std::optional<QString> &nas)
{
    return openWith(path, machinePath(path), nas, machine::name());
}

Result<Library> Library::assemble(
    Db db, const QString &machineFile, const std::optional<QString> &nas, const QString &machine)
{
    GR_LET(local, Db::sqlite(machineFile));
    GR_TRY(createMachineTables(local));
    return Library(std::move(db), std::move(local), nas, machine);
}

Result<Library> Library::openWith(const QString &path, const QString &machineFile,
    const std::optional<QString> &nas, const QString &machine)
{
    GR_LET(db, Db::sqlite(path));
    GR_LET(conn, db.sqliteConn());
    GR_LET(version, userVersion(*conn));
    if (version > Version) {
        return fail(QStringLiteral("%1 is from a newer Ghost Run: update Ghost Run to open it").arg(path));
    }
    GR_LET(local, Db::sqlite(machineFile));
    GR_TRY(createMachineTables(local));
    if (version < 12) {
        GR_TRY(createTablesBefore12(*conn));
        GR_TRY(createOrganiseTables(*conn));
        GR_TRY(createVideoTables(*conn));
        GR_TRY(createFeatureTables(*conn));
        GR_TRY(createStravaTables(*conn));
        GR_TRY(moveMachinePart(db, local, machine));
    }
    if (version < 13) {
        GR_TRY(createMachineRoots(*conn));
    }
    Library library(std::move(db), std::move(local), nas, machine);
    if (version < 12) {
        GR_TRY(library.rekey());
    }
    return library;
}

QString Library::stored(const QString &path) const
{
    if (m_nas) {
        if (const auto inside = paths::stripPrefix(path, *m_nas); inside && !inside->isEmpty()) {
            return *inside;
        }
    }
    return path;
}

QString Library::unstored(const QString &text) const
{
    if (m_nas && !text.startsWith(QLatin1Char('/'))) {
        return paths::join(*m_nas, text);
    }
    return text;
}

QString Library::owner(const QString &stored) const
{
    return stored.startsWith(QLatin1Char('/')) ? m_machine : QString();
}

Result<std::size_t> Library::rekey()
{
    if (!m_nas || readOnly()) {
        return 0;
    }
    QString prefix = *m_nas;
    if (!prefix.endsWith(QLatin1Char('/'))) {
        prefix += QLatin1Char('/');
    }
    const std::int64_t n = chars(prefix);
    const std::int64_t rest = n + 1;
    std::size_t changed = 0;
    struct Table {
        Db *db;
        const char *name;
        const char *extra;
    };
    for (const Table t : {Table {&m_db, "clips", ", machine = ''"}, Table {&m_db, "drafts", ""},
             Table {&m_db, "video_items", ""}, Table {&m_local, "clip_state", ""}}) {
        Db &db = *t.db;
        const QString table = QLatin1StringView(t.name).toString();
        GR_TRY(db.transaction([&]() -> Result<void> {
            if (table != QLatin1String("video_items")) {
                GR_TRY(db.execute(QStringLiteral("DELETE FROM %1 WHERE substr(path, 1, $1) = $2\n"
                                                 "  AND substr(path, $3) IN (SELECT path FROM %1)")
                                      .arg(table),
                    {n, prefix, rest}));
            }
            GR_LET(count,
                db.execute(QStringLiteral("UPDATE %1 SET path = substr(path, $3)%2\n"
                                          "WHERE substr(path, 1, $1) = $2")
                               .arg(table, QLatin1StringView(t.extra)),
                    {n, prefix, rest}));
            changed += static_cast<std::size_t>(count);
            return {};
        }));
    }
    return changed;
}

Result<std::vector<Clip>> Library::clips()
{
    GR_LET(stateRows,
        m_local.query(QStringLiteral("SELECT ") + StateColumns + QStringLiteral(" FROM clip_state")));
    QHash<QString, State> states;
    for (const Row &r : stateRows) {
        GR_LET(s, stateRow(r));
        states.insert(s.first, s.second);
    }
    GR_LET(rows,
        m_db.query(QStringLiteral("SELECT ") + ClipColumns
                + QStringLiteral(" FROM clips WHERE machine = '' OR machine = $1\n"
                                 "ORDER BY recorded IS NULL, recorded DESC, path"),
            {m_machine}));
    std::vector<Clip> out;
    out.reserve(rows.size());
    for (const Row &r : rows) {
        GR_LET(stored, r.text(0));
        const State state = states.take(stored);
        GR_LET(clip, clipRow(r, state.proxy, state.local, state.preview));
        out.push_back(std::move(clip));
    }
    return out;
}

Result<std::optional<Clip>> Library::get(const QString &path)
{
    const QString key = stored(path);
    GR_LET(row,
        m_db.queryOpt(
            QStringLiteral("SELECT ") + ClipColumns + QStringLiteral(" FROM clips WHERE path = $1"), {key}));
    if (!row) {
        return std::optional<Clip>();
    }
    GR_LET(stateRaw,
        m_local.queryOpt(
            QStringLiteral("SELECT ") + StateColumns + QStringLiteral(" FROM clip_state WHERE path = $1"),
            {key}));
    State state;
    if (stateRaw) {
        GR_LET(s, stateRow(*stateRaw));
        state = s.second;
    }
    GR_LET(clip, clipRow(*row, state.proxy, state.local, state.preview));
    return std::optional<Clip>(std::move(clip));
}

Result<Clip> Library::clipRow(const Row &r, const ProxyState &proxy, const std::optional<QString> &local,
    const std::optional<QString> &preview) const
{
    Clip c;
    GR_LET(path, r.text(0));
    GR_LET(size, r.unsignedInt(1));
    GR_LET(modified, r.integer(2));
    GR_LET(recorded, r.optText(3));
    GR_LET(source, r.text(4));
    GR_LET(info, r.optText(5));
    GR_LET(probeError, r.optText(6));
    c.path = unstored(path);
    c.size = size;
    c.modifiedNs = modified;
    c.recorded = recorded;
    c.recordedSource = source;
    // A row written by a later version with a different shape is just reprobed.
    if (info) {
        if (const auto json = Json::parse(info->toUtf8())) {
            if (auto m = mediaInfoFromJson(*json)) {
                c.info = *m;
            }
        }
    }
    c.probeError = probeError;
    c.proxy = proxy;
    c.local = local;
    c.preview = preview;
    return c;
}

Result<void> Library::upsert(const Clip &clip)
{
    const QString key = stored(clip.path);
    if (readOnly()) {
        return saveState(key, clip);
    }
    std::optional<QString> info;
    if (clip.info) {
        info = QString::fromUtf8(toJson(*clip.info).compact());
    }
    // Unchanged rows aren't written again: a shared catalog sees every machine's scans.
    GR_TRY(m_db.execute(
        QStringLiteral(R"(INSERT INTO clips (path, size, modified_ns, recorded, recorded_source, info,
               probe_error, machine)
             VALUES ($1, $2, $3, $4, $5, $6, $7, $8)
             ON CONFLICT (path) DO UPDATE SET size = excluded.size,
               modified_ns = excluded.modified_ns, recorded = excluded.recorded,
               recorded_source = excluded.recorded_source, info = excluded.info,
               probe_error = excluded.probe_error, machine = excluded.machine
             WHERE clips.size IS DISTINCT FROM excluded.size
               OR clips.modified_ns IS DISTINCT FROM excluded.modified_ns
               OR clips.recorded IS DISTINCT FROM excluded.recorded
               OR clips.recorded_source IS DISTINCT FROM excluded.recorded_source
               OR clips.info IS DISTINCT FROM excluded.info
               OR clips.probe_error IS DISTINCT FROM excluded.probe_error
               OR clips.machine IS DISTINCT FROM excluded.machine)"),
        {key, clip.size, clip.modifiedNs, clip.recorded, clip.recordedSource, info, clip.probeError,
            owner(key)}));
    return saveState(key, clip);
}

Result<void> Library::saveState(const QString &key, const Clip &clip)
{
    QString state;
    std::optional<QString> proxyPath;
    std::optional<QString> proxyError;
    if (clip.proxy.kind == ProxyState::Kind::Ready) {
        state = QStringLiteral("ready");
        proxyPath = clip.proxy.text;
    } else if (clip.proxy.kind == ProxyState::Kind::Failed) {
        state = QStringLiteral("failed");
        proxyError = clip.proxy.text;
    }
    GR_TRY(m_local.execute(
        QStringLiteral(R"(INSERT INTO clip_state (path, proxy_state, proxy_path, proxy_error, local, preview)
             VALUES ($1, $2, $3, $4, $5, $6)
             ON CONFLICT (path) DO UPDATE SET proxy_state = excluded.proxy_state,
               proxy_path = excluded.proxy_path, proxy_error = excluded.proxy_error,
               local = excluded.local, preview = excluded.preview)"),
        {key, state, proxyPath, proxyError, clip.local, clip.preview}));
    return {};
}

Result<void> Library::setPreview(const QString &path, const std::optional<QString> &preview)
{
    GR_LET(clip, get(path));
    if (clip) {
        clip->preview = preview;
        return saveState(stored(path), *clip);
    }
    return {};
}

Result<void> Library::setProxy(const QString &path, const ProxyState &proxy)
{
    GR_LET(clip, get(path));
    if (clip) {
        clip->proxy = proxy;
        return saveState(stored(path), *clip);
    }
    return {};
}

Result<std::size_t> Library::retain(const QSet<QString> &keep)
{
    if (readOnly()) {
        return 0;
    }
    GR_LET(all, clips());
    QStringList gone;
    for (const Clip &c : all) {
        if (!keep.contains(c.path)) {
            gone << stored(c.path);
        }
    }
    GR_TRY(m_db.transaction([&]() -> Result<void> {
        for (const QString &key : gone) {
            GR_TRY(m_db.execute(QStringLiteral("DELETE FROM clips WHERE path = $1"), {key}));
        }
        return {};
    }));
    GR_TRY(m_local.transaction([&]() -> Result<void> {
        for (const QString &key : gone) {
            GR_TRY(m_local.execute(QStringLiteral("DELETE FROM clip_state WHERE path = $1"), {key}));
        }
        return {};
    }));
    return static_cast<std::size_t>(gone.size());
}

Result<void> Library::copyTo(const QString &path)
{
    GR_LET(conn, m_db.sqliteConn());
    if (auto r = conn->execute(QStringLiteral("VACUUM INTO ?1"), {path}); !r) {
        return std::unexpected(context(r.error(), QStringLiteral("copying the library to %1").arg(path)));
    }
    return {};
}

// ---- Renders ----

Result<std::optional<Rendered>> Library::rendered(const QString &runId)
{
    GR_LET(row,
        m_local.queryOpt(
            QStringLiteral("SELECT ") + RenderColumns + QStringLiteral(" FROM renders WHERE run_id = $1"),
            {runId}));
    if (!row) {
        return std::optional<Rendered>();
    }
    GR_LET(r, renderedRow(*row));
    return std::optional<Rendered>(std::move(r));
}

Result<QHash<QString, Rendered>> Library::renders()
{
    GR_LET(rows, m_local.query(QStringLiteral("SELECT ") + RenderColumns + QStringLiteral(" FROM renders")));
    QHash<QString, Rendered> out;
    for (const Row &row : rows) {
        GR_LET(r, renderedRow(row));
        out.insert(r.runId, r);
    }
    return out;
}

Result<void> Library::setRendered(const Rendered &r)
{
    GR_TRY(m_local.execute(
        QStringLiteral(R"(INSERT INTO renders (run_id, clip, overlay, first_frame, timecode, fingerprint,
               rendered_ms)
             VALUES ($1, $2, $3, $4, $5, $6, $7)
             ON CONFLICT (run_id) DO UPDATE SET clip = excluded.clip,
               overlay = excluded.overlay, first_frame = excluded.first_frame,
               timecode = excluded.timecode, fingerprint = excluded.fingerprint,
               rendered_ms = excluded.rendered_ms)"),
        {r.runId, r.clip, r.overlay, r.firstFrame, r.timecode, r.fingerprint, r.renderedMs}));
    return {};
}

// ---- Drafts, references, targets ----

Result<std::optional<Draft>> Library::draft(const QString &clip)
{
    GR_LET(row,
        m_db.queryOpt(
            QStringLiteral("SELECT course_id, frames, confidence, source FROM drafts WHERE path = $1"),
            {stored(clip)}));
    if (!row) {
        return std::optional<Draft>();
    }
    GR_LET(d, draftRow(*row, 0));
    return std::optional<Draft>(std::move(d));
}

Result<void> Library::setDraft(const QString &clip, const Draft &draft)
{
    GR_TRY(m_db.execute(
        QStringLiteral(R"(INSERT INTO drafts (path, course_id, frames, confidence, source, updated_ms)
             VALUES ($1, $2, $3, $4, $5, $6)
             ON CONFLICT (path) DO UPDATE SET course_id = excluded.course_id,
               frames = excluded.frames, confidence = excluded.confidence,
               source = excluded.source, updated_ms = excluded.updated_ms)"),
        {stored(clip), draft.courseId, mapJson(draft.frames), mapJson(draft.confidence), draft.source,
            QDateTime::currentMSecsSinceEpoch()}));
    return {};
}

Result<void> Library::clearDraft(const QString &clip)
{
    GR_TRY(m_db.execute(QStringLiteral("DELETE FROM drafts WHERE path = $1"), {stored(clip)}));
    return {};
}

Result<QHash<QString, Draft>> Library::drafts()
{
    GR_LET(
        rows, m_db.query(QStringLiteral("SELECT path, course_id, frames, confidence, source FROM drafts")));
    QHash<QString, Draft> out;
    for (const Row &r : rows) {
        GR_LET(path, r.text(0));
        GR_LET(d, draftRow(r, 1));
        out.insert(unstored(path), d);
    }
    return out;
}

Result<std::optional<QString>> Library::reference(const QString &courseId)
{
    GR_LET(row,
        m_db.queryOpt(
            QStringLiteral("SELECT run_id FROM course_references WHERE course_id = $1"), {courseId}));
    if (!row) {
        return std::optional<QString>();
    }
    GR_LET(id, row->text(0));
    return std::optional<QString>(id);
}

Result<void> Library::setReference(const QString &courseId, const QString &runId)
{
    GR_TRY(m_db.execute(QStringLiteral("INSERT INTO course_references (course_id, run_id) VALUES ($1, $2)\n"
                                       "ON CONFLICT (course_id) DO UPDATE SET run_id = excluded.run_id"),
        {courseId, runId}));
    return {};
}

Result<std::optional<double>> Library::target(const QString &courseId)
{
    GR_LET(row,
        m_db.queryOpt(QStringLiteral("SELECT seconds FROM course_targets WHERE course_id = $1"), {courseId}));
    if (!row) {
        return std::optional<double>();
    }
    GR_LET(seconds, row->real(0));
    return std::optional<double>(seconds);
}

Result<void> Library::setTarget(const QString &courseId, std::optional<double> seconds)
{
    if (seconds) {
        GR_TRY(
            m_db.execute(QStringLiteral("INSERT INTO course_targets (course_id, seconds) VALUES ($1, $2)\n"
                                        "ON CONFLICT (course_id) DO UPDATE SET seconds = excluded.seconds"),
                {courseId, *seconds}));
    } else {
        GR_TRY(m_db.execute(QStringLiteral("DELETE FROM course_targets WHERE course_id = $1"), {courseId}));
    }
    return {};
}

// ---- Machines ----

Result<void> Library::noteLocalRoot(const std::optional<QString> &local)
{
    if (readOnly()) {
        return {};
    }
    GR_LET(rows,
        m_db.query(QStringLiteral("SELECT local_root FROM machine_roots WHERE machine = $1"), {m_machine}));
    std::optional<QString> had;
    if (!rows.empty()) {
        GR_LET(text, rows.front().text(0));
        had = text;
    }
    if (local) {
        if (had != local) {
            GR_TRY(m_db.execute(
                QStringLiteral("INSERT INTO machine_roots (machine, local_root) VALUES ($1, $2)\n"
                               "ON CONFLICT (machine) DO UPDATE SET local_root = excluded.local_root"),
                {m_machine, *local}));
        }
    } else if (had) {
        GR_TRY(m_db.execute(QStringLiteral("DELETE FROM machine_roots WHERE machine = $1"), {m_machine}));
    }
    return {};
}

Result<std::vector<std::pair<QString, QString>>> Library::otherLocalRoots()
{
    GR_LET(rows,
        m_db.query(QStringLiteral("SELECT machine, local_root FROM machine_roots WHERE machine <> $1\n"
                                  "ORDER BY machine"),
            {m_machine}));
    std::vector<std::pair<QString, QString>> out;
    out.reserve(rows.size());
    for (const Row &r : rows) {
        GR_LET(machine, r.text(0));
        GR_LET(root, r.text(1));
        out.emplace_back(machine, root);
    }
    return out;
}

// ---- Tables ----

Result<void> createTablesBefore12(sqlite::Database &db)
{
    GR_TRY(db.exec(QStringLiteral(R"(CREATE TABLE IF NOT EXISTS clips (
           path TEXT PRIMARY KEY,
           size INTEGER NOT NULL,
           modified_ns INTEGER NOT NULL,
           recorded TEXT,
           recorded_source TEXT NOT NULL,
           info TEXT,
           probe_error TEXT,
           proxy_state TEXT NOT NULL DEFAULT '',
           proxy_path TEXT,
           proxy_error TEXT
         );
         CREATE TABLE IF NOT EXISTS drafts (
           path TEXT PRIMARY KEY,
           course_id TEXT NOT NULL,
           frames TEXT NOT NULL,
           confidence TEXT NOT NULL,
           source TEXT NOT NULL,
           updated_ms INTEGER NOT NULL
         );
         CREATE TABLE IF NOT EXISTS course_targets (
           course_id TEXT PRIMARY KEY,
           seconds REAL NOT NULL
         );
         CREATE TABLE IF NOT EXISTS course_references (
           course_id TEXT PRIMARY KEY,
           run_id TEXT NOT NULL
         );
         CREATE TABLE IF NOT EXISTS renders (
           run_id TEXT PRIMARY KEY,
           clip TEXT NOT NULL,
           overlay TEXT NOT NULL,
           first_frame INTEGER NOT NULL,
           timecode TEXT NOT NULL,
           fingerprint TEXT NOT NULL,
           rendered_ms INTEGER NOT NULL
         );)")));
    GR_LET(hasLocal, hasColumn(db, "clips", "local"));
    if (!hasLocal) {
        GR_TRY(db.exec(QStringLiteral("ALTER TABLE clips ADD COLUMN local TEXT;\n"
                                      "ALTER TABLE clips ADD COLUMN preview TEXT;")));
    }
    return {};
}

Result<void> createOrganiseTables(sqlite::Database &db)
{
    return db.exec(QStringLiteral(R"(CREATE TABLE IF NOT EXISTS clip_tags (
               clip TEXT NOT NULL,
               tag TEXT NOT NULL,
               PRIMARY KEY (clip, tag)
             );
             CREATE TABLE IF NOT EXISTS clip_flags (
               clip TEXT PRIMARY KEY,
               flag TEXT NOT NULL
             );
             CREATE TABLE IF NOT EXISTS collections (
               id INTEGER PRIMARY KEY,
               name TEXT NOT NULL UNIQUE
             );
             CREATE TABLE IF NOT EXISTS collection_clips (
               collection INTEGER NOT NULL REFERENCES collections(id) ON DELETE CASCADE,
               clip TEXT NOT NULL,
               PRIMARY KEY (collection, clip)
             );
             CREATE TABLE IF NOT EXISTS ride_names (
               clip TEXT PRIMARY KEY,
               name TEXT NOT NULL
             );)"));
}

Result<void> createVideoTables(sqlite::Database &db)
{
    GR_TRY(db.exec(QStringLiteral(R"(CREATE TABLE IF NOT EXISTS videos (
               id INTEGER PRIMARY KEY,
               title TEXT NOT NULL,
               kind TEXT NOT NULL DEFAULT 'clips',
               status TEXT NOT NULL DEFAULT 'planned',
               project TEXT,
               timeline TEXT,
               link TEXT,
               published TEXT,
               created_ms INTEGER NOT NULL
             );
             CREATE TABLE IF NOT EXISTS video_items (
               video INTEGER NOT NULL,
               position INTEGER NOT NULL,
               clip TEXT NOT NULL,
               path TEXT NOT NULL,
               first_frame INTEGER NOT NULL,
               frames INTEGER NOT NULL,
               timer TEXT,
               card TEXT,
               caption TEXT,
               PRIMARY KEY (video, position)
             );
             CREATE TABLE IF NOT EXISTS video_usage (
               video INTEGER NOT NULL,
               source TEXT NOT NULL,
               clip TEXT NOT NULL,
               first_frame INTEGER NOT NULL,
               frames INTEGER NOT NULL
             );)")));
    // Schema 8 had no cards; 9 no captions.
    GR_LET(hasCard, hasColumn(db, "video_items", "card"));
    if (!hasCard) {
        GR_TRY(db.exec(QStringLiteral("ALTER TABLE video_items ADD COLUMN card TEXT;")));
    }
    GR_LET(hasCaption, hasColumn(db, "video_items", "caption"));
    if (!hasCaption) {
        GR_TRY(db.exec(QStringLiteral("ALTER TABLE video_items ADD COLUMN caption TEXT;")));
    }
    return {};
}

Result<void> createFeatureTables(sqlite::Database &db)
{
    return db.exec(QStringLiteral(R"(CREATE TABLE IF NOT EXISTS features (
               id INTEGER PRIMARY KEY,
               name TEXT NOT NULL UNIQUE
             );
             CREATE TABLE IF NOT EXISTS feature_attempts (
               clip TEXT PRIMARY KEY,
               feature INTEGER NOT NULL REFERENCES features(id) ON DELETE CASCADE,
               outcome TEXT NOT NULL DEFAULT ''
             );)"));
}

Result<void> createStravaTables(sqlite::Database &db)
{
    return db.exec(QStringLiteral(R"(CREATE TABLE IF NOT EXISTS strava_activities (
               id INTEGER PRIMARY KEY,
               name TEXT NOT NULL,
               sport TEXT NOT NULL,
               start_local TEXT NOT NULL,
               elapsed_seconds INTEGER NOT NULL,
               distance_m REAL NOT NULL,
               climb_m REAL NOT NULL
             );
             CREATE TABLE IF NOT EXISTS strava_streams (
               activity INTEGER PRIMARY KEY,
               streams TEXT NOT NULL
             );
             CREATE TABLE IF NOT EXISTS strava_efforts (
               activity INTEGER NOT NULL,
               segment INTEGER NOT NULL,
               name TEXT NOT NULL,
               start_local TEXT NOT NULL,
               elapsed_seconds REAL NOT NULL
             );)"));
}

} // namespace ghostrun::library
