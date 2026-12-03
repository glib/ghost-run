#include "timer/markers.h"

#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <tuple>

namespace ghostrun::timer {

namespace {

const QRegularExpression &sectorRe()
{
    static const QRegularExpression re(QStringLiteral(R"(\AS([1-9][0-9]*)\z)"));
    return re;
}

bool isTimingMarker(const QString &name)
{
    return name == u"Start" || name == u"Finish" || sectorRe().match(name).hasMatch();
}

/// Start, then sectors by number, then Finish, then anything else by name.
std::tuple<int, quint64, QString> sortKey(const QString &name)
{
    if (name == u"Start") {
        return { 0, 0, QString() };
    }
    if (const auto m = sectorRe().match(name); m.hasMatch()) {
        bool ok = false;
        const quint64 n = m.captured(1).toULongLong(&ok);
        return { 1, ok ? n : std::numeric_limits<quint64>::max(), QString() };
    }
    if (name == u"Finish") {
        return { 2, 0, QString() };
    }
    return { 3, 0, name };
}

} // namespace

QString SnapshotResult::message() const
{
    return badSectorCount ? QStringLiteral("sector_count must be at least 1")
                          : errors.join(QStringLiteral("; "));
}

Result<QStringList> expectedMarkerNames(const Course &course)
{
    if (course.sectorCount < 1) {
        return fail(QStringLiteral("sector_count must be at least 1"));
    }
    QStringList names { QStringLiteral("Start") };
    for (std::int64_t i = 1; i < course.sectorCount; ++i) {
        names << QStringLiteral("S%1").arg(i);
    }
    names << QStringLiteral("Finish");
    return names;
}

SnapshotResult parseMarkerSnapshot(const std::vector<RawMarker> &markers, const Course &course)
{
    SnapshotResult out;
    const auto expected = expectedMarkerNames(course);
    if (!expected) {
        out.badSectorCount = true;
        return out;
    }
    std::vector<const RawMarker *> timing;
    for (const auto &m : markers) {
        if (isTimingMarker(m.name)) {
            timing.push_back(&m);
        }
    }
    QHash<QString, int> counts;
    for (const auto *m : timing) {
        counts[m->name] += 1;
    }
    for (const QString &name : *expected) {
        const int n = counts.value(name, 0);
        if (n == 0) {
            out.errors << QStringLiteral("missing marker %1").arg(name);
        } else if (n > 1) {
            out.errors << QStringLiteral("duplicate marker %1").arg(name);
        }
    }
    QStringList unexpected;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (!expected->contains(it.key())) {
            unexpected << it.key();
        }
    }
    std::sort(unexpected.begin(), unexpected.end(),
        [](const QString &a, const QString &b) { return sortKey(a) < sortKey(b); });
    for (const QString &n : unexpected) {
        out.errors << QStringLiteral("unexpected marker %1").arg(n);
    }
    if (!out.errors.isEmpty()) {
        return out;
    }

    // The last marker of a name wins, as when Rust collected them into a map.
    QHash<QString, std::int64_t> frames;
    for (const auto *m : timing) {
        frames[m->name] = m->frame;
    }
    for (qsizetype i = 0; i + 1 < expected->size(); ++i) {
        const QString &prev = expected->at(i);
        const QString &next = expected->at(i + 1);
        const auto pf = frames.value(prev);
        const auto nf = frames.value(next);
        if (nf <= pf) {
            out.errors << QStringLiteral("marker %1 frame %2 must be after %3 frame %4")
                              .arg(next)
                              .arg(nf)
                              .arg(prev)
                              .arg(pf);
        }
    }
    if (!out.errors.isEmpty()) {
        return out;
    }
    MarkerSnapshot snapshot;
    for (const QString &n : *expected) {
        snapshot.frames[n] = frames.value(n);
    }
    out.snapshot = std::move(snapshot);
    return out;
}

std::vector<RawMarker> rawMarkers(const MarkerFrames &frames)
{
    std::vector<RawMarker> out;
    out.reserve(frames.size());
    for (const auto &[name, frame] : frames) {
        out.push_back({ name, frame });
    }
    return out;
}

} // namespace ghostrun::timer
