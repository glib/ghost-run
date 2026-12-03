#include "library/db.h"

#include <sqlite3.h>

namespace ghostrun::library {

namespace {

/// `{:?}` of a value, for "expected an integer, got Text(\"x\")".
QString debug(const Value &v)
{
    if (std::holds_alternative<std::nullptr_t>(v)) {
        return QStringLiteral("Null");
    }
    if (const auto *i = std::get_if<std::int64_t>(&v)) {
        return QStringLiteral("Int(%1)").arg(*i);
    }
    if (const auto *r = std::get_if<double>(&v)) {
        return QStringLiteral("Real(%1)").arg(*r);
    }
    return QStringLiteral("Text(\"%1\")").arg(std::get<QString>(v));
}

std::unexpected<Error> wrong(std::size_t i, const char *expected, const Value &got)
{
    return fail(
        QStringLiteral("column %1: expected %2, got %3").arg(i).arg(QLatin1String(expected), debug(got)));
}

/// Whether a statement writes (so a read-only connection refuses it).
bool writes(const QString &sql)
{
    const QString first = sql.simplified().section(QLatin1Char(' '), 0, 0);
    return first.compare(QLatin1String("SELECT"), Qt::CaseInsensitive) != 0
        && first.compare(QLatin1String("WITH"), Qt::CaseInsensitive) != 0;
}

/// The first line of a statement, to say which one failed.
QString sqlContext(const QString &sql)
{
    return QStringLiteral("running `%1`").arg(sql.trimmed().section(QLatin1Char('\n'), 0, 0));
}

} // namespace

Result<Value> Row::value(std::size_t i) const
{
    if (i >= m_values.size()) {
        return fail(QStringLiteral("no column %1 in a row of %2").arg(i).arg(m_values.size()));
    }
    return m_values[i];
}

Result<std::int64_t> Row::integer(std::size_t i) const
{
    auto v = value(i);
    if (!v) {
        return std::unexpected(v.error());
    }
    if (const auto *n = std::get_if<std::int64_t>(&*v)) {
        return *n;
    }
    return wrong(i, "an integer", *v);
}

Result<std::uint64_t> Row::unsignedInt(std::size_t i) const
{
    auto v = integer(i);
    if (!v) {
        return std::unexpected(v.error());
    }
    return static_cast<std::uint64_t>(*v);
}

Result<double> Row::real(std::size_t i) const
{
    auto v = value(i);
    if (!v) {
        return std::unexpected(v.error());
    }
    if (const auto *r = std::get_if<double>(&*v)) {
        return *r;
    }
    if (const auto *n = std::get_if<std::int64_t>(&*v)) {
        return static_cast<double>(*n);
    }
    return wrong(i, "a number", *v);
}

Result<bool> Row::boolean(std::size_t i) const
{
    auto v = integer(i);
    if (!v) {
        return std::unexpected(v.error());
    }
    return *v != 0;
}

Result<QString> Row::text(std::size_t i) const
{
    auto v = value(i);
    if (!v) {
        return std::unexpected(v.error());
    }
    if (const auto *t = std::get_if<QString>(&*v)) {
        return *t;
    }
    return wrong(i, "text", *v);
}

Result<std::optional<std::int64_t>> Row::optInteger(std::size_t i) const
{
    auto v = value(i);
    if (!v) {
        return std::unexpected(v.error());
    }
    if (std::holds_alternative<std::nullptr_t>(*v)) {
        return std::optional<std::int64_t>();
    }
    auto n = integer(i);
    if (!n) {
        return std::unexpected(n.error());
    }
    return std::optional<std::int64_t>(*n);
}

Result<std::optional<double>> Row::optReal(std::size_t i) const
{
    auto v = value(i);
    if (!v) {
        return std::unexpected(v.error());
    }
    if (std::holds_alternative<std::nullptr_t>(*v)) {
        return std::optional<double>();
    }
    auto r = real(i);
    if (!r) {
        return std::unexpected(r.error());
    }
    return std::optional<double>(*r);
}

Result<std::optional<QString>> Row::optText(std::size_t i) const
{
    auto v = value(i);
    if (!v) {
        return std::unexpected(v.error());
    }
    if (std::holds_alternative<std::nullptr_t>(*v)) {
        return std::optional<QString>();
    }
    auto t = text(i);
    if (!t) {
        return std::unexpected(t.error());
    }
    return std::optional<QString>(*t);
}

Result<Db> Db::sqlite(const QString &path)
{
    auto db = sqlite::Database::open(path);
    if (!db) {
        return std::unexpected(context(db.error(), QStringLiteral("opening %1").arg(path)));
    }
    Db out;
    out.m_db = std::move(*db);
    if (auto r = out.m_db.setBusyTimeout(5000); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = out.m_db.exec(QStringLiteral("PRAGMA journal_mode=WAL;")); !r) {
        return std::unexpected(r.error());
    }
    return out;
}

Result<Db> Db::sqliteReadOnly(const QString &path, const QString &why)
{
    auto db = sqlite::Database::open(path, sqlite::Database::Mode::ReadOnly);
    if (!db) {
        return std::unexpected(context(db.error(), QStringLiteral("opening %1").arg(path)));
    }
    Db out;
    out.m_db = std::move(*db);
    if (auto r = out.m_db.setBusyTimeout(5000); !r) {
        return std::unexpected(r.error());
    }
    out.m_readOnly = why;
    return out;
}

Db Db::postgres(pg::Connection conn, pg::Pool *pool, QString key)
{
    Db out;
    out.m_pg = std::move(conn);
    out.m_pool = pool;
    out.m_key = std::move(key);
    return out;
}

Db::~Db()
{
    // ROLLBACK outside a transaction is only a warning: it checks the
    // connection still works, and ends anything left open.
    if (m_pg && m_pool != nullptr && m_pg->isOpen() && m_pg->batch(QStringLiteral("ROLLBACK"))) {
        m_pool->put(m_key, std::move(*m_pg));
    }
}

Result<sqlite::Database *> Db::sqliteConn()
{
    if (m_pg) {
        return fail(QStringLiteral("the catalog is on Postgres"));
    }
    return &m_db;
}

Result<pg::Result_> Db::pgExec(const QString &sql, const std::vector<Param> &params)
{
    std::vector<pg::Value> values;
    values.reserve(params.size());
    for (const Param &p : params) {
        std::visit([&](const auto &v) { values.emplace_back(v); }, p.value());
    }
    auto r = m_pg->exec(sql, values);
    if (!r) {
        return std::unexpected(context(r.error(), sqlContext(sql)));
    }
    return r;
}

Result<void> Db::writable() const
{
    if (m_readOnly) {
        return fail(*m_readOnly);
    }
    return {};
}

Result<void> Db::batch(const QString &sql)
{
    if (m_pg) {
        return m_pg->batch(sql);
    }
    return m_db.exec(sql);
}

Result<sqlite::Statement> Db::prepare(const QString &sql, const std::vector<Param> &params)
{
    auto stmt = m_db.prepare(sqliteSql(sql));
    if (!stmt) {
        return std::unexpected(context(stmt.error(), sqlContext(sql)));
    }
    std::vector<sqlite::Value> values;
    values.reserve(params.size());
    for (const Param &p : params) {
        std::visit([&](const auto &v) { values.emplace_back(v); }, p.value());
    }
    if (auto b = stmt->bind(values); !b) {
        return std::unexpected(b.error());
    }
    return stmt;
}

Result<std::int64_t> Db::execute(const QString &sql, const std::vector<Param> &params)
{
    if (auto w = writable(); !w) {
        return std::unexpected(w.error());
    }
    if (m_pg) {
        GR_LET(r, pgExec(sql, params));
        return r.changed;
    }
    auto stmt = prepare(sql, params);
    if (!stmt) {
        return std::unexpected(stmt.error());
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
    return sqlite3_changes64(m_db.handle());
}

Result<std::vector<Row>> Db::query(const QString &sql, const std::vector<Param> &params)
{
    if (writes(sql)) {
        if (auto w = writable(); !w) {
            return std::unexpected(w.error());
        }
    }
    if (m_pg) {
        GR_LET(r, pgExec(sql, params));
        std::vector<Row> rows;
        rows.reserve(r.rows.size());
        for (auto &values : r.rows) {
            rows.emplace_back(std::move(values));
        }
        return rows;
    }
    auto stmt = prepare(sql, params);
    if (!stmt) {
        return std::unexpected(stmt.error());
    }
    const int n = stmt->columnCount();
    std::vector<Row> rows;
    while (true) {
        auto more = stmt->step();
        if (!more) {
            return std::unexpected(more.error());
        }
        if (!*more) {
            break;
        }
        std::vector<Value> values;
        values.reserve(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            // A blob is read as text, as db.rs does.
            std::visit([&](const auto &v) { values.emplace_back(v); }, stmt->value(i));
        }
        rows.emplace_back(std::move(values));
    }
    return rows;
}

Result<std::optional<Row>> Db::queryOpt(const QString &sql, const std::vector<Param> &params)
{
    auto rows = query(sql, params);
    if (!rows) {
        return std::unexpected(rows.error());
    }
    if (rows->empty()) {
        return std::optional<Row>();
    }
    return std::optional<Row>(std::move(rows->front()));
}

Result<Value> Db::queryOne(const QString &sql, const std::vector<Param> &params)
{
    auto row = queryOpt(sql, params);
    if (!row) {
        return std::unexpected(row.error());
    }
    if (!*row) {
        return fail(QStringLiteral("the query returned no row"));
    }
    return (*row)->value(0);
}

Result<void> Db::transaction(const std::function<Result<void>()> &f)
{
    if (auto w = writable(); !w) {
        return w;
    }
    if (auto b = batch(QStringLiteral("BEGIN")); !b) {
        return b;
    }
    auto r = f();
    if (!r) {
        (void)batch(QStringLiteral("ROLLBACK"));
        return r;
    }
    return batch(QStringLiteral("COMMIT"));
}

QString sqliteSql(const QString &sql)
{
    QString out;
    out.reserve(sql.size());
    bool quoted = false;
    for (qsizetype i = 0; i < sql.size(); ++i) {
        const QChar c = sql[i];
        if (c == QLatin1Char('\'')) {
            quoted = !quoted;
        }
        if (c == QLatin1Char('$') && !quoted && i + 1 < sql.size() && sql[i + 1] >= QLatin1Char('0')
            && sql[i + 1] <= QLatin1Char('9')) {
            out += QLatin1Char('?');
        } else {
            out += c;
        }
    }
    return out;
}

} // namespace ghostrun::library
