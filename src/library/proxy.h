#pragma once

// Proxies (was crates/library/src/proxy.rs): where they go and checking one
// matches its clip. Making them comes with the media work (step 7).

#include "base/error.h"
#include "library/footage.h"
#include "library/probe.h"

#include <QString>
#include <optional>
#include <utility>

namespace ghostrun::library {
struct Clip;
}

namespace ghostrun::library::proxy {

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

} // namespace ghostrun::library::proxy
