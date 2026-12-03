#include "library/pg.h"

#include "base/json.h"

#include <QByteArray>
#include <cerrno>
#include <cstdlib>
#include <libpq-fe.h>
#include <poll.h>

namespace ghostrun::library::pg {

namespace {

/// libpq's message without its trailing newline.
QString message(const char *text)
{
    return QString::fromUtf8(text).trimmed();
}

/// Postgres's type ids, as `pg_type` has them.
constexpr Oid Bool = 16;
constexpr Oid Int8 = 20;
constexpr Oid Int2 = 21;
constexpr Oid Int4 = 23;
constexpr Oid Float4 = 700;
constexpr Oid Float8 = 701;

Value read(const PGresult *res, int row, int col)
{
    if (PQgetisnull(res, row, col) != 0) {
        return nullptr;
    }
    const char *text = PQgetvalue(res, row, col);
    switch (PQftype(res, col)) {
    case Int8:
    case Int4:
    case Int2:
        return static_cast<std::int64_t>(std::strtoll(text, nullptr, 10));
    case Bool:
        return std::int64_t {text[0] == 't' ? 1 : 0};
    case Float4:
    case Float8:
        return std::strtod(text, nullptr);
    default:
        return QString::fromUtf8(text);
    }
}

void quiet(void * /*arg*/, const char * /*message*/) { }

} // namespace

Connection::~Connection()
{
    if (m_conn != nullptr) {
        PQfinish(m_conn);
    }
}

Connection::Connection(Connection &&other) noexcept
    : m_conn(std::exchange(other.m_conn, nullptr))
{
}

Connection &Connection::operator=(Connection &&other) noexcept
{
    if (this != &other) {
        if (m_conn != nullptr) {
            PQfinish(m_conn);
        }
        m_conn = std::exchange(other.m_conn, nullptr);
    }
    return *this;
}

Result<Connection> Connection::connect(const Params &params)
{
    const QByteArray host = params.host.toUtf8();
    const QByteArray port = QByteArray::number(params.port);
    const QByteArray db = params.database.toUtf8();
    const QByteArray user = params.user.toUtf8();
    const QByteArray password = params.password.toUtf8();
    const QByteArray timeout = QByteArray::number(static_cast<qlonglong>(params.connectTimeout.count()));
    const QByteArray application = params.applicationName.toUtf8();
    const char *keys[] = {"host", "port", "dbname", "user", "password", "application_name", "connect_timeout",
        "keepalives", "keepalives_idle", "sslmode", nullptr};
    const char *values[] = {host.constData(), port.constData(), db.constData(), user.constData(),
        password.constData(), application.constData(), timeout.constData(), "1", "60", "disable", nullptr};
    Connection c(PQconnectdbParams(keys, values, 0));
    if (c.m_conn == nullptr) {
        return fail(QStringLiteral("out of memory"));
    }
    if (PQstatus(c.m_conn) != CONNECTION_OK) {
        return fail(message(PQerrorMessage(c.m_conn)));
    }
    // "there is no transaction in progress" and the like aren't for the user.
    PQsetNoticeProcessor(c.m_conn, quiet, nullptr);
    return c;
}

Result<Params> Connection::parse(const QString &conninfo)
{
    char *error = nullptr;
    PQconninfoOption *options = PQconninfoParse(conninfo.toUtf8().constData(), &error);
    if (options == nullptr) {
        const QString why = error != nullptr ? message(error) : QStringLiteral("out of memory");
        PQfreemem(error);
        return fail(why);
    }
    Params p;
    p.host = QStringLiteral("localhost");
    p.user = QStringLiteral("postgres");
    for (const PQconninfoOption *o = options; o->keyword != nullptr; ++o) {
        if (o->val == nullptr) {
            continue;
        }
        const QString key = QString::fromUtf8(o->keyword);
        const QString val = QString::fromUtf8(o->val);
        if (key == QLatin1String("host")) {
            p.host = val;
        } else if (key == QLatin1String("port")) {
            p.port = static_cast<std::uint16_t>(val.toUInt());
        } else if (key == QLatin1String("user")) {
            p.user = val;
        } else if (key == QLatin1String("password")) {
            p.password = val;
        } else if (key == QLatin1String("dbname")) {
            p.database = val;
        }
    }
    PQconninfoFree(options);
    return p;
}

bool Connection::isOpen() const
{
    return m_conn != nullptr && PQstatus(m_conn) == CONNECTION_OK;
}

bool Connection::isValid(std::chrono::milliseconds timeout) const
{
    if (!isOpen() || PQsendQuery(m_conn, "") == 0) {
        return false;
    }
    const auto until = std::chrono::steady_clock::now() + timeout;
    bool ok = true;
    while (PQisBusy(m_conn) != 0) {
        const auto left
            = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        pollfd fd {PQsocket(m_conn), POLLIN, 0};
        if (left.count() <= 0 || ::poll(&fd, 1, static_cast<int>(left.count())) <= 0
            || PQconsumeInput(m_conn) == 0) {
            ok = false;
            break;
        }
    }
    if (!ok) {
        return false;
    }
    while (PGresult *r = PQgetResult(m_conn)) {
        ok = ok && PQresultStatus(r) == PGRES_EMPTY_QUERY;
        PQclear(r);
    }
    return ok && isOpen();
}

Result<void> Connection::batch(const QString &sql) const
{
    if (m_conn == nullptr) {
        return fail(QStringLiteral("the catalog connection is closed"));
    }
    PGresult *r = PQexec(m_conn, sql.toUtf8().constData());
    const ExecStatusType status = PQresultStatus(r);
    const QString why = message(PQresultErrorMessage(r));
    PQclear(r);
    if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK && status != PGRES_EMPTY_QUERY) {
        return fail(why.isEmpty() ? message(PQerrorMessage(m_conn)) : why);
    }
    return {};
}

