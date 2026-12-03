#include "app/libraryworker.h"

#include "app/librarystate.h"
#include "app/resolveprojects.h"
#include "ingest/jobs.h"
#include "ingest/paths.h"
#include "ingest/storage.h"
#include "library/catalog_backup.h"
#include "library/hydrate.h"
#include "library/power.h"
#include "library/preview.h"
#include "library/proxy.h"
#include "library/scan.h"
#include "library/settings.h"
#include "library/shared.h"

#include <QDate>
#include <QFileInfo>
#include <QtDebug>
#include <algorithm>
#include <numeric>

namespace ghostrun::app::librarypage {

using ingest::Cancel;
using library::Clip;
using library::Library;
using library::ProxyState;
using library::Roots;

Worker::Worker(std::function<void(Reply)> reply)
    : m_reply(std::move(reply))
    , m_thread([this](const std::stop_token &stop) { run(stop); })
{
}

Worker::~Worker()
{
    {
        const std::scoped_lock lock(m_mutex);
        if (m_running) {
            m_running->request();
        }
        for (auto &queued : m_queue) {
            queued.second.request();
        }
    }
    m_thread.request_stop();
    m_wake.notify_all();
    // The jthread joins here.
}

void Worker::send(Command command, Cancel cancel)
{
    {
        const std::scoped_lock lock(m_mutex);
        m_queue.emplace_back(std::move(command), std::move(cancel));
    }
    m_wake.notify_all();
}

namespace {

QString libraryPath()
{
    return ingest::paths::join(library::dataDir(), QStringLiteral("library.sqlite3"));
}

/// Brings this machine's copy of a shared catalog up to date (was
/// `catalog_ui::refresh_copy_quietly`), and keeps a connection that worked
/// on the NAS.
void refreshCopyQuietly()
{
    const auto cfg = library::shared::Config::load();
    if (!cfg || !*cfg) {
        return;
    }
    if (const auto r = library::shared::refreshCopy(**cfg, libraryPath(), false); !r) {
        qWarning().noquote() << "Shared catalog: this machine's copy wasn't refreshed:" << r.error().message;
        return;
    }
    const auto settings = ingest::Settings::load();
    if (settings && settings->archive) {
        if (const auto saved = library::shared::saveOnNas(**cfg, settings->archive->path); !saved) {
            qWarning().noquote() << "Shared catalog: the connection wasn't saved on the NAS:"
                                 << saved.error().message;
        }
    }
}

void sendClips(Library &library, const std::function<void(Reply)> &reply)
{
    if (auto clips = library.clips()) {
        reply(ClipsReply {std::move(*clips), library::proxy::sharedNames(roots())});
    }
}

/// Makes the queued proxies, several at once (`proxy::plan`), recording each
/// in the library as it finishes. Returns how many were made and failed.
std::pair<std::size_t, std::size_t> makeProxies(Library &library, std::vector<Clip> queue, const Roots &roots,
    const Cancel &cancel, const std::function<void(Reply)> &reply)
{
    const std::size_t total = queue.size();
    std::uint32_t w = 3840;
    std::uint32_t h = 2160;
    std::uint64_t most = 0;
    for (const Clip &c : queue) {
        if (c.info && std::uint64_t {c.info->width} * c.info->height > most) {
            most = std::uint64_t {c.info->width} * c.info->height;
            w = c.info->width;
            h = c.info->height;
        }
    }
    const library::proxy::Plan plan = library::proxy::plan(w, h, total);
    std::mutex lock;
    std::deque<std::pair<std::size_t, Clip>> waiting;
    for (std::size_t i = 0; i < total; ++i) {
        waiting.emplace_back(i, std::move(queue[i]));
    }
    // Each clip's progress, 0–1, for the overall bar.
    std::vector<double> progress(total, 0.0);
    std::size_t finished = 0;
    std::deque<std::pair<QString, ProxyState>> results;
    std::condition_variable resultReady;
    std::size_t running = plan.jobs;
    const auto report = [&] {
        // Called with `lock` held.
        const double fraction = std::accumulate(progress.begin(), progress.end(), 0.0)
            / static_cast<double>(std::max<std::size_t>(total, 1));
        const QString atOnce = plan.jobs > 1 ? QStringLiteral(", %1 at a time").arg(plan.jobs) : QString();
        reply(StatusReply {
            QStringLiteral("Making proxies: %1 of %2 done%3").arg(finished).arg(total).arg(atOnce),
            fraction});
    };
    std::vector<std::jthread> threads;
    threads.reserve(plan.jobs);
    for (std::size_t j = 0; j < plan.jobs; ++j) {
        threads.emplace_back([&] {
            for (;;) {
                std::pair<std::size_t, Clip> job;
                {
                    const std::scoped_lock l(lock);
                    if (cancel.requested() || waiting.empty()) {
                        break;
                    }
                    job = std::move(waiting.front());
                    waiting.pop_front();
                }
                const auto &[i, clip] = job;
                reply(MakingReply {clip.path});
                // A NAS clip's: the NAS's if it has one, else made (and
                // shared), beside where its local copy goes.
                const auto result = library::proxy::ensure(roots, clip, plan.threads, cancel, [&](double f) {
                    const std::scoped_lock l(lock);
                    progress[i] = f;
                    report();
                });
                if (!result && cancel.requested()) {
                    reply(MadeReply {clip.path});
                    break;
                }
                const ProxyState state
                    = result ? ProxyState::ready(result->first) : ProxyState::failed(result.error().message);
                const std::scoped_lock l(lock);
                progress[i] = 1.0;
                ++finished;
                report();
                results.emplace_back(clip.path, state);
                resultReady.notify_all();
            }
            const std::scoped_lock l(lock);
            --running;
            resultReady.notify_all();
        });
    }
    // The library is this thread's: record results here as they come.
    std::size_t made = 0;
    std::size_t failed = 0;
    for (;;) {
        std::pair<QString, ProxyState> result;
        {
            std::unique_lock l(lock);
            resultReady.wait(l, [&] { return !results.empty() || running == 0; });
            if (results.empty()) {
                break;
            }
            result = std::move(results.front());
            results.pop_front();
        }
        if (result.second.kind == ProxyState::Kind::Ready) {
            ++made;
        } else {
            ++failed;
        }
        (void)library.setProxy(result.first, result.second);
        reply(MadeReply {result.first});
        sendClips(library, reply);
    }
    return {made, failed};
}

/// What `pool` did.
struct Pooled {
    std::vector<std::pair<QString, QString>> made;
    QStringList failed;
    bool paused = false;

