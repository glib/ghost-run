#pragma once

// Sending to Resolve (was in crates/app/src/output_page.rs): rendered runs
// added over their clips on the open timeline, or made into a new project
// back to back (and recorded as a video), and a catalog video built as a
// project with its cards, captions and overlays. NAS clips without a local
// copy are copied down (with a proxy) first. Each blocks on the bridge:
// the jobs drawer runs them off the UI thread.

#include "app/resolvebridge.h"
#include "library/store.h"

#include <QString>
#include <optional>
#include <vector>

namespace ghostrun::app::resolve {

/// A run whose overlay is rendered: its clip and the overlay.
struct Finished {
    QString runId;
    QString clip;
    QString overlay;
};

/// The file Resolve should use for `clip`, and its proxy if it has one
/// ready: a NAS clip without a local copy is copied here (and given a proxy)
/// first; a clip the Library doesn't know is used as it is.
Result<std::pair<QString, std::optional<QString>>> ensureLocal(
    library::Library &library, const std::vector<library::Clip> &clips, const QString &clip);
/// Puts each overlay above its clip on the open timeline.
Result<QString> addOverlays(const Bridge &bridge, const std::vector<Finished> &items);
/// A new project named `name` with the runs back to back, recorded as a video.
Result<QString> createProject(const Bridge &bridge, const QString &name, const std::vector<Finished> &items);
/// Builds catalog video `id` as a project: cards, clips, overlays where its
/// runs are, captions; then records its project and what it used.
Result<QString> createVideo(const Bridge &bridge, std::int64_t id, const std::optional<QString> &runDatabase,
    const std::optional<QString> &brandKit);

} // namespace ghostrun::app::resolve
