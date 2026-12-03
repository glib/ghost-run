#include "timer/commit.h"

#include "timer/capturetime.h"
#include "timer/database.h"
#include "timer/markers.h"
#include "timer/matching.h"
#include "timer/timing.h"

#include <QFileInfo>
#include <QTimeZone>

namespace ghostrun::timer {

ClipInfo ClipInfo::forFile(const QString &path, double sourceFps)
{
    ClipInfo c;
    c.filename = originalName(QFileInfo(path).fileName());
    c.sourcePath = path;
    c.sourceFps = sourceFps;
    if (auto t = capture_time::fromDjiFilename(c.filename, QTimeZone::systemTimeZone())) {
        c.captureTime = t;
        c.captureTimeSource = QString::fromLatin1(capture_time::FilenameTimestampSource);
    } else if (auto ct = capture_time::changedTime(path)) {
        c.captureTime = ct;
        c.captureTimeSource = QString::fromLatin1(capture_time::FilesystemCreatedSource);
    }
    return c;
}

QString originalName(const QString &name)
{
    for (const char *suffix : { ".mov", ".MOV" }) {
        if (name.endsWith(QLatin1String(suffix))) {
            QString original = name.chopped(4);
            if (original.contains(QLatin1Char('.'))) {
                return original;
            }
            return name;
        }
    }
    return name;
}

const RunRecord *existingRun(const TimerDatabase &db, const ClipInfo &clip)
{
    if (clip.sourcePath) {
        for (const auto &r : db.runs) {
            if (r.sourcePath == clip.sourcePath) {
                return &r;
            }
        }
    }
    for (const auto &r : db.runs) {
        if (r.filename == clip.filename) {
            return &r;
        }
    }
    return nullptr;
}

Result<QString> commit(TimerDatabase &db, const QString &courseId, const ClipInfo &clip,
    const MarkerFrames &markers, const QString &nowUtc)
{
    const Course *found = nullptr;
    for (const auto &c : db.courses) {
        if (c.id == courseId) {
            found = &c;
            break;
        }
    }
    if (found == nullptr) {
        return fail(QStringLiteral("no course %1").arg(courseId));
    }
    const Course course = *found;
    const auto snapshot = parseMarkerSnapshot(rawMarkers(markers), course);
    if (!snapshot.ok()) {
        return fail(snapshot.message());
    }
    if (auto t = computeTiming(*snapshot.snapshot, course, clip.sourceFps); !t) {
        return std::unexpected(t.error());
    }
    const QString fingerprint = clipFingerprint(clip.filename, snapshot.snapshot->frames);
    std::optional<QString> captured;
    if (clip.captureTime) {
        if (auto n = capture_time::normalize(*clip.captureTime); n && *n) {
            captured = *n;
        }
    }
    if (const RunRecord *existing = existingRun(db, clip)) {
        RunRecord run = *existing;
        run.courseId = course.id;
        run.filename = clip.filename;
        run.sourceFps = clip.sourceFps;
        run.markerFrames = snapshot.snapshot->frames;
        // A real capture time replaces a missing or made-up one.
        if ((!run.captureTime || run.captureTimeSource == QLatin1String(capture_time::DateFallbackSource))
            && captured) {
            run.captureTime = captured;
            run.captureTimeSource = clip.captureTimeSource;
            run.date = captured->left(10);
        }
        if (clip.sourcePath) {
            run.sourcePath = clip.sourcePath;
        }
        run.fingerprint = fingerprint;
        run.committed = true;
        run.committedAt = nowUtc;
        QString id = run.id;
        db.upsertRun(std::move(run));
        return id;
    }
    const QString date = captured ? captured->left(10) : localToday();
    std::optional<QString> capture = captured;
    if (!capture) {
        if (auto d = capture_time::fromDate(date); d && *d) {
            capture = *d;
        }
    }
    std::optional<QString> source;
    if (captured) {
        source = clip.captureTimeSource;
    } else if (capture) {
        source = QString::fromLatin1(capture_time::DateFallbackSource);
    }
    QString id = nextRunId(db, date);
    RunRecord run
        = RunRecord::make(id, course.id, date, clip.filename, clip.sourceFps, snapshot.snapshot->frames);
    run.captureTime = capture;
    run.captureTimeSource = source;
    run.sourcePath = clip.sourcePath;
    run.fingerprint = fingerprint;
    run.committed = true;
    run.ignored = false;
    run.committedAt = nowUtc;
    db.runs.push_back(std::move(run));
    return id;
}

QString nextRunId(const TimerDatabase &db, const QString &date)
{
    const QString stem = QStringLiteral("run_") + QString(date).replace(QLatin1Char('-'), QLatin1Char('_'));
    for (int i = 1;; ++i) {
        const QString id = QStringLiteral("%1_%2").arg(stem).arg(i, 3, 10, QLatin1Char('0'));
        if (db.runById(id) == nullptr) {
            return id;
        }
    }
}

QString utcNow()
{
    return utcTimestamp();
}

} // namespace ghostrun::timer
