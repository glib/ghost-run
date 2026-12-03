#pragma once

// A Postgres connection through libpq, for the shared catalog (was the
// `postgres` crate in crates/library): parameters and results as text, read
// back by column type into the catalog's values (integers, booleans as 0/1,
// doubles, the rest as text), no TLS (the server is on the household's own
// network), and a pool of idle connections filed by everything but the
// password.

#include "base/error.h"

#include <QString>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <variant>
#include <vector>

struct pg_conn;

namespace ghostrun::library::pg {

using Value = std::variant<std::nullptr_t, std::int64_t, double, QString>;

/// What a statement returned: its rows and how many rows it changed.
struct Result_ {
    std::vector<std::vector<Value>> rows;
    std::int64_t changed = 0;
};

struct Params {
    QString host;
    std::uint16_t port = 5432;
    QString database;
    QString user;
    QString password;
    /// How long connecting may take.
    std::chrono::seconds connectTimeout {3};
    /// What the server lists the session as.
    QString applicationName = QStringLiteral("ghost-run");
};

class Connection {
public:
    Connection() = default;
    ~Connection();
    Connection(Connection &&other) noexcept;
    Connection &operator=(Connection &&other) noexcept;
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;

    static Result<Connection> connect(const Params &params);
    /// A libpq connection string's (`host=… port=… user=…`) parts.
    static Result<Params> parse(const QString &conninfo);

    [[nodiscard]] bool isOpen() const;
    /// One round trip within `timeout`: a connection the server dropped
    /// looks open until it's used.
    [[nodiscard]] bool isValid(std::chrono::milliseconds timeout) const;
    /// Statements with no parameters, perhaps several.
    Result<void> batch(const QString &sql) const;
    /// One statement with `$1`… parameters.
    Result<Result_> exec(const QString &sql, const std::vector<Value> &params = {}) const;

private:
    explicit Connection(pg_conn *conn)
        : m_conn(conn)
    {
    }
    pg_conn *m_conn = nullptr;
};

/// Idle connections, by key; at most `Size` are kept.
struct Pool {
    static constexpr std::size_t Size = 4;
    std::mutex mutex;
    std::vector<std::pair<QString, Connection>> idle;

    void put(const QString &key, Connection conn);
};

} // namespace ghostrun::library::pg
