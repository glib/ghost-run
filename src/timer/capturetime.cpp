#include "timer/capturetime.h"

#include "timer/py.h"

#include <QDate>
#include <QDateTime>
#include <QFile>
#include <QRegularExpression>
#include <QStringList>
#include <cerrno>
#include <sys/stat.h>

namespace ghostrun::timer::capture_time {

namespace {

std::optional<int> digits(QStringView s)
{
    if (s.isEmpty()) {
        return std::nullopt;
    }
    int out = 0;
    for (QChar c : s) {
        if (c < u'0' || c > u'9') {
            return std::nullopt;
        }
        if (out > 100000000) {
            return std::nullopt;
        }
        out = out * 10 + (c.unicode() - u'0');
    }
    return out;
}

/// Python's `date.fromisoformat` error for `text`.
Error errorFor(const QString &text)
{
    const QByteArray b = text.toUtf8();
    const bool shaped = b.size() == 10 && b[4] == '-' && b[7] == '-';
    auto bytesDigits = [&](qsizetype from, qsizetype to) -> std::optional<int> {
        if (from >= b.size()) {
            return std::nullopt;
        }
        return digits(QString::fromUtf8(b.mid(from, std::min(to, b.size()) - from)));
    };
    const auto year = bytesDigits(0, 4);
    const auto month = b.size() >= 7 ? bytesDigits(5, 7) : std::nullopt;
    if (shaped && year && *year == 0) {
        return Error(QStringLiteral("year 0 is out of range"));
    }
    if (shaped && year && month && (*month < 1 || *month > 12)) {
        return Error(QStringLiteral("month must be in 1..12"));
    }
    if (shaped && year && month && bytesDigits(8, 10)) {
        return Error(QStringLiteral("day is out of range for month"));
    }
    return Error(QStringLiteral("Invalid isoformat string: '%1'").arg(text));
}

QString formatUtc(const QDateTime &dt)
{
    return dt.toUTC().toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss'Z'"));
}

std::optional<QDate> parseDate(QStringView s)
{
    if (s.size() != 10 || s[4] != u'-' || s[7] != u'-') {
        return std::nullopt;
    }
    const auto y = digits(s.mid(0, 4));
    const auto m = digits(s.mid(5, 2));
    const auto d = digits(s.mid(8, 2));
    if (!y || *y < 1 || !m || !d) {
        return std::nullopt;
    }
    const QDate date(*y, *m, *d);
    if (!date.isValid()) {
        return std::nullopt;
    }
    return date;
}

std::optional<QTime> parseTime(QStringView s)
{
    QStringView hms = s;
    std::optional<QStringView> frac;
    for (qsizetype i = 0; i < s.size(); ++i) {
        if (s[i] == u'.' || s[i] == u',') {
            hms = s.left(i);
            frac = s.mid(i + 1);
            break;
        }
    }
    const auto parts = hms.split(u':');
    if (parts.isEmpty() || parts.size() > 3) {
        return std::nullopt;
    }
    for (const auto &p : parts) {
        if (p.size() != 2) {
            return std::nullopt;
        }
    }
    const auto h = digits(parts[0]);
    const auto m = parts.size() > 1 ? digits(parts[1]) : std::optional<int>(0);
    const auto sec = parts.size() > 2 ? digits(parts[2]) : std::optional<int>(0);
    if (!h || !m || !sec) {
        return std::nullopt;
    }
    if (frac) {
        if (parts.size() != 3 || frac->isEmpty()) {
            return std::nullopt;
        }
        for (QChar c : *frac) {
            if (c < u'0' || c > u'9') {
                return std::nullopt;
            }
        }
    }
    const QTime t(*h, *m, *sec);
    if (!t.isValid()) {
        return std::nullopt;
    }
    return t;
}

std::optional<int> parseOffset(QStringView s)
{
    const int sign = s.startsWith(u'-') ? -1 : 1;
    const auto parts = s.mid(1).split(u':');
    if (parts.size() < 2 || parts.size() > 3) {
        return std::nullopt;
    }
    for (const auto &p : parts) {
        if (p.size() != 2) {
            return std::nullopt;
        }
    }
    const auto h = digits(parts[0]);
    const auto m = digits(parts[1]);
    const auto sec = parts.size() > 2 ? digits(parts[2]) : std::optional<int>(0);
    if (!h || !m || !sec || *h > 23 || *m > 59 || *sec > 59) {
        return std::nullopt;
    }
    return sign * (*h * 3600 + *m * 60 + *sec);
}

std::optional<QDateTime> parseIso(QStringView s)
{
    if (s.size() < 10) {
        return std::nullopt;
    }
    const auto date = parseDate(s.left(10));
    if (!date) {
        return std::nullopt;
    }
    QStringView rest = s.mid(10);
    if (rest.isEmpty()) {
        return QDateTime(*date, QTime(0, 0), QTimeZone::UTC);
    }
    rest = rest.mid(1); // one separator character of any kind
    QStringView timePart = rest;
    std::optional<QStringView> offset;
    for (qsizetype i = 0; i < rest.size(); ++i) {
        if (rest[i] == u'+' || rest[i] == u'-') {
            timePart = rest.left(i);
            offset = rest.mid(i);
            break;
        }
    }
    const auto time = parseTime(timePart);
    if (!time) {
        return std::nullopt;
    }
    int seconds = 0;
    if (offset) {
        const auto o = parseOffset(*offset);
        if (!o) {
            return std::nullopt;
        }
        seconds = *o;
    }
    return QDateTime(*date, *time, QTimeZone::fromSecondsAheadOfUtc(seconds));
}

} // namespace

Result<std::optional<QString>> normalize(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return std::optional<QString>();
    }
    QString iso = trimmed;
    iso.replace(QLatin1Char('Z'), QLatin1String("+00:00"));
    const auto dt = parseIso(iso);
    if (!dt) {
        return std::unexpected(errorFor(trimmed));
    }
    return std::optional<QString>(formatUtc(*dt));
}

