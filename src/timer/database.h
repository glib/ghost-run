#pragma once

// The YAML run database (schema v2; v1 files load and are saved as v2), read
// and written exactly as every earlier tool did.

#include "base/error.h"
#include "timer/models.h"

#include <vector>

namespace ghostrun::timer {

/// Kinds of `Error` the database gives.
enum DatabaseErrorKind {
    DbRead = 1,
    DbParse,
    DbNotMapping,
    DbUnsupportedSchema,
    DbInvalid,
    DbWrite,
    DbCourseNotFound,
};

struct TimerDatabase {
    std::vector<Course> courses;
    std::vector<RunRecord> runs;

    /// Loads a database; a missing file is an empty one.
    static Result<TimerDatabase> load(const QString &path);
    /// Parses database text; `path` is only used in messages.
    static Result<TimerDatabase> fromYaml(const QString &text, const QString &path);
    /// The database as YAML, in the Python tool's layout and key order.
    [[nodiscard]] QString toYaml() const;
    /// Saves atomically through `<name>.tmp`, removed if anything fails.
    [[nodiscard]] Result<void> save(const QString &path) const;

    [[nodiscard]] Result<const Course *> courseById(const QString &courseId) const;
    [[nodiscard]] const RunRecord *runById(const QString &runId) const;
    /// Replaces the run with the same id, or appends it.
    void upsertRun(RunRecord run);

    bool operator==(const TimerDatabase &) const = default;
};

} // namespace ghostrun::timer
