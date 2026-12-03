#pragma once

// What an import is made of, and how the journal stores it (was
// crates/ingest/src/model.rs). The JSON is serde's, field for field, so the
// Rust app and this one read each other's journals.

#include "base/error.h"
#include "base/json.h"
#include "ingest/probe.h"
#include "ingest/settings.h"

#include <QString>
#include <QStringList>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <variant>
#include <vector>

struct stat;

namespace ghostrun::ingest {

/// Bounds active assets and the number of temporary local originals.
inline constexpr std::size_t MaxInFlight = 2;

/// A cancel request shared by everything working on one job.
class Cancel {
public:
    void request() const { m_flag->store(true); }
    [[nodiscard]] bool requested() const { return m_flag->load(); }
    /// Fails once canceled.
    [[nodiscard]] Result<void> check() const;

private:
    std::shared_ptr<std::atomic<bool>> m_flag = std::make_shared<std::atomic<bool>>(false);
};

enum class Stage : std::uint8_t {
    Pending,
    Copying,
    Staging,
    Checking,
    Converting,
    AwaitingArchive,
    Verified,
    NotRequested,
    Failed,
    Canceled,
    Interrupted,
};
/// What the window shows: "Copying original".
QString stageName(Stage stage);
/// What the journal stores: "Copying".
QString stageKey(Stage stage);
std::optional<Stage> stageFromKey(const QString &key);

struct Identity {
    std::uint64_t dev = 0;
    std::uint64_t ino = 0;
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
    std::int64_t mtimeNs = 0;
    std::int64_t ctime = 0;
    std::int64_t ctimeNs = 0;

    static Identity of(const struct stat &st);
    bool operator==(const Identity &) const = default;
};

struct Candidate {
    QString relative;
    Identity identity;
    std::optional<Probe> probe;
    std::optional<QString> probeError;
    bool selected = false;
    bool editing = false;
    std::optional<QString> sidecarFor;
};

struct Evidence {
    QString sha256;
    std::uint64_t bytes = 0;
    QString checkedAt;
    QStringList checks;
};

struct Attempt {
    QString id;
    QString startedAt;
    std::optional<QString> archivePartial;
    std::optional<QString> editingPartial;
    /// Temporary source copy on a local editing destination; never a published original.
    std::optional<QString> stagingPartial;
    std::optional<QString> error;
};

struct Item {
    Candidate source;
    QString archivePath;
    std::optional<QString> editingPath;
    Stage archive = Stage::Pending;
    Stage editing = Stage::Pending;
    std::optional<Evidence> archiveEvidence;
    std::optional<Evidence> inputEvidence;
    std::optional<Evidence> outputEvidence;
    std::vector<Attempt> attempts;
    std::optional<QString> error;
    QStringList notices;

    [[nodiscard]] bool complete() const;
};

struct Batch {
    std::uint32_t schema = 1;
    QString id;
    QString createdAt;
    Settings settings;
    QString profile;
    std::optional<QString> tools;
    std::vector<Item> items;
    std::uint64_t skipped = 0;
    QString status;
    std::uint64_t archiveBytes = 0;
    std::uint64_t editingBytes = 0;
    QStringList storageNotes;

    [[nodiscard]] std::uint64_t stagingBytes() const;
    [[nodiscard]] double verifiedFraction() const;
    /// Whether the card can be wiped: an import whose every selected original
    /// is verified in the archive. Files left unselected aren't archived.
    [[nodiscard]] bool safeToWipe() const;
    [[nodiscard]] QString summary() const;
};

std::uint64_t stagingReserve(const Settings &settings, const std::vector<Item> &items);

// serde's JSON for each, and back.
Json toJson(const Identity &v);
Json toJson(const Candidate &v);
Json toJson(const Evidence &v);
Json toJson(const Attempt &v);
Json toJson(const Item &v);
Json toJson(const Batch &v);
Result<Item> itemFromJson(const Json &json);
Result<Batch> batchFromJson(const Json &json);
Result<Item> parseItem(const QByteArray &text);
Result<Batch> parseBatch(const QByteArray &text);

enum class Lane : std::uint8_t { Archive, LocalCopy, Editing };
Lane laneForStage(const QString &stage);
QString laneLabel(Lane lane);

struct ActivityEvent {
    Lane lane = Lane::Archive;
    std::size_t item = 0;
    bool active = false;
};
struct ProgressEvent {
    std::size_t item = 0;
    QString stage;
    std::uint64_t bytes = 0;
    std::uint64_t total = 0;
};
struct ItemEvent {
    std::size_t index = 0;
    Item item;
};
struct MessageEvent {
    QString text;
};
using Event = std::variant<ActivityEvent, ProgressEvent, ItemEvent, MessageEvent>;

/// A bounded queue of events from a running job (Rust's `sync_channel`):
/// `send` waits for room, `trySend` drops the event when there is none.
/// Once closed, sends are dropped and `receive` drains what's left.
class EventChannel {
public:
    explicit EventChannel(std::size_t capacity = 64)
        : m_capacity(capacity)
    {
    }
    void send(Event event);
    void trySend(Event event);
    /// The next event, waiting up to `timeoutMs` (negative: no limit);
    /// nothing on timeout, or when closed and empty.
    std::optional<Event> receive(int timeoutMs = -1);
    void close();

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::deque<Event> m_queue;
    std::size_t m_capacity;
    bool m_closed = false;
};
/// Where a job's events go; none drops them.
using Events = std::shared_ptr<EventChannel>;

void send(const Events &events, Event event);
void progress(
    const Events &events, std::size_t item, const QString &stage, std::uint64_t bytes, std::uint64_t total);

/// Now, as chrono's `Utc::now().to_rfc3339()`: "2026-08-27T06:58:59.987654+00:00".
QString now();
/// A new random UUID, as text.
QString newId();

} // namespace ghostrun::ingest
