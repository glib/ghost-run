#pragma once

#include <QString>
#include <optional>

namespace ghostrun {

/// `v1.2.3-0-gabc` → `1.2.3`; `v1.2.3-4-gabc-dirty` → `1.2.3+4.gabc.dirty`.
/// Ordered the same as 1.2.3, so the next release is still offered.
/// Anything else (no tag, not a describe) → nothing.
std::optional<QString> versionFromDescribe(const QString &describe);

/// The version baked in: the release's from CI, else from `git describe`,
/// else `0.0.0+dev`.
QString version();

} // namespace ghostrun
