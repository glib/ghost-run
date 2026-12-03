#pragma once

// Import's settings (was crates/ingest/src/settings.rs): where originals come
// from and go, saved as the same TOML the Rust app writes.

#include "base/error.h"
#include "base/json.h"

#include <QByteArray>
#include <QString>
#include <cstdint>
#include <optional>

namespace ghostrun::ingest {

struct Destination {
    QString path;
    /// Stable filesystem type, mount source, and filesystem root. Never mount options/credentials.
    QString expectedMount;
    bool shared = false;

    /// The folder at `path` as a destination: local storage, or (always, with
    /// `requireCifs`) an OS-mounted CIFS share.
    static Result<Destination> select(const QString &path, bool requireCifs);
    bool operator==(const Destination &) const = default;
};

enum class Workflow : std::uint8_t { Ingest, Convert };

struct Settings {
    std::uint32_t version = 1;
    QString source;
    std::optional<Destination> archive;
    std::optional<Destination> editing;
    bool highContrast = false;
    double textScale = 1.0;
    Workflow workflow = Workflow::Ingest;

    /// The saved settings, or the defaults when there are none.
    static Result<Settings> load();
    Result<void> save() const;
    /// `toml::to_string_pretty`'s text, byte for byte.
    [[nodiscard]] QByteArray toToml() const;
    static Result<Settings> fromToml(const QByteArray &text);
};

Json toJson(const Settings &settings);
Result<Settings> settingsFromJson(const Json &json);

/// Import's settings: `~/.config/ghost-run/import` (beside the app's own
/// `settings.toml`, which is a different file).
QString configDir();
/// Import's job journal and lock: `~/.local/share/ghost-run/import`.
QString dataDir();

/// Moves settings and the journal from where the separate resolve-ingest app
/// kept them (`.../resolve-ingest`), once: only when the old folder exists and
/// the new one doesn't. Call before anything opens either folder.
Result<void> moveFromResolveIngest();
/// Moves `from` to `to` unless `to` exists (a rename, else a copy).
Result<void> moveDir(const QString &from, const QString &to);
Result<void> copyDir(const QString &from, const QString &to);

} // namespace ghostrun::ingest
