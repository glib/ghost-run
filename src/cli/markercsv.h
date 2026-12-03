#pragma once

#include "base/error.h"
#include "timer/models.h"

#include <QStringList>
#include <vector>

namespace ghostrun::cli {

/// Reads `name,frame` rows as Python's `csv.DictReader` did; errors read as
/// the Python CLI's.
Result<std::vector<timer::RawMarker>> readMarkerCsv(const QString &path);
/// Splits CSV text into records (quotes, `""`, CRLF; blank lines skipped).
std::vector<QStringList> parseCsv(const QString &text);
/// An OS error as Python printed one: `[Errno 2] No such file or directory: 'x'`.
QString pythonOsError(int err, const QString &path);

} // namespace ghostrun::cli