Result<std::optional<QString>> normalizeValue(const Value *value)
{
    if (value == nullptr || value->isNull()) {
        return std::optional<QString>();
    }
    return normalize(py::toStr(*value).value_or(QString()));
}

Result<std::optional<QString>> fromDate(const QString &runDate)
{
    if (runDate.isEmpty()) {
        return std::optional<QString>();
    }
    const auto date = parseDate(runDate);
    if (!date) {
        return std::unexpected(errorFor(runDate));
    }
    return std::optional<QString>(formatUtc(QDateTime(*date, QTime(23, 59, 59), QTimeZone::UTC)));
}

std::optional<QString> effective(const std::optional<QString> &captureTime, const QString &runDate)
{
    if (captureTime) {
        if (auto n = normalize(*captureTime); n && *n) {
            return *n;
        }
    }
    if (auto d = fromDate(runDate); d && *d) {
        return *d;
    }
    return std::nullopt;
}

std::optional<QString> fromDjiFilename(const QString &filename, const QTimeZone &zone)
{
    const qsizetype slash
        = std::max(filename.lastIndexOf(QLatin1Char('/')), filename.lastIndexOf(QLatin1Char('\\')));
    const QString name = filename.mid(slash + 1);
    static const QRegularExpression re(QStringLiteral(R"(\ADJI_(\d{14})_\d+_[^.]+(?:\.[^.]+)?\z)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(name);
    if (!m.hasMatch()) {
        return std::nullopt;
    }
    const QString stamp = m.captured(1);
    const QDate date(stamp.left(4).toInt(), stamp.mid(4, 2).toInt(), stamp.mid(6, 2).toInt());
    const QTime time(stamp.mid(8, 2).toInt(), stamp.mid(10, 2).toInt(), stamp.mid(12, 2).toInt());
    if (!date.isValid() || !time.isValid()) {
        return std::nullopt;
    }
    // The earliest instant that reads as this local time; none in a gap.
    QDateTime local(date, time, zone, QDateTime::TransitionResolution::PreferBefore);
    if (!local.isValid() || local.date() != date || local.time() != time) {
        return std::nullopt;
    }
    return formatUtc(local);
}

std::optional<QString> changedTime(const QString &path, int *errnoOut)
{
    struct stat st {};
    if (::stat(QFile::encodeName(path).constData(), &st) != 0) {
        if (errnoOut != nullptr) {
            *errnoOut = errno;
        }
        return std::nullopt;
    }
    return formatUtc(QDateTime::fromSecsSinceEpoch(st.st_ctime, QTimeZone::UTC));
}

} // namespace ghostrun::timer::capture_time
