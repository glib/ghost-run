#pragma once

// The Inbox page's logic with no widgets (was crates/app/src/import_page.rs):
// which of a card's clips are on the NAS already, what an import of the
// ticked ones takes, the clips by recording day, how far each has got, and
// what happened in a sentence or two.

#include "ingest/cards.h"
#include "ingest/jobs.h"
#include "ingest/model.h"

#include <QDate>
#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QString>
#include <functional>
#include <optional>
#include <vector>

namespace ghostrun::app::importpage {

/// What the page's worker is doing.
enum class Busy : std::uint8_t { No, Scanning, Importing };

/// How a status reads: plain, done, needs a look, or failed.
enum class Tone : std::uint8_t { Plain, Good, Warning, Bad };

/// How far a clip's current step has got.
struct Progress {
    QString stage;
    std::uint64_t bytes = 0;
    std::uint64_t total = 0;
    /// When this step was first seen, and its bytes then (for the speed).
    QElapsedTimer began;
    std::uint64_t first = 0;
};

/// What happened to the local copies after an import (`settleBatch`).
struct Settle {
    std::size_t kept = 0;
    std::size_t removed = 0;
    std::uint64_t freed = 0;
    /// Clip name and why, for the ones whose preview or proxy failed, or
    /// whose copy couldn't be removed.
    std::vector<std::pair<QString, QString>> failed;
    /// Originals verified on the NAS by the batch, for the Library.
    QStringList originals;
};

struct State {
    std::vector<ingest::cards::Card> cards;
    /// What is listed: a card's mount point or a folder.
    std::optional<QString> source;
    std::vector<ingest::Candidate> candidates;
    /// Card path (relative) → the original on the NAS.
    QHash<QString, QString> imported;
    QSet<QString> ticked;
    /// Clips whose local copy stays after the import, to edit now.
    QSet<QString> keep;
    /// Keep every ticked clip's local copy.
    bool keepAll = false;
    /// Relative path → thumbnail PNG.
    QHash<QString, QString> thumbs;
    std::optional<ingest::Batch> batch;
    QHash<std::size_t, Progress> progress;
    Busy busy = Busy::No;
    /// Shown above the list: what happened.
    std::optional<std::pair<QString, Tone>> result;

    /// The ticked clips whose local copies are kept.
    [[nodiscard]] QSet<QString> kept() const;
    [[nodiscard]] bool idle() const { return busy == Busy::No; }
};

/// Card paths already verified on the NAS, matched to the import journal by
/// path on the card, size and modification time, while the original is
/// still there.
QHash<QString, QString> imported(const std::vector<ingest::Candidate> &candidates,
    const std::vector<ingest::Archived> &archived, const std::function<bool(const QString &)> &exists);
/// The clips listed: videos that get an editing copy (not sidecars, not
/// other files).
std::vector<const ingest::Candidate *> clips(const std::vector<ingest::Candidate> &candidates);
/// The candidates for an import: each ticked clip and its sidecars.
std::vector<ingest::Candidate> selection(
    const std::vector<ingest::Candidate> &candidates, const QSet<QString> &ticked);
/// The clips by recording day, oldest first.
std::vector<std::pair<QDate, std::vector<const ingest::Candidate *>>> byDay(
    const std::vector<ingest::Candidate> &candidates);

/// "Wed 26 Aug 2026 · 3 clips · 1.2 GB · 1 already on the NAS".
QString dayHeading(const QDate &day, const std::vector<const ingest::Candidate *> &clips,
    const QHash<QString, QString> &imported);
/// "18:42 · 1:05 · 640 MB".
QString clipDetail(const ingest::Candidate &clip);
/// How far a clip in the batch has got.
std::pair<QString, Tone> itemStatus(const ingest::Item &item, const Progress *progress);
/// What happened, in a sentence or two.
std::pair<QString, Tone> resultText(const ingest::Batch &batch, const Settle &settled);
/// The NAS folder of the batch's first original.
std::optional<QString> nasFolder(const ingest::Batch &batch);
/// The footer while a batch runs: "Importing · 2 of 5 done · 80 MB/s".
QString importingText(const ingest::Batch &batch, const QHash<std::size_t, Progress> &progress);
/// The footer otherwise: "12 clips · 3 already on the NAS · 9 ticked (8 GB)".
QString summaryText(const State &state);
/// "Import", "Import 1 clip", "Import 4 clips".
QString importLabel(std::size_t ticked);
/// Takes in a pipeline event; true if something shown changed.
bool apply(State &state, const ingest::Event &event);
/// Takes in a finished batch: what's verified now counts as on the NAS, and
/// finished clips are unticked.
void finished(State &state, ingest::Batch batch, const Settle &settled);
QString firstLine(const QString &text);

} // namespace ghostrun::app::importpage
