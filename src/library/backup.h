#pragma once

// Whether each clip's original is safely on the NAS (was
// crates/library/src/backup.rs), from the Import page's journal: an editing
// copy the journal made, or an original it archived, counts once its archive
// copy is verified and still there. Everything else is local only.

#include <QHash>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace ghostrun::library::backup {

/// An original the import journal verified in the archive (absolute paths).
struct Archived {
    QString original;
    std::optional<QString> editing;
    QString verifiedAt;
    bool operator==(const Archived &) const = default;
};

struct Backup {
    enum class Kind : std::uint8_t {
        /// Not imported through Ghost Run: no verified copy on the NAS.
        LocalOnly,
        /// An editing copy whose original is verified on the NAS.
        OnNas,
        /// The verified original itself (a NAS folder in the Library).
        IsOriginal,
        /// Verified once, but the original isn't there now.
        Missing,
    };
    Kind kind = Kind::LocalOnly;
    /// OnNas, Missing: the original.
    QString original;
    /// OnNas, IsOriginal: when it was verified.
    QString verifiedAt;

    bool operator==(const Backup &) const = default;
    [[nodiscard]] bool isSafe() const { return kind == Kind::OnNas || kind == Kind::IsOriginal; }
};

/// Each clip's backup state. `exists` says whether an archived original is
/// still there (a stat on the share).
QHash<QString, Backup> states(const QStringList &clips, const std::vector<Archived> &archived,
    const std::function<bool(const QString &)> &exists);

} // namespace ghostrun::library::backup
