#pragma once

// The Inbox's work off the UI thread (was the worker in
// crates/app/src/import_page.rs): reading a card or folder, and running an
// import through `ingest::pipeline`. After the copies (decision 0005) each new
// clip's preview is made from its local copy, then the copy is kept (with a
// proxy) if asked, else removed now that its original is verified on the
// NAS. The page runs these on an `app::Runner`; the journal is opened only
// while an import runs, since it allows one user at a time.

#include "app/importstate.h"
#include "base/error.h"
#include "ingest/model.h"
#include "ingest/settings.h"
#include "library/footage.h"
#include "library/store.h"

#include <functional>
#include <optional>

namespace ghostrun::app::importpage {

/// A card or folder read.
struct Scanned {
    QString source;
    std::vector<ingest::Candidate> candidates;
    /// Relative path → the original on the NAS, for those imported already.
    QHash<QString, QString> imported;
};
/// Lists `source`'s files; `progress` gets how many so far (now and then).
Result<Scanned> scan(
    const QString &source, const ingest::Cancel &cancel, const std::function<void(std::size_t)> &progress);

/// After the copies: clip `done` of `total`, its step ("preview" or
/// "proxy") and how far.
using Settling
    = std::function<void(std::size_t done, std::size_t total, const QString &step, double fraction)>;

/// A batch run and its local copies settled.
struct Imported {
    ingest::Batch batch;
    Settle settled;
};
/// Plans and runs an import of `candidates` (the selection set), keeping the
/// local copies of `keep` (relative paths). `started` gets the batch once
/// it's planned and journaled.
Result<Imported> importBatch(const ingest::Settings &settings,
    const std::vector<ingest::Candidate> &candidates, const QSet<QString> &keep, const ingest::Cancel &cancel,
    const ingest::Events &events, const std::function<void(const ingest::Batch &)> &started,
    const Settling &settling);
/// Runs a stopped or failed batch again.
Result<Imported> retry(const QString &id, const QSet<QString> &keep, const ingest::Cancel &cancel,
    const ingest::Events &events, const std::function<void(const ingest::Batch &)> &started,
    const Settling &settling);

/// The Library's clip for an item whose original is verified on the NAS and
/// whose local copy was made and verified: none for anything else.
std::optional<library::Clip> importedClip(const ingest::Item &item, const library::Roots &roots);
/// Makes each new clip's preview and keeps or removes its local copy.
/// Failures are noted and leave the copy in place; nothing here fails the
/// import.
Settle settleBatch(const ingest::Batch &batch, const library::Roots &roots, const QSet<QString> &keep,
    const ingest::Cancel &cancel, const Settling &settling);

} // namespace ghostrun::app::importpage
