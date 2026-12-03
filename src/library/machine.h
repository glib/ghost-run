#pragma once

// This machine's name (was crates/library/src/machine.rs), for what belongs
// to one machine: clips outside the NAS footage root in a shared catalog,
// and the names of catalog backups.

#include <QString>

namespace ghostrun::library::machine {

/// The host name, lower-cased, with anything but letters, digits, `-` and
/// `_` made `-` (`GHOST_RUN_MACHINE` overrides it, for tests).
QString name();
/// The host name as the system gives it.
QString hostName();
/// `raw` made safe in file names: "Bazzite.local" → "bazzite-local".
QString clean(const QString &raw);

} // namespace ghostrun::library::machine
