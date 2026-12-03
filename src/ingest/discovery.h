#pragma once

// Finding what's on a card (was crates/ingest/src/discovery.rs).

#include "ingest/model.h"

#include <functional>

namespace ghostrun::ingest::discovery {

Result<std::vector<Candidate>> scan(const QString &path, const Cancel &cancel);

/// Conversion scans omit nested Resolve-generated folders. Archive scans retain every original.
/// The callback runs before each probe so even a slow file is identified to the user.
Result<std::vector<Candidate>> scanWithProgress(const QString &path, const Cancel &cancel,
    bool excludeResolveGenerated, const std::function<void(std::size_t, const QString &)> &progress);

} // namespace ghostrun::ingest::discovery