    [[nodiscard]] bool empty() const { return made.empty() && failed.isEmpty() && !paused; }

    [[nodiscard]] QString text(const QString &one, const QString &many) const
    {
        QString text = QStringLiteral(" Made %1 %2.").arg(made.size()).arg(plural(made.size(), one, many));
        if (!failed.isEmpty()) {
            text += QStringLiteral(" %1 failed (%2).").arg(failed.size()).arg(failed.first());
        }
        if (paused) {
            text
                += QStringLiteral(" Paused while on battery: the rest are made after a scan on mains power.");
        }
        return text;
    }
};

using Make = std::function<Result<QString>(const Clip &, std::size_t, const std::function<void(double)> &)>;

/// Runs `make` on each clip of `queue`, a few at a time, stopping while on
/// battery; each made file is returned with its clip's path.
Pooled pool(std::vector<Clip> queue, const QString &what, const Cancel &cancel,
    const std::function<void(Reply)> &reply, const Make &make)
{
    Pooled out;
    if (queue.empty()) {
        return out;
    }
    const std::size_t total = queue.size();
    const std::size_t cores = std::max(1U, std::thread::hardware_concurrency());
    // Decoding 4K is the slow part; a few at once keeps the cores busy
    // without the NAS becoming the limit.
    const std::size_t jobs = std::min(std::clamp<std::size_t>(cores / 8, 1, 4), total);
    const std::size_t threads = std::max<std::size_t>(cores / jobs, 1);
    std::mutex lock;
    std::deque<std::pair<std::size_t, Clip>> waiting;
    for (std::size_t i = 0; i < total; ++i) {
        waiting.emplace_back(i, std::move(queue[i]));
    }
    std::vector<double> progress(total, 0.0);
    std::size_t finished = 0;
    bool paused = false;
    std::vector<std::pair<QString, Result<QString>>> results;
    const auto report = [&] {
        const double fraction
            = std::accumulate(progress.begin(), progress.end(), 0.0) / static_cast<double>(total);
        reply(StatusReply {
            QStringLiteral("Making %1: %2 of %3 done").arg(what).arg(finished).arg(total), fraction});
    };
    {
        std::vector<std::jthread> workers;
        workers.reserve(jobs);
        for (std::size_t j = 0; j < jobs; ++j) {
            workers.emplace_back([&] {
                for (;;) {
                    if (cancel.requested()) {
                        break;
                    }
                    // Unplugged: leave the rest for later.
                    if (library::power::onBattery()) {
                        const std::scoped_lock l(lock);
                        paused = true;
                        break;
                    }
                    std::pair<std::size_t, Clip> job;
                    {
                        const std::scoped_lock l(lock);
                        if (waiting.empty()) {
                            break;
                        }
                        job = std::move(waiting.front());
                        waiting.pop_front();
                    }
                    const auto &[i, clip] = job;
                    Result<QString> result = make(clip, threads, [&](double f) {
                        const std::scoped_lock l(lock);
                        progress[i] = f;
                        report();
                    });
                    const std::scoped_lock l(lock);
                    progress[i] = 1.0;
                    ++finished;
                    report();
                    results.emplace_back(clip.path, std::move(result));
                }
            });
        }
    }
    for (auto &[path, result] : results) {
        if (result) {
            out.made.emplace_back(path, *result);
        } else if (!cancel.requested()) {
            out.failed.append(QFileInfo(path).fileName() + QStringLiteral(": ") + result.error().message);
        }
    }
    out.paused = paused;
    return out;
}

/// Makes the catalog's preview for each NAS clip that has none, then the
/// NAS's proxy for each that has none (decision 0009: what a laptop edits
/// on), a few at a time; returns a sentence for the status line (empty if
/// there was nothing to do).
QString makePreviews(
    Library &library, const Roots &roots, const Cancel &cancel, const std::function<void(Reply)> &reply)
{
    if (!roots.nasOnline) {
        // Previews are made for the NAS, and read from it.
        return {};
    }
    const std::vector<Clip> clips = library.clips().value_or(std::vector<Clip> {});
    std::vector<Clip> onNas;
    std::ranges::copy_if(
        clips, std::back_inserter(onNas), [&](const Clip &c) { return roots.onNas(c.path); });
    // Previews and proxies made here before they were kept on the NAS go up
    // first.
    const auto shared = std::ranges::count_if(
        onNas, [&](const Clip &c) { return library::preview::share(roots, c).value_or(false); });
    const auto sharedProxies = std::ranges::count_if(
        onNas, [&](const Clip &c) { return library::proxy::share(roots, c).value_or(false); });
    QString text;
    if (shared > 0) {
        text += QStringLiteral(" Put %1 %2 on the NAS.")
                    .arg(shared)
                    .arg(plural(static_cast<std::size_t>(shared), QStringLiteral("preview"),
                        QStringLiteral("previews")));
    }
    if (sharedProxies > 0) {
        text += QStringLiteral(" Put %1 %2 on the NAS.")
                    .arg(sharedProxies)
                    .arg(plural(static_cast<std::size_t>(sharedProxies), QStringLiteral("proxy"),
                        QStringLiteral("proxies")));
    }
    // Newest first: the footage most likely to be timed soon.
    const auto newestFirst = [](const Clip &a, const Clip &b) { return a.recorded > b.recorded; };
    std::vector<Clip> queue;
    std::ranges::copy_if(
        onNas, std::back_inserter(queue), [](const Clip &c) { return !c.preview && c.info; });
    std::ranges::stable_sort(queue, newestFirst);
    const Pooled previews = pool(std::move(queue), QStringLiteral("previews of NAS clips"), cancel, reply,
        [&](const Clip &clip, std::size_t threads,
            const std::function<void(double)> &progress) -> Result<QString> {
            auto r = library::preview::ensure(roots, clip, threads, cancel, progress);
            if (!r) {
                return std::unexpected(r.error());
            }
            return r->first;
        });
    for (const auto &[path, preview] : previews.made) {
        (void)library.setPreview(path, preview);
    }
    if (!previews.empty()) {
        sendClips(library, reply);
        text += previews.text(QStringLiteral("preview"), QStringLiteral("previews"));
    }
    if (previews.paused || cancel.requested()) {
        return text;
    }
    queue.clear();
    std::ranges::copy_if(onNas, std::back_inserter(queue),
        [&](const Clip &c) { return c.info && !library::proxy::onNas(roots, c); });
    std::ranges::stable_sort(queue, newestFirst);
    const Pooled proxies = pool(std::move(queue), QStringLiteral("proxies of NAS clips"), cancel, reply,
        [&](const Clip &clip, std::size_t threads, const std::function<void(double)> &progress) {
            return library::proxy::makeShared(roots, clip, threads, cancel, progress);
        });
    if (!proxies.empty()) {
        text += proxies.text(QStringLiteral("proxy for the NAS"), QStringLiteral("proxies for the NAS"));
    }
    return text;
}

void scan(
    Library &library, const ScanCommand &c, const Cancel &cancel, const std::function<void(Reply)> &reply)
{
    const auto result
        = library::scan::scan(c.folders, c.roots, library, cancel, [&](const library::scan::Progress &p) {
              QString text;
              if (const auto *probing = std::get_if<library::scan::Probing>(&p)) {
                  text = QStringLiteral("Reading %1 (%2 of %3)")
                             .arg(QFileInfo(probing->path).fileName())
                             .arg(probing->done + 1)
                             .arg(probing->total);
              } else {
                  text = QStringLiteral("Looking for footage…");
              }
              reply(StatusReply {text, std::nullopt});
          });
    sendClips(library, reply);
    if (const auto clips = library.clips()) {
        reply(BackupsReply {backups(*clips)});
    }
    refreshCopyQuietly();
    std::optional<Result<library::catalog_backup::Report>> backedUp;
    if (c.backupTo) {
        if (const auto root = ingest::Root::destination(c.backupTo->archive); !root) {
            backedUp = std::unexpected(root.error());
        } else {
            backedUp = library::catalog_backup::run(library, c.backupTo->runDatabase,
                c.backupTo->archive.path, QDate::currentDate(),
                ingest::paths::join(library::dataDir(), QStringLiteral("backup-staging")));
        }
    }
    const QString offline = c.roots.nas && !c.roots.nasOnline
        ? QStringLiteral(" The NAS isn't mounted: its clips are shown as last catalogued.")
        : QString();
    QString note = offline;
    if (backedUp) {
        if (*backedUp) {
            if (!(*backedUp)->failed.isEmpty()) {
                note += QStringLiteral(" Catalog backup to the NAS failed: %1.")
                            .arg((*backedUp)->failed.join(QStringLiteral("; ")));
            } else if (!(*backedUp)->written.isEmpty()) {
                note += QStringLiteral(" Catalog backed up to the NAS.");
            }
        } else if (offline.isEmpty()) {
            note += QStringLiteral(" Catalog backup to the NAS failed: %1.").arg(backedUp->error().message);
        }
    }
    QString previews;
    if (result && c.background && !cancel.requested()) {
        previews = makePreviews(library, c.roots, cancel, reply);
    }
    if (!result) {
        reply(DoneReply {false, QStringLiteral("Scan failed: %1.%2").arg(result.error().message, note)});
    } else if (cancel.requested()) {
        reply(DoneReply {true,
            QStringLiteral("Stopped after reading %1 clips.%2%3").arg(result->probed).arg(note, previews)});
    } else {
        reply(DoneReply {true, scanSummary(*result) + note + previews});
    }
}

void proxies(
    Library &library, ProxiesCommand c, const Cancel &cancel, const std::function<void(Reply)> &reply)
{
    if (const auto ok = library::proxy::checkFfmpeg(); !ok) {
        reply(DoneReply {false, ok.error().message});
        return;
    }
    const auto [made, failed] = makeProxies(library, std::move(c.queue), c.roots, cancel, reply);
    QString text = QStringLiteral("Made %1 %2.")
                       .arg(made)
                       .arg(plural(made, QStringLiteral("proxy"), QStringLiteral("proxies")));
    if (failed > 0) {
        text += QStringLiteral(" %1 failed: see the Proxy column.").arg(failed);
    }
    if (cancel.requested()) {
        text += QStringLiteral(" Stopped.");
    }
    reply(DoneReply {true, text});
}

void copies(Library &library, CopiesCommand c, const Cancel &cancel, const std::function<void(Reply)> &reply)
{
    const auto status = [&](const QString &text, double f) { reply(StatusReply {text, f}); };
    QString text;
    switch (c.what) {
    case Copies::Hydrate:
        text = library::hydrate::copyHere(library, c.clips, c.roots, cancel, status).text();
        break;
    case Copies::ProxiesHere:
        text = library::hydrate::proxiesHere(library, c.clips, c.roots, cancel, status).text();
        break;
    case Copies::Dehydrate: {
        // Not footage a Resolve project being edited uses.
        auto [free, kept] = resolveprojects::guard(std::move(c.clips), c.roots);
        text = library::hydrate::removeLocalCopies(library, free, c.roots).text() + kept;
        break;
    }
    }
    sendClips(library, reply);
    reply(DoneReply {true, text});
}

} // namespace

Maker::Maker(Make make, std::function<void(QString, std::optional<QString>)> done)
    : m_make(std::move(make))
    , m_done(std::move(done))
    , m_thread([this](const std::stop_token &stop) {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(m_mutex);
                if (!m_wake.wait(lock, stop, [this] { return !m_wanted.empty(); })) {
                    return;
                }
                job = std::move(m_wanted.back());
                m_wanted.pop_back();
            }
            std::optional<QString> png = m_make(job);
            m_done(job.clip, std::move(png));
        }
    })
{
}

