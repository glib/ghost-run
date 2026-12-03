#pragma once

// Local copies of NAS clips (was crates/library/src/hydrate.rs, decision
// 0005): hydrate pulls an original down as an editing copy (the video as it
// is, the audio as 24-bit PCM, in a MOV) at its fixed local path, and its
// proxy is fetched or made beside it; `proxiesHere` brings only the proxies
// (decision 0009). Dehydrate removes the copy and its proxy, only while the
// original is on the NAS.

#include "base/error.h"
#include "library/footage.h"
#include "library/scan.h"

#include <QString>
#include <QStringList>
#include <functional>
#include <vector>

namespace ghostrun::library {
class Library;
struct Clip;
} // namespace ghostrun::library

namespace ghostrun::library::hydrate {

using Status = std::function<void(const QString &, double)>;

/// Makes `clip`'s local copy (an original on the NAS) if it has none; its path.
Result<QString> hydrate(
    const Clip &clip, const Roots &roots, const Cancel &cancel, const std::function<void(double)> &progress);
/// Removes `clip`'s local copy and its proxy once the original is checked to
/// be on the NAS now; the bytes freed.
Result<std::uint64_t> dehydrate(const Clip &clip, const Roots &roots);

/// What `removeLocalCopies` did.
struct Removed {
    std::size_t removed = 0;
    std::uint64_t freed = 0;
    /// Each clip not removed, and why.
    QStringList failed;
    [[nodiscard]] QString text() const;
};
/// Bytes as GB with one decimal, or MB under 1 GB.
QString sizeText(std::uint64_t bytes);
/// Dehydrates each clip, saving where it is now in the catalog.
Removed removeLocalCopies(Library &library, const std::vector<Clip> &clips, const Roots &roots);

/// What `copyHere` and `proxiesHere` did.
struct Copied {
    std::size_t copied = 0;
    /// Only proxies were brought.
    bool proxies = false;
    QStringList failed;
    /// Stopped before the end.
    bool stopped = false;
    [[nodiscard]] QString text() const;
};
/// Hydrates each clip and makes its proxy if it has none.
Copied copyHere(Library &library, const std::vector<Clip> &clips, const Roots &roots, const Cancel &cancel,
    const Status &status);
/// Brings each clip's proxy here without its local copy.
Copied proxiesHere(Library &library, const std::vector<Clip> &clips, const Roots &roots, const Cancel &cancel,
    const Status &status);

/// What `settle` did with a newly imported clip's local copy: kept (with its
/// proxy made), or removed, freeing `freed` bytes.
struct Settled {
    bool kept = true;
    std::uint64_t freed = 0;
    bool operator==(const Settled &) const = default;
};
/// After an import: makes the preview and proxy of a clip just verified on
/// the NAS from its local copy and shares both, then keeps or removes the copy.
Result<Settled> settle(const Clip &clip, const Roots &roots, bool keep, const Cancel &cancel,
    const std::function<void(const QString &, double)> &progress);
/// The bytes the local copies of NAS clips take, proxies included.
std::uint64_t localBytes(const std::vector<Clip> &clips, const Roots &roots);

} // namespace ghostrun::library::hydrate
