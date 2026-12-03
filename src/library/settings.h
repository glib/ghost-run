#pragma once

// The app's own settings, in `$XDG_CONFIG_HOME/ghost-run/settings.toml`
// (was crates/library/src/settings.rs), as the same TOML the Rust app writes.
// (The Import page keeps its own in `ghost-run/import`.)

#include "base/error.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <optional>

namespace ghostrun::library {

/// Dark or light colours.
enum class Appearance : std::uint8_t { Dark, Light, System };

/// What the app does about new releases.
enum class UpdatePolicy : std::uint8_t {
    /// Say a release is out and install it when asked.
    Ask,
    /// Install releases in the background; a restart starts the new one.
    Automatic,
    /// Don't ask GitHub at all.
    Off,
};

/// What an overlay compares the run with.
enum class Comparison : std::uint8_t {
    /// The course's best lap before this run.
    BestLap,
    /// The fastest of each sector before this run, added up.
    Optimal,
};

/// The main window's size, restored on the next start.
struct WindowSize {
    std::int32_t width = 0;
    std::int32_t height = 0;
    bool maximized = false;
    bool operator==(const WindowSize &) const = default;
};

/// The default for `AppSettings::localCopiesGb`.
inline constexpr std::uint32_t LocalCopiesGb = 50;

struct AppSettings {
    /// Folders the Library lists clips from (searched recursively).
    QStringList footageFolders;
    /// The run database (`timer_db.yaml`).
    std::optional<QString> runDatabase;
    /// A Resolve project (`.drp`) new projects start from.
    std::optional<QString> resolveTemplate;
    /// Where overlays are rendered; none: an `Overlays` folder beside each clip.
    std::optional<QString> overlayFolder;
    Comparison comparison = Comparison::BestLap;
    /// Overlays show the live gap to the comparison ("the ghost").
    bool ghost = false;
    /// The Distrobox DaVinci Resolve is installed in (default `davincibox`).
    std::optional<QString> resolveContainer;
    /// Resolve's project database on the shared catalog's server.
    std::optional<QString> resolveDatabase;
    /// Past this many GB of local copies of NAS clips, the Library suggests removing some.
    std::optional<std::uint32_t> localCopiesGb;
    /// A folder of video kinds (`*.toml`) replacing or adding to the built-in ones.
    std::optional<QString> kindsFolder;
    /// A brand kit's `brand.toml`.
    std::optional<QString> brandKit;
    /// Make missing previews in the background; none: unless this machine has a battery.
    std::optional<bool> previewsInBackground;
    UpdatePolicy updates = UpdatePolicy::Ask;
    Appearance appearance = Appearance::Dark;
    std::optional<WindowSize> window;
    /// Text size over the desktop's (1.0 to 2.0); none: the Import settings' old one.
    std::optional<double> textScale;
    /// Plainer, stronger text and borders; none: the Import settings' old one.
    std::optional<bool> highContrast;

    bool operator==(const AppSettings &) const = default;

    /// Whether this machine makes missing previews in the background: as
    /// set, else on a machine without a battery (a desktop).
    [[nodiscard]] bool backgroundPreviews() const;
    /// `localCopiesGb` in bytes, with its default.
    [[nodiscard]] std::uint64_t localCopiesLimit() const;

    static QString path();
    static Result<AppSettings> load();
    [[nodiscard]] Result<void> save() const;
    /// A missing file gives the defaults.
    static Result<AppSettings> loadFrom(const QString &path);
    /// Written to a temporary file and renamed, so a crash can't leave half a file.
    [[nodiscard]] Result<void> saveTo(const QString &path) const;

    /// `toml::to_string_pretty`'s text, byte for byte.
    [[nodiscard]] QByteArray toToml() const;
    /// serde's reading: unknown keys ignored, missing ones the defaults.
    static Result<AppSettings> fromToml(const QByteArray &text);
};

/// `$XDG_CONFIG_HOME/ghost-run` (default `~/.config/ghost-run`).
QString configDir();
/// `$XDG_DATA_HOME/ghost-run` (default `~/.local/share/ghost-run`).
QString dataDir();

} // namespace ghostrun::library
