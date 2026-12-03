#pragma once

// Sector and lap times from marker frames: seconds = frame delta / source fps.

#include "base/error.h"
#include "timer/models.h"

#include <optional>

namespace ghostrun::timer {

Result<TimingResult> computeTiming(const MarkerSnapshot &snapshot, const Course &course, double sourceFps);

/// `M:SS.mmm`, milliseconds rounded half to even; nothing if negative.
std::optional<QString> formatDuration(double seconds);
/// `+S.mmm` / `-S.mmm`; zero is `+0.000`.
QString formatDelta(double seconds);

} // namespace ghostrun::timer
