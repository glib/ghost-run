#pragma once

// TOML as the Rust app's `toml` crate writes it (toml_writer's string forms)
// and reads it (into the same JSON serde would deserialize from).

#include "base/error.h"
#include "base/json.h"

#include <QByteArray>
#include <QString>

namespace ghostrun {

/// toml_writer's choice of string form for `text` (`TomlStringBuilder::as_default`), with its escapes.
QByteArray tomlString(const QString &text);
/// A TOML document as JSON: tables as objects (in the file's order), arrays,
/// strings, integers, floats and booleans. Dates are read as text.
Result<Json> tomlToJson(const QByteArray &text);

} // namespace ghostrun
