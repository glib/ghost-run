#include "app/resolveprojects.h"

#include "library/organise.h"
#include "library/settings.h"
#include "library/shared.h"
#include "library/videos.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <algorithm>
#include <set>
#include <tuple>

namespace ghostrun::app::resolveprojects {

using library::Clip;
using library::Library;
using library::videos::Use;

namespace {

/// The same stretches of the same clips, in any order.
bool sameUses(const std::vector<Use> &a, const std::vector<Use> &b)
{
    using Key = std::tuple<QString, std::int64_t, std::int64_t>;
    auto keys = [](const std::vector<Use> &uses) {
        std::vector<Key> out;
        out.reserve(uses.size());
        for (const Use &u : uses) {
            out.emplace_back(u.clip, u.firstFrame, u.frames);
        }
        std::ranges::sort(out);
        return out;
    };
    return keys(a) == keys(b);
}

} // namespace

QString notSetUp()
{
    return QCoreApplication::translate("Videos",
        "Connect the shared catalog (Settings → Shared catalog) to see Resolve's projects here: they're read "
        "from Resolve's database on the same server.");
}

QString when(std::optional<std::int64_t> secs)
{
    if (!secs) {
        return {};
    }
    return QDateTime::fromSecsSinceEpoch(*secs).toLocalTime().date().toString(Qt::ISODate);
}

Result<Loaded> rowsOf(Library &library, std::vector<library::resolvedb::Project> projects,
    const library::Roots &roots, const std::function<bool(const QString &)> &exists)
{
    GR_LET(clips, library.clips());
    GR_LET(videos, library::videos::videos(library));
    GR_LET(usage, library::videos::usage(library));
    const library::Roots withOthers = roots.withOthers(library);
    const library::resolvedb::Matcher m(clips, withOthers);
    Loaded out;
    for (const auto &p : projects) {
        for (const auto &t : p.timelines) {
            if (t.items.empty()) {
                continue;
            }
            const auto video = std::ranges::find_if(videos,
                [&](const library::videos::Video &v) { return v.project == p.name && v.timeline == t.name; });
            if (video != videos.end()) {
                std::vector<Use> uses;
                for (const auto &i : t.onTimeline()) {
                    if (const Clip *c = m.find(i.path)) {
                        uses.push_back(Use {video->id, library::organise::key(*c), i.firstFrame, i.frames});
                    }
                }
                const auto had = usage.find(video->id);
                const bool same = had != usage.end() ? sameUses(had->second, uses) : uses.empty();
                // Never wipe what a video was built with for a timeline that reads as empty.
                if (!uses.empty() && !same && !library.readOnly()) {
                    GR_TRY(library::videos::setUsage(library, video->id, QStringLiteral("timeline"), uses));
                    ++out.updated;
                }
            }
            QStringList away;
            for (const QString &f : t.files()) {
                if (away.size() >= 12) {
                    break;
                }
                if (exists(f)) {
                    continue;
                }
                const QString name = QFileInfo(f).fileName();
                const Clip *c = m.find(f);
                if (c == nullptr) {
                    away << QStringLiteral("%1: not in the Library (%2)").arg(name, f);
                } else if (withOthers.onNas(c->path)) {
                    away << QStringLiteral("%1: on the NAS").arg(name);
                } else {
                    away << QStringLiteral("%1: in the Library, somewhere else").arg(name);
                }
            }
            out.rows.push_back(Row {p.name, t.name, t.modified ? t.modified : p.modified,
                library::resolvedb::footage(t, m, exists),
                video != videos.end() ? std::optional(video->id) : std::nullopt, away});
        }
    }
    std::ranges::stable_sort(out.rows, [](const Row &a, const Row &b) { return a.modified > b.modified; });
    out.projects = std::move(projects);
    return out;
}

Result<std::optional<Loaded>> rows(const std::optional<QString> &database, const library::Roots &roots)
{
    GR_LET(projects, load(database));
    if (!projects) {
        return std::nullopt;
    }
    GR_LET(library, Library::openDefault());
    GR_LET(loaded, rowsOf(library, std::move(*projects), roots, [](const QString &path) {
        return QFileInfo(path).isFile();
    }));
    return std::optional(std::move(loaded));
}

Result<std::optional<std::vector<library::resolvedb::Project>>> load(const std::optional<QString> &database)
{
    GR_LET(cfg, library::shared::Config::load());
    if (!cfg) {
        return std::nullopt;
    }
    GR_LET(picked, library::resolvedb::pick(*cfg, database));
    auto projects = library::resolvedb::read(picked);
    if (!projects) {
        return std::unexpected(context(
            projects.error(), QStringLiteral("reading Resolve's projects from %1").arg(picked.describe())));
    }
    return std::optional(std::move(*projects));
}

std::pair<std::vector<Clip>, QString> guard(std::vector<Clip> clips, const library::Roots &roots)
{
    const auto settings = library::AppSettings::load();
    const std::optional<QString> database = settings ? settings->resolveDatabase : std::nullopt;
    const auto projects = load(database);
    if (!projects) {
        return {std::move(clips),
            QStringLiteral(" (Resolve's projects couldn't be checked for these clips: %1)")
                .arg(projects.error().message)};
    }
    if (!*projects) {
        return {std::move(clips), QString()};
    }
    auto library = Library::openDefault();
    std::set<std::pair<QString, QString>> published;
    std::vector<Clip> all;
    library::Roots withOthers = roots;
    if (library) {
        if (const auto videos = library::videos::videos(*library)) {
            for (const auto &v : *videos) {
                if (v.status == library::videos::Status::Published && v.project && v.timeline) {
                    published.emplace(*v.project, *v.timeline);
                }
            }
        }
        all = library->clips().value_or(std::vector<Clip> {});
        withOthers = roots.withOthers(*library);
    }
    const library::resolvedb::Matcher m(all, withOthers);
    const std::int64_t since = QDateTime::currentSecsSinceEpoch() - EditingDays * 86'400;
    return keepUsed(std::move(clips), library::resolvedb::inUse(**projects, m, since, published));
}

std::pair<std::vector<Clip>, QString> keepUsed(
    std::vector<Clip> clips, const std::map<QString, QStringList> &used)
{
    QStringList keptBy;
    std::size_t kept = 0;
    std::vector<Clip> free;
    free.reserve(clips.size());
    for (Clip &c : clips) {
        const auto it = used.find(library::organise::key(c));
        if (it == used.end()) {
            free.push_back(std::move(c));
            continue;
        }
        ++kept;
        for (const QString &p : it->second) {
            if (!keptBy.contains(p)) {
                keptBy.append(p);
            }
        }
    }
    if (kept == 0) {
        return {std::move(free), QString()};
    }
    return {std::move(free),
        QStringLiteral(" Kept %1 %2 that Resolve projects saved in the last %3 days use (%4).")
            .arg(kept)
            .arg(kept == 1 ? QStringLiteral("copy") : QStringLiteral("copies"))
            .arg(EditingDays)
            .arg(keptBy.join(QStringLiteral(", ")))};
}

} // namespace ghostrun::app::resolveprojects
