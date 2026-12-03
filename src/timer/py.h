#pragma once

// Python-compatible conversions, as the retired Python tool made them: the
// database's fields are coerced with str()/int()/float()/bool(), errors show
// repr(), and timings round half to even (Python's round()).

#include "timer/value.h"

#include <QString>
#include <cstdint>
#include <optional>

namespace ghostrun::timer::py {

/// `str(value)` for scalars; nothing for sequences and mappings.
std::optional<QString> toStr(const Value &value);
/// `int(value)`: floats truncated, strings parsed (spaces and `_` allowed).
std::optional<std::int64_t> toInt(const Value &value);
/// `float(value)`.
std::optional<double> toFloat(const Value &value);
/// `bool(value)`.
bool truthy(const Value &value);
/// `repr(value)`, for messages; a missing value is `None`.
QString repr(const Value *value);
/// The shortest digits that read back as `f`, with `.0` when there'd be no
/// point (Rust's `{:?}`, which the Rust code printed): `1e16`, `9.999e-5`.
QString floatRepr(double f);
/// `json.dumps(s)`: non-ASCII as `\uXXXX`.
QString jsonString(const QString &s);
/// `round(x)` to an integer: halves to the even neighbour.
std::int64_t roundHalfEven(double x);

} // namespace ghostrun::timer::py
