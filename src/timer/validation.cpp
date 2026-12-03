#include "timer/validation.h"

#include "timer/capturetime.h"
#include "timer/database.h"
#include "timer/markers.h"
#include "timer/timing.h"

#include <QHash>

namespace ghostrun::timer {

namespace {

/// Ids that appear more than once, in order of first appearance.
QStringList duplicates(const QStringList &ids)
{
    QStringList order;
    QHash<QString, int> counts;
    for (const QString &id : ids) {
        if (counts[id]++ == 0) {
            order << id;
        }
    }
    QStringList out;
    for (const QString &id : order) {
        if (counts.value(id) > 1) {
            out << id;
        }
    }
    return out;
}

} // namespace

QStringList validateDatabase(const TimerDatabase &database)
{
    QStringList errors;
    QStringList courseIds;
    for (const auto &c : database.courses) {
        courseIds << c.id;
    }
    for (const QString &id : duplicates(courseIds)) {
        errors << QStringLiteral("duplicate course id: %1").arg(id);
    }
    // Later courses with the same id win, as in Python's dict.
    QHash<QString, const Course *> courses;
    for (const auto &c : database.courses) {
        courses.insert(c.id, &c);
    }
    for (const auto &course : database.courses) {
        if (course.id.trimmed().isEmpty()) {
            errors << QStringLiteral("course id is required");
        }
        if (course.name.trimmed().isEmpty()) {
            errors << QStringLiteral("course %1 name is required").arg(course.id);
        }
        if (course.sectorCount < 1) {
            errors << QStringLiteral("course %1 sector_count must be at least 1").arg(course.id);
        }
    }
    QStringList runIds;
    for (const auto &r : database.runs) {
        runIds << r.id;
    }
    for (const QString &id : duplicates(runIds)) {
        errors << QStringLiteral("duplicate run id: %1").arg(id);
    }
    QStringList sources;
    for (const char *s : capture_time::Sources) {
        sources << QString::fromLatin1(s);
    }
    for (const auto &run : database.runs) {
        const Course *course = courses.value(run.courseId);
        if (course == nullptr) {
            errors << QStringLiteral("run %1 references missing course %2").arg(run.id, run.courseId);
            continue;
        }
        if (std::isnan(run.sourceFps) || run.sourceFps <= 0.0) {
            errors << QStringLiteral("run %1 source_fps must be greater than 0").arg(run.id);
            continue;
        }
        if (run.captureTimeSource && !sources.contains(*run.captureTimeSource)) {
            errors << QStringLiteral("run %1 capture_time_source must be one of %2")
                          .arg(run.id, sources.join(QStringLiteral(", ")));
        }
        if (run.captureTime) {
            if (auto n = capture_time::normalize(*run.captureTime); !n) {
                errors << QStringLiteral("run %1 capture_time is invalid: %2").arg(run.id, n.error().message);
            }
        }
        const auto snapshot = parseMarkerSnapshot(rawMarkers(run.markerFrames), *course);
        if (!snapshot.ok()) {
            if (snapshot.badSectorCount) {
                errors << QStringLiteral("run %1: %2").arg(run.id, snapshot.message());
            } else {
                for (const QString &m : snapshot.errors) {
                    errors << QStringLiteral("run %1: %2").arg(run.id, m);
                }
            }
        } else if (auto t = computeTiming(*snapshot.snapshot, *course, run.sourceFps); !t) {
            errors << QStringLiteral("run %1: %2").arg(run.id, t.error().message);
        }
    }
    return errors;
}

} // namespace ghostrun::timer
