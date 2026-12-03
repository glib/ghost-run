#pragma once

// What only Liam can say about the footage (was
// crates/library/src/organise.rs): rides (clips grouped by when they were
// recorded, with a name), tags, pick/reject flags and collections. Kept by
// each clip's key (its file name and size), so they stay with a clip that
// moves on the NAS. Rides aren't stored: only their names, on their first clip.

#include "base/error.h"
#include "library/features.h"
#include "library/store.h"

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <optional>
#include <set>
#include <vector>

namespace ghostrun::library::organise {

/// A gap longer than this (in seconds) between one clip's end and the next
/// one's start starts a new ride.
inline constexpr std::int64_t RideGapSeconds = std::int64_t {3} * 60 * 60;

/// A clip's key: its lower-case file name and size.
QString key(const Clip &clip);

enum class Flag : std::uint8_t { Pick, Reject };

struct Collection {
    std::int64_t id = 0;
    QString name;
    /// Its clips' keys.
    QSet<QString> clips;
    bool operator==(const Collection &) const = default;
};

/// Clips recorded close together.
struct Ride {
    /// Its first clip's key: what the ride is known by in the panel.
    QString id;
    QDateTime start;
    QDateTime end;
    /// Keys, in recording order.
    QStringList clips;
    /// As named, if it has been.
    std::optional<QString> name;

    /// Its name, else when it was: "Sun 24 Nov 2026, 09:30".
    [[nodiscard]] QString title() const;
    bool operator==(const Ride &) const = default;
};

/// Everything here, read at once.
struct Catalog {
    QHash<QString, std::set<QString>> tags;
    QHash<QString, Flag> flags;
    /// By name.
    std::vector<Collection> collections;
    /// Clip key → the name of the ride it's in (kept on one clip per ride).
    QHash<QString, QString> rideNames;
    /// Clip key → the name of the Strava activity it was filmed in.
    QHash<QString, QString> activityNames;
    /// By name.
    std::vector<features::Feature> features;

    /// Every tag in use, sorted, with how many clips have it.
    [[nodiscard]] std::vector<std::pair<QString, std::size_t>> allTags() const;
    /// The rides `clips` make, named by hand or else after their Strava activity.
    [[nodiscard]] std::vector<Ride> rides(const std::vector<Clip> &clips) const;
    [[nodiscard]] const std::set<QString> *tagsOf(const QString &key) const;
};

/// The rides `clips` make, newest first. Clips with no recording time are in none.
std::vector<Ride> rides(const std::vector<Clip> &clips, const QHash<QString, QString> &names);

Result<Catalog> catalog(Library &library);
/// Flags these clips, or clears their flag.
Result<void> setFlag(Library &library, const QStringList &clips, std::optional<Flag> flag);
Result<void> addTag(Library &library, const QStringList &clips, const QString &tag);
Result<void> removeTag(Library &library, const QStringList &clips, const QString &tag);
/// The collection called `name` (any case), made if there's none.
Result<std::int64_t> collection(Library &library, const QString &name);
Result<void> renameCollection(Library &library, std::int64_t id, const QString &name);
Result<void> deleteCollection(Library &library, std::int64_t id);
Result<void> addToCollection(Library &library, std::int64_t id, const QStringList &clips);
Result<void> removeFromCollection(Library &library, std::int64_t id, const QStringList &clips);
/// Names the ride made of these clips (an empty name clears it), on its first clip only.
Result<void> nameRide(Library &library, const Ride &ride, const QString &name);

} // namespace ghostrun::library::organise
