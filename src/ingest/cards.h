#pragma once

// Camera cards the system has mounted (was crates/ingest/src/cards.rs): a
// removable filesystem under a `media` folder (`/run/media/<user>/<label>`,
// `/media/<user>/<label>`) with a `DCIM` folder at its top, the folder every
// camera writes. Found from the mount table, so a card is recognised however
// often it's reinserted, and whatever path it lands on.

#include <QString>
#include <functional>
#include <vector>

namespace ghostrun::ingest::cards {

struct Card {
    /// Where it's mounted.
    QString path;
    /// Its label (the mount folder's name).
    QString name;
    bool operator==(const Card &) const = default;
};

/// The cards mounted now.
std::vector<Card> find();
/// The cards in a mount table; `camera` says whether a mount point holds a
/// camera's folders.
std::vector<Card> parse(const QString &mountinfo, const std::function<bool(const QString &)> &camera);

} // namespace ghostrun::ingest::cards
