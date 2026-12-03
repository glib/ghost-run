#include "timer/file.h"

#include "timer/validation.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <cerrno>

namespace ghostrun::timer {

namespace {

/// The file's SHA-256, nothing if it doesn't exist; an error otherwise.
Result<std::optional<QString>> readHash(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        const int err = errno;
        if (err == ENOENT) {
            return std::optional<QString>();
        }
        return fail(QStringLiteral("%1 (os error %2)").arg(osErrorText(err)).arg(err));
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    return std::optional<QString>(QString::fromLatin1(h.result().toHex()));
}

} // namespace

Result<std::pair<DatabaseFile, TimerDatabase>> DatabaseFile::load(const QString &path)
{
    auto loaded = readHash(path);
    if (!loaded) {
        return fail(
            DbWrite, QStringLiteral("could not write database %1: %2").arg(path, loaded.error().message));
    }
    auto db = TimerDatabase::load(path);
    if (!db) {
        return std::unexpected(db.error());
    }
    DatabaseFile file;
    file.m_path = path;
    file.m_loaded = *loaded;
    file.m_knownErrors = validateDatabase(*db);
    return std::pair { std::move(file), std::move(*db) };
}

bool DatabaseFile::unchanged() const
{
    const auto now = readHash(m_path);
    return now.has_value() && *now == m_loaded;
}

Result<void> DatabaseFile::save(const TimerDatabase &db)
{
    if (!unchanged()) {
        return fail(SaveChangedOnDisk,
            QStringLiteral("%1 changed since it was loaded (the Resolve script, or another copy of the "
                           "app?); reload it and make the change again")
                .arg(m_path));
    }
    QStringList fresh;
    for (const QString &e : validateDatabase(db)) {
        if (!m_knownErrors.contains(e)) {
            fresh << e;
        }
    }
    if (!fresh.isEmpty()) {
        return fail(SaveInvalid,
            QStringLiteral("the change would make the database invalid: %1")
                .arg(fresh.join(QStringLiteral("; "))));
    }
    if (m_loaded) {
        if (auto b = backup(); !b) {
            return fail(
                SaveBackup, QStringLiteral("could not back up the database: %1").arg(b.error().message));
        }
    }
    if (auto saved = db.save(m_path); !saved) {
        return saved;
    }
    if (auto h = readHash(m_path); h) {
        m_loaded = *h;
    } else {
        m_loaded.reset();
    }
    m_knownErrors = validateDatabase(db);
    return {};
}

QString DatabaseFile::backupDir() const
{
    const QFileInfo info(m_path);
    return info.dir().filePath(info.fileName() + QStringLiteral(".backups"));
}

Result<void> DatabaseFile::backup() const
{
    const QString dir = backupDir();
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("could not make %1").arg(dir));
    }
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss.zzz"));
    const QString target = QDir(dir).filePath(stamp + QStringLiteral(".yaml"));
    QFile::remove(target);
    if (!QFile::copy(m_path, target)) {
        return fail(QStringLiteral("could not copy %1 to %2").arg(m_path, target));
    }
    QStringList backups = QDir(dir).entryList({ QStringLiteral("*.yaml") }, QDir::Files, QDir::Name);
    std::sort(backups.begin(), backups.end());
    const auto excess = std::max<qsizetype>(backups.size() - KeepBackups, 0);
    for (qsizetype i = 0; i < excess; ++i) {
        QFile::remove(QDir(dir).filePath(backups[i]));
    }
    return {};
}

} // namespace ghostrun::timer
