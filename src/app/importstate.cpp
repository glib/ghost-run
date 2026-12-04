#include "app/importstate.h"

#include "ingest/catalog.h"
#include "ingest/diagnostics.h"
#include "ingest/layout.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QLocale>
#include <algorithm>
#include <map>
#include <tuple>

namespace ghostrun::app::importpage {

using ingest::Candidate;
using ingest::Stage;

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("ImportPage", text);
}

QString plural(std::size_t n, const char *one, const char *many)
{
    return n == 1 ? tr(one) : tr(many);
}

QDateTime recordedAt(const Candidate &c)
{
    return ingest::recorded(c).date;
}

} // namespace

QSet<QString> State::kept() const
{
    QSet<QString> out;
    for (const QString &r : ticked) {
        if (keepAll || keep.contains(r)) {
            out.insert(r);
        }
    }
    return out;
}

QHash<QString, QString> imported(const std::vector<Candidate> &candidates,
    const std::vector<ingest::Archived> &archived, const std::function<bool(const QString &)> &exists)
{
    std::map<std::tuple<QString, std::uint64_t, std::int64_t>, QString> bySource;
    for (const ingest::Archived &a : archived) {
        bySource[{a.sourceRelative, a.sourceSize, a.sourceMtime}] = a.original;
    }
    QHash<QString, QString> out;
    for (const Candidate &c : candidates) {
        const auto it = bySource.find({c.relative, c.identity.size, c.identity.mtime});
        if (it != bySource.end() && exists(it->second)) {
            out.insert(c.relative, it->second);
        }
    }
    return out;
}

std::vector<const Candidate *> clips(const std::vector<Candidate> &candidates)
{
    std::vector<const Candidate *> out;
    for (const Candidate &c : candidates) {
        if (c.editing) {
            out.push_back(&c);
        }
    }
    return out;
}

std::vector<Candidate> selection(const std::vector<Candidate> &candidates, const QSet<QString> &ticked)
{
    std::vector<Candidate> out = candidates;
    for (Candidate &c : out) {
        c.selected = c.editing ? ticked.contains(c.relative) : c.sidecarFor && ticked.contains(*c.sidecarFor);
    }
    return out;
}

std::vector<std::pair<QDate, std::vector<const Candidate *>>> byDay(const std::vector<Candidate> &candidates)
{
    std::vector<const Candidate *> list = clips(candidates);
    std::ranges::stable_sort(list, [](const Candidate *a, const Candidate *b) {
        const QDateTime ra = recordedAt(*a);
        const QDateTime rb = recordedAt(*b);
        return ra != rb ? ra < rb : a->relative < b->relative;
    });
    std::vector<std::pair<QDate, std::vector<const Candidate *>>> days;
    for (const Candidate *c : list) {
        const QDate day = ingest::layout::day(*c);
        if (!days.empty() && days.back().first == day) {
            days.back().second.push_back(c);
        } else {
            days.push_back({day, {c}});
        }
    }
    return days;
}

QString dayHeading(
    const QDate &day, const std::vector<const Candidate *> &clips, const QHash<QString, QString> &imported)
{
    std::uint64_t bytes = 0;
    std::size_t onNas = 0;
    for (const Candidate *c : clips) {
        bytes += c->identity.size;
        onNas += imported.contains(c->relative) ? 1 : 0;
    }
    QString text = QStringLiteral("%1 · %2 %3 · %4")
                       .arg(QLocale::c().toString(day, QStringLiteral("ddd d MMM yyyy")))
                       .arg(clips.size())
                       .arg(plural(clips.size(), "clip", "clips"), ingest::diagnostics::humanBytes(bytes));
    if (onNas > 0) {
        text += tr(" · %1 already on the NAS").arg(onNas);
    }
    return text;
}

QString clipDetail(const Candidate &clip)
{
    QString duration;
    if (clip.probe) {
        if (const double d = clip.probe->duration(); d > 0) {
            const auto s = static_cast<std::uint64_t>(d);
            duration = QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
        }
    }
    return QStringLiteral("%1 · %2 · %3")
        .arg(recordedAt(clip).toString(QStringLiteral("HH:mm")), duration,
            ingest::diagnostics::humanBytes(clip.identity.size));
}