Maker::~Maker()
{
    {
        const std::scoped_lock lock(m_mutex);
        m_wanted.clear();
    }
    m_thread.request_stop();
    m_wake.notify_all();
}

void Maker::ask(Job job)
{
    {
        const std::scoped_lock lock(m_mutex);
        m_wanted.push_back(std::move(job));
    }
    m_wake.notify_all();
}

void Worker::run(const std::stop_token &stop)
{
    for (;;) {
        std::pair<Command, Cancel> next;
        {
            std::unique_lock lock(m_mutex);
            if (!m_wake.wait(lock, stop, [this] { return !m_queue.empty(); })) {
                return;
            }
            next = std::move(m_queue.front());
            m_queue.pop_front();
            m_running = next.second;
        }
        const Cancel &cancel = next.second;
        // Opened for each command: a shared catalog may have come back (or
        // gone) since the last one.
        auto library = Library::openDefault();
        if (!library) {
            m_reply(DoneReply {
                false, QStringLiteral("Library could not be opened: %1").arg(library.error().message)});
        } else if (const auto *s = std::get_if<ScanCommand>(&next.first)) {
            scan(*library, *s, cancel, m_reply);
        } else if (auto *p = std::get_if<ProxiesCommand>(&next.first)) {
            proxies(*library, std::move(*p), cancel, m_reply);
        } else if (const auto *a = std::get_if<AutoPlaceCommand>(&next.first)) {
            m_reply(DoneReply {true, autoPlace(*library, a->jobs, a->references, a->roots, cancel, m_reply)});
            sendClips(*library, m_reply);
        } else if (auto *c = std::get_if<CopiesCommand>(&next.first)) {
            copies(*library, std::move(*c), cancel, m_reply);
        }
        const std::scoped_lock lock(m_mutex);
        m_running.reset();
    }
}

