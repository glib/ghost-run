#pragma once

// What went wrong, in the user's terms (was crates/ingest/src/errors.rs).

#include "base/error.h"

#include <cstdint>

namespace ghostrun::ingest {

enum class Category : std::uint8_t {
    SourceChanged,
    DestinationUnavailable,
    PermissionDenied,
    InsufficientSpace,
    Conflict,
    ChecksumMismatch,
    MalformedMedia,
    MissingTool,
    Conversion,
    Verification,
    TransientIo,
};

/// What to do about it.
QString nextStep(Category category);
Category classify(const Error &error);

} // namespace ghostrun::ingest
