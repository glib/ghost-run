#pragma once

// Proxies (was crates/library/src/proxy.rs): a ProRes 422 Proxy copy of
// each clip about 540 lines tall, in a `Proxy` folder beside it, frame for
// frame and timecode for timecode the clip. A NAS clip's goes beside where
// its local copy goes, and the NAS keeps one of each in
// `<footage root>/.ghost-run/proxies/` (decision 0009).

#include "base/error.h"
#include "library/footage.h"
#include "library/probe.h"
#include "library/scan.h"

#include <QSet>
#include <QString>
#include <functional>
#include <optional>
#include <utility>

namespace ghostrun::library {
struct Clip;
}

namespace ghostrun::library::preview {
enum class Got : std::uint8_t;
}

namespace ghostrun::library::proxy {

using Progress = std::function<void(double)>;

inline constexpr auto Folder = "Proxy";

/// `<clip folder>/Proxy/<clip name without its last extension>.mov`.
QString proxyPath(const QString &clip);
/// About 540 lines of the stored frame (the previews' size), or the clip's own size.
std::pair<std::uint32_t, std::uint32_t> proxySize(const MediaInfo &info);
/// The size proxies were before decision 0009: half the clip's.
std::pair<std::uint32_t, std::uint32_t> oldSize(const MediaInfo &info);
/// Checks `proxy` is a proxy of the clip described by `clip` (at `clipPath`).
Result<void> verify(const QString &clipPath, const MediaInfo &clip, const QString &proxy);
/// Where this machine keeps the clip's proxy: for an original on the NAS,
/// beside where its local copy goes, else beside the clip. None for a NAS
/// clip when there's no local folder.
std::optional<QString> localPath(const Roots &roots, const Clip &clip);
/// Whether `path` is inside a proxy folder or is one of our partial files.
bool isProxyOrPartial(const QString &path);

/// How many proxies to make at once, and the threads each ffmpeg gets.
struct Plan {
    std::size_t jobs = 1;
    std::size_t threads = 1;
    bool operator==(const Plan &) const = default;
};
/// The plan for `clips` clips up to `width × height` on this machine.
Plan plan(std::uint32_t width, std::uint32_t height, std::size_t clips);
/// Spreads `cores` over jobs of about four threads, as many as there are
/// clips, within half the `available` memory.
Plan planFor(std::uint32_t width, std::uint32_t height, std::size_t clips, std::size_t cores,
    std::optional<std::uint64_t> available);

/// Makes and checks the clip's proxy at `proxyPath`, through a hidden
/// partial file; `progress` gets 0.0–1.0.
Result<QString> make(
    const QString &clipPath, const MediaInfo &clip, const Cancel &cancel, const Progress &progress);
/// `make` with `threads` for each of ffmpeg's decoder, scaler and encoder (0: ffmpeg's choice).
Result<QString> makeWith(const QString &clipPath, const MediaInfo &clip, std::size_t threads,
    const Cancel &cancel, const Progress &progress);
/// `makeWith`, writing the proxy to `out`.
Result<QString> makeTo(const QString &clipPath, const MediaInfo &clip, const QString &out,
    std::size_t threads, const Cancel &cancel, const Progress &progress);

/// Where proxies are kept on the NAS, for every machine.
std::optional<QString> sharedDir(const Roots &roots);
/// The NAS's proxy of the clip (its original's path and size) in `dir`.
QString sharedPath(const QString &dir, const QString &clip, std::uint64_t size);
/// Its file name: the original's name and size.
QString sharedName(const QString &clip, std::uint64_t size);
/// The names of the proxies on the NAS, read in one go; empty when it isn't mounted.
QSet<QString> sharedNames(const Roots &roots);
/// The NAS's proxy of a NAS clip, if the NAS is mounted and has one.
std::optional<QString> onNas(const Roots &roots, const Clip &clip);
/// Puts this machine's proxy of a NAS clip on the NAS if it isn't there yet
/// (and is the small size); whether it copied one.
Result<bool> share(const Roots &roots, const Clip &clip);
/// The clip's proxy on this machine: the one it has, else a copy of the
/// NAS's, else one made now and shared.
Result<std::pair<QString, preview::Got>> ensure(const Roots &roots, const Clip &clip, std::size_t threads,
    const Cancel &cancel, const Progress &progress);
/// Makes the NAS's proxy of a NAS clip straight onto the NAS, leaving none here.
Result<QString> makeShared(const Roots &roots, const Clip &clip, std::size_t threads, const Cancel &cancel,
    const Progress &progress);
/// Rewrites `partial` with the clip's rotation flag (stream copy).
Result<void> setRotation(const QString &partial, const MediaInfo &clip);
/// Removes a stale partial left by a crash, if there is one.
void cleanPartial(const QString &clipPath);
/// Fails unless ffmpeg has the encoder proxies need.
Result<void> checkFfmpeg();

} // namespace ghostrun::library::proxy
