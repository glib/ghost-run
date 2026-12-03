#include "app/resolveprojects.h"

#include "library/organise.h"
#include "library/settings.h"
#include "library/shared.h"
#include "library/videos.h"

#include <QDateTime>
#include <set>

namespace ghostrun::app::resolveprojects {

using library::Clip;
using library::Library;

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
