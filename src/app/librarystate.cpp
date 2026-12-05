#include "app/librarystate.h"

#include "library/proxy.h"
#include "timer/board.h"
#include "timer/timing.h"

#include <QDateTime>
#include <QFileInfo>
#include <QLocale>
#include <algorithm>
#include <cmath>
#include <map>

namespace ghostrun::app::librarypage {

using library::Clip;
using library::ProxyState;
using library::backup::Backup;
using library::organise::Flag;

namespace {

bool ready(const Clip &clip)
{
    return clip.proxy.kind == ProxyState::Kind::Ready;
}

QString parentOf(const QString &path)
{
    return QFileInfo(path).path();
}

} // namespace

bool View::renamable() const
{
    return kind == Kind::Course || kind == Kind::Ride || kind == Kind::Collection || kind == Kind::Feature;
}

namespace {

struct Named {
    View::Kind kind;
    const char *key;
};
constexpr std::array<Named, 10> Plain {{
    {View::Kind::All, "all"},
    {View::Kind::Untimed, "untimed"},
    {View::Kind::NotOnNas, "nas"},
    {View::Kind::Local, "local"},
    {View::Kind::Drafts, "drafts"},
    {View::Kind::Picks, "picks"},
    {View::Kind::Rejected, "rejected"},
    {View::Kind::Unused, "unused"},
    {View::Kind::InVideo, "invideo"},
    {View::Kind::Released, "released"},
}};

} // namespace

QString viewKey(const View &view)
{
    switch (view.kind) {
    case View::Kind::Course:
        return QStringLiteral("course:") + view.text;
    case View::Kind::Ride:
        return QStringLiteral("ride:") + view.text;
    case View::Kind::Collection:
        return QStringLiteral("collection:%1").arg(view.id);
    case View::Kind::Tag:
        return QStringLiteral("tag:") + view.text;
    case View::Kind::Feature:
        return QStringLiteral("feature:%1").arg(view.id);
    default:
        break;
    }
    for (const Named &n : Plain) {
        if (n.kind == view.kind) {
            return QLatin1String(n.key);
        }
    }
    return QStringLiteral("all");
}

View viewNamed(const QString &key)
{
    for (const Named &n : Plain) {
        if (key == QLatin1String(n.key)) {
            return View::of(n.kind);
        }
    }
    const qsizetype colon = key.indexOf(QLatin1Char(':'));
    if (colon < 0) {
        return {};
    }
    const QString kind = key.left(colon);
    const QString rest = key.mid(colon + 1);
    bool ok = false;
    if (kind == QLatin1String("course")) {
        return View::course(rest);
    }
    if (kind == QLatin1String("ride")) {
        return View::ride(rest);
    }
    if (kind == QLatin1String("tag")) {
        return View::tag(rest);
    }
    if (kind == QLatin1String("collection")) {
        const qint64 id = rest.toLongLong(&ok);
        return ok ? View::collection(id) : View {};
    }
    if (kind == QLatin1String("feature")) {
        const qint64 id = rest.toLongLong(&ok);
        return ok ? View::feature(id) : View {};
    }
    return {};
}

const RunInfo *State::runOf(const QString &clip) const
{
    const auto it = runs.constFind(runKey(clip));
    return it == runs.cend() ? nullptr : &*it;
}

QString plural(std::size_t n, const QString &one, const QString &many)
{
    return n == 1 ? one : many;
}

QString duration(double seconds)
{
    const auto s = static_cast<std::int64_t>(std::round(seconds));
    if (s >= 3600) {
        return QStringLiteral("%1:%2:%3")
            .arg(s / 3600)
            .arg(s / 60 % 60, 2, 10, QLatin1Char('0'))
            .arg(s % 60, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

QString gb(std::uint64_t bytes)
{
    return QStringLiteral("%1 GB").arg(static_cast<double>(bytes) / 1e9, 0, 'f', 1);
}

QString shortTime(const QString &stamp)
{
    QString t = stamp;
    t.replace(QLatin1Char('T'), QLatin1Char(' '));
    return t.left(16);
}

QString scanSummary(const library::scan::ScanReport &r)
{
    QString text = QStringLiteral("%1 %2 found")
                       .arg(r.found)
                       .arg(plural(r.found, QStringLiteral("clip"), QStringLiteral("clips")));
    if (r.probed > 0) {
        text += QStringLiteral(", %1 new or changed").arg(r.probed);
    }
    if (r.removed > 0) {
        text += QStringLiteral(", %1 gone").arg(r.removed);
    }
    if (r.unreadable > 0) {
        text += QStringLiteral(", %1 unreadable").arg(r.unreadable);
    }
    return text + QLatin1Char('.');
}

QString runKey(const QString &path)
{
    QString name = QFileInfo(path).fileName().toLower();
    if (name.endsWith(QLatin1String(".mov"))) {
        const QString original = name.chopped(4);
        if (original.contains(QLatin1Char('.'))) {
            return original;
        }
    }
    return name;
}

QHash<QString, RunInfo> runsByClip(const timer::TimerDatabase &db)
{
    QHash<QString, std::pair<std::optional<double>, std::optional<std::size_t>>> places;
    for (const timer::Course &c : db.courses) {
        const timer::CourseBoard board = timer::courseBoard(c, db.runs);
        for (const timer::BoardRow &row : board.rows) {
            places.insert(row.runId, {row.lapSeconds, row.rank});
        }
    }
    QHash<QString, RunInfo> out;
    for (const timer::RunRecord &run : db.runs) {
        const auto course = db.courseById(run.courseId);
        const auto place = places.value(run.id);
        out.insert(runKey(run.filename),
            RunInfo {
                run.id,
                run.courseId,
                course ? (*course)->name : run.courseId,
                place.first,
                place.second,
                run.ignored,
            });
    }
    return out;
}

QString lapText(const RunInfo &r)
{
    if (!r.lap) {
        return {};
    }
    const std::optional<QString> lap = timer::formatDuration(*r.lap);
    if (!lap) {
        return {};
    }
    if (!r.rank) {
        return *lap;
    }
    if (*r.rank == 1) {
        return *lap + QStringLiteral(" · best");
    }
    return *lap + QStringLiteral(" · #%1").arg(*r.rank);
}

QString tickedText(std::size_t clips, std::size_t runs)
{
    QString timed;
    if (runs == clips) {
        timed = clips == 1 ? QStringLiteral("timed") : QStringLiteral("all timed");
    } else if (runs == 0) {
        timed = QStringLiteral("not timed yet");
    } else {
        timed = QStringLiteral("%1 timed").arg(runs);
    }
    return QStringLiteral("%1 %2 ticked · %3")
        .arg(clips)
        .arg(plural(clips, QStringLiteral("clip"), QStringLiteral("clips")), timed);
}

QStringList tickedRuns(const State &s)
{
    QStringList ids;
    ids.reserve(s.selected.size());
    for (const QString &path : s.selected) {
        if (const RunInfo *r = s.runOf(path)) {
            ids.append(r->id);
        }
    }
    ids.sort();
    ids.removeDuplicates();
    return ids;
}

bool here(const Clip &clip)
{
    return clip.local.has_value() || ready(clip);
}

bool safe(const State &s, const QString &clip)
{
    if (s.roots.onNas(clip)) {
        return true;
    }
    const auto it = s.backups.constFind(clip);
    return it != s.backups.cend() && it->isSafe();
}

bool nasProxy(const State &s, const Clip &clip)
{
    return s.roots.onNas(clip.path)
        && s.nasProxies.contains(library::proxy::sharedName(clip.path, clip.size));
}

bool shownIn(const View &view, const RunInfo *run, bool safe, bool local)
{
    switch (view.kind) {
    case View::Kind::All:
        return true;
    case View::Kind::Untimed:
        return run == nullptr;
    case View::Kind::NotOnNas:
        return !safe;
    case View::Kind::Local:
        return local;
    case View::Kind::Course:
        return run != nullptr && run->courseId == view.text;
    default:
        // Decided by the catalog, in `shows`.
        return false;
    }
}

bool shows(const State &s, const View &view, const Clip &clip)
{
    const auto key = [&] { return library::organise::key(clip); };
    switch (view.kind) {
    case View::Kind::Drafts:
        return s.drafted.contains(clip.path);
    case View::Kind::Picks:
    case View::Kind::Rejected: {
        const auto it = s.catalog.flags.constFind(key());
        const Flag want = view.kind == View::Kind::Picks ? Flag::Pick : Flag::Reject;
        return it != s.catalog.flags.cend() && *it == want;
    }
    case View::Kind::Unused:
        return !s.uses.contains(key());
    case View::Kind::InVideo:
        return s.uses.value(key()).unpublished;
    case View::Kind::Released:
        return s.uses.value(key()).published;
    case View::Kind::Ride: {
        const auto ride = std::ranges::find(s.rides, view.text, &library::organise::Ride::id);
        return ride != s.rides.end() && ride->clips.contains(key());
    }
    case View::Kind::Collection: {
        const auto c = std::ranges::find(s.catalog.collections, view.id, &library::organise::Collection::id);
        return c != s.catalog.collections.end() && c->clips.contains(key());
    }
    case View::Kind::Tag: {
        const std::set<QString> *tags = s.catalog.tagsOf(key());
        return tags != nullptr && tags->contains(view.text);
    }
    case View::Kind::Feature: {
        const auto f = std::ranges::find(s.catalog.features, view.id, &library::features::Feature::id);
        return f != s.catalog.features.end() && f->attempt(key()) != nullptr;
    }
    default:
        break;
    }
    const bool local = s.roots.onNas(clip.path) && here(clip);
    return shownIn(view, s.runOf(clip.path), safe(s, clip.path), local);
}

QString clipTitle(const State &s, const Clip &clip)
{
    QDateTime when;
    if (clip.recorded) {
        when = QDateTime::fromString(*clip.recorded, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
    const QString key = library::organise::key(clip);
    const auto ride = std::ranges::find_if(s.rides,
        [&](const library::organise::Ride &r) { return r.name.has_value() && r.clips.contains(key); });
    const QLocale c = QLocale::c();
    if (ride != s.rides.end()) {
        if (when.isValid()) {
            return *ride->name + QStringLiteral(" · ") + c.toString(when, QStringLiteral("HH:mm"));
        }
        return *ride->name;
    }
    if (when.isValid()) {
        return c.toString(when, QStringLiteral("ddd d MMM yyyy, HH:mm"));
    }
    return clip.name();
}

Text tagsText(const State &s, const Clip &clip)
{
    const QString key = library::organise::key(clip);
    QStringList parts;
    const auto flag = s.catalog.flags.constFind(key);
    if (flag != s.catalog.flags.cend()) {
        parts.append(*flag == Flag::Pick ? QStringLiteral("Pick") : QStringLiteral("Reject"));
    }
    if (const std::set<QString> *tags = s.catalog.tagsOf(key)) {
        for (const QString &t : *tags) {
            parts.append(t);
        }
    }
    Text out {parts.join(QStringLiteral(" · ")), std::nullopt};
    if (!out.text.isEmpty()) {
        out.tip = out.text;
    }
    return out;
}

Text draftText(const State &s, const library::Draft &d)
{
    QString course = QStringLiteral("Draft");
    for (const auto &[id, name] : s.courses) {
        if (id == d.courseId) {
            course = name;
            break;
        }
    }
    const QString tip = QStringLiteral("Markers placed, not committed yet: double-click to check and commit");
    if (d.source == QLatin1String("auto")) {
        const std::size_t n = d.toCheck();
        if (n == 0) {
            return {course + QStringLiteral(": looks right"),
                tip + QStringLiteral(". Auto-placed, all markers confident.")};
        }
        return {QStringLiteral("%1: %2 to check").arg(course).arg(n),
            tip
                + QStringLiteral(". Auto-place wasn't sure of %1 %2.")
                    .arg(n)
                    .arg(plural(n, QStringLiteral("marker"), QStringLiteral("markers")))};
    }
    return {course + QStringLiteral(": draft"), tip};
}

Text nasText(const State &s, const Clip &clip)
{
    QString tip = QStringLiteral("Original on the NAS: ") + clip.path;
    if (!s.roots.nasOnline) {
        tip += QStringLiteral("\nThe NAS isn't mounted now: shown as last catalogued.");
    }
    if (!clip.preview) {
        tip += QStringLiteral("\nNo preview yet: it's made when the clip is timed or auto-placed, or in the "
                              "background (Settings → "
                              "Make missing previews).");
    }
    if (clip.local) {
        return {
            QStringLiteral("NAS · copy here"), tip + QStringLiteral("\nLocal copy to edit: ") + *clip.local};
    }
    if (ready(clip)) {
        return {QStringLiteral("NAS · proxy here"),
            tip + QStringLiteral("\nOnly its proxy is here, to edit on: ") + clip.proxy.text
                + QStringLiteral(
                    "\nResolve plays the proxy; render on a machine with the original (Copy here).")};
    }
    if (nasProxy(s, clip)) {
        return {QStringLiteral("NAS"),
            tip + QStringLiteral("\nIts proxy is on the NAS too: Proxies here brings it down to edit on.")};
    }
    return {QStringLiteral("NAS"), tip};
}

Text backupText(const Backup *backup)
{
    if (backup == nullptr) {
        return {};
    }
    switch (backup->kind) {
    case Backup::Kind::LocalOnly:
        return {QStringLiteral("Local only"),
            QStringLiteral("Not imported through Ghost Run: no verified copy on the NAS")};
    case Backup::Kind::OnNas:
        return {QStringLiteral("Backed up"),
            QStringLiteral("Original verified on the NAS %1: %2")
                .arg(shortTime(backup->verifiedAt), backup->original)};
    case Backup::Kind::IsOriginal:
        return {QStringLiteral("Original"),
            QStringLiteral("This is the original, verified on the NAS %1")
                .arg(shortTime(backup->verifiedAt))};
    case Backup::Kind::Missing:
        return {QStringLiteral("Missing"),
            QStringLiteral(
                "Verified once, but not there now (moved, deleted, or the share isn't mounted): %1")
                .arg(backup->original)};
    }
    return {};
}

Tone storedTone(const State &s, const Clip &clip)
{
    if (s.roots.onNas(clip.path)) {
        return Tone::Good;
    }
    const auto it = s.backups.constFind(clip.path);
    if (it == s.backups.cend()) {
        return Tone::None;
    }
    switch (it->kind) {
    case Backup::Kind::OnNas:
    case Backup::Kind::IsOriginal:
        return Tone::Good;
    case Backup::Kind::LocalOnly:
        return Tone::Warning;
    case Backup::Kind::Missing:
        return Tone::Bad;
    }
    return Tone::None;
}

Tone proxyTone(const Clip &clip)
{
    switch (clip.proxy.kind) {
    case ProxyState::Kind::Ready:
        return Tone::Good;
    case ProxyState::Kind::Failed:
        return Tone::Bad;
    case ProxyState::Kind::Missing:
        break;
    }
    return Tone::None;
}

namespace {

Text proxyCell(const State &s, const Clip &clip)
{
    if (s.making.contains(clip.path)) {
        return {QStringLiteral("Making…"), std::nullopt};
    }
    if (s.queued.contains(clip.path)) {
        return {QStringLiteral("Queued"), std::nullopt};
    }
    switch (clip.proxy.kind) {
    case ProxyState::Kind::Ready:
        return {QStringLiteral("Ready"), clip.proxy.text};
    case ProxyState::Kind::Failed:
        return {QStringLiteral("Failed"), clip.proxy.text};
    case ProxyState::Kind::Missing:
        break;
    }
    if (!clip.info) {
        return {};
    }
    if (nasProxy(s, clip)) {
        return {QStringLiteral("On the NAS"),
            QStringLiteral(
                "Its proxy is on the NAS, not here yet. Proxies here (or Open in Resolve → Proxies only) "
                "brings it down to edit on.")};
    }
    if (s.roots.onNas(clip.path) && !clip.local) {
        return {QString(),
            QStringLiteral(
                "No proxy on the NAS yet. A machine without a battery makes them in the background; "
                "Proxies here makes this one now.")};
    }
    return {QString(), QStringLiteral("No proxy yet")};
}

Text courseCell(const State &s, const Clip &clip)
{
    const RunInfo *run = s.runOf(clip.path);
    const auto draft = s.drafted.constFind(clip.path);
    const bool drafted = draft != s.drafted.cend();
    if (run != nullptr) {
        QString text = run->course;
        if (run->ignored) {
            text += QStringLiteral(" (ignored)");
        }
        if (drafted) {
            text += QStringLiteral(" (changed)");
        }
        return {text, drafted ? run->id + QStringLiteral(": markers changed, not committed yet") : run->id};
    }
    if (drafted) {
        return draftText(s, *draft);
    }
    const auto hint = s.stravaHints.constFind(clip.path);
    if (hint != s.stravaHints.cend()) {
        return {hint->first + QLatin1Char('?'),
            QStringLiteral("Strava: this clip passes %1's start %2 in")
                .arg(hint->first, duration(hint->second))};
    }
    return {};
}

Text videoCell(const Clip &clip)
{
    if (!clip.info) {
        return {QStringLiteral("Can't read"), clip.probeError};
    }
    const library::MediaInfo &i = *clip.info;
    QString tip = i.codec + QStringLiteral(" · ")
        + (i.frames ? QString::number(*i.frames) : QStringLiteral("?")) + QStringLiteral(" frames");
    if (i.timecode) {
        tip += QStringLiteral(" · timecode ") + *i.timecode;
    }
    if (i.rotation != 0) {
        tip += QStringLiteral(" · rotated %1°").arg(i.rotation);
    }
    return {QStringLiteral("%1×%2 · %3 fps").arg(i.width).arg(i.height).arg(i.fps(), 0, 'f', 2), tip};
}

} // namespace

Text cell(const State &s, const Clip &clip, int cell)
{
    switch (cell) {
    case CellClip:
        return {clipTitle(s, clip), clip.path};
    case CellRecorded: {
        QString source;
        if (clip.recordedSource == QLatin1String("filename")) {
            source = QStringLiteral("From the file name (the camera's clock)");
        } else if (clip.recordedSource == QLatin1String("metadata")) {
            source = QStringLiteral("From the clip's metadata (the camera's clock)");
        } else {
            source = QStringLiteral("From the file's modification time: the camera didn't say");
        }
        const QString mark
            = clip.recordedSource == QLatin1String("modified") ? QStringLiteral(" *") : QString();
        return {clip.recorded.value_or(QString()) + mark, source};
    }
    case CellLength:
        if (clip.info && clip.info->durationSeconds) {
            return {duration(*clip.info->durationSeconds), std::nullopt};
        }
        return {};
    case CellVideo:
        return videoCell(clip);
    case CellProxy:
        return proxyCell(s, clip);
    case CellCourse:
        return courseCell(s, clip);
    case CellLap: {
        const RunInfo *run = s.runOf(clip.path);
        return {run != nullptr ? lapText(*run) : QString(), std::nullopt};
    }
    case CellStored:
        if (s.roots.onNas(clip.path)) {
            return nasText(s, clip);
        }
        return backupText(s.backups.contains(clip.path) ? &*s.backups.constFind(clip.path) : nullptr);
    case CellTags:
        return tagsText(s, clip);
    default: {
        const QString folder = parentOf(clip.path);
        return {folder, folder};
    }
    }
}

std::weak_ordering textOrder(const QString &a, const QString &b)
{
    if (a.isEmpty() != b.isEmpty()) {
        return a.isEmpty() ? std::weak_ordering::greater : std::weak_ordering::less;
    }
    const int c = a.toLower().compare(b.toLower());
    return c < 0 ? std::weak_ordering::less
        : c > 0  ? std::weak_ordering::greater
                 : std::weak_ordering::equivalent;
}

std::partial_ordering numberOrder(std::optional<double> a, std::optional<double> b)
{
    if (a && b) {
        return *a <=> *b;
    }
    if (a.has_value() == b.has_value()) {
        return std::partial_ordering::equivalent;
    }
    return a ? std::partial_ordering::less : std::partial_ordering::greater;
}

bool lessThan(const State &s, const Clip &a, const Clip &b, int cell)
{
    const auto length = [](const Clip &c) -> std::optional<double> {
        return c.info ? c.info->durationSeconds : std::nullopt;
    };
    const auto pixels = [](const Clip &c) -> std::optional<double> {
        if (!c.info) {
            return std::nullopt;
        }
        return static_cast<double>(c.info->width) * c.info->height * 1000.0 + c.info->fps();
    };
    const auto lap = [&](const Clip &c) -> std::optional<double> {
        const RunInfo *r = s.runOf(c.path);
        return r != nullptr ? r->lap : std::nullopt;
    };
    std::partial_ordering order = std::partial_ordering::equivalent;
    switch (cell) {
    case CellClip:
        // It shows when the clip was recorded, so it sorts by that.
        order = a.recorded <=> b.recorded;
        if (std::is_eq(order)) {
            order = textOrder(a.name(), b.name());
        }
        break;
    case CellRecorded:
        order = a.recorded <=> b.recorded;
        break;
    case CellLength:
        order = numberOrder(length(a), length(b));
        break;
    case CellVideo:
        order = numberOrder(pixels(a), pixels(b));
        break;
    case CellLap:
        order = numberOrder(lap(a), lap(b));
        break;
    default:
        order = textOrder(librarypage::cell(s, a, cell).text, librarypage::cell(s, b, cell).text);
        break;
    }
    if (std::is_neq(order)) {
        return std::is_lt(order);
    }
    return a.path < b.path;
}

std::vector<Clip> proxyQueue(const State &s)
{
    std::vector<Clip> out;
    for (const Clip &c : s.clips) {
        if (!s.selected.isEmpty() && !s.selected.contains(c.path)) {
            continue;
        }
        if (ready(c) || !c.info) {
            continue;
        }
        const bool reachable = !s.roots.onNas(c.path) || c.local.has_value()
            || (s.selected.contains(c.path) && s.roots.local.has_value() && s.roots.nasOnline);
        if (reachable) {
            out.push_back(c);
        }
    }
    return out;
}

QString proxiesQuestion(const std::vector<Clip> &queue)
{
    double seconds = 0;
    double bytes = 0;
    for (const Clip &c : queue) {
        if (!c.info) {
            continue;
        }
        const library::MediaInfo &i = *c.info;
        seconds += i.durationSeconds.value_or(0.0);
        // ProRes 422 Proxy runs about 45 Mb/s at 1920x1080, 29.97 fps.
        const auto [w, h] = library::proxy::proxySize(i);
        const double rate = 45e6 / 8.0 * static_cast<double>(w) * h / (1920.0 * 1080.0) * i.fps() / 29.97;
        bytes += rate * i.durationSeconds.value_or(0.0);
    }
    return QStringLiteral(
        "%1 %2, %3 of footage. They take about %4 GB, in a Proxy folder beside each clip.\n\n"
        "Resolve finds them there as proxy media, and the frame viewer and auto-markers use them.")
        .arg(queue.size())
        .arg(plural(queue.size(), QStringLiteral("clip"), QStringLiteral("clips")), duration(seconds))
        .arg(bytes / 1e9, 0, 'f', 1);
}

std::vector<PanelRow> panelRows(const State &s)
{
    const auto count = [&](const View &view) {
        return static_cast<std::size_t>(
            std::ranges::count_if(s.clips, [&](const Clip &c) { return shows(s, view, c); }));
    };
    std::vector<PanelRow> rows {
        {QStringLiteral("all"), QStringLiteral("All clips"), s.clips.size()},
        {QStringLiteral("untimed"), QStringLiteral("Not timed yet"), count(View::of(View::Kind::Untimed))},
        {QStringLiteral("nas"), QStringLiteral("Not on the NAS"), count(View::of(View::Kind::NotOnNas))},
        {QStringLiteral("local"), QStringLiteral("Local copies"), count(View::of(View::Kind::Local))},
        {QStringLiteral("drafts"), QStringLiteral("Drafts to check"), count(View::of(View::Kind::Drafts))},
        {QStringLiteral("picks"), QStringLiteral("Picks"), count(View::of(View::Kind::Picks))},
        {QStringLiteral("rejected"), QStringLiteral("Rejected"), count(View::of(View::Kind::Rejected))},
        {QStringLiteral("unused"), QStringLiteral("Not in a video"), count(View::of(View::Kind::Unused))},
        {QStringLiteral("invideo"), QStringLiteral("In a video"), count(View::of(View::Kind::InVideo))},
        {QStringLiteral("released"), QStringLiteral("Released"), count(View::of(View::Kind::Released))},
    };
    const auto section = [&](const QString &title, const std::vector<std::pair<View, QString>> &items) {
        if (items.empty()) {
            return;
        }
        rows.push_back({QString(), title, 0});
        for (const auto &[view, name] : items) {
            rows.push_back({viewKey(view), name, count(view)});
        }
    };
    std::vector<std::pair<View, QString>> items;
    items.reserve(s.catalog.collections.size());
    for (const auto &c : s.catalog.collections) {
        items.emplace_back(View::collection(c.id), c.name);
    }
    section(QStringLiteral("Collections"), items);
    items.clear();
    for (const auto &f : s.catalog.features) {
        items.emplace_back(View::feature(f.id), f.name);
    }
    section(QStringLiteral("Features"), items);
    items.clear();
    for (const auto &[tag, n] : s.catalog.allTags()) {
        items.emplace_back(View::tag(tag), tag);
    }
    section(QStringLiteral("Tags"), items);
    items.clear();
    for (const auto &[id, name] : s.courses) {
        items.emplace_back(View::course(id), name);
    }
    section(QStringLiteral("Courses"), items);
    items.clear();
    for (const auto &r : s.rides) {
        items.emplace_back(View::ride(r.id), r.title());
    }
    section(QStringLiteral("Rides"), items);
    return rows;
}

void keepView(State &s)
{
    bool there = true;
    switch (s.view.kind) {
    case View::Kind::Ride:
        there = std::ranges::any_of(s.rides, [&](const auto &r) { return r.id == s.view.text; });
        break;
    case View::Kind::Collection:
        there = std::ranges::any_of(s.catalog.collections, [&](const auto &c) { return c.id == s.view.id; });
        break;
    case View::Kind::Tag:
        there = std::ranges::any_of(
            s.catalog.tags, [&](const auto &tags) { return tags.contains(s.view.text); });
        break;
    case View::Kind::Feature:
        there = std::ranges::any_of(s.catalog.features, [&](const auto &f) { return f.id == s.view.id; });
        break;
    case View::Kind::Course:
        // Unless the run database couldn't be read: its courses are unknown.
        there = s.runsError.has_value()
            || std::ranges::any_of(s.courses, [&](const auto &c) { return c.first == s.view.text; });
        break;
    default:
        break;
    }
    if (!there) {
        s.view = View {};
    }
}

QStringList newTags(const QString &text)
{
    QStringList out;
    QSet<QString> seen;
    for (const QString &part : text.split(QLatin1Char(','))) {
        const QString t = part.trimmed();
        if (t.isEmpty() || seen.contains(t.toLower())) {
            continue;
        }
        seen.insert(t.toLower());
        out.append(t);
    }
    return out;
}

std::vector<TagState> tagStates(const State &s, const QStringList &keys)
{
    std::vector<TagState> out;
    const auto tags = s.catalog.allTags();
    out.reserve(tags.size());
    for (const auto &[tag, n] : tags) {
        const auto having = std::ranges::count_if(keys, [&](const QString &k) {
            const std::set<QString> *t = s.catalog.tagsOf(k);
            return t != nullptr && t->contains(tag);
        });
        out.push_back({tag, having == keys.size(), having > 0});
    }
    return out;
}

} // namespace ghostrun::app::librarypage
