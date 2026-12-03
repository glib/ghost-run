#pragma once

// Videos (was crates/library/src/videos.rs, decision 0005): a video is one
// Resolve timeline. Ghost Run keeps its title, kind, status, the clips that
// go in it in order (part of each, timer overlay or not), cards between
// them, and its usage: the clip ranges in it, as built and as read back from
// the final timeline. Clips are kept by key and by path as last seen.

#include "base/error.h"
#include "library/store.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace ghostrun::library::videos {

enum class Status : std::uint8_t { Planned, InResolve, Published };
inline constexpr std::array AllStatuses {Status::Planned, Status::InResolve, Status::Published};
/// As stored: "planned", "in_resolve", "published".
QString text(Status status);
QString label(Status status);

enum class CardKind : std::uint8_t { Title, End, Chart };
QString label(CardKind kind);

/// A card a kind puts between clips: a title, an end, or a course's
/// personal bests on a chart.
struct Card {
    CardKind kind = CardKind::Title;
    QString text;
    QString subtitle;
    double seconds = 0;
    /// The course a chart is of.
    std::optional<QString> course;

    /// serde's JSON, and reading it back (none if it isn't one).
    [[nodiscard]] QByteArray toJson() const;
    static std::optional<Card> fromJson(const QByteArray &text);
    bool operator==(const Card &) const = default;
};

/// A clip in a video: which part, and whether its run's timer goes on. Or a card.
struct Item {
    /// The clip's key.
    QString clip;
    /// Where the clip was when it was added (or last found).
    QString path;
    std::int64_t firstFrame = 0;
    std::int64_t frames = 0;
    /// The run whose timer overlay goes over it, if any.
    std::optional<QString> timer;
    /// A card instead of a clip (`clip` and `path` empty).
    std::optional<Card> card;
    /// Text shown low on the clip the whole time it's on.
    std::optional<QString> caption;

    /// The whole of `clip`, with no timer.
    static Item whole(const Clip &clip);
    static Item ofCard(Card card);
    bool operator==(const Item &) const = default;
};

/// How many frames `clip` has, as catalogued.
std::int64_t frames(const Clip &clip);

struct Video {
    std::int64_t id = 0;
    QString title;
    /// `clips` (chosen clips), or a kind's name.
    QString kind;
    Status status = Status::Planned;
    /// The Resolve project and timeline it was built as, or linked to.
    std::optional<QString> project;
    std::optional<QString> timeline;
    std::optional<QString> link;
    /// When it was published (`YYYY-MM-DD`).
    std::optional<QString> published;
    std::vector<Item> items;
    bool operator==(const Video &) const = default;
};

/// A stretch of a clip used in a video.
struct Use {
    std::int64_t video = 0;
    QString clip;
    std::int64_t firstFrame = 0;
    std::int64_t frames = 0;
    bool operator==(const Use &) const = default;
};
using Usage = std::map<std::int64_t, std::vector<Use>>;

/// A clip on a Resolve timeline, as the bridge reads it.
struct OnTimeline {
    QString path;
    std::int64_t firstFrame = 0;
    std::int64_t frames = 0;
};

/// Which catalogued clip each timeline item is, as items in timeline order
/// with no timer; and the names of files that aren't in the catalog.
std::pair<std::vector<Item>, QStringList> matchTimeline(
    const std::vector<Clip> &clips, const std::vector<OnTimeline> &found);

/// Which kinds of video a clip is in.
struct Used {
    bool unpublished = false;
    bool published = false;
    bool operator==(const Used &) const = default;
};
/// Each clip key's videos, for the Library's views.
QHash<QString, Used> clipUses(const std::vector<Video> &videos, const Usage &usage);
/// The clips of `video` that no other unpublished video needs.
QSet<QString> freeable(std::int64_t video, const std::vector<Video> &videos, const Usage &usage);

// ---- The catalog ----

/// Every video, newest first.
Result<std::vector<Video>> videos(Library &library);
Result<std::optional<Video>> video(Library &library, std::int64_t id);
/// A new planned video; its id.
Result<std::int64_t> newVideo(Library &library, const QString &title, const QString &kind);
/// Saves a video's title, status, Resolve names, link and date (not its items).
Result<void> saveVideo(Library &library, const Video &v);
/// Replaces a video's clips.
Result<void> setItems(Library &library, std::int64_t video, const std::vector<Item> &items);
/// Adds clips to the end of a video, skipping ones already in it; how many were added.
Result<std::size_t> addItems(Library &library, std::int64_t video, const std::vector<Item> &items);
Result<void> deleteVideo(Library &library, std::int64_t id);
/// Replaces a video's usage from `source` (`built` or `timeline`).
Result<void> setUsage(
    Library &library, std::int64_t video, const QString &source, const std::vector<Use> &uses);
/// The videos whose usage was read back from their timeline.
Result<std::set<std::int64_t>> readBack(Library &library);
/// Each video's usage: what was read from its timeline if that's been done, else what was built.
Result<Usage> usage(Library &library);

} // namespace ghostrun::library::videos