std::pair<QString, Tone> itemStatus(const ingest::Item &item, const Progress *progress)
{
    if (item.error) {
        return {tr("Failed: %1").arg(firstLine(*item.error)), Tone::Bad};
    }
    if (item.complete()) {
        return {tr("Done ✓"), Tone::Good};
    }
    if (progress != nullptr) {
        QString pct;
        if (progress->total > 0) {
            pct = QStringLiteral(" %1%").arg(
                static_cast<double>(progress->bytes) * 100.0 / static_cast<double>(progress->total), 0, 'f',
                0);
        }
        return {progress->stage + pct, Tone::Plain};
    }
    if (item.archive == Stage::Pending) {
        return {tr("Waiting"), Tone::Plain};
    }
    if (item.archive == Stage::Verified && item.editing == Stage::Pending) {
        return {tr("On the NAS · editing copy next"), Tone::Plain};
    }
    if (item.archive == Stage::Canceled || item.editing == Stage::Canceled) {
        return {tr("Stopped"), Tone::Warning};
    }
    if (item.archive == Stage::Interrupted || item.editing == Stage::Interrupted) {
        return {tr("Interrupted"), Tone::Warning};
    }
    return {ingest::stageName(item.archive), Tone::Plain};
}

std::pair<QString, Tone> resultText(const ingest::Batch &batch, const Settle &settled)
{
    std::size_t videos = 0;
    std::size_t done = 0;
    std::vector<const ingest::Item *> failed;
    std::uint64_t bytes = 0;
    for (const ingest::Item &i : batch.items) {
        if (i.complete()) {
            bytes += i.source.identity.size;
        }
        if (!i.source.editing) {
            continue;
        }
        ++videos;
        done += i.complete() ? 1 : 0;
        if (i.error) {
            failed.push_back(&i);
        }
    }
    QString text = tr("Imported %1 of %2 %3 (%4).")
                       .arg(done)
                       .arg(videos)
                       .arg(plural(videos, "clip", "clips"), ingest::diagnostics::humanBytes(bytes));
    if (!failed.empty()) {
        text += tr(" %1 failed: %2")
                    .arg(failed.size())
                    .arg(firstLine(failed.front()->error.value_or(QString())));
    }
    const std::size_t k = settled.kept;
    const std::size_t n = settled.removed;
    if (k == 0 && n > 0) {
        text += tr(" Previews made; %1 local %2 removed (%3).")
                    .arg(n)
                    .arg(plural(n, "copy", "copies"), ingest::diagnostics::humanBytes(settled.freed));
    } else if (k > 0 && n == 0) {
        text += tr(" Previews made; %1 local %2 kept here to edit.").arg(k).arg(plural(k, "copy", "copies"));
    } else if (k > 0) {
        text += tr(" Previews made; %1 local %2 kept here to edit, %3 removed (%4).")
                    .arg(k)
                    .arg(plural(k, "copy", "copies"))
                    .arg(n)
                    .arg(ingest::diagnostics::humanBytes(settled.freed));
    }
    if (!settled.failed.empty()) {
        const auto &[name, why] = settled.failed.front();
        text += tr(" %1 local %2 left in place: %3: %4")
                    .arg(settled.failed.size())
                    .arg(plural(settled.failed.size(), "copy was", "copies were"), name, firstLine(why));
    }
    if (batch.safeToWipe()) {
        text += tr(" Every original is verified on the NAS: you can wipe the card.");
        return {text, Tone::Good};
    }
    text += tr(" Keep the card: not every original is verified on the NAS yet.");
    return {text, Tone::Warning};
}

std::optional<QString> nasFolder(const ingest::Batch &batch)
{
    if (!batch.settings.archive || batch.items.empty()) {
        return std::nullopt;
    }
    const QString original
        = batch.settings.archive->path + QLatin1Char('/') + batch.items.front().archivePath;
    return QFileInfo(original).path();
}

