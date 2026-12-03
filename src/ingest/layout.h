#pragma once

// Where an import puts each file (was crates/ingest/src/layout.rs):
// `<YYYY>/<YYYY-MM-DD>/<name as the camera wrote it>` under the archive (and
// the same path plus `.mov` under the editing destination), the day by the
// camera's clock. A name already taken that day, ignoring case (SMB shares
// fold case), goes in a numbered folder (`2/`, `3/`…); a sidecar goes wherever
// its video goes. Nothing is renamed or overwritten. Batches made before this
// layout used `<UTC date>/<batch id>/originals/<escaped path>` and are still
// read. See `docs/decisions/0005-workspaces-and-hydrated-footage.md`.

#include "ingest/model.h"

#include <QDate>
#include <functional>

namespace ghostrun::ingest::layout {

/// The day a file was recorded, by the camera's clock: from its name or its
/// embedded date (cameras write their own clock there); a file with neither
/// goes by its modification time on this machine's clock.
QDate day(const Candidate &c);

/// The file name as the camera wrote it, with only what SMB can't store
/// escaped as `~hh` (and `~` itself, so it reads back): `\ : * ? " < > |`,
/// control characters, and a trailing space or dot.
Result<QString> smbName(const QString &name);

/// Archive paths for the selected files, in their order. `taken` says whether
/// a path (relative to the archive) is already used there or, as an editing
/// copy, under the editing destination.
Result<QStringList> archivePaths(const std::vector<Candidate> &all,
    const std::vector<const Candidate *> &selected,
    const std::function<Result<bool>(const QString &)> &taken);

/// The editing copy for an archived original: the same path with `.mov`
/// added; for a batch made before this layout, its `clips/` twin.
Result<QString> editingPath(const QString &archivePath);

} // namespace ghostrun::ingest::layout
