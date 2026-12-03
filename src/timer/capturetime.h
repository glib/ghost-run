#pragma once

// Capture times: when a run's clip was recorded, as a UTC string
// `YYYY-MM-DDTHH:MM:SSZ`. "Best before this run" orders runs by it.

#include "base/error.h"
#include "timer/value.h"

#include <QString>
#include <QTimeZone>
#include <optional>

namespace ghostrun::timer::capture_time {

inline constexpr const char *FilenameTimestampSource = "filename_timestamp";
inline constexpr const char *FilesystemCreatedSource = "filesystem_created";
inline constexpr const char *DateFallbackSource = "date_fallback";
inline constexpr const char *ManualSource = "manual";

/// Valid `capture_time_source` values, sorted (as Python lists them).
inline constexpr const char *Sources[]
    = { DateFallbackSource, FilenameTimestampSource, FilesystemCreatedSource, ManualSource };

/// Normalizes a stored capture time to UTC `YYYY-MM-DDTHH:MM:SSZ`, accepting
/// what Python's `datetime.fromisoformat` does (after `Z` → `+00:00`). Times
/// without an offset are UTC; fractions are dropped. Empty is nothing.
Result<std::optional<QString>> normalize(const QString &text);
/// `normalize` for a YAML value (null and non-strings as Python's `str()`).
Result<std::optional<QString>> normalizeValue(const Value *value);
/// 23:59:59 UTC on a run's date, so dated runs sort after timed ones that day.
Result<std::optional<QString>> fromDate(const QString &runDate);
/// The capture time used for ordering: the stored one, else the date's.
std::optional<QString> effective(const std::optional<QString> &captureTime, const QString &runDate);
/// A DJI file name's local capture time (`DJI_YYYYMMDDHHMMSS_seq_type.ext`)
/// in `zone`, as UTC.
std::optional<QString> fromDjiFilename(const QString &filename, const QTimeZone &zone);
/// The file's ctime (`st_ctime`) as UTC, or nothing if it can't be read.
std::optional<QString> changedTime(const QString &path, int *errnoOut = nullptr);

} // namespace ghostrun::timer::capture_time
