#include "cli/markercsv.h"

#include "timer/py.h"

#include <QFile>
#include <cerrno>

namespace ghostrun::cli {

QString pythonOsError(int err, const QString &path)
{
    return QStringLiteral("[Errno %1] %2: '%3'").arg(err).arg(osErrorText(err), path);
}

std::vector<QStringList> parseCsv(const QString &text)
{
    std::vector<QStringList> records;
    QStringList record;
    QString field;
    bool inQuotes = false;
    bool fieldStarted = false;
    bool any = false; // anything on this line at all
    auto endField = [&] {
        record << field;
        field.clear();
        fieldStarted = false;
    };
    auto endRecord = [&] {
        if (any) {
            endField();
            records.push_back(record);
        }
        record.clear();
        field.clear();
        fieldStarted = false;
        any = false;
    };
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (inQuotes) {
            if (c == QLatin1Char('"')) {
                if (i + 1 < text.size() && text[i + 1] == QLatin1Char('"')) {
                    field += QLatin1Char('"');
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                field += c;
            }
            continue;
        }
        if (c == QLatin1Char('"') && !fieldStarted) {
            inQuotes = true;
            fieldStarted = true;
            any = true;
        } else if (c == QLatin1Char(',')) {
            any = true;
            endField();
        } else if (c == QLatin1Char('\n') || c == QLatin1Char('\r')) {
            endRecord();
            if (c == QLatin1Char('\r') && i + 1 < text.size() && text[i + 1] == QLatin1Char('\n')) {
                ++i;
            }
        } else {
            field += c;
            fieldStarted = true;
            any = true;
        }
    }
    endRecord();
    return records;
}

Result<std::vector<timer::RawMarker>> readMarkerCsv(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        const int err = errno;
        return fail(QStringLiteral("could not read marker CSV %1: %2").arg(path, pythonOsError(err, path)));
    }
    const QByteArray bytes = file.readAll();
    const QString text = QString::fromUtf8(bytes);
    if (text.toUtf8() != bytes) {
        // Where the valid UTF-8 ends, as Rust reports it.
        qsizetype validUpTo = 0;
        for (qsizetype n = bytes.size(); n >= 0; --n) {
            if (QString::fromUtf8(bytes.left(n)).toUtf8() == bytes.left(n)) {
                validUpTo = n;
                break;
            }
        }
        return fail(
            QStringLiteral("could not read marker CSV %1: 'utf-8' codec can't decode byte at position %2")
                .arg(path)
                .arg(validUpTo));
    }
    const auto records = parseCsv(text);
    const QStringList header = records.empty() ? QStringList() : records.front();
    // A repeated column name: the last one wins, as in a dict.
    const qsizetype nameCol = header.lastIndexOf(QStringLiteral("name"));
    const qsizetype frameCol = header.lastIndexOf(QStringLiteral("frame"));
    if (nameCol < 0 || frameCol < 0) {
        QStringList missing;
        if (frameCol < 0) {
            missing << QStringLiteral("frame");
        }
        if (nameCol < 0) {
            missing << QStringLiteral("name");
        }
        return fail(QStringLiteral("marker CSV missing columns: %1").arg(missing.join(QStringLiteral(", "))));
    }
    std::vector<timer::RawMarker> markers;
    // Rows are numbered from 2 (after the header); blank lines aren't rows.
    for (std::size_t index = 1; index < records.size(); ++index) {
        const QStringList &record = records[index];
        const auto row = index + 1;
        const QString name = nameCol < record.size() ? record[nameCol].trimmed() : QString();
        if (name.isEmpty()) {
            return fail(QStringLiteral("%1: row %2 missing marker name").arg(path).arg(row));
        }
        std::optional<std::int64_t> frame;
        std::optional<timer::Value> shown;
        if (frameCol < record.size()) {
            shown = timer::Value(record[frameCol]);
            frame = timer::py::toInt(*shown);
        }
        if (!frame) {
            return fail(QStringLiteral("%1: row %2 invalid frame %3")
                    .arg(path)
                    .arg(row)
                    .arg(timer::py::repr(shown ? &*shown : nullptr)));
        }
        markers.push_back({ name, *frame });
    }
    return markers;
}

} // namespace ghostrun::cli
