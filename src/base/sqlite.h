#pragma once

// The sqlite3 C API behind a small wrapper (decision 0010: not QtSql, whose
// driver hides the online backup API the library needs). Errors carry
// SQLite's own message, as rusqlite's do.

#include "base/error.h"

#include <QString>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace ghostrun::sqlite {

/// A value to bind: NULL, an integer, a real or text.
using Value = std::variant<std::nullptr_t, std::int64_t, double, QString>;

class Statement;

class Database {
public:
    enum class Mode : std::uint8_t { ReadWrite, ReadOnly };

    Database() = default;
    ~Database();
    Database(Database &&other) noexcept;
    Database &operator=(Database &&other) noexcept;
    Database(const Database &) = delete;
    Database &operator=(const Database &) = delete;

    /// Opens (creating, for ReadWrite) the database at `path`.
    static Result<Database> open(const QString &path, Mode mode = Mode::ReadWrite);

    /// Runs one or more statements with no results.
    Result<void> exec(const QString &sql);
    Result<Statement> prepare(const QString &sql);
    /// Runs one statement with `params`; the number of rows it changed.
    Result<std::int64_t> execute(const QString &sql, const std::vector<Value> &params = {});
    /// The first column of the first row, if there is one.
    Result<std::optional<Value>> queryValue(const QString &sql, const std::vector<Value> &params = {});
    Result<void> setBusyTimeout(int ms);

    [[nodiscard]] sqlite3 *handle() const { return m_db; }
    [[nodiscard]] QString lastError() const;

private:
    explicit Database(sqlite3 *db)
        : m_db(db)
    {
    }
    sqlite3 *m_db = nullptr;
};

class Statement {
public:
    ~Statement();
    Statement(Statement &&other) noexcept;
    Statement &operator=(Statement &&other) noexcept;
    Statement(const Statement &) = delete;
    Statement &operator=(const Statement &) = delete;

    Result<void> bind(const std::vector<Value> &params);
    /// Moves to the next row: true while there is one.
    Result<bool> step();
    Result<void> reset();

    [[nodiscard]] std::int64_t integer(int column) const;
    [[nodiscard]] double real(int column) const;
    [[nodiscard]] QString text(int column) const;
    [[nodiscard]] bool isNull(int column) const;
    [[nodiscard]] Value value(int column) const;
    [[nodiscard]] int columnCount() const;

private:
    friend class Database;
    Statement(sqlite3 *db, sqlite3_stmt *stmt)
        : m_db(db)
        , m_stmt(stmt)
    {
    }
    sqlite3 *m_db = nullptr;
    sqlite3_stmt *m_stmt = nullptr;
};

/// A transaction that rolls back unless committed.
class Transaction {
public:
    static Result<Transaction> begin(Database &db);
    ~Transaction();
    Transaction(Transaction &&other) noexcept;
    Transaction &operator=(Transaction &&) = delete;
    Transaction(const Transaction &) = delete;
    Transaction &operator=(const Transaction &) = delete;
    Result<void> commit();

private:
    explicit Transaction(Database *db)
        : m_db(db)
    {
    }
    Database *m_db = nullptr;
};

} // namespace ghostrun::sqlite
