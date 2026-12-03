#include "ingest/catalog.h"

#include "ingest/paths.h"

#include <QRegularExpression>
#include <QTimeZone>

namespace ghostrun::ingest {

QString fileType(const Candidate &c)
{
    const QString ext = paths::extension(c.relative).value_or(QString()).toUpper();
    return ext.isEmpty() ? QStringLiteral("No extension") : ext;
}

namespace {

/// chrono's "%Y%m%d%H%M%S" on 14 digits.
std::optional<QDateTime> stamp(const QString &digits)
{
    const auto n = [&](qsizetype at, qsizetype len) { return digits.mid(at, len).toInt(); };
    const QDate date(n(0, 4), n(4, 2), n(6, 2));
    const QTime time(n(8, 2), n(10, 2), n(12, 2));
    if (!date.isValid() || !time.isValid()) {
        return std::nullopt;
    }
    return QDateTime(date, time, QTimeZone::UTC);
}

/// chrono's `DateTime::parse_from_rfc3339`, as the UTC time.
std::optional<QDateTime> rfc3339(const QString &text)
{
    static const QRegularExpression Re(QStringLiteral(
        R"(^(\d{4})-(\d{2})-(\d{2})[Tt ](\d{2}):(\d{2}):(\d{2})(?:\.(\d+))?(?:([Zz])|([+-])(\d{2}):(\d{2}))$)"));
    const auto m = Re.match(text);
    if (!m.hasMatch()) {
        return std::nullopt;
    }
    const QDate date(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
    const QTime time(m.captured(4).toInt(), m.captured(5).toInt(), m.captured(6).toInt(),
        m.captured(7).isEmpty() ? 0 : m.captured(7).left(3).leftJustified(3, QLatin1Char('0')).toInt());
    if (!date.isValid() || !time.isValid()) {
        return std::nullopt;
    }
    QDateTime t(date, time, QTimeZone::UTC);
    if (m.captured(8).isEmpty()) {
        const int hours = m.captured(10).toInt();
        const int minutes = m.captured(11).toInt();
        if (hours > 23 || minutes > 59) {
            return std::nullopt;
        }
        const int offset = (hours * 3600 + minutes * 60) * (m.captured(9) == QLatin1String("-") ? -1 : 1);
        t = t.addSecs(-offset);
    }
    return t;
}

} // namespace

Recorded recorded(const Candidate &c)
{
    const QString name = paths::stem(c.relative).value_or(QString());
    QStringList groups;
    QString run;
    for (const QChar ch : name) {
        if (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) {
            run += ch;
        } else if (!run.isEmpty()) {
            groups << run;
            run.clear();
        }
    }
    if (!run.isEmpty()) {
        groups << run;
    }
    for (qsizetype i = 0; i < groups.size(); ++i) {
        std::optional<QString> digits;
        if (groups[i].size() == 14) {
            digits = groups[i];
        } else if (groups[i].size() == 8 && i + 1 < groups.size() && groups[i + 1].size() == 6) {
            digits = groups[i] + groups[i + 1];
        }
        if (digits) {
            if (auto date = stamp(*digits)) {
                return {*date,
                    QStringLiteral("Recording date from filename · camera clock, timezone unspecified")};
            }
        }
    }
    if (c.probe) {
        std::vector<const Json *> dates {&c.probe->format["tags"]["creation_time"]};
        for (const Stream &s : c.probe->streams) {
            dates.push_back(&s.tags["creation_time"]);
        }
        for (const Json *value : dates) {
            if (const auto text = value->string()) {
                if (auto date = rfc3339(*text)) {
                    return {*date, QStringLiteral("Creation date embedded in media · UTC")};
                }
            }
        }
    }
    return {QDateTime::fromSecsSinceEpoch(c.identity.mtime, QTimeZone::UTC),
        QStringLiteral("File modification date · UTC · recording date unavailable")};
}

QString naiveText(const QDateTime &date)
{
    QString out = date.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (const int ms = date.time().msec(); ms != 0) {
        out += QStringLiteral(".%1").arg(ms, 3, 10, QLatin1Char('0'));
    }
    return out;
}

} // namespace ghostrun::ingest