QString autoPlace(Library &library, const std::vector<Clip> &jobs,
    const std::vector<library::automarkers::Reference> &references, const Roots &roots, const Cancel &cancel,
    const std::function<void(Reply)> &reply)
{
    namespace automarkers = library::automarkers;
    const std::optional<QString> cache = automarkers::cacheDir();
    std::size_t placed = 0;
    std::size_t toCheck = 0;
    QStringList unmatched;
    QStringList failed;
    const auto n = static_cast<double>(jobs.size());
    for (std::size_t i = 0; i < jobs.size(); ++i) {
        if (cancel.requested()) {
            break;
        }
        const Clip &job = jobs[i];
        const QString name = job.name();
        const double at = static_cast<double>(i) / n;
        const std::optional<QString> preview = neededPreview(job, roots, cancel, [&](double f) {
            reply(StatusReply {
                QStringLiteral("Getting the preview of %1 (%2 of %3)…").arg(name).arg(i + 1).arg(jobs.size()),
                at + f / n / 2.0});
        });
        if (preview) {
            (void)library.setPreview(job.path, preview);
        }
        const QString footage = preview.value_or(automarkers::footage(job));
        reply(StatusReply {
            QStringLiteral("Matching %1 (%2 of %3)…").arg(name).arg(i + 1).arg(jobs.size()), at});
        const auto ranked = automarkers::matchCourses(references, footage, cache);
        if (!ranked) {
            failed.append(name + QStringLiteral(": ") + ranked.error().message);
            continue;
        }
        if (ranked->empty() || ranked->front().matchCost >= automarkers::PoorMatch) {
            unmatched.append(name);
            continue;
        }
        const automarkers::Placement &best = ranked->front();
        library::Draft draft;
        draft.courseId = best.courseId;
        draft.frames = best.markers;
        draft.confidence = best.confidence;
        draft.source = QStringLiteral("auto");
        if (const auto saved = library.setDraft(job.path, draft); !saved) {
            failed.append(name + QStringLiteral(": ") + saved.error().message);
            continue;
        }
        ++placed;
        if (!best.toCheck().isEmpty()) {
            ++toCheck;
        }
    }
    QString text = QStringLiteral("Placed markers in %1 %2")
                       .arg(placed)
                       .arg(plural(placed, QStringLiteral("clip"), QStringLiteral("clips")));
    if (toCheck > 0) {
        text += QStringLiteral(" (%1 with markers to check by eye): double-click each to check and commit.")
                    .arg(toCheck);
    } else if (placed > 0) {
        text += QStringLiteral(": double-click each to check and commit.");
    } else {
        text += QLatin1Char('.');
    }
    if (!unmatched.isEmpty()) {
        text += QStringLiteral(" No course matched %1: time %2 by hand.")
                    .arg(unmatched.join(QStringLiteral(", ")),
                        unmatched.size() == 1 ? QStringLiteral("it") : QStringLiteral("them"));
    }
    if (!failed.isEmpty()) {
        text += QStringLiteral(" Failed: %1.").arg(failed.join(QStringLiteral("; ")));
    }
    if (cancel.requested()) {
        text += QStringLiteral(" Stopped.");
    }
    return text;
}