Result<Result_> Connection::exec(const QString &sql, const std::vector<Value> &params) const
{
    if (m_conn == nullptr) {
        return fail(QStringLiteral("the catalog connection is closed"));
    }
    std::vector<QByteArray> texts;
    texts.reserve(params.size());
    std::vector<const char *> values;
    values.reserve(params.size());
    for (const Value &v : params) {
        if (std::holds_alternative<std::nullptr_t>(v)) {
            values.push_back(nullptr);
            continue;
        }
        if (const auto *i = std::get_if<std::int64_t>(&v)) {
            texts.push_back(QByteArray::number(static_cast<qlonglong>(*i)));
        } else if (const auto *d = std::get_if<double>(&v)) {
            texts.push_back(shortestDouble(*d));
        } else {
            texts.push_back(std::get<QString>(v).toUtf8());
        }
        values.push_back(texts.back().constData());
    }
    PGresult *r = PQexecParams(m_conn, sql.toUtf8().constData(), static_cast<int>(params.size()), nullptr,
        values.data(), nullptr, nullptr, 0);
    const ExecStatusType status = PQresultStatus(r);
    if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
        QString why = message(PQresultErrorMessage(r));
        PQclear(r);
        return fail(why.isEmpty() ? message(PQerrorMessage(m_conn)) : why);
    }
    Result_ out;
    const int rows = PQntuples(r);
    const int cols = PQnfields(r);
    out.rows.reserve(static_cast<std::size_t>(rows));
    for (int row = 0; row < rows; ++row) {
        std::vector<Value> values2;
        values2.reserve(static_cast<std::size_t>(cols));
        for (int col = 0; col < cols; ++col) {
            values2.push_back(read(r, row, col));
        }
        out.rows.push_back(std::move(values2));
    }
    out.changed = std::strtoll(PQcmdTuples(r), nullptr, 10);
    PQclear(r);
    return out;
}

void Pool::put(const QString &key, Connection conn)
{
    const std::scoped_lock lock(mutex);
    if (idle.size() < Size) {
        idle.emplace_back(key, std::move(conn));
    }
}

} // namespace ghostrun::library::pg
