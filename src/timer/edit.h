#pragma once

// Changes the app makes to a database: moving runs to another course,
// ignoring and deleting them, adding and renaming courses. Each applies
// whole or fails without changing anything, and none can leave a run whose
// markers don't fit its course.

#include "base/error.h"
#include "timer/database.h"

#include <QStringList>

namespace ghostrun::timer::edit {

/// Kinds of `Error` from these edits.
enum EditErrorKind { NoCourse = 1, NoRun, SectorMismatch, NoName, NoSectors, DuplicateName };

/// Moves runs to another course with the same number of sectors.
Result<void> moveRuns(TimerDatabase &db, const QStringList &ids, const QString &courseId);
Result<void> setIgnored(TimerDatabase &db, const QStringList &ids, bool ignored);
Result<void> deleteRuns(TimerDatabase &db, const QStringList &ids);
/// Adds a course and returns its id: the name in lower case with
/// underscores (`Lower Whistler A-Line` → `lower_whistler_a_line`), unique.
Result<QString> addCourse(TimerDatabase &db, const QString &name, std::int64_t sectorCount);
/// Renames a course; its id stays.
Result<void> renameCourse(TimerDatabase &db, const QString &courseId, const QString &name);

} // namespace ghostrun::timer::edit
