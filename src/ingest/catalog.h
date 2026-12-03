#pragma once

// Display metadata for scanned files (was crates/ingest/src/catalog.rs).
// Filesystem ctime is not a recording date.

#include "ingest/model.h"

#include <QDateTime>

namespace ghostrun::ingest {

struct Recorded {
    /// The date and time as read, with no zone (kept as UTC).
    QDateTime date;
    QString origin;
};

/// "MP4", or "No extension".
QString fileType(const Candidate &c);
Recorded recorded(const Candidate &c);
/// chrono's `NaiveDateTime` text: "2026-08-26 18:42:26".
QString naiveText(const QDateTime &date);

} // namespace ghostrun::ingest
