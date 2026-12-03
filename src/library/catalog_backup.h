#pragma once

// A daily copy of the catalog and the run database on the NAS (was
// crates/library/src/catalog_backup.rs), in `<archive>/.ghost-run/backups/`.
// One copy a day per machine, named after it (`library-<machine>-<date>`),
// the newest `Keep` of each kind kept per machine; only files this module
// names are ever removed.
//
// SQLite never writes to the share: the library is copied into a local
// staging folder first; then plain file copies go to the share under a
// hidden temporary name, are synced, read back and compared, and renamed.
// Each file is tried on its own, and the share's part has a time limit, so a
// hung mount is reported rather than waited on for ever.

#include "base/error.h"
#include "library/store.h"

#include <QDate>
#include <QString>
#include <QStringList>
#include <chrono>
#include <optional>

namespace ghostrun::library::catalog_backup {

/// How many daily copies of each file are kept.
inline constexpr std::size_t Keep = 30;
/// How long the copies onto the share may take.
inline constexpr std::chrono::seconds ShareTimeout {120};

struct Report {
    /// Files written this time (none when today's copies exist).
    QStringList written;
    /// Old copies removed.
    std::size_t removed = 0;
    /// What couldn't be backed up, and why.
    QStringList failed;
    bool operator==(const Report &) const = default;
};

/// The backup folder for an archive.
QString folder(const QString &archive);

/// Backs up the library and, if given, the run database into `archive`'s
/// backup folder for `today`, unless today's copies are there already.
/// `staging` is a local folder the library is copied into first. Fails only
/// when the share isn't there; each file's failure is in the report.
Result<Report> run(Library &library, const std::optional<QString> &runDatabase, const QString &archive,
    const QDate &today, const QString &staging);
/// The same, as machine `machine`, with the share's part limited to `timeout`.
Result<Report> runWith(Library &library, const std::optional<QString> &runDatabase, const QString &archive,
    const QDate &today, const QString &staging, const QString &machine, std::chrono::milliseconds timeout);

/// Copies `src` into `dir` as `name` with plain file writes: a hidden
/// temporary name, synced, read back and compared, then renamed.
Result<QString> copyChecked(const QString &src, const QString &dir, const QString &name);
/// Whether two files hold the same bytes.
Result<bool> sameBytes(const QString &a, const QString &b);

} // namespace ghostrun::library::catalog_backup
