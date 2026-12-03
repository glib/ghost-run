#include "ingest/pipeline.h"

#include "ingest/errors.h"
#include "ingest/layout.h"
#include "ingest/media.h"
#include "ingest/paths.h"
#include "ingest/storage.h"
#include "ingest/verification.h"

#include <QCryptographicHash>
#include <QSet>
#include <cerrno>
#include <deque>
#include <future>
#include <map>
#include <thread>

// `?` for a Result<void>.
#define GR_TRY(expr)                                                                                         \
    do {                                                                                                     \
        if (auto tried_ = (expr); !tried_) {                                                                 \
            return std::unexpected(std::move(tried_.error()));                                               \
        }                                                                                                    \
    } while (false)

namespace ghostrun::ingest::pipeline {

// ---- Semaphore and lanes ----

Semaphore::Permit Semaphore::acquire(const std::shared_ptr<Semaphore> &semaphore)
{
    std::unique_lock lock(semaphore->m_mutex);
    semaphore->m_freed.wait(lock, [&] { return semaphore->m_permits > 0; });
    --semaphore->m_permits;
    return Permit(semaphore);
}

void Semaphore::Permit::release()
{
    if (m_owner) {
        {
            const std::scoped_lock lock(m_owner->m_mutex);
            ++m_owner->m_permits;
        }
        m_owner->m_freed.notify_one();
        m_owner.reset();
    }
}

Lanes Lanes::forWorkflow(Workflow workflow)
{
    Lanes lanes;
    if (workflow == Workflow::Convert) {
        lanes.editing = std::make_shared<Semaphore>(2);
    }
    return lanes;
}

namespace {

constexpr std::uint64_t Reserve = 16ULL * 1024 * 1024;

std::uint64_t saturatingAdd(std::uint64_t a, std::uint64_t b)
{
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

Result<std::uint64_t> checkedAdd(std::uint64_t a, std::uint64_t b, const char *what)
{
    if (b > UINT64_MAX - a) {
        return fail(QString::fromLatin1(what));
    }
    return a + b;
}

/// `context` for an Option: its message when there's nothing.
template<class T> Result<const T *> need(const std::optional<T> &value, const QString &message)
{
    if (!value) {
        return fail(message);
    }
    return &*value;
}

Result<Identity> identityOf(const Fd &file)
{
    auto st = file.stat();
    if (!st) {
        return std::unexpected(st.error());
    }
    return Identity::of(*st);
}

Result<Identity> identityAt(const Root &root, const QString &path)
{
    auto file = root.read(path);
    if (!file) {
        return std::unexpected(file.error());
    }
    return identityOf(*file);
}

/// An identity check: `message` unless the file at `path` is still `expected`.
Result<void> unchanged(
    const Root &root, const QString &path, const Identity &expected, const QString &message)
{
    auto id = identityAt(root, path);
    if (!id) {
        return std::unexpected(id.error());
    }
    if (!(*id == expected)) {
        return fail(message);
    }
    return {};
}

Result<std::pair<Root, QString>> checkedDestination(const Destination &destination, const QString &label)
{
    const auto check = [&]() -> Result<std::pair<Root, QString>> {
        auto root = Root::destination(destination);
        if (!root) {
            return std::unexpected(root.error());
        }
        auto note = root->capabilities();
        if (!note) {
            return std::unexpected(note.error());
        }
        return std::pair<Root, QString> {std::move(*root), *note};
    };
    auto result = check();
    if (result) {
        return result;
    }
    QString hint;
    if (result.error().os == EACCES || result.error().os == EPERM) {
        hint = destination.shared
            ? QStringLiteral(
                  " Give your Linux user write access through the CIFS mount ownership/permissions, and "
                  "check the NAS account's permission to create, rename, and delete files in this folder.")
            : QStringLiteral(
                  " Choose a writable folder in Settings or give your Linux user permission to create, "
                  "rename, and delete files in this folder.");
    } else if (result.error().os == EROFS) {
        hint = QStringLiteral(
            " This filesystem is read-only. Mount it read-write or choose a writable folder in Settings.");
    }
    return std::unexpected(context(result.error(),
        QStringLiteral("%1 ‘%2’ failed its storage check.%3").arg(label, destination.path, hint)));
}

Result<void> space(const Root &ar, const Root *ed, std::uint64_t archive, std::uint64_t editing)
{
    const auto freeAt = [](const Root &root) { return root.freeBytes(); };
    if (ed != nullptr && ar.sameFilesystem(*ed)) {
        auto free = freeAt(ar);
        if (!free) {
            return std::unexpected(free.error());
        }
        if (*free < saturatingAdd(saturatingAdd(archive, editing), Reserve)) {
            return fail(QStringLiteral("Insufficient space on the combined archive/editing filesystem"));
        }
        return {};
    }
    auto free = freeAt(ar);
    if (!free) {
        return std::unexpected(free.error());
    }
    if (*free < saturatingAdd(archive, Reserve)) {
        return fail(QStringLiteral("Insufficient archive space"));
    }
    if (ed != nullptr) {
        auto edFree = freeAt(*ed);
        if (!edFree) {
            return std::unexpected(edFree.error());
        }
        if (*edFree < saturatingAdd(editing, Reserve)) {
            return fail(QStringLiteral("Insufficient editing space"));
        }
    }
    return {};
}

Result<void> record(Jobs &jobs, const Batch &batch, std::size_t index, const Events &events)
{
    GR_TRY(jobs.saveItem(batch, index));
    send(events, ItemEvent {index, batch.items[index]});
    return {};
}

QString partial(const QString &finalPath, const QString &attempt, const QString &kind)
{
    return paths::join(
        paths::parent(finalPath).value_or(QString()), QStringLiteral(".ri-%1-%2.partial").arg(attempt, kind));
}

Result<Batch> planConversion(
    Settings settings, const std::vector<Candidate> &candidates, const Cancel &cancel)
{
    auto source = Root::source(settings.source);
    if (!source) {
        return std::unexpected(source.error());
    }
    auto destination = need(settings.editing, QStringLiteral("Choose where to save converted files"));
    if (!destination) {
        return std::unexpected(destination.error());
    }
    if (!paths::same(settings.source, (*destination)->path)) {
        GR_TRY(rejectOverlap({settings.source, (*destination)->path}));
    }
    auto checked = checkedDestination(**destination, QStringLiteral("Conversion destination"));
    if (!checked) {
        return std::unexpected(checked.error());
    }
    auto &[editing, note] = *checked;
    std::uint64_t skipped = 0;
    std::vector<Item> items;
    QSet<QString> targets;
    std::uint64_t bytes = 0;
    for (const Candidate &original : candidates) {
        if (!original.selected) {
            ++skipped;
            continue;
        }
        Candidate c = original;
        GR_TRY(cancel.check());
        if (!c.probe) {
            return fail(QStringLiteral(
                "A selected file could not be probed. Select video files or retry its probe."));
        }
        if (c.probe->video() == nullptr) {
            return fail(QStringLiteral("Select decodable video files for conversion: %1").arg(c.relative));
        }
        auto id = identityAt(*source, c.relative);
        if (!id) {
            return std::unexpected(id.error());
        }
        if (!(*id == c.identity)) {
            return fail(QStringLiteral("Source changed since scanning: %1").arg(c.relative));
        }
        const auto filename = paths::fileName(c.relative);
        if (!filename || filename->contains(QChar::ReplacementCharacter)) {
            return fail(QStringLiteral("Conversion requires a UTF-8 filename"));
        }
        const QString path = paths::withFileName(c.relative, *filename + QStringLiteral(".mov"));
        const QString folded = path.toLower();
        if (targets.contains(folded)) {
            return fail(QStringLiteral("Conversion filenames collide on a case-insensitive destination: %1")
                    .arg(path));
        }
        targets.insert(folded);
        auto exists = editing.exists(path);
        if (!exists) {
            return std::unexpected(exists.error());
        }
        if (*exists) {
            return fail(
                QStringLiteral("Conversion output already exists: %1. Choose another output folder or use "
                               "History to recheck a recorded conversion.")
                    .arg(paths::join(editing.path(), path)));
        }
        auto total = checkedAdd(bytes, c.probe->estimate(c.identity.size), "Conversion size overflow");
        if (!total) {
            return std::unexpected(total.error());
        }
        bytes = *total;
        const QStringList notices = c.probe->notices();
        c.editing = true;
        Item item;
        item.source = std::move(c);
        item.editingPath = path;
        item.archive = Stage::NotRequested;
        item.editing = Stage::Pending;
        item.notices = notices;
        items.push_back(std::move(item));
    }
    if (items.empty()) {
        return fail(QStringLiteral("Select at least one video to convert"));
    }
    auto free = editing.freeBytes();
    if (!free) {
        return std::unexpected(free.error());
    }
    if (*free < saturatingAdd(bytes, Reserve)) {
        return fail(QStringLiteral("Insufficient space for converted files"));
    }
    settings.archive.reset();
    auto tools = media::checkTools(cancel);
    if (!tools) {
        return std::unexpected(tools.error());
    }
    Batch b;
    b.schema = 1;
    b.id = newId();
    b.createdAt = now();
    b.settings = std::move(settings);
    b.profile = QString::fromLatin1(Profile);
    b.tools = *tools;
    b.items = std::move(items);
    b.skipped = skipped;
    b.status = QStringLiteral("Ready");
    b.archiveBytes = 0;
    b.editingBytes = bytes;
    b.storageNotes = QStringList {note,
        QStringLiteral(
            "Conversion only: source files stay in place; outputs append .mov to the original filename.")};
    return b;
}

// ---- Workers: bounded archive, local-copy, and conversion lanes. Only the coordinator writes the journal.
// ----

struct Change {
    enum class Kind : std::uint8_t {
        Archive,
        Editing,
        ArchiveEvidence,
        InputEvidence,
        OutputEvidence,
        Notice,
        Tools
    };
    Kind kind = Kind::Notice;
    Stage stage = Stage::Pending;
    Evidence evidence;
    QString text;

    static Change archive(Stage s) { return {Kind::Archive, s, {}, {}}; }
    static Change editing(Stage s) { return {Kind::Editing, s, {}, {}}; }
    static Change withEvidence(Kind k, Evidence e) { return {k, Stage::Pending, std::move(e), {}}; }
    static Change withText(Kind k, QString t) { return {k, Stage::Pending, {}, std::move(t)}; }
};

struct Update {
    std::size_t index = 0;
    Change change;
    /// Empty when journaled, else the journal's error.
    std::promise<std::optional<QString>> ack;
};

struct Done {
    std::size_t index = 0;
    std::uint64_t retry = 0;
    Result<void> archive;
    Result<void> editing;
    /// Set when the worker stopped unexpectedly.
    std::optional<QString> crash;
};

/// What workers send the coordinator.
class Inbox {
public:
    void push(std::variant<Update, Done> message)
    {
        {
            const std::scoped_lock lock(m_mutex);
            m_queue.push_back(std::move(message));
        }
        m_arrived.notify_one();
    }
    std::variant<Update, Done> pop()
    {
        std::unique_lock lock(m_mutex);
        m_arrived.wait(lock, [this] { return !m_queue.empty(); });
        auto message = std::move(m_queue.front());
        m_queue.pop_front();
        return message;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_arrived;
    std::deque<std::variant<Update, Done>> m_queue;
};

/// Journals one change for one item, waiting until it's durable.
struct Save {
    std::size_t index = 0;
    std::shared_ptr<Inbox> inbox;

    [[nodiscard]] Result<void> apply(Change change) const
    {
        std::promise<std::optional<QString>> ack;
        auto done = ack.get_future();
        inbox->push(Update {index, std::move(change), std::move(ack)});
        const auto error = done.get();
        if (error) {
            return fail(*error);
        }
        return {};
    }
};

struct Work {
    Item item;
    Settings settings;
    Save save;
    int lock = -1;
    Cancel cancel;
    Events events;
};

/// Says a lane is busy with an item for as long as it lives.
class Activity {
public:
    Activity(const Work &work, Lane lane)
        : m_events(work.events)
        , m_lane(lane)
        , m_item(work.save.index)
    {
        send(m_events, ActivityEvent {m_lane, m_item, true});
    }
    ~Activity() { send(m_events, ActivityEvent {m_lane, m_item, false}); }
    Activity(const Activity &) = delete;
    Activity &operator=(const Activity &) = delete;
    Activity(Activity &&) = delete;
    Activity &operator=(Activity &&) = delete;

private:
    Events m_events;
    Lane m_lane;
    std::size_t m_item;
};

struct VerifiedArchive {
    Evidence evidence;
    Root root;
    Identity identity;
};
using ArchiveResult = std::expected<std::shared_ptr<VerifiedArchive>, QString>;

struct Staged {
    Evidence evidence;
    Identity identity;
};

struct Prepared {
    Root root;
    std::optional<QString> tmp;
    Evidence evidence;
    Identity identity;
};

Result<Root> editingRoot(const Settings &settings, const QString &missing)
{
    auto d = need(settings.editing, missing);
    if (!d) {
        return std::unexpected(d.error());
    }
    return Root::destination(**d);
}

Result<Evidence> copyStream(const Work &w, const Root &source, const QString &relative,
    const Identity &identity, const Root &target, const QString &tmp, const QString &stage)
{
    auto input = source.read(relative);
    if (!input) {
        return std::unexpected(input.error());
    }
    auto inputId = identityOf(*input);
    if (!inputId) {
        return std::unexpected(inputId.error());
    }
    if (!(*inputId == identity)) {
        return fail(QStringLiteral("Source removed or changed. Rescan before starting a new batch."));
    }
    auto output = target.create(tmp);
    if (!output) {
        return std::unexpected(output.error());
    }
    QCryptographicHash sha(QCryptographicHash::Sha256);
    std::uint64_t bytes = 0;
    std::vector<char> buffer(std::size_t {1024} * 1024);
    while (true) {
        GR_TRY(w.cancel.check());
        GR_TRY(target.validate());
        auto n = input->read(buffer);
        if (!n) {
            return std::unexpected(
                context(n.error(), QStringLiteral("Cannot read source. Reconnect it and retry.")));
        }
        if (*n == 0) {
            break;
        }
        const QByteArrayView chunk(buffer.data(), static_cast<qsizetype>(*n));
        if (auto written = output->writeAll(chunk); !written) {
            return std::unexpected(context(written.error(),
                QStringLiteral("Cannot write %1 to %2. Check permissions, availability, and free space.")
                    .arg(stage, target.path())));
        }
        sha.addData(chunk);
        bytes += *n;
        progress(w.events, w.save.index, stage, bytes, identity.size);
    }
    GR_TRY(source.validate());
    auto after = identityOf(*input);
    if (!after) {
        return std::unexpected(after.error());
    }
    bool same = bytes == identity.size && *after == identity;
    if (same) {
        auto again = identityAt(source, relative);
        if (!again) {
            return std::unexpected(again.error());
        }
        same = *again == identity;
    }
    if (!same) {
        return fail(QStringLiteral("Source changed during copy. Rescan the card."));
    }
    GR_TRY(output->sync());
    Evidence e;
    e.sha256 = QString::fromLatin1(sha.result().toHex());
    e.bytes = bytes;
    e.checkedAt = now();
    e.checks << QStringLiteral("Source stream SHA-256 and stable identity/size/timestamps");
    return e;
}

Result<std::shared_ptr<VerifiedArchive>> archiveOriginal(const Work &w)
{
    const Activity activity(w, Lane::Archive);
    GR_TRY(w.cancel.check());
    auto archiveSetting = need(w.settings.archive, QStringLiteral("Missing archive setting"));
    if (!archiveSetting) {
        return std::unexpected(archiveSetting.error());
    }
    auto ar = Root::destination(**archiveSetting);
    if (!ar) {
        return std::unexpected(ar.error());
    }
    const QString &path = w.item.archivePath;
    auto exists = ar->exists(path);
    if (!exists) {
        return std::unexpected(exists.error());
    }
    if (*exists) {
        GR_TRY(w.save.apply(Change::archive(Stage::Checking)));
        auto expected = need(w.item.archiveEvidence,
            QStringLiteral("Existing archive has no verification evidence. Conflict; nothing overwritten."));
        if (!expected) {
            return std::unexpected(expected.error());
        }
        auto input = ar->read(path);
        if (!input) {
            return std::unexpected(input.error());
        }
        auto identity = identityOf(*input);
        if (!identity) {
            return std::unexpected(identity.error());
        }
        auto actual = verification::hash(
            *input, w.cancel, w.events, w.save.index, QStringLiteral("Rechecking original"));
        if (!actual) {
            return std::unexpected(actual.error());
        }
        GR_TRY(verification::compareHash(*actual, **expected));
        GR_TRY(ar->validate());
        GR_TRY(unchanged(*ar, path, *identity, QStringLiteral("Original changed during verification")));
        GR_TRY(w.save.apply(Change::archive(Stage::Verified)));
        return std::make_shared<VerifiedArchive>(VerifiedArchive {*actual, std::move(*ar), *identity});
    }
    GR_TRY(w.save.apply(Change::archive(Stage::Copying)));
    auto source = withContext(Root::source(w.settings.source),
        QStringLiteral("Source unavailable. Reconnect the original card or select its current mount."));
    if (!source) {
        return std::unexpected(source.error());
    }
    const Attempt *attempt = w.item.attempts.empty() ? nullptr : &w.item.attempts.back();
    if (attempt == nullptr || !attempt->archivePartial) {
        return fail(QStringLiteral("Missing archive attempt path"));
    }
    const QString &tmp = *attempt->archivePartial;
    auto expected = copyStream(w, *source, w.item.source.relative, w.item.source.identity, *ar, tmp,
        QStringLiteral("Copying original"));
    if (!expected) {
        return std::unexpected(expected.error());
    }
    GR_TRY(w.save.apply(Change::archive(Stage::Checking)));
    auto written = ar->read(tmp);
    if (!written) {
        return std::unexpected(written.error());
    }
    auto readback
        = verification::hash(*written, w.cancel, w.events, w.save.index, QStringLiteral("Checking original"));
    if (!readback) {
        return std::unexpected(readback.error());
    }
    GR_TRY(verification::compareHash(*readback, *expected));
    readback->checks << expected->checks;
    // Publication cannot proceed until this evidence is durably acknowledged.
    GR_TRY(w.save.apply(Change::withEvidence(Change::Kind::ArchiveEvidence, *readback)));
    GR_TRY(w.cancel.check());
    GR_TRY(ar->publish(tmp, path));
    auto identity = identityAt(*ar, path);
    if (!identity) {
        return std::unexpected(identity.error());
    }
    GR_TRY(w.save.apply(Change::archive(Stage::Verified)));
    return std::make_shared<VerifiedArchive>(VerifiedArchive {*readback, std::move(*ar), *identity});
}

Result<std::shared_ptr<VerifiedArchive>> awaitArchive(std::future<ArchiveResult> &archive)
{
    if (!archive.valid()) {
        return fail(QStringLiteral("Archive worker stopped"));
    }
    ArchiveResult result = archive.get();
    if (!result) {
        return fail(QStringLiteral(
            "Editing publication is waiting for a verified original; retry after resolving the "
            "archive error: %1")
                .arg(result.error()));
    }
    return *result;
}

Result<Staged> stageLocal(const Work &w, const Evidence *archive)
{
    const Activity activity(w, Lane::LocalCopy);
    GR_TRY(w.cancel.check());
    GR_TRY(w.save.apply(Change::editing(Stage::Staging)));
    auto ed = editingRoot(w.settings, QStringLiteral("Missing editing destination"));
    if (!ed) {
        return std::unexpected(ed.error());
    }
    const std::uint64_t size = w.item.source.identity.size;
    if (!w.item.source.probe) {
        return fail(QStringLiteral("Probe unavailable"));
    }
    const std::uint64_t estimate = w.item.source.probe->estimate(size);
    auto free = ed->freeBytes();
    if (!free) {
        return std::unexpected(free.error());
    }
    if (*free < saturatingAdd(saturatingAdd(size, estimate), Reserve)) {
        return fail(QStringLiteral("Insufficient local space for the temporary original and editing copy"));
    }
    const Attempt *attempt = w.item.attempts.empty() ? nullptr : &w.item.attempts.back();
    if (attempt == nullptr || !attempt->stagingPartial) {
        return fail(QStringLiteral("Missing local-copy attempt path"));
    }
    const QString &tmp = *attempt->stagingPartial;
    std::optional<Root> source;
    QString relative;
    Identity identity;
    if (archive != nullptr) {
        auto ar = Root::destination(*w.settings.archive);
        if (!ar) {
            return std::unexpected(ar.error());
        }
        auto id = identityAt(*ar, w.item.archivePath);
        if (!id) {
            return std::unexpected(id.error());
        }
        source = std::move(*ar);
        relative = w.item.archivePath;
        identity = *id;
    } else {
        auto src = withContext(
            Root::source(w.settings.source), QStringLiteral("Source unavailable for local copy"));
        if (!src) {
            return std::unexpected(src.error());
        }
        source = std::move(*src);
        relative = w.item.source.relative;
        identity = w.item.source.identity;
    }
    auto expected = copyStream(w, *source, relative, identity, *ed, tmp, QStringLiteral("Copying locally"));
    if (!expected) {
        return std::unexpected(expected.error());
    }
    auto file = ed->read(tmp);
    if (!file) {
        return std::unexpected(file.error());
    }
    auto copied = identityOf(*file);
    if (!copied) {
        return std::unexpected(copied.error());
    }
    auto readback
        = verification::hash(*file, w.cancel, w.events, w.save.index, QStringLiteral("Checking local copy"));
    if (!readback) {
        return std::unexpected(readback.error());
    }
    GR_TRY(verification::compareHash(*readback, *expected));
    if (archive != nullptr) {
        GR_TRY(verification::compareHash(*readback, *archive));
    }
    GR_TRY(unchanged(*ed, tmp, *copied, QStringLiteral("Local copy changed during verification")));
    return Staged {*readback, *copied};
}

Result<Prepared> convertAndCheck(const Work &w, bool existing, const Staged *staged)
{
    GR_TRY(w.cancel.check());
    auto ed = editingRoot(w.settings, QStringLiteral("Missing editing destination"));
    if (!ed) {
        return std::unexpected(ed.error());
    }
    if (!w.item.editingPath) {
        return fail(QStringLiteral("Missing editing path"));
    }
    const QString &outputPath = *w.item.editingPath;
    if (!w.item.source.probe) {
        return fail(QStringLiteral("Probe unavailable. Retry probe or archive only."));
    }
    const Probe &expected = *w.item.source.probe;
    QString path;
    std::optional<QString> tmp;
    if (existing) {
        GR_TRY(w.save.apply(Change::editing(Stage::Checking)));
        if (!w.item.outputEvidence) {
            return fail(QStringLiteral(
                "Existing editing file has no matching evidence. Conflict; nothing overwritten."));
        }
        auto file = ed->read(outputPath);
        if (!file) {
            return std::unexpected(file.error());
        }
        auto actual = verification::hash(
            *file, w.cancel, w.events, w.save.index, QStringLiteral("Rechecking editing checksum"));
        if (!actual) {
            return std::unexpected(actual.error());
        }
        GR_TRY(verification::compareHash(*actual, *w.item.outputEvidence));
        path = outputPath;
    } else {
        auto free = ed->freeBytes();
        if (!free) {
            return std::unexpected(free.error());
        }
        if (*free < saturatingAdd(expected.estimate(w.item.source.identity.size), Reserve)) {
            return fail(QStringLiteral("Insufficient editing space"));
        }
        auto tools = media::checkTools(w.cancel);
        if (!tools) {
            return std::unexpected(tools.error());
        }
        GR_TRY(w.save.apply(Change::withText(Change::Kind::Tools, *tools)));
        const Attempt *attempt = w.item.attempts.empty() ? nullptr : &w.item.attempts.back();
        if (attempt == nullptr || !attempt->editingPartial) {
            return fail(QStringLiteral("Missing editing attempt path"));
        }
        const QString partialPath = *attempt->editingPartial;
        GR_TRY(w.save.apply(Change::editing(Stage::Converting)));
        Result<Fd> input = fail(QString());
        if (w.settings.workflow == Workflow::Convert) {
            auto source = Root::source(w.settings.source);
            if (!source) {
                return std::unexpected(source.error());
            }
            input = source->read(w.item.source.relative);
            if (!input) {
                return std::unexpected(input.error());
            }
            auto id = identityOf(*input);
            if (!id) {
                return std::unexpected(id.error());
            }
            if (!(*id == w.item.source.identity)) {
                return fail(QStringLiteral("Source changed before conversion"));
            }
        } else if (staged != nullptr) {
            if (!attempt->stagingPartial) {
                return fail(QStringLiteral("Missing local copy"));
            }
            input = ed->read(*attempt->stagingPartial);
        } else {
            auto ar = Root::destination(*w.settings.archive);
            if (!ar) {
                return std::unexpected(ar.error());
            }
            input = ar->read(w.item.archivePath);
        }
        if (!input) {
            return std::unexpected(input.error());
        }
        auto inputIdentity = identityOf(*input);
        if (!inputIdentity) {
            return std::unexpected(inputIdentity.error());
        }
        if (staged != nullptr && !(*inputIdentity == staged->identity)) {
            return fail(QStringLiteral("Verified local copy changed before conversion"));
        }
        auto output = ed->create(partialPath);
        if (!output) {
            return std::unexpected(output.error());
        }
        auto diagnostics
            = media::convert(*input, *output, expected, w.lock, w.cancel, w.events, w.save.index);
        if (!diagnostics) {
            return std::unexpected(diagnostics.error());
        }
        auto after = identityOf(*input);
        if (!after) {
            return std::unexpected(after.error());
        }
        if (!(*after == *inputIdentity)) {
            return fail(QStringLiteral("Conversion input changed while reading"));
        }
        GR_TRY(w.save.apply(Change::withText(Change::Kind::Notice, *diagnostics)));
        GR_TRY(output->sync());
        path = partialPath;
        tmp = partialPath;
    }
    GR_TRY(ed->validate());
    auto identity = identityAt(*ed, path);
    if (!identity) {
        return std::unexpected(identity.error());
    }
    GR_TRY(w.save.apply(Change::editing(Stage::Checking)));
    auto probed = ed->read(path);
    if (!probed) {
        return std::unexpected(probed.error());
    }
    auto probe = media::probe(*probed, w.lock, w.cancel);
    if (!probe) {
        return std::unexpected(probe.error());
    }
    auto notices = verification::structure(expected, *probe);
    if (!notices) {
        return std::unexpected(notices.error());
    }
    for (const QString &notice : *notices) {
        GR_TRY(w.save.apply(Change::withText(Change::Kind::Notice, notice)));
    }
    {
        auto file = ed->read(path);
        if (!file) {
            return std::unexpected(file.error());
        }
        GR_TRY(media::decode(*file, *probe, w.lock, w.cancel, w.events, w.save.index));
    }
    auto file = ed->read(path);
    if (!file) {
        return std::unexpected(file.error());
    }
    auto evidence = verification::hash(
        *file, w.cancel, w.events, w.save.index, QStringLiteral("Checking editing checksum"));
    if (!evidence) {
        return std::unexpected(evidence.error());
    }
    GR_TRY(unchanged(*ed, path, *identity, QStringLiteral("Editing file changed during verification")));
    if (existing) {
        GR_TRY(verification::compareHash(*evidence, *w.item.outputEvidence));
    }
    evidence->checks
        << QStringLiteral("Expected stream manifest, formats, color, rotation, and timing tolerances")
        << QStringLiteral("Full decode of all expected video/audio streams; not a content-equivalence proof");
    GR_TRY(w.save.apply(Change::withEvidence(Change::Kind::OutputEvidence, *evidence)));
    return Prepared {std::move(*ed), tmp, *evidence, *identity};
}

Result<void> editingCopy(const Work &w, const Lanes &lanes, std::future<ArchiveResult> archive)
{
    auto existing = [&]() -> Result<bool> {
        GR_TRY(w.cancel.check());
        auto ed = editingRoot(w.settings, QStringLiteral("Missing editing destination"));
        if (!ed) {
            return std::unexpected(ed.error());
        }
        if (!w.item.editingPath) {
            return fail(QStringLiteral("Missing editing path"));
        }
        return ed->exists(*w.item.editingPath);
    }();
    if (!existing) {
        return std::unexpected(existing.error());
    }
    const bool local = w.settings.editing && !w.settings.editing->shared;
    std::shared_ptr<VerifiedArchive> verified;
    std::optional<Staged> staged;
    if (!*existing) {
        // A retry with archive evidence works without the card, after rechecking the archive.
        if (!local || w.item.archiveEvidence) {
            GR_TRY(w.save.apply(Change::editing(Stage::AwaitingArchive)));
            auto v = awaitArchive(archive);
            if (!v) {
                return std::unexpected(v.error());
            }
            verified = *v;
        }
        if (local) {
            const auto permit = Semaphore::acquire(lanes.local);
            auto s = stageLocal(w, verified ? &verified->evidence : nullptr);
            if (!s) {
                return std::unexpected(s.error());
            }
            staged = std::move(*s);
            GR_TRY(w.save.apply(Change::editing(Stage::Pending)));
        }
    }
    auto prepared = [&]() -> Result<Prepared> {
        const auto permit = Semaphore::acquire(lanes.editing);
        const Activity activity(w, Lane::Editing);
        return convertAndCheck(w, *existing, staged ? &*staged : nullptr);
    }();
    if (!prepared) {
        return std::unexpected(prepared.error());
    }
    GR_TRY(w.save.apply(Change::editing(Stage::AwaitingArchive)));
    if (!verified) {
        auto v = awaitArchive(archive);
        if (!v) {
            return std::unexpected(v.error());
        }
        verified = *v;
    }
    // Independent card reads must describe exactly the same original, even if both were stable.
    if (staged) {
        GR_TRY(verification::compareHash(staged->evidence, verified->evidence));
    }
    Evidence evidence = prepared->evidence;
    if (staged) {
        evidence.checks << QStringLiteral(
            "Verified local conversion input SHA-256 matches the verified archive");
    }
    GR_TRY(w.save.apply(Change::withEvidence(Change::Kind::OutputEvidence, evidence)));
    GR_TRY(w.cancel.check());
    // Recheck the archive mount before exposing a completed editing copy.
    GR_TRY(verified->root.validate());
    GR_TRY(unchanged(verified->root, w.item.archivePath, verified->identity,
        QStringLiteral("Verified original changed before editing publication")));
    const QString path = prepared->tmp.value_or(*w.item.editingPath);
    GR_TRY(unchanged(prepared->root, path, prepared->identity,
        QStringLiteral("Verified editing file changed before publication")));
    if (prepared->tmp) {
        GR_TRY(prepared->root.publish(*prepared->tmp, *w.item.editingPath));
    } else {
        GR_TRY(prepared->root.validate());
    }
    return w.save.apply(Change::editing(Stage::Verified));
}

Result<void> convertOnly(const Work &w)
{
    GR_TRY(w.cancel.check());
    auto source = Root::source(w.settings.source);
    if (!source) {
        return std::unexpected(source.error());
    }
    auto input = source->read(w.item.source.relative);
    if (!input) {
        return std::unexpected(input.error());
    }
    auto id = identityOf(*input);
    if (!id) {
        return std::unexpected(id.error());
    }
    if (!(*id == w.item.source.identity)) {
        return fail(QStringLiteral("Source changed since scanning; rescan before conversion"));
    }
    GR_TRY(w.save.apply(Change::editing(Stage::Checking)));
    auto evidence = verification::hash(
        *input, w.cancel, w.events, w.save.index, QStringLiteral("Checking conversion input"));
    if (!evidence) {
        return std::unexpected(evidence.error());
    }
    auto ed = editingRoot(w.settings, QStringLiteral("Missing conversion destination"));
    if (!ed) {
        return std::unexpected(ed.error());
    }
    auto existing = ed->exists(*w.item.editingPath);
    if (!existing) {
        return std::unexpected(existing.error());
    }
    if (*existing) {
        if (!w.item.inputEvidence) {
            return fail(QStringLiteral("Existing conversion has no source evidence; nothing overwritten"));
        }
        GR_TRY(verification::compareHash(*evidence, *w.item.inputEvidence));
    }
    GR_TRY(w.save.apply(Change::withEvidence(Change::Kind::InputEvidence, *evidence)));
    auto prepared = convertAndCheck(w, *existing, nullptr);
    if (!prepared) {
        return std::unexpected(prepared.error());
    }
    GR_TRY(source->validate());
    GR_TRY(unchanged(*source, w.item.source.relative, w.item.source.identity,
        QStringLiteral("Source changed during conversion")));
    const QString path = prepared->tmp.value_or(*w.item.editingPath);
    GR_TRY(unchanged(prepared->root, path, prepared->identity,
        QStringLiteral("Converted output changed before publication")));
    GR_TRY(w.cancel.check());
    if (prepared->tmp) {
        GR_TRY(prepared->root.publish(*prepared->tmp, *w.item.editingPath));
    }
    return w.save.apply(Change::editing(Stage::Verified));
}

/// One item's work: its archive copy and editing copy side by side.
std::pair<Result<void>, Result<void>> runItem(const Work &work, const Lanes &lanes)
{
    if (work.settings.workflow == Workflow::Convert) {
        const auto permit = Semaphore::acquire(lanes.editing);
        const Activity activity(work, Lane::Editing);
        return {Result<void>(), convertOnly(work)};
    }
    std::promise<ArchiveResult> archiveDone;
    std::future<ArchiveResult> archiveFuture = archiveDone.get_future();
    Result<void> archive;
    // Never abandon a writer or supervised child when its sibling fails: both finish before this returns.
    std::thread archiveThread([&] {
        auto result = [&] {
            const auto permit = Semaphore::acquire(lanes.archive);
            return archiveOriginal(work);
        }();
        if (result) {
            archiveDone.set_value(*result);
        } else {
            archiveDone.set_value(std::unexpected(result.error().message));
            archive = std::unexpected(result.error());
        }
    });
    Result<void> editing;
    if (work.item.source.editing) {
        editing = editingCopy(work, lanes, std::move(archiveFuture));
    }
    archiveThread.join();
    const Attempt *attempt = work.item.attempts.empty() ? nullptr : &work.item.attempts.back();
    if (archive && editing && attempt != nullptr && attempt->stagingPartial) {
        const QString &path = *attempt->stagingPartial;
        auto removed = [&]() -> Result<void> {
            auto root = editingRoot(work.settings, QStringLiteral("Missing editing destination"));
            if (!root) {
                return std::unexpected(root.error());
            }
            auto exists = root->exists(path);
            if (!exists) {
                return std::unexpected(exists.error());
            }
            if (*exists) {
                return root->removeOwned(path);
            }
            return {};
        }();
        if (!removed) {
            (void)work.save.apply(Change::withText(Change::Kind::Notice,
                QStringLiteral("Local temporary copy retained; use History cleanup: %1")
                    .arg(removed.error().message)));
        }
    }
    return {archive, editing};
}

void applyChange(Batch &batch, Item &item, Change change)
{
    switch (change.kind) {
    case Change::Kind::Archive:
        item.archive = change.stage;
        break;
    case Change::Kind::Editing:
        item.editing = change.stage;
        break;
    case Change::Kind::ArchiveEvidence:
        item.archiveEvidence = std::move(change.evidence);
        break;
    case Change::Kind::InputEvidence:
        item.inputEvidence = std::move(change.evidence);
        break;
    case Change::Kind::OutputEvidence:
        item.outputEvidence = std::move(change.evidence);
        break;
    case Change::Kind::Notice:
        item.notices << change.text;
        break;
    case Change::Kind::Tools:
        batch.tools = change.text;
        break;
    }
}

} // namespace

Result<Batch> plan(const Settings &settings, const std::vector<Candidate> &candidates, const Cancel &cancel)
{
    if (settings.workflow == Workflow::Convert) {
        return planConversion(settings, candidates, cancel);
    }
    std::uint64_t skipped = 0;
    std::vector<const Candidate *> selected;
    for (const Candidate &c : candidates) {
        if (c.selected) {
            selected.push_back(&c);
        } else {
            ++skipped;
        }
    }
    if (selected.empty()) {
        return fail(QStringLiteral("Select at least one original to archive."));
    }
    auto archive = need(settings.archive, QStringLiteral("Choose an original archive in Settings."));
    if (!archive) {
        return std::unexpected(archive.error());
    }
    const bool editingRequested
        = std::ranges::any_of(selected, [](const Candidate *c) { return c->editing; });
    const Destination *editing = settings.editing ? &*settings.editing : nullptr;
    if (editingRequested && editing == nullptr) {
        return fail(QStringLiteral("Choose an editing destination."));
    }
    QStringList locations {settings.source, (*archive)->path};
    if (editing != nullptr) {
        locations << editing->path;
    }
    GR_TRY(rejectOverlap(locations));
    auto source = Root::source(settings.source);
    if (!source) {
        return std::unexpected(source.error());
    }
    auto checkedArchive = checkedDestination(**archive, QStringLiteral("Original archive"));
    if (!checkedArchive) {
        return std::unexpected(checkedArchive.error());
    }
    Root &ar = checkedArchive->first;
    QStringList notes {checkedArchive->second};
    std::optional<Root> ed;
    if (editing != nullptr) {
        auto checked = checkedDestination(*editing, QStringLiteral("Editing destination"));
        if (!checked) {
            return std::unexpected(checked.error());
        }
        notes << checked->second;
        ed = std::move(checked->first);
    }
    std::optional<QString> tools;
    if (editingRequested) {
        auto t = media::checkTools(cancel);
        if (!t) {
            return std::unexpected(t.error());
        }
        tools = *t;
    }
    const QString id = newId();
    for (const Candidate *c : selected) {
        if (c->relative.contains(QChar::ReplacementCharacter)) {
            return fail(QStringLiteral(
                "Non-UTF8 filenames cannot be journaled in v1: %1. Rename a copy before ingest.")
                    .arg(paths::debug(c->relative)));
        }
    }
    auto archivePaths = layout::archivePaths(candidates, selected, [&](const QString &p) -> Result<bool> {
        auto inArchive = ar.exists(p);
        if (!inArchive || *inArchive) {
            return inArchive;
        }
        if (!ed) {
            return false;
        }
        auto editingTwin = layout::editingPath(p);
        if (!editingTwin) {
            return std::unexpected(editingTwin.error());
        }
        return ed->exists(*editingTwin);
    });
    if (!archivePaths) {
        return std::unexpected(archivePaths.error());
    }
    std::vector<Item> items;
    std::uint64_t archiveBytes = 0;
    std::uint64_t editingBytes = 0;
    for (std::size_t n = 0; n < selected.size(); ++n) {
        const Candidate &c = *selected[n];
        const QString &archivePath = (*archivePaths)[static_cast<qsizetype>(n)];
        GR_TRY(cancel.check());
        auto current = identityAt(*source, c.relative);
        if (!current) {
            return std::unexpected(current.error());
        }
        if (!(*current == c.identity)) {
            return fail(
                QStringLiteral("Source changed since scanning: %1. Rescan the card.").arg(c.relative));
        }
        // The original extension stays and .mov is added: same-stem inputs stay distinct.
        std::optional<QString> editingPath;
        if (c.editing) {
            auto p = layout::editingPath(archivePath);
            if (!p) {
                return std::unexpected(p.error());
            }
            editingPath = *p;
        }
        auto conflict = ar.exists(archivePath);
        if (!conflict) {
            return std::unexpected(conflict.error());
        }
        if (*conflict) {
            return fail(QStringLiteral("Archive conflict: %1").arg(archivePath));
        }
        if (editingPath) {
            auto taken = ed->exists(*editingPath);
            if (!taken) {
                return std::unexpected(taken.error());
            }
            if (*taken) {
                return fail(QStringLiteral("Editing conflict: %1").arg(*editingPath));
            }
        }
        auto total = checkedAdd(archiveBytes, c.identity.size, "Batch size overflow");
        if (!total) {
            return std::unexpected(total.error());
        }
        archiveBytes = *total;
        if (c.editing) {
            if (!c.probe) {
                return fail(QStringLiteral("Probe failed. Retry probe or choose Archive only."));
            }
            if (c.probe->video() == nullptr || !(c.probe->duration() > 0.)) {
                return fail(
                    QStringLiteral("Unknown/empty media duration. Choose Archive only or retry probe."));
            }
            if (!c.probe->video()->pixFmt) {
                return fail(
                    QStringLiteral("The video could not be decoded during probing. Install FFmpeg with this "
                                   "video's decoder, retry probe, or choose Archive only."));
            }
            auto sum = checkedAdd(editingBytes, c.probe->estimate(c.identity.size), "Batch size overflow");
            if (!sum) {
                return std::unexpected(sum.error());
            }
            editingBytes = *sum;
        }
        Item item;
        item.source = c;
        item.archivePath = archivePath;
        item.editingPath = editingPath;
        item.archive = Stage::Pending;
        item.editing = c.editing ? Stage::Pending : Stage::NotRequested;
        item.notices = c.probe ? c.probe->notices() : QStringList();
        items.push_back(std::move(item));
    }
    const std::uint64_t stagingBytes = stagingReserve(settings, items);
    if (stagingBytes > 0) {
        notes << QStringLiteral(
            "Pipelined local copies: up to %1 originals staged in the editing destination; %2 extra "
            "bytes reserved. Archive and local reads overlap; one audio conversion runs at a time.")
                     .arg(MaxInFlight)
                     .arg(stagingBytes);
    }
    GR_TRY(space(ar, ed ? &*ed : nullptr, archiveBytes, saturatingAdd(editingBytes, stagingBytes)));
    Batch b;
    b.schema = 1;
    b.id = id;
    b.createdAt = now();
    b.settings = settings;
    b.profile = QString::fromLatin1(Profile);
    b.tools = tools;
    b.items = std::move(items);
    b.skipped = skipped;
    b.status = QStringLiteral("Ready");
    b.archiveBytes = archiveBytes;
    b.editingBytes = editingBytes;
    b.storageNotes = notes;
    return b;
}

Result<void> run(
    Jobs &jobs, Batch &batch, std::optional<std::size_t> only, const Cancel &cancel, const Events &events)
{
    return runWithLanes(jobs, batch, only, cancel, events, Lanes::forWorkflow(batch.settings.workflow));
}

Result<void> runWithLanes(Jobs &jobs, Batch &batch, std::optional<std::size_t> only, const Cancel &cancel,
    const Events &events, const Lanes &lanes)
{
    if (batch.profile != QLatin1String(Profile)) {
        return fail(QStringLiteral(
            "This batch uses a different conversion profile. Use its original application version."));
    }
    if (only && *only >= batch.items.size()) {
        return fail(QStringLiteral("Item index out of range"));
    }
    batch.status = QStringLiteral("Running");
    GR_TRY(jobs.save(batch));
    std::deque<std::pair<std::size_t, std::uint64_t>> queue;
    for (std::size_t i = 0; i < batch.items.size(); ++i) {
        if (!only || *only == i) {
            queue.emplace_back(i, 0);
        }
    }
    const auto inbox = std::make_shared<Inbox>();
    std::map<std::size_t, std::thread> tasks;
    bool blocked = false;
    std::optional<Error> fatal;
    const Workflow workflow = batch.settings.workflow;
    while (true) {
        while (tasks.size() < MaxInFlight && !cancel.requested() && !blocked && !fatal && !queue.empty()) {
            const auto [index, retry] = queue.front();
            queue.pop_front();
            Item &item = batch.items[index];
            item.error.reset();
            item.archive = workflow == Workflow::Convert ? Stage::NotRequested : Stage::Pending;
            item.editing = item.source.editing ? Stage::Pending : Stage::NotRequested;
            Attempt attempt;
            attempt.id = newId();
            attempt.startedAt = now();
            if (workflow == Workflow::Ingest) {
                attempt.archivePartial = partial(item.archivePath, attempt.id, QStringLiteral("archive"));
            }
            if (item.editingPath) {
                attempt.editingPartial = partial(*item.editingPath, attempt.id, QStringLiteral("editing"));
                if (workflow == Workflow::Ingest && batch.settings.editing
                    && !batch.settings.editing->shared) {
                    attempt.stagingPartial = partial(*item.editingPath, attempt.id, QStringLiteral("source"));
                }
            }
            item.attempts.push_back(std::move(attempt));
            // Every worker-owned filename is durable before any worker can create it.
            if (auto r = record(jobs, batch, index, events); !r) {
                fatal = r.error();
                cancel.request();
                break;
            }
            Work work {
                batch.items[index], batch.settings, Save {index, inbox}, jobs.lockFd(), cancel, events};
            tasks.emplace(index, std::thread([work = std::move(work), lanes, inbox, index, retry]() mutable {
                Done done;
                done.index = index;
                done.retry = retry;
                try {
                    if (retry > 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(250 * retry));
                    }
                    auto [archive, editing] = runItem(work, lanes);
                    done.archive = std::move(archive);
                    done.editing = std::move(editing);
                } catch (const std::exception &e) {
                    done.crash = QString::fromUtf8(e.what());
                }
                inbox->push(std::move(done));
            }));
        }
        if (tasks.empty()) {
            break;
        }
        auto message = inbox->pop();
        if (auto *update = std::get_if<Update>(&message)) {
            Result<void> result;
            if (fatal) {
                result = fail(QStringLiteral("Journal failed; stopping workers before further publication"));
            } else {
                applyChange(batch, batch.items[update->index], std::move(update->change));
                result = record(jobs, batch, update->index, events);
            }
            update->ack.set_value(result ? std::nullopt : std::optional<QString>(result.error().message));
            if (!result) {
                if (!fatal) {
                    fatal = result.error();
                }
                cancel.request();
            }
            continue;
        }
        auto &done = std::get<Done>(message);
        tasks.at(done.index).join();
        tasks.erase(done.index);
        if (done.crash) {
            if (!fatal) {
                fatal = Error(QStringLiteral("Pipeline worker stopped unexpectedly: %1").arg(*done.crash));
            }
            cancel.request();
            continue;
        }
        std::vector<const Error *> errors;
        for (const Result<void> *r : {&done.archive, &done.editing}) {
            if (!*r) {
                errors.push_back(&r->error());
            }
        }
        const bool transient = std::ranges::any_of(
            errors, [](const Error *e) { return classify(*e) == Category::TransientIo; });
        blocked = blocked || std::ranges::any_of(errors, [](const Error *e) {
            return classify(*e) == Category::DestinationUnavailable;
        });
        QStringList messages;
        for (const Error *e : errors) {
            messages << (cancel.requested() ? QStringLiteral("Canceled") : nextStep(classify(*e)))
                    + QLatin1Char('\n') + e->message;
        }
        Item &item = batch.items[done.index];
        const Stage failed = cancel.requested() ? Stage::Canceled : Stage::Failed;
        if (!done.archive) {
            item.archive = failed;
        }
        if (!done.editing && item.source.editing) {
            item.editing = failed;
        }
        if (!messages.isEmpty()) {
            const QString text = messages.join(QLatin1Char('\n'));
            if (!cancel.requested()) {
                item.error = text;
            }
            item.attempts.back().error = text;
            send(events, MessageEvent {text});
        }
        if (auto r = record(jobs, batch, done.index, events); !r) {
            if (!fatal) {
                fatal = r.error();
            }
            cancel.request();
        }
        if (transient && done.retry < 2 && !cancel.requested() && !blocked) {
            queue.emplace_back(done.index, done.retry + 1);
        }
    }
    // All workers and FFmpeg children have stopped before returning.
    if (fatal) {
        return std::unexpected(*fatal);
    }
    if (cancel.requested()) {
        for (const auto &[index, retry] : queue) {
            Item &item = batch.items[index];
            if (item.archive != Stage::Verified && item.archive != Stage::NotRequested) {
                item.archive = Stage::Canceled;
            }
            if (item.source.editing && item.editing != Stage::Verified) {
                item.editing = Stage::Canceled;
            }
            GR_TRY(record(jobs, batch, index, events));
        }
    }
    if (std::ranges::all_of(batch.items, [](const Item &i) { return i.complete(); })) {
        batch.status = QStringLiteral("Completed");
    } else if (cancel.requested()) {
        batch.status = QStringLiteral("Canceled");
    } else if (blocked) {
        batch.status = QStringLiteral("Blocked · reconnect destination and retry");
    } else {
        batch.status = QStringLiteral("Needs attention");
    }
    return jobs.save(batch);
}

Result<std::vector<Partial>> stalePartials(const Batch &batch)
{
    std::vector<Partial> found;
    for (const Item &item : batch.items) {
        for (const Attempt &attempt : item.attempts) {
            for (const auto &[archive, path] :
                {std::pair {true, &attempt.archivePartial}, std::pair {false, &attempt.editingPartial},
                    std::pair {false, &attempt.stagingPartial}}) {
                if (!*path) {
                    continue;
                }
                const auto &setting = archive ? batch.settings.archive : batch.settings.editing;
                auto d = need(setting, QStringLiteral("Missing destination"));
                if (!d) {
                    return std::unexpected(d.error());
                }
                auto root = Root::destination(**d);
                if (!root) {
                    return std::unexpected(root.error());
                }
                auto exists = root->exists(**path);
                if (!exists) {
                    return std::unexpected(exists.error());
                }
                if (*exists) {
                    auto file = root->read(**path);
                    if (!file) {
                        return std::unexpected(file.error());
                    }
                    auto st = file->stat();
                    if (!st) {
                        return std::unexpected(st.error());
                    }
                    found.push_back({archive, **path, static_cast<std::uint64_t>(st->st_size)});
                }
            }
        }
    }
    return found;
}

Result<std::uint64_t> cleanup(const Jobs &jobs, const Batch &batch)
{
    // Holding Jobs owns the exclusive lock, including any inherited child lock after a crash.
    (void)jobs.lockFd();
    auto partials = stalePartials(batch);
    if (!partials) {
        return std::unexpected(partials.error());
    }
    std::uint64_t bytes = 0;
    for (const Partial &p : *partials) {
        const auto &setting = p.archive ? batch.settings.archive : batch.settings.editing;
        auto root = Root::destination(*setting);
        if (!root) {
            return std::unexpected(root.error());
        }
        GR_TRY(root->removeOwned(p.path));
        bytes += p.size;
    }
    return bytes;
}

Result<void> prepareArchivedEditing(
    Jobs &jobs, Batch &batch, std::size_t index, const Cancel &cancel, const Events &events)
{
    if (index >= batch.items.size()) {
        return fail(QStringLiteral("Item index out of range"));
    }
    auto archiveSetting = need(batch.settings.archive, QStringLiteral("Missing archive destination"));
    if (!archiveSetting) {
        return std::unexpected(archiveSetting.error());
    }
    auto ar = Root::destination(**archiveSetting);
    if (!ar) {
        return std::unexpected(ar.error());
    }
    auto ed = editingRoot(batch.settings,
        QStringLiteral("This batch has no editing destination. Configure one before creating a new batch."));
    if (!ed) {
        return std::unexpected(ed.error());
    }
    const Item &current = batch.items[index];
    auto expected
        = need(current.archiveEvidence, QStringLiteral("Archive must be verified before retrying its probe"));
    if (!expected) {
        return std::unexpected(expected.error());
    }
    {
        auto file = ar->read(current.archivePath);
        if (!file) {
            return std::unexpected(file.error());
        }
        auto actual = verification::hash(*file, cancel, events, index, QStringLiteral("Rechecking original"));
        if (!actual) {
            return std::unexpected(actual.error());
        }
        GR_TRY(verification::compareHash(*actual, **expected));
    }
    auto file = ar->read(current.archivePath);
    if (!file) {
        return std::unexpected(file.error());
    }
    auto probe = media::probe(*file, jobs.lockFd(), cancel);
    if (!probe) {
        return std::unexpected(probe.error());
    }
    if (!(probe->video() != nullptr && probe->video()->pixFmt && probe->duration() > 0.)) {
        return fail(QStringLiteral("No decodable motion video. Keep this file archive only."));
    }
    auto target = layout::editingPath(current.archivePath);
    if (!target) {
        return std::unexpected(target.error());
    }
    auto taken = ed->exists(*target);
    if (!taken) {
        return std::unexpected(taken.error());
    }
    if (*taken) {
        return fail(QStringLiteral(
            "Editing target already exists. Inspect the conflict before requesting conversion."));
    }
    GR_TRY(space(*ar, &*ed, 0, probe->estimate(current.source.identity.size)));
    auto tools = media::checkTools(cancel);
    if (!tools) {
        return std::unexpected(tools.error());
    }
    batch.tools = *tools;
    Item &item = batch.items[index];
    item.source.editing = true;
    item.source.probeError.reset();
    item.notices << probe->notices();
    item.source.probe = std::move(*probe);
    item.editingPath = *target;
    item.editing = Stage::Pending;
    item.error.reset();
    batch.status = QStringLiteral("Editing requested · ready to retry");
    return record(jobs, batch, index, events);
}

} // namespace ghostrun::ingest::pipeline
