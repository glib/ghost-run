#include "base/sqlite.h"

#include <sqlite3.h>

namespace ghostrun::sqlite {

namespace {

Error sqliteError(sqlite3 *db)
{
    return Error(QString::fromUtf8(sqlite3_errmsg(db)));
}

} // namespace

Database::~Database()
{
    if (m_db != nullptr) {
        sqlite3_close_v2(m_db);
    }
}

Database::Database(Database &&other) noexcept
    : m_db(std::exchange(other.m_db, nullptr))
{
}

Database &Database::operator=(Database &&other) noexcept
{
    if (this != &other) {
        if (m_db != nullptr) {
            sqlite3_close_v2(m_db);
        }
        m_db = std::exchange(other.m_db, nullptr);
    }
    return *this;
}

Result<Database> Database::open(const QString &path, Mode mode)
{
    sqlite3 *db = nullptr;
    const int flags
        = (mode == Mode::ReadOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE)
        | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_URI;
    const int rc = sqlite3_open_v2(path.toUtf8().constData(), &db, flags, nullptr);
    Database out(db);
    if (rc != SQLITE_OK) {
        return std::unexpected(
            db != nullptr ? sqliteError(db) : Error(QString::fromUtf8(sqlite3_errstr(rc))));
    }
    sqlite3_extended_result_codes(db, 1);
    return out;
}

QString Database::lastError() const
{
    return QString::fromUtf8(sqlite3_errmsg(m_db));
}

Result<void> Database::exec(const QString &sql)
{
    char *message = nullptr;
    if (sqlite3_exec(m_db, sql.toUtf8().constData(), nullptr, nullptr, &message) != SQLITE_OK) {
        Error e(QString::fromUtf8(message != nullptr ? message : sqlite3_errmsg(m_db)));
        sqlite3_free(message);
        return std::unexpected(e);
    }
    return {};
}

Result<Statement> Database::prepare(const QString &sql)
{
    sqlite3_stmt *stmt = nullptr;
    const QByteArray text = sql.toUtf8();
    if (sqlite3_prepare_v2(m_db, text.constData(), static_cast<int>(text.size()), &stmt, nullptr)
        != SQLITE_OK) {
        return std::unexpected(sqliteError(m_db));
    }
    return Statement(m_db, stmt);
}

Result<std::int64_t> Database::execute(const QString &sql, const std::vector<Value> &params)
{
    auto stmt = prepare(sql);
    if (!stmt) {
        return std::unexpected(stmt.error());
    }
    if (auto b = stmt->bind(params); !b) {
        return std::unexpected(b.error());
    }
    while (true) {
        auto row = stmt->step();
        if (!row) {
            return std::unexpected(row.error());
        }
        if (!*row) {
            break;
        }
    }
    return sqlite3_changes64(m_db);
}

Result<std::optional<Value>> Database::queryValue(const QString &sql, const std::vector<Value> &params)
{
    auto stmt = prepare(sql);
    if (!stmt) {
        return std::unexpected(stmt.error());
    }
    if (auto b = stmt->bind(params); !b) {
        return std::unexpected(b.error());
    }
    auto row = stmt->step();
    if (!row) {
        return std::unexpected(row.error());
    }
    if (!*row) {
        return std::optional<Value>();
    }
    return std::optional<Value>(stmt->value(0));
}

Result<void> Database::setBusyTimeout(int ms)
{
    if (sqlite3_busy_timeout(m_db, ms) != SQLITE_OK) {
        return std::unexpected(sqliteError(m_db));
    }
    return {};
}

Statement::~Statement()
{
    if (m_stmt != nullptr) {
        sqlite3_finalize(m_stmt);
    }
}

Statement::Statement(Statement &&other) noexcept
    : m_db(other.m_db)
    , m_stmt(std::exchange(other.m_stmt, nullptr))
{
}

Statement &Statement::operator=(Statement &&other) noexcept
{
    if (this != &other) {
        if (m_stmt != nullptr) {
            sqlite3_finalize(m_stmt);
        }
        m_db = other.m_db;
        m_stmt = std::exchange(other.m_stmt, nullptr);
    }
    return *this;
}

Result<void> Statement::bind(const std::vector<Value> &params)
{
    for (std::size_t i = 0; i < params.size(); ++i) {
        const int at = static_cast<int>(i) + 1;
        int rc = SQLITE_OK;
        if (std::holds_alternative<std::nullptr_t>(params[i])) {
            rc = sqlite3_bind_null(m_stmt, at);
        } else if (const auto *n = std::get_if<std::int64_t>(&params[i])) {
            rc = sqlite3_bind_int64(m_stmt, at, *n);
        } else if (const auto *d = std::get_if<double>(&params[i])) {
            rc = sqlite3_bind_double(m_stmt, at, *d);
        } else {
            const QByteArray text = std::get<QString>(params[i]).toUtf8();
            rc = sqlite3_bind_text64(m_stmt, at, text.constData(), static_cast<sqlite3_uint64>(text.size()),
                SQLITE_TRANSIENT, SQLITE_UTF8);
        }
        if (rc != SQLITE_OK) {
            return std::unexpected(sqliteError(m_db));
        }
    }
    return {};
}

Result<bool> Statement::step()
{
    const int rc = sqlite3_step(m_stmt);
    if (rc == SQLITE_ROW) {
        return true;
    }
    if (rc == SQLITE_DONE) {
        return false;
    }
    return std::unexpected(sqliteError(m_db));
}

Result<void> Statement::reset()
{
    sqlite3_reset(m_stmt);
    if (sqlite3_clear_bindings(m_stmt) != SQLITE_OK) {
        return std::unexpected(sqliteError(m_db));
    }
    return {};
}

std::int64_t Statement::integer(int column) const
{
    return sqlite3_column_int64(m_stmt, column);
}

double Statement::real(int column) const
{
    return sqlite3_column_double(m_stmt, column);
}

QString Statement::text(int column) const
{
    const auto *text = reinterpret_cast<const char *>(sqlite3_column_text(m_stmt, column));
    return QString::fromUtf8(text, sqlite3_column_bytes(m_stmt, column));
}

bool Statement::isNull(int column) const
{
    return sqlite3_column_type(m_stmt, column) == SQLITE_NULL;
}

int Statement::columnCount() const
{
    return sqlite3_column_count(m_stmt);
}

Value Statement::value(int column) const
{
    switch (sqlite3_column_type(m_stmt, column)) {
    case SQLITE_INTEGER:
        return integer(column);
    case SQLITE_FLOAT:
        return real(column);
    case SQLITE_NULL:
        return nullptr;
    default:
        return text(column);
    }
}

Result<Transaction> Transaction::begin(Database &db)
{
    if (auto r = db.exec(QStringLiteral("BEGIN DEFERRED")); !r) {
        return std::unexpected(r.error());
    }
    return Transaction(&db);
}

Transaction::~Transaction()
{
    if (m_db != nullptr) {
        (void)m_db->exec(QStringLiteral("ROLLBACK"));
    }
}

Transaction::Transaction(Transaction &&other) noexcept
    : m_db(std::exchange(other.m_db, nullptr))
{
}

Result<void> Transaction::commit()
{
    auto r = m_db->exec(QStringLiteral("COMMIT"));
    if (r) {
        m_db = nullptr;
    }
    return r;
}

} // namespace ghostrun::sqlite
