#include "app/importworker.h"

#include "ingest/discovery.h"
#include "ingest/jobs.h"
#include "ingest/pipeline.h"
#include "library/hydrate.h"
#include "library/probe.h"

#include <QElapsedTimer>
#include <QFileInfo>

namespace ghostrun::app::importpage {

namespace {

/// Progress at most every 200 ms.
class Throttle {
public:
    Throttle() { m_last.start(); }
    bool due()
    {
        if (m_last.elapsed() <= 200) {
            return false;
        }
        m_last.restart();
        return true;
    }

private:
    QElapsedTimer m_last;
};

/// Runs `batch` and settles its copies.
Result<Imported> runAndSettle(ingest::Batch batch, const QSet<QString> &keep, const ingest::Cancel &cancel,
    const ingest::Events &events, const std::function<void(const ingest::Batch &)> &started,
    const Settling &settling)
{
    {
        GR_LET(jobs, ingest::Jobs::open(ingest::dataDir()));
        GR_TRY(jobs.save(batch));
        started(batch);
        GR_TRY(ingest::pipeline::run(jobs, batch, std::nullopt, cancel, events));
        // The journal is closed here, for History elsewhere.
    }
    const auto roots = library::Roots::fromImport(batch.settings);
    Settle settled = settleBatch(batch, roots, keep, cancel, settling);
    return Imported {std::move(batch), std::move(settled)};
}

} // namespace

Result<Scanned> scan(
    const QString &source, const ingest::Cancel &cancel, const std::function<void(std::size_t)> &progress)
{
    Throttle throttle;
    const auto found = [&](std::size_t n, const QString &) {
        if (throttle.due()) {
            progress(n);
        }
    };
    GR_LET(candidates, ingest::discovery::scanWithProgress(source, cancel, false, found));
    const auto archived = ingest::archived(ingest::dataDir()).value_or(std::vector<ingest::Archived> {});
    auto onNas = imported(candidates, archived, [](const QString &p) { return QFileInfo::exists(p); });
    return Scanned {source, std::move(candidates), std::move(onNas)};
}

Result<Imported> importBatch(const ingest::Settings &settings,
    const std::vector<ingest::Candidate> &candidates, const QSet<QString> &keep, const ingest::Cancel &cancel,
    const ingest::Events &events, const std::function<void(const ingest::Batch &)> &started,
    const Settling &settling)
{
    GR_LET(batch, ingest::pipeline::plan(settings, candidates, cancel));
    return runAndSettle(std::move(batch), keep, cancel, events, started, settling);
}

Result<Imported> retry(const QString &id, const QSet<QString> &keep, const ingest::Cancel &cancel,
    const ingest::Events &events, const std::function<void(const ingest::Batch &)> &started,
    const Settling &settling)
{
    ingest::Batch batch;
    {
        GR_LET(jobs, ingest::Jobs::open(ingest::dataDir()));
        GR_LET(loaded, jobs.load(id));
        batch = std::move(loaded);
    }
    return runAndSettle(std::move(batch), keep, cancel, events, started, settling);
}

std::optional<library::Clip> importedClip(const ingest::Item &item, const library::Roots &roots)
{
    if (!(item.source.editing && !item.error && item.archive == ingest::Stage::Verified
            && item.editing == ingest::Stage::Verified)
        || !roots.nas) {
        return std::nullopt;
    }
    const QString path = *roots.nas + QLatin1Char('/') + item.archivePath;
    const auto local = roots.localCopy(path);
    if (!local || !QFileInfo(*local).isFile()) {
        return std::nullopt;
    }
    auto info = library::probe::probe(*local);
    if (!info) {
        return std::nullopt;
    }
    library::Clip clip;
    clip.path = path;
    clip.size = item.source.identity.size;
    clip.info = std::move(*info);
    clip.local = *local;
    return clip;
}

Settle settleBatch(const ingest::Batch &batch, const library::Roots &roots, const QSet<QString> &keep,
    const ingest::Cancel &cancel, const Settling &settling)
{
    Settle out;
    if (batch.settings.archive) {
        for (const ingest::Item &i : batch.items) {
            if (i.source.editing && i.archive == ingest::Stage::Verified) {
                out.originals << batch.settings.archive->path + QLatin1Char('/') + i.archivePath;
            }
        }
    }
    std::vector<std::pair<library::Clip, bool>> clips;
    for (const ingest::Item &i : batch.items) {
        if (auto clip = importedClip(i, roots)) {
            clips.emplace_back(std::move(*clip), keep.contains(i.source.relative));
        }
    }
    const std::size_t total = clips.size();
    for (std::size_t done = 0; done < total; ++done) {
        if (cancel.requested()) {
            break;
        }
        const auto &[clip, kept] = clips[done];
        Throttle throttle;
        auto result
            = library::hydrate::settle(clip, roots, kept, cancel, [&](const QString &step, double fraction) {
                  if (throttle.due()) {
                      settling(done, total, step, fraction);
                  }
              });
        if (!result) {
            out.failed.emplace_back(clip.name(), result.error().message);
        } else if (result->kept) {
            ++out.kept;
        } else {
            ++out.removed;
            out.freed += result->freed;
        }
    }
    return out;
}

} // namespace ghostrun::app::importpage
