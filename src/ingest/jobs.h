#pragma once

// The job journal (was crates/ingest/src/jobs.rs): `jobs.sqlite3` with each
// batch's header and items as serde JSON, and `application.lock`, which one
// Ghost Run (and its supervised FFmpeg children) holds while importing.

#include "base/sqlite.h"
#include "ingest/fd.h"
#include "ingest/model.h"

namespace ghostrun::ingest {

class Jobs {
public:
    /// Opens the journal in `dir`, taking its lock; batches left running are
    /// marked interrupted.
    static Result<Jobs> open(const QString &dir);

    Jobs(Jobs &&) noexcept = default;
    Jobs &operator=(Jobs &&) noexcept = default;
    Jobs(const Jobs &) = delete;
    Jobs &operator=(const Jobs &) = delete;
    ~Jobs() = default;

    [[nodiscard]] int lockFd() const { return m_lock.get(); }
    Result<void> save(const Batch &batch);
    Result<void> saveItem(const Batch &batch, std::size_t index);
    [[nodiscard]] Result<Batch> load(const QString &id);
    /// Every batch, newest first.
    [[nodiscard]] Result<std::vector<Batch>> history();

private:
    Jobs() = default;
    Result<void> saveIndices(const Batch &batch, const std::vector<std::size_t> &indices);

    // Declared first, released last: after the database closes, as in Rust.
    Fd m_lock;
    sqlite::Database m_db;
};

/// An original the journal has verified in the archive, and its editing copy
/// if that was verified too. Absolute paths, as the batch's locations were
/// set when it ran.
struct Archived {
    QString original;
    std::optional<QString> editing;
    /// When the archive copy was last checked against the source.
    QString verifiedAt;
    /// The source file, as it was when imported: its path under the
    /// source folder (the card), size and modification time. A card put back
    /// in shows the same, so its files can be recognised as imported.
    QString sourceRelative;
    std::uint64_t sourceSize = 0;
    std::int64_t sourceMtime = 0;
    bool operator==(const Archived &) const = default;
};

/// Every verified original in the journal in `dir`, read without taking the
/// application lock (the Import page holds it while open): read-only, so it
/// never changes the journal. A missing journal has none.
Result<std::vector<Archived>> archived(const QString &dir);

} // namespace ghostrun::ingest
