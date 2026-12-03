#pragma once

// Saving a database the app has edited, carefully: never over changes made
// by someone else since it was loaded, never into an invalid database, and
// always with a backup of what was there.

#include "base/error.h"
#include "timer/database.h"

#include <QStringList>
#include <optional>
#include <utility>

namespace ghostrun::timer {

/// Backups kept beside the database.
inline constexpr int KeepBackups = 20;

/// Kinds of `Error` from `DatabaseFile::save` (database errors keep theirs).
enum SaveErrorKind { SaveChangedOnDisk = 100, SaveInvalid, SaveBackup };

/// A database file and what it held when loaded.
class DatabaseFile {
public:
    static Result<std::pair<DatabaseFile, TimerDatabase>> load(const QString &path);

    [[nodiscard]] const QString &path() const { return m_path; }
    /// Whether the file is still as it was loaded.
    [[nodiscard]] bool unchanged() const;
    /// Writes `db` over the file, backing up the old one first.
    Result<void> save(const TimerDatabase &db);
    /// `<dir>/<name>.backups/`, where the copies go.
    [[nodiscard]] QString backupDir() const;

private:
    Result<void> backup() const;

    QString m_path;
    /// The file's hash when loaded; nothing if it didn't exist.
    std::optional<QString> m_loaded;
    /// Problems the database already had (not blamed on an edit).
    QStringList m_knownErrors;
};

} // namespace ghostrun::timer
