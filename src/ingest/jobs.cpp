#include "ingest/jobs.h"

#include "ingest/paths.h"
#include "ingest/storage.h"

#include <QDir>
#include <QFileInfo>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <thread>

namespace ghostrun::ingest {

namespace {

Result<QString> textValue(
    sqlite::Database &db, const QString &query, const std::vector<sqlite::Value> &params)
{
    auto v = db.queryValue(query, params);
    if (!v) {
        return std::unexpected(v.error());
    }
    if (!*v) {
        return fail(QStringLiteral("Query returned no rows"));
    }
    if (const auto *s = std::get_if<QString>(&**v)) {
        return *s;
    }
    return fail(QStringLiteral("Invalid column type"));
}

Result<std::vector<QString>> texts(
    sqlite::Database &db, const QString &query, const std::vector<sqlite::Value> &params)
{
    auto stmt = db.prepare(query);
    if (!stmt) {
        return std::unexpected(stmt.error());
    }
    if (auto b = stmt->bind(params); !b) {
        return std::unexpected(b.error());
    }
    std::vector<QString> out;
    while (true) {
        auto row = stmt->step();
        if (!row) {
            return std::unexpected(row.error());
        }
        if (!*row) {
            break;
        }
        out.push_back(stmt->text(0));
    }
    return out;
}

Batch header(const Batch &b)
{
    Batch h = b;
    h.items.clear();
    return h;
}

} // namespace

Result<Jobs> Jobs::open(const QString &dir)
{
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("couldn't create %1").arg(dir));
    }
    auto resolved = canonicalize(dir);
    if (!resolved) {
        return std::unexpected(resolved.error());
    }
    auto mount = mountFor(*resolved);
    if (!mount) {
        return std::unexpected(mount.error());
    }
    const QString &type = mount->fsType;
    if (type == QLatin1String("cifs") || type == QLatin1String("smb3") || type == QLatin1String("nfs")
        || type == QLatin1String("nfs4") || type.startsWith(QLatin1String("fuse"))) {
        return fail(
            QStringLiteral("Job journal must be on local storage. Set XDG_DATA_HOME to a local directory."));
    }
    auto lock = Fd::open(paths::join(dir, QStringLiteral("application.lock")), O_RDWR | O_CREAT, 0666);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    // A forked child holds a copy of every open descriptor until it execs,
    // so a lock just released can stay held for a moment (seen with
    // parallel tests spawning ffmpeg); a worker that is exiting is the same.
    // Wait briefly before deciding another instance is running.
    for (int tries = 1;; ++tries) {
        if (::flock(lock->get(), LOCK_EX | LOCK_NB) == 0) {
            break;
        }
        const Error e = lastOsError();
        if (tries >= 40) {
            return std::unexpected(context(e,
                QStringLiteral("Another Ghost Run instance or supervised worker is active. "
                               "Wait for it to stop before retrying.")));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    auto db = sqlite::Database::open(paths::join(dir, QStringLiteral("jobs.sqlite3")));
    if (!db) {
        return std::unexpected(db.error());
    }
    auto version = db->queryValue(QStringLiteral("PRAGMA user_version"));
    if (!version) {
        return std::unexpected(version.error());
    }
    const std::int64_t v
        = *version && std::holds_alternative<std::int64_t>(**version) ? std::get<std::int64_t>(**version) : 0;
    if (v > 2) {
        return fail(QStringLiteral("Unsupported job database version"));
    }
    if (auto r = db->exec(QStringLiteral("PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; CREATE TABLE IF "
                                         "NOT EXISTS batches (id TEXT PRIMARY KEY, "
                                         "created_at TEXT NOT NULL, status TEXT NOT NULL, manifest TEXT NOT "
                                         "NULL); CREATE TABLE IF NOT EXISTS "
                                         "transitions (seq INTEGER PRIMARY KEY, batch_id TEXT NOT NULL, "
                                         "recorded_at TEXT NOT NULL, manifest TEXT NOT "
                                         "NULL);"));
        !r) {
        return std::unexpected(r.error());
    }
    if (auto r = db->exec(
            QStringLiteral("CREATE TABLE IF NOT EXISTS batch_items (batch_id TEXT NOT NULL, position "
                           "INTEGER NOT NULL, manifest TEXT NOT NULL, PRIMARY KEY(batch_id, position));"));
        !r) {
        return std::unexpected(r.error());
    }
    if (v < 2) {
        auto old = texts(*db, QStringLiteral("SELECT manifest FROM batches"), {});
        if (!old) {
            return std::unexpected(old.error());
        }
        auto tx = sqlite::Transaction::begin(*db);
        if (!tx) {
            return std::unexpected(tx.error());
        }
        for (const QString &data : *old) {
            auto batch = parseBatch(data.toUtf8());
            if (!batch) {
                return std::unexpected(batch.error());
            }
            for (std::size_t index = 0; index < batch->items.size(); ++index) {
                if (auto r
                    = db->execute(QStringLiteral("INSERT OR REPLACE INTO batch_items VALUES (?1, ?2, ?3)"),
                        {batch->id, static_cast<std::int64_t>(index),
                            QString::fromUtf8(toJson(batch->items[index]).compact())});
                    !r) {
                    return std::unexpected(r.error());
                }
            }
            batch->items.clear();
            if (auto r = db->execute(QStringLiteral("UPDATE batches SET manifest=?1 WHERE id=?2"),
                    {QString::fromUtf8(toJson(*batch).compact()), batch->id});
                !r) {
                return std::unexpected(r.error());
            }
        }
        if (auto r = db->exec(QStringLiteral("PRAGMA user_version = 2")); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = tx->commit(); !r) {
            return std::unexpected(r.error());
        }
    }
    Jobs jobs;
    jobs.m_db = std::move(*db);
    jobs.m_lock = std::move(*lock);
    auto history = jobs.history();
    if (!history) {
        return std::unexpected(history.error());
    }
    for (Batch &batch : *history) {
        if (batch.status != QLatin1String("Running")) {
            continue;
        }
        batch.status = QStringLiteral("Interrupted · ready for recovery");
        for (Item &item : batch.items) {
            for (Stage *stage : {&item.archive, &item.editing}) {
                if (*stage == Stage::Copying || *stage == Stage::Staging || *stage == Stage::Checking
                    || *stage == Stage::Converting || *stage == Stage::AwaitingArchive) {
                    *stage = Stage::Interrupted;
                }
            }
        }
        if (auto r = jobs.save(batch); !r) {
            return std::unexpected(r.error());
        }
    }
    return jobs;
}

Result<void> Jobs::save(const Batch &batch)
{
    std::vector<std::size_t> all(batch.items.size());
    for (std::size_t i = 0; i < all.size(); ++i) {
        all[i] = i;
    }
    return saveIndices(batch, all);
}

Result<void> Jobs::saveItem(const Batch &batch, std::size_t index)
{
    return saveIndices(batch, {index});
}

Result<void> Jobs::saveIndices(const Batch &batch, const std::vector<std::size_t> &indices)
{
    // Header is small; each transition stores only its affected item and preserves old evidence.
    // Avoid serializing/cloning all probes on every file-stage change in a large batch.
    const QString data = QString::fromUtf8(toJson(header(batch)).compact());
    auto tx = sqlite::Transaction::begin(m_db);
    if (!tx) {
        return std::unexpected(tx.error());
    }
    if (auto r
        = m_db.execute(QStringLiteral("INSERT INTO batches VALUES (?1, ?2, ?3, ?4) ON CONFLICT(id) DO UPDATE "
                                      "SET status=excluded.status, manifest=excluded.manifest"),
            {batch.id, batch.createdAt, batch.status, data});
        !r) {
        return std::unexpected(r.error());
    }
    for (const std::size_t index : indices) {
        const Json item = toJson(batch.items.at(index));
        auto changed
            = m_db.execute(QStringLiteral("INSERT INTO batch_items VALUES (?1, ?2, ?3) ON CONFLICT(batch_id, "
                                          "position) DO UPDATE SET manifest=excluded.manifest WHERE "
                                          "batch_items.manifest != excluded.manifest"),
                {batch.id, static_cast<std::int64_t>(index), QString::fromUtf8(item.compact())});
        if (!changed) {
            return std::unexpected(changed.error());
        }
        if (*changed > 0) {
            // serde_json::json! keeps its maps sorted.
            const Json audit = Json(
                Json::Object {{QStringLiteral("position"), static_cast<std::uint64_t>(index)},
                    {QStringLiteral("item"),
                        item}}).sorted();
            if (auto r = m_db.execute(
                    QStringLiteral(
                        "INSERT INTO transitions(batch_id, recorded_at, manifest) VALUES (?1, ?2, ?3)"),
                    {batch.id, now(), QString::fromUtf8(audit.compact())});
                !r) {
                return std::unexpected(r.error());
            }
        }
    }
    return tx->commit();
}

Result<Batch> Jobs::load(const QString &id)
{
    auto data = textValue(m_db, QStringLiteral("SELECT manifest FROM batches WHERE id=?1"), {id});
    if (!data) {
        return std::unexpected(data.error());
    }
    auto batch = parseBatch(data->toUtf8());
    if (!batch) {
        return batch;
    }
    if (batch->schema != 1) {
        return fail(QStringLiteral("Unsupported batch schema"));
    }
    auto rows = texts(
        m_db, QStringLiteral("SELECT manifest FROM batch_items WHERE batch_id=?1 ORDER BY position"), {id});
    if (!rows) {
        return std::unexpected(rows.error());
    }
    batch->items.clear();
    for (const QString &row : *rows) {
        auto item = parseItem(row.toUtf8());
        if (!item) {
            return std::unexpected(item.error());
        }
        batch->items.push_back(std::move(*item));
    }
    return batch;
}

Result<std::vector<Batch>> Jobs::history()
{
    auto ids = texts(m_db, QStringLiteral("SELECT id FROM batches ORDER BY created_at DESC"), {});
    if (!ids) {
        return std::unexpected(ids.error());
    }
    std::vector<Batch> out;
    for (const QString &id : *ids) {
        auto b = load(id);
        if (!b) {
            return std::unexpected(b.error());
        }
        out.push_back(std::move(*b));
    }
    return out;
}

Result<std::vector<Archived>> archived(const QString &dir)
{
    const QString path = paths::join(dir, QStringLiteral("jobs.sqlite3"));
    if (!QFileInfo::exists(path)) {
        return std::vector<Archived>();
    }
    auto db = sqlite::Database::open(path, sqlite::Database::Mode::ReadOnly);
    if (!db) {
        return std::unexpected(db.error());
    }
    if (auto r = db->setBusyTimeout(5000); !r) {
        return std::unexpected(r.error());
    }
    auto headers = db->prepare(QStringLiteral("SELECT id, manifest FROM batches"));
    if (!headers) {
        return std::unexpected(headers.error());
    }
    std::vector<std::pair<QString, QString>> batches;
    while (true) {
        auto row = headers->step();
        if (!row) {
            return std::unexpected(row.error());
        }
        if (!*row) {
            break;
        }
        batches.emplace_back(headers->text(0), headers->text(1));
    }
    std::vector<Archived> out;
    for (const auto &[id, text] : batches) {
        auto batch = parseBatch(text.toUtf8());
        if (!batch) {
            return std::unexpected(batch.error());
        }
        if (!batch->settings.archive) {
            continue;
        }
        auto rows = texts(*db, QStringLiteral("SELECT manifest FROM batch_items WHERE batch_id=?1"), {id});
        if (!rows) {
            return std::unexpected(rows.error());
        }
        for (const QString &row : *rows) {
            auto item = parseItem(row.toUtf8());
            if (!item) {
                return std::unexpected(item.error());
            }
            if (!item->archiveEvidence || item->archive != Stage::Verified) {
                continue;
            }
            Archived a;
            a.original = paths::join(batch->settings.archive->path, item->archivePath);
            if (item->editing == Stage::Verified && item->editingPath && batch->settings.editing) {
                a.editing = paths::join(batch->settings.editing->path, *item->editingPath);
            }
            a.verifiedAt = item->archiveEvidence->checkedAt;
            a.sourceRelative = item->source.relative;
            a.sourceSize = item->source.identity.size;
            a.sourceMtime = item->source.identity.mtime;
            out.push_back(std::move(a));
        }
    }
    return out;
}

} // namespace ghostrun::ingest
