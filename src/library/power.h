#pragma once

// Whether this machine runs on a battery (was crates/library/src/power.rs),
// from `/sys/class/power_supply`: a laptop makes previews only when they're
// needed, and background work pauses while it's unplugged.

#include <QString>

namespace ghostrun::library::power {

/// Whether the machine has a battery (a laptop).
bool hasBattery();
/// Whether it's running on its battery now.
bool onBattery();
/// The same, for supplies listed in `root`.
bool hasBatteryIn(const QString &root);
bool onBatteryIn(const QString &root);

} // namespace ghostrun::library::power