QString importingText(const ingest::Batch &batch, const QHash<std::size_t, Progress> &progress)
{
    std::size_t videos = 0;
    std::size_t done = 0;
    for (const ingest::Item &i : batch.items) {
        if (i.source.editing) {
            ++videos;
            done += i.complete() ? 1 : 0;
        }
    }
    double speed = 0;
    for (const Progress &p : progress) {
        const bool copying
            = p.stage.contains(QLatin1String("original")) || p.stage.contains(QLatin1String("local"));
        const double seconds = p.began.isValid() ? static_cast<double>(p.began.elapsed()) / 1000.0 : 0;
        if (copying && seconds > 1.0) {
            speed += static_cast<double>(p.bytes - std::min(p.first, p.bytes)) / seconds;
        }
    }
    QString text = tr("Importing · %1 of %2 done").arg(done).arg(videos);
    if (speed > 0) {
        text += QStringLiteral(" · %1/s").arg(
            ingest::diagnostics::humanBytes(static_cast<std::uint64_t>(speed)));
    }
    return text;
}

QString summaryText(const State &state)
{
    if (!state.source) {
        return {};
    }
    const auto listed = clips(state.candidates);
    if (listed.empty()) {
        return tr("No clips on this card.");
    }
    std::size_t onNas = 0;
    std::size_t ticked = 0;
    std::uint64_t bytes = 0;
    for (const Candidate *c : listed) {
        onNas += state.imported.contains(c->relative) ? 1 : 0;
        if (state.ticked.contains(c->relative)) {
            ++ticked;
            bytes += c->identity.size;
        }
    }
    QString text = tr("%1 %2 · %3 already on the NAS · %4 ticked (%5)")
                       .arg(listed.size())
                       .arg(plural(listed.size(), "clip", "clips"))
                       .arg(onNas)
                       .arg(ticked)
                       .arg(ingest::diagnostics::humanBytes(bytes));
    if (const auto kept = state.kept().size(); kept > 0 && !state.keepAll) {
        text += tr(" · %1 kept here").arg(kept);
    }
    return text;
}

QString importLabel(std::size_t ticked)
{
    if (ticked == 0) {
        return tr("Import");
    }
    return ticked == 1 ? tr("Import 1 clip") : tr("Import %1 clips").arg(ticked);
}

bool apply(State &state, const ingest::Event &event)
{
    if (const auto *p = std::get_if<ingest::ProgressEvent>(&event)) {
        auto it = state.progress.find(p->item);
        if (it == state.progress.end() || it->stage != p->stage) {
            Progress fresh {p->stage, p->bytes, p->total, {}, p->bytes};
            fresh.began.start();
            state.progress.insert(p->item, std::move(fresh));
        } else {
            it->bytes = p->bytes;
            it->total = p->total;
        }
        return true;
    }
    if (const auto *i = std::get_if<ingest::ItemEvent>(&event)) {
        state.progress.remove(i->index);
        if (state.batch && i->index < state.batch->items.size()) {
            state.batch->items[i->index] = i->item;
        }
        return true;
    }
    return false;
}

void finished(State &state, ingest::Batch batch, const Settle &settled)
{
    state.busy = Busy::No;
    state.progress.clear();
    if (batch.settings.archive) {
        for (const ingest::Item &i : batch.items) {
            if (i.archive == Stage::Verified) {
                state.imported.insert(
                    i.source.relative, batch.settings.archive->path + QLatin1Char('/') + i.archivePath);
            }
        }
    }
    for (const ingest::Item &i : batch.items) {
        if (i.complete()) {
            state.ticked.remove(i.source.relative);
        }
    }
    state.keep.intersect(state.ticked);
    state.result = resultText(batch, settled);
    state.batch = std::move(batch);
}

QString firstLine(const QString &text)
{
    return text.section(QLatin1Char('\n'), 0, 0);
}

} // namespace ghostrun::app::importpage
