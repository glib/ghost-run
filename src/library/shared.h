#pragma once

// A catalog shared between machines (was crates/library/src/shared.rs, #69,
// decision 0007): the library's tables in a Postgres database of their own
// (`ghost_run`, on the resolve-db container), instead of this machine's
// `library.sqlite3`.
//
// - Where it is (server, database, user, password) is in
//   `<data dir>/shared-catalog.json` (0600), never in settings.toml. With no
//   such file the catalog is this machine's own.
// - What belongs to one machine stays in its machine file, shared or not.
// - `library.sqlite3` becomes this machine's copy of the shared catalog
//   (`refreshCopy`, whenever it has changed since the last copy: triggers
//   count changes in the `ghost_run_changes` sequence). When the server can't
//   be reached the Library opens that copy read-only. `stop` leaves it as
//   this machine's own catalog.
// - The shared database isn't backed up by Ghost Run: the container is.

#include "base/error.h"
#include "library/pg.h"
#include "library/store.h"

#include <QString>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <utility>

namespace ghostrun::library::shared {

/// The schema this Ghost Run writes (the same number as SQLite's).
inline constexpr std::uint32_t Schema = 13;
/// How long connecting may take before the server counts as unreachable.
inline constexpr std::chrono::seconds ConnectTimeout {3};
/// After failing to connect, how long the copy is used without trying again.
inline constexpr std::chrono::seconds RetryAfter {30};

/// Where the shared catalog is.
struct Config {
    QString host;
    std::uint16_t port = 5432;
    QString database = QStringLiteral("ghost_run");
    QString user = QStringLiteral("ghost_run");
    QString password;

    /// The same catalog, perhaps with a new password.
    [[nodiscard]] bool sameCatalog(const Config &other) const { return key() == other.key(); }
    /// The saved config, if this machine shares its catalog.
    static Result<std::optional<Config>> load();
    static Result<std::optional<Config>> loadFrom(const QString &path);
    /// Written readable by this user only, through a temporary file.
    [[nodiscard]] Result<void> saveTo(const QString &path) const;
    /// `ghost_run on resolve-db.home`.
    [[nodiscard]] QString describe() const;
    /// What pooled connections are filed under: everything but the password.
    [[nodiscard]] QString key() const;
    [[nodiscard]] pg::Params params() const;
    bool operator==(const Config &) const = default;
};

/// `<data dir>/shared-catalog.json`.
QString configPath();
/// `<footage root>/.ghost-run/shared-catalog.json`: the connection as the
/// last machine that reached the server saved it, password and all, so
/// another machine with the NAS mounted can use it.
QString nasConfigPath(const QString &nas);
/// The connection saved on the NAS, if there is one (and it can be read).
std::optional<Config> onNas(const QString &nas);
/// Saves `cfg` on the NAS unless it's there already, only into a mounted
/// share (not missing or empty). Returns whether it wrote.
Result<bool> saveOnNas(const Config &cfg, const QString &nas);

/// The library: the shared catalog, or this machine's copy of it read-only
/// when the server can't be reached.
Result<Library> open(const Config &cfg, const QString &path, const std::optional<QString> &nas);
/// `open` as machine `machine`.
Result<Library> openAs(
    const Config &cfg, const QString &path, const std::optional<QString> &nas, const QString &machine);

/// Every shared table and its columns, in the order both schemas have them.
struct Table {
    const char *name;
    std::vector<const char *> columns;
};
const std::vector<Table> &tables();

/// What's in a catalog, to say what a switch would do.
struct Summary {
    std::int64_t clips = 0;
    std::int64_t drafts = 0;
    std::int64_t tagged = 0;
    std::int64_t videos = 0;
    /// Which machine filled it, and when (a shared catalog only).
    std::optional<std::pair<QString, QString>> filledBy;

    [[nodiscard]] bool isEmpty() const { return clips == 0 && drafts == 0 && tagged == 0 && videos == 0; }
    /// `412 clips, 3 drafts, 40 tagged, 2 videos`.
    [[nodiscard]] QString text() const;
    bool operator==(const Summary &) const = default;
};

/// What the shared catalog holds: none if no machine has filled it yet.
/// Connects afresh (not from the pool), so it's also the connection test.
Result<std::optional<Summary>> remote(const Config &cfg);
/// What this machine's own catalog holds.
Result<Summary> local(const QString &path, const std::optional<QString> &nas);

/// Makes `path` (`library.sqlite3`) a copy of the shared catalog if it has
/// changed since this run's last copy (always with `force`), written in by
/// SQLite's online backup so open connections to it can stay open. Returns
/// whether it copied.
Result<bool> refreshCopy(const Config &cfg, const QString &path, bool force);

/// What `start` did.
struct Started {
    /// This machine's catalog filled the shared one (`rows` copied), else
    /// joined it, its own put aside as `aside`.
    bool copiedIn = false;
    std::size_t rows = 0;
    std::optional<QString> aside;
};

/// Starts sharing: fills the empty shared catalog from this machine's own
/// if `copyIn`, else joins the filled one, keeping a copy of this machine's
/// own as `library-before-shared-<date>.sqlite3`. Then saves the config and
/// makes this machine's copy in `path`.
Result<Started> start(const Config &cfg, const QString &path, const std::optional<QString> &nas, bool copyIn,
    const QString &configFile);
/// Stops sharing: this machine's copy (refreshed first if the server can be
/// reached) becomes its own catalog again. Returns whether it's up to date.
Result<bool> stop(const Config &cfg, const QString &path, const QString &configFile);
/// Whether the shared catalog can be reached now (pooled or connecting).
Result<void> reachable(const Config &cfg);
/// Connects afresh, never from the pool, so a new password is really tried.
Result<void> tryConnect(const Config &cfg);
/// Forgets a failure to connect, so the next open tries again at once.
void retryNow();

/// Makes the tables if they aren't there; refuses a newer schema. (For the
/// tests: several sessions at once mustn't race.)
Result<void> ensureSchema(const pg::Connection &conn);
/// The schema `ghost_run_meta` records, if any.
Result<std::optional<std::uint32_t>> schemaOf(const pg::Connection &conn);

} // namespace ghostrun::library::shared
