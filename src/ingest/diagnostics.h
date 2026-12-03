#pragma once

// Reports and sizes for people (was crates/ingest/src/diagnostics.rs).

#include "ingest/model.h"

namespace ghostrun::ingest::diagnostics {

/// Writes the batch as a pretty JSON report to a new file (never over one).
Result<void> exportReport(const Batch &batch, const QString &path);
/// "1.5 GiB", "12 B".
QString humanBytes(std::uint64_t bytes);

} // namespace ghostrun::ingest::diagnostics
