#pragma once

// Updates from Ghost Run's GitHub releases (was crates/library/src/update.rs,
// `docs/releasing.md`): each release carries one tarball built in the same
// Fedora as the distrobox the app runs in, and a `SHA256SUMS`. `check` asks
// GitHub for the latest release, `download` fetches and checks it and unpacks
// it into a staging folder, `tryRun` makes sure the new binary starts on
// this machine (a box on an older Fedora lacks the libraries it was built
// against), and `install` swaps it in beside the running one. A running
// binary can be replaced on Linux: the new one starts at the next launch.
//
// The requests carry nothing but the app's name and version.

#include "base/error.h"

#include <QString>
#include <QStringList>
#include <array>
#include <compare>
#include <cstdint>
#include <optional>

namespace ghostrun::library::update {

/// Where releases are asked for (`GHOST_RUN_UPDATES` replaces it, for tests
/// and trying it out).
inline constexpr const char *GithubApi = "https://api.github.com";
/// The repository releases come from.
inline constexpr const char *Repo = "glib/ghost-run";
/// The checksums asset.
inline constexpr const char *Sums = "SHA256SUMS";
/// The binaries a release replaces, in `bin/` of the tarball and beside the
/// running app.
inline constexpr std::array<const char *, 2> Binaries {"ghost-run", "rtimer"};
/// The launcher's icon, under `share/` of the tarball and the install prefix.
inline constexpr const char *Icon = "icons/hicolor/scalable/apps/io.github.glib.GhostRun.svg";

/// A semantic version, ordered as the `semver` crate orders them.
struct Version {
    std::uint64_t major = 0;
    std::uint64_t minor = 0;
    std::uint64_t patch = 0;
    /// Pre-release identifiers (`-rc.1`), and build metadata (`+4.gabc`).
    QStringList pre;
    QStringList build;

    /// `1.2.3`, `1.2.3-rc.1+4.gabc`; nothing if it isn't one.
    static std::optional<Version> parse(const QString &text);
    [[nodiscard]] QString toString() const;
    friend std::strong_ordering operator<=>(const Version &a, const Version &b);
    friend bool operator==(const Version &a, const Version &b) { return std::is_eq(a <=> b); }
};

struct Asset {
    QString name;
    QString url;
    bool operator==(const Asset &) const = default;
};

/// A release newer than this build.
struct Release {
    Version version;
    /// The release notes (Markdown, from the commits it holds).
    QString notes;
    /// The release's page.
    QString page;
    /// The tarball for this machine.
    Asset tarball;
    Asset sums;
    bool operator==(const Release &) const = default;
};

/// The tarball's name for `version` on this machine.
QString tarballName(const Version &version);
/// GitHub, or `GHOST_RUN_UPDATES`.
QString base();
/// This build's version (`ghostrun::version()`). Unparseable counts as
/// 0.0.0, so any release is newer.
Version parseVersion(const QString &text);
/// Whether `current` was built from a release (no `+N.gHASH` from
/// `git describe`): only those update without asking, so a build of your
/// own branch is never replaced behind your back.
bool isReleaseBuild(const Version &current);
/// The latest release, if it's newer than `current` and has a tarball for
/// this machine.
Result<std::optional<Release>> check(const QString &base, const Version &current);
/// Downloads `release`, checks it against its `SHA256SUMS` and unpacks it
/// into `<staging>/<version>/` (emptied first); returns that folder.
Result<QString> download(const Release &release, const Version &current, const QString &staging);
/// Runs the staged `ghost-run --version` and checks it says `version`: it
/// won't start if this machine lacks the libraries it was built against.
Result<void> tryRun(const QString &staged, const Version &version);
/// Release notes (`scripts/release.py`'s Markdown) as plain text for a
/// dialog: headings end in a colon, bullets are •, bold marks go.
QString plainNotes(const QString &markdown);
/// Where this binary was installed (`<prefix>/bin`), if it can be updated
/// there: not a build under a Cargo `target` folder, and a folder we can write.
std::optional<QString> installDir(const QString &exe);
/// Puts the staged binaries into `bin` (each written beside its old one,
/// then renamed over it, so a failure leaves the old one whole) and the icon
/// into `bin/../share`. The launcher is left alone: `make install` wrote it
/// for this machine's box.
Result<void> install(const QString &staged, const QString &bin);

} // namespace ghostrun::library::update
