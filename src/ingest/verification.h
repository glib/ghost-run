#pragma once

// Checksums and the editing copy's structure checks (was crates/ingest/src/verification.rs).

#include "ingest/fd.h"
#include "ingest/model.h"

namespace ghostrun::ingest::verification {

/// SHA-256 of the whole file, reporting progress as `stage`.
Result<Evidence> hash(
    const Fd &file, const Cancel &cancel, const Events &events, std::size_t index, const QString &stage);
Result<void> compareHash(const Evidence &actual, const Evidence &expected);
/// Checks an editing copy against its source; notices about what differs harmlessly.
Result<QStringList> structure(const Probe &source, const Probe &output);

} // namespace ghostrun::ingest::verification
