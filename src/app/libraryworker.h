#pragma once

// The Library page's worker (was `worker` in crates/app/src/library_page.rs):
// scans, proxy encodes and auto-placing run on a thread of its own, one
// command at a time; each sends `Reply`s back, which the page gets on its
// own thread.

#include "ingest/model.h"
#include "ingest/settings.h"
#include "library/auto.h"
#include "library/backup.h"
#include "library/footage.h"
#include "library/store.h"

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <variant>
#include <vector>

namespace ghostrun::app::librarypage {

/// Where a scan backs the catalog up to.
struct BackupTo {
    /// Import's archive, checked to be the share it was set up as (an
    /// unmounted share leaves an empty local folder behind).
    ingest::Destination archive;
    std::optional<QString> runDatabase;
};

/// Scan these folders, then back the catalog up to the NAS archive (with the
/// run database) if there is one. Then, with `background` (Settings → Make
/// missing previews), share this machine's previews on the NAS and make the
/// ones NAS clips are missing.
struct ScanCommand {
    QStringList folders;
    library::Roots roots;
    std::optional<BackupTo> backupTo;
    bool background = false;
};
/// Make each clip's proxy.
struct ProxiesCommand {
    std::vector<library::Clip> queue;
    library::Roots roots;
};
/// Place markers in each clip from the best-matching course (a NAS clip's
/// preview fetched or made first).
struct AutoPlaceCommand {
    std::vector<library::Clip> jobs;
    std::vector<library::automarkers::Reference> references;
    library::Roots roots;
};
/// What to do with NAS clips' local copies.
enum class Copies : std::uint8_t {
    /// Copy these NAS clips down to edit, with proxies.
    Hydrate,
    /// Bring only these NAS clips' proxies here (decision 0009).
    ProxiesHere,
    /// Remove these NAS clips' local copies (not footage a Resolve project
    /// being edited uses).
    Dehydrate,
};
struct CopiesCommand {
    Copies what = Copies::Hydrate;
    std::vector<library::Clip> clips;
    library::Roots roots;
};
using Command = std::variant<ScanCommand, ProxiesCommand, AutoPlaceCommand, CopiesCommand>;

/// The catalog's clips, and the names of the proxies on the NAS.
struct ClipsReply {
    std::vector<library::Clip> clips;
    QSet<QString> nasProxies;
};
struct StatusReply {
    QString text;
    std::optional<double> fraction;
};
/// A clip's proxy is being made now.
struct MakingReply {
    QString clip;
};
/// A clip's proxy is finished (made or not).
struct MadeReply {
    QString clip;
};
/// Whether each clip's original is on the NAS, after a scan.
struct BackupsReply {
    QHash<QString, library::backup::Backup> backups;
};
/// The command ended: how, in a sentence for the status line.
struct DoneReply {
    bool ok = true;
    QString text;
};
using Reply = std::variant<ClipsReply, StatusReply, MakingReply, MadeReply, BackupsReply, DoneReply>;

class Worker {
public:
    /// `reply` is called on the worker's thread: it posts to the page's.
    explicit Worker(std::function<void(Reply)> reply);
    /// Stops the command running and waits for it.
    ~Worker();
    Worker(const Worker &) = delete;
    Worker &operator=(const Worker &) = delete;
    Worker(Worker &&) = delete;
    Worker &operator=(Worker &&) = delete;

    /// Queues `command`; `cancel` stops it.
    void send(Command command, ingest::Cancel cancel);

private:
    void run(const std::stop_token &stop);

    std::function<void(Reply)> m_reply;
    std::mutex m_mutex;
    std::condition_variable_any m_wake;
    std::deque<std::pair<Command, ingest::Cancel>> m_queue;
    std::optional<ingest::Cancel> m_running;
    std::jthread m_thread;
};

/// Makes thumbnails or filmstrips on a thread of its own, the most recently
/// asked first (the rows on screen now), and hands each to `done` (on that
/// thread): the clip's path and the PNG, or none if none could be made.
class Maker {
public:
    struct Job {
        QString clip;
        /// The file to read (its proxy, preview or original).
        QString source;
        double seconds = 0;
    };
    using Make = std::function<std::optional<QString>(const Job &)>;

    Maker(Make make, std::function<void(QString clip, std::optional<QString> png)> done);
    ~Maker();
    Maker(const Maker &) = delete;
    Maker &operator=(const Maker &) = delete;
    Maker(Maker &&) = delete;
    Maker &operator=(Maker &&) = delete;

    void ask(Job job);

private:
    Make m_make;
    std::function<void(QString, std::optional<QString>)> m_done;
    std::mutex m_mutex;
    std::condition_variable_any m_wake;
    std::vector<Job> m_wanted;
    std::jthread m_thread;
};

/// Places markers in each clip from the course that matches it best, as an
/// `auto` draft; returns what happened.
QString autoPlace(library::Library &library, const std::vector<library::Clip> &jobs,
    const std::vector<library::automarkers::Reference> &references, const library::Roots &roots,
    const ingest::Cancel &cancel, const std::function<void(Reply)> &reply);

/// For a NAS clip with neither a proxy nor a preview on this machine: its
/// preview, fetched from the NAS or made now. None when it has one already
/// or none could be had (then the original is read).
std::optional<QString> neededPreview(const library::Clip &clip, const library::Roots &roots,
    const ingest::Cancel &cancel, const std::function<void(double)> &progress);

/// The NAS footage root and the local root, from Import's settings; the NAS
/// counts as online only while it's mounted as it was set up.
library::Roots roots();
/// The folders a scan covers: the footage folders, plus Import's editing
/// destination, so imported clips show up without adding it by hand, and the
/// NAS footage root while it's mounted.
QStringList scanFolders(const QStringList &footageFolders, const library::Roots &roots);
/// When the import journal last changed (its database or write-ahead log).
std::optional<QDateTime> journalChanged();
/// Each clip's backup state, from the import journal (read-only) and a stat
/// of each archived original.
QHash<QString, library::backup::Backup> backups(const std::vector<library::Clip> &clips);

} // namespace ghostrun::app::librarypage
