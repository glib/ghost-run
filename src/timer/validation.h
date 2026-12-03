#pragma once

// Database consistency checks (`validate-db`); messages and their order are
// the Python tool's.

#include <QStringList>

namespace ghostrun::timer {

struct TimerDatabase;

QStringList validateDatabase(const TimerDatabase &database);

} // namespace ghostrun::timer
