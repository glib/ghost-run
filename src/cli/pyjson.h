#pragma once

#include "timer/value.h"

namespace ghostrun::cli {

/// JSON as Python's `json.dumps(value, indent=2, sort_keys=True)` printed
/// it (non-ASCII escaped, floats as `repr`).
QString pythonJson(const timer::Value &value);

} // namespace ghostrun::cli