std::optional<QString> neededPreview(
    const Clip &clip, const Roots &roots, const Cancel &cancel, const std::function<void(double)> &progress)
{
    if (!roots.onNas(clip.path) || clip.proxy.kind == ProxyState::Kind::Ready
        || library::preview::here(roots, clip.path, clip.size) || !clip.info) {
        return std::nullopt;
    }
    auto r = library::preview::ensure(roots, clip, 0, cancel, progress);
    if (!r) {
        return std::nullopt;
    }
    return r->first;
}

Roots roots()
{
    return Roots::fromImport(ingest::Settings::load().value_or(ingest::Settings {}));
}

QStringList scanFolders(const QStringList &footageFolders, const Roots &roots)
{
    QStringList folders = footageFolders;
    std::vector<QString> extra;
    if (roots.local) {
        extra.push_back(*roots.local);
    }
    if (roots.nas && roots.nasOnline) {
        extra.push_back(*roots.nas);
    }
    for (const QString &root : extra) {
        const bool covered = std::ranges::any_of(folders, [&](const QString &f) {
            return root == f || root.startsWith(f.endsWith(QLatin1Char('/')) ? f : f + QLatin1Char('/'));
        });
        if (!covered) {
            folders.append(root);
        }
    }
    return folders;
}

std::optional<QDateTime> journalChanged()
{
    std::optional<QDateTime> latest;
    for (const char *name : {"jobs.sqlite3", "jobs.sqlite3-wal"}) {
        const QFileInfo f(ingest::paths::join(ingest::dataDir(), QLatin1String(name)));
        if (f.exists() && (!latest || f.lastModified() > *latest)) {
            latest = f.lastModified();
        }
    }
    return latest;
}

QHash<QString, library::backup::Backup> backups(const std::vector<Clip> &clips)
{
    std::vector<library::backup::Archived> archived;
    if (const auto journal = ingest::archived(ingest::dataDir())) {
        archived.reserve(journal->size());
        for (const auto &a : *journal) {
            archived.push_back({a.original, a.editing, a.verifiedAt});
        }
    }
    QStringList paths;
    paths.reserve(static_cast<qsizetype>(clips.size()));
    for (const Clip &c : clips) {
        paths.append(c.path);
    }
    return library::backup::states(paths, archived, [](const QString &p) { return QFileInfo::exists(p); });
}

} // namespace ghostrun::app::librarypage
