#pragma once

// Features (was crates/library/src/features.rs): a spot on a trail, a jump
// or a drop, and the clips that are attempts at it, each landed, crashed or
// not said. Kept by clip key, like tags; a clip is an attempt at one feature
// at most.

#include "base/error.h"

#include <QString>
#include <QStringList>
#include <cstdint>
#include <vector>

namespace ghostrun::library {
class Library;
}

namespace ghostrun::library::features {

enum class Outcome : std::uint8_t {
    Landed,
    Crashed,
    /// Not said (yet).
    Unknown,
};

/// "Landed", "Crashed", or nothing.
QString label(Outcome outcome);

struct Attempt {
    /// The clip's key.
    QString clip;
    Outcome outcome = Outcome::Unknown;
    bool operator==(const Attempt &) const = default;
};

struct Feature {
    std::int64_t id = 0;
    QString name;
    /// In no particular order: kinds put them in the order recorded.
    std::vector<Attempt> attempts;

    [[nodiscard]] const Attempt *attempt(const QString &clip) const;
    bool operator==(const Feature &) const = default;
};

/// Every feature, by name, with its attempts.
Result<std::vector<Feature>> features(Library &library);
/// The feature called `name` (any case), made if it's new; its id.
Result<std::int64_t> feature(Library &library, const QString &name);
/// Makes these clips attempts at `feature` with this outcome (moving them from another).
Result<void> setAttempts(Library &library, std::int64_t feature, const QStringList &clips, Outcome outcome);
/// These clips aren't attempts at anything.
Result<void> removeAttempts(Library &library, const QStringList &clips);
Result<void> renameFeature(Library &library, std::int64_t id, const QString &name);
/// Deletes a feature; its clips stay in the Library.
Result<void> deleteFeature(Library &library, std::int64_t id);

} // namespace ghostrun::library::features
