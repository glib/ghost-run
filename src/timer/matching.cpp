#include "timer/matching.h"

#include "timer/capturetime.h"
#include "timer/py.h"

#include <QCryptographicHash>
#include <QStringList>

namespace ghostrun::timer {

QString markerSnapshotHash(const MarkerFrames &frames)
{
    QStringList body;
    for (const auto &[name, frame] : frames) {
        body << QStringLiteral("%1:%2").arg(py::jsonString(name)).arg(frame);
    }
    const QByteArray json = (QLatin1Char('{') + body.join(QLatin1Char(',')) + QLatin1Char('}')).toUtf8();
    return QString::fromLatin1(QCryptographicHash::hash(json, QCryptographicHash::Sha256).left(8).toHex());
}

QString clipFingerprint(const QString &filename, const MarkerFrames &frames)
{
    return filename + QLatin1Char(':') + markerSnapshotHash(frames);
}

QString runOrderTime(const RunRecord &run)
{
    if (auto t = capture_time::effective(run.captureTime, run.date)) {
        return *t;
    }
    if (run.committedAt && !run.committedAt->isEmpty()) {
        return *run.committedAt;
    }
    return run.date;
}

namespace {

const RunRecord *earliest(const std::vector<const RunRecord *> &runs)
{
    const RunRecord *best = nullptr;
    QString bestTime;
    for (const RunRecord *r : runs) {
        const QString t = runOrderTime(*r);
        if (best == nullptr || std::tie(t, r->id) < std::tie(bestTime, best->id)) {
            best = r;
            bestTime = t;
        }
    }
    return best;
}

} // namespace

const RunRecord *findMatchingRun(const std::vector<RunRecord> &runs, const QString &courseId,
    const QString &filename, const MarkerFrames &frames, const std::optional<QString> &clipId)
{
    std::vector<const RunRecord *> courseRuns;
    for (const auto &r : runs) {
        if (r.courseId == courseId) {
            courseRuns.push_back(&r);
        }
    }
    if (clipId && !clipId->isEmpty()) {
        std::vector<const RunRecord *> byClip;
        for (const auto *r : courseRuns) {
            if (r->clipId == clipId) {
                byClip.push_back(r);
            }
        }
        if (const auto *r = earliest(byClip)) {
            return r;
        }
    }
    const QString fingerprint = clipFingerprint(filename, frames);
    std::vector<const RunRecord *> byFingerprint;
    for (const auto *r : courseRuns) {
        if (r->fingerprint == fingerprint) {
            byFingerprint.push_back(r);
        }
    }
    if (const auto *r = earliest(byFingerprint)) {
        return r;
    }
    std::vector<const RunRecord *> bySnapshot;
    for (const auto *r : courseRuns) {
        if (r->filename == filename && r->markerFrames == frames) {
            bySnapshot.push_back(r);
        }
    }
    return earliest(bySnapshot);
}

} // namespace ghostrun::timer
