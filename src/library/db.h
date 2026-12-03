#pragma once

// The catalog's SQL connection (was crates/library/src/db.rs). Queries are
// written once, in the SQL SQLite and Postgres share: parameters `$1`, `$2`…
// (each may appear more than once), upserts with `ON CONFLICT`, new ids from
// `RETURNING id`, `lower(x) = lower($1)` for case-insensitive matching. The
// same calls run on this machine's SQLite file or the shared catalog's
// Postgres server (`library/shared.h`).

#include "base/error.h"
#include "base/sqlite.h"
#include "library/pg.h"

#include <QString>
#include <cstdint>
#include <functional>
#include <optional>
#include <type_traits>
#include <variant>
#include <vector>

namespace ghostrun::library {

/// One SQL value: NULL, an integer, a real or text.
using Value = std::variant<std::nullptr_t, std::int64_t, double, QString>;

/// What can be passed as a parameter, as db.rs's `ToValue` makes them.
class Param {
public:
    Param(std::nullptr_t) { }
    Param(Value v)
        : m_value(std::move(v))
    {
    }
    template<class T>
        requires std::is_integral_v<T>
    Param(T v)
        : m_value(static_cast<std::int64_t>(v))
    {
    }
    Param(double v)
        : m_value(v)
    {
    }
    Param(QString v)
        : m_value(std::move(v))
    {
    }
    Param(const char *v)
        : m_value(QString::fromUtf8(v))
    {
    }
    template<class T>
    Param(const std::optional<T> &v)
        : m_value(v ? Param(*v).value() : Value(nullptr))
    {
    }
    [[nodiscard]] const Value &value() const { return m_value; }

private:
    Value m_value = nullptr;
};

/// One result row.
class Row {
public:
    explicit Row(std::vector<Value> values)
        : m_values(std::move(values))
    {
    }
    [[nodiscard]] std::size_t size() const { return m_values.size(); }
    /// Column `i` (from 0), as is.
    [[nodiscard]] Result<Value> value(std::size_t i) const;
    [[nodiscard]] Result<std::int64_t> integer(std::size_t i) const;
    /// An integer read as unsigned: past `i64::MAX` it wraps, as SQLite stored it.
    [[nodiscard]] Result<std::uint64_t> unsignedInt(std::size_t i) const;
    [[nodiscard]] Result<double> real(std::size_t i) const;
    [[nodiscard]] Result<bool> boolean(std::size_t i) const;
    [[nodiscard]] Result<QString> text(std::size_t i) const;
    [[nodiscard]] Result<std::optional<std::int64_t>> optInteger(std::size_t i) const;
    [[nodiscard]] Result<std::optional<double>> optReal(std::size_t i) const;
    [[nodiscard]] Result<std::optional<QString>> optText(std::size_t i) const;

private:
    std::vector<Value> m_values;
};

/// A connection: a SQLite file, or a Postgres server.
class Db {
public:
    /// A SQLite file, made if it isn't there, in WAL mode.
    static Result<Db> sqlite(const QString &path);
    /// A SQLite file opened only for reading; writes are refused with `why`.
    static Result<Db> sqliteReadOnly(const QString &path, const QString &why);
    /// A Postgres connection, which goes back to `pool` under `key` when
    /// this is dropped.
    static Db postgres(pg::Connection conn, pg::Pool *pool, QString key);

    Db() = default;
    ~Db();
    Db(Db &&) noexcept = default;
    Db &operator=(Db &&) noexcept = default;
    Db(const Db &) = delete;
    Db &operator=(const Db &) = delete;

    /// Why writes are refused, if they are.
    [[nodiscard]] const std::optional<QString> &readOnly() const { return m_readOnly; }
    [[nodiscard]] bool isPostgres() const { return m_pg.has_value(); }
    /// The SQLite connection, for what only SQLite has (`PRAGMA`s, table
    /// definitions, `VACUUM INTO`).
    Result<sqlite::Database *> sqliteConn();

    /// Runs statements with no parameters (table definitions, `BEGIN`).
    Result<void> batch(const QString &sql);
    /// Runs one statement; how many rows it changed.
    Result<std::int64_t> execute(const QString &sql, const std::vector<Param> &params = {});
    /// Every row a query returns. (A query that writes, `INSERT … RETURNING`,
    /// is refused when the connection is read-only.)
    Result<std::vector<Row>> query(const QString &sql, const std::vector<Param> &params = {});
    /// The first row a query returns, if any.
    Result<std::optional<Row>> queryOpt(const QString &sql, const std::vector<Param> &params = {});
    /// The first column of the first row, which must be there.
    Result<Value> queryOne(const QString &sql, const std::vector<Param> &params = {});
    /// Runs `f` in a transaction: committed if it succeeds, rolled back if it fails.
    Result<void> transaction(const std::function<Result<void>()> &f);

private:
    Result<void> writable() const;
    Result<sqlite::Statement> prepare(const QString &sql, const std::vector<Param> &params);

    Result<pg::Result_> pgExec(const QString &sql, const std::vector<Param> &params);

    sqlite::Database m_db;
    std::optional<QString> m_readOnly;
    std::optional<pg::Connection> m_pg;
    pg::Pool *m_pool = nullptr;
    QString m_key;
};

/// `$1` → `?1`: SQLite reads `$1` as a parameter *named* `$1`, numbered by
/// first appearance; `?1` is by number. Text in quotes is left alone.
QString sqliteSql(const QString &sql);

} // namespace ghostrun::library
