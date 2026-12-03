#pragma once

// Linux directory-descriptor storage contract (was crates/ingest/src/storage.rs).
// Every descent rejects symlinks and mount crossings.

#include "base/error.h"
#include "ingest/fd.h"
#include "ingest/settings.h"

#include <QString>
#include <cstdint>
#include <optional>
#include <vector>

namespace ghostrun::ingest {

struct Mount {
    QString id;
    QString device;
    QString root;
    QString point;
    QString fsType;
    QString source;

    /// What a destination remembers: "cifs|//nas/video|/".
    [[nodiscard]] QString stable() const;
};

std::vector<Mount> parseMounts(const QString &text);
/// The mount `path` (absolute, resolved) is on.
Result<Mount> mountFor(const QString &path);

/// A folder opened once and reached only through its descriptor.
class Root {
public:
    static Result<Root> source(const QString &path);
    static Result<Root> destination(const Destination &d);

    Root(Root &&) noexcept = default;
    Root &operator=(Root &&) noexcept = default;
    Root(const Root &) = delete;
    Root &operator=(const Root &) = delete;
    ~Root() = default;

    /// Fails if the folder's mount or the folder itself changed since opening.
    [[nodiscard]] Result<void> validate() const;
    /// A regular file under the folder, for reading.
    [[nodiscard]] Result<Fd> read(const QString &relative) const;
    /// A new file (never an existing one), creating its folders.
    [[nodiscard]] Result<Fd> create(const QString &relative) const;
    [[nodiscard]] Result<bool> exists(const QString &relative) const;
    /// Renames `tmp` to `target` without replacing anything; whether the
    /// folder's sync is supported.
    [[nodiscard]] Result<bool> publish(const QString &tmp, const QString &target) const;
    /// Removes one of our `.ri-*.partial` files.
    [[nodiscard]] Result<void> removeOwned(const QString &relative) const;
    /// Checks no-clobber publication works here; a note saying so.
    [[nodiscard]] Result<QString> capabilities() const;
    [[nodiscard]] Result<std::uint64_t> freeBytes() const;
    [[nodiscard]] std::uint64_t device() const { return m_dev; }
    [[nodiscard]] bool sameFilesystem(const Root &other) const;
    [[nodiscard]] const QString &path() const { return m_path; }

private:
    Root() = default;
    static Result<Root> open(const QString &path, std::optional<Destination> expected);
    struct Parent {
        Fd dir;
        QByteArray name;
    };
    [[nodiscard]] Result<Parent> parent(const QString &relative, bool create) const;

    QString m_path;
    Fd m_dir;
    Mount m_mount;
    std::uint64_t m_dev = 0;
    std::uint64_t m_ino = 0;
    std::optional<Destination> m_expected;
};

/// fsync on a folder: false where the filesystem doesn't support it.
Result<bool> syncDir(const Fd &dir);
/// Fails when any two of `paths` overlap, directly or through mount aliases.
Result<void> rejectOverlap(const QStringList &paths);
/// ASCII encoding is reversible and case-fold safe, even for non-UTF8 names. Uppercase is escaped.
Result<QString> safeRelative(const QString &path);
/// realpath(3).
Result<QString> canonicalize(const QString &path);

} // namespace ghostrun::ingest
