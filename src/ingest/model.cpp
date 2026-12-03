#include "ingest/model.h"

#include <QUuid>
#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <sys/stat.h>

namespace ghostrun::ingest {

Result<void> Cancel::check() const
{
    if (requested()) {
        return fail(QStringLiteral("Canceled. Partial files are incomplete; retry when ready."));
    }
    return {};
}

namespace {

struct StageNames {
    Stage stage;
    const char *key;
    const char *name;
};
constexpr std::array<StageNames, 11> Stages {{
    {Stage::Pending, "Pending", "Queued"},
    {Stage::Copying, "Copying", "Copying original"},
    {Stage::Staging, "Staging", "Copying locally"},
    {Stage::Checking, "Checking", "Checking"},
    {Stage::Converting, "Converting", "Converting audio"},
    {Stage::AwaitingArchive, "AwaitingArchive", "Waiting for archive verification"},
    {Stage::Verified, "Verified", "Verified"},
    {Stage::NotRequested, "NotRequested", "Archive only"},
    {Stage::Failed, "Failed", "Failed"},
    {Stage::Canceled, "Canceled", "Canceled"},
    {Stage::Interrupted, "Interrupted", "Interrupted"},
}};

} // namespace

QString stageName(Stage stage)
{
    return QString::fromLatin1(Stages.at(static_cast<std::size_t>(stage)).name);
}

QString stageKey(Stage stage)
{
    return QString::fromLatin1(Stages.at(static_cast<std::size_t>(stage)).key);
}

std::optional<Stage> stageFromKey(const QString &key)
{
    for (const auto &s : Stages) {
        if (key == QLatin1String(s.key)) {
            return s.stage;
        }
    }
    return std::nullopt;
}

Identity Identity::of(const struct stat &st)
{
    Identity id;
    id.dev = st.st_dev;
    id.ino = st.st_ino;
    id.size = static_cast<std::uint64_t>(st.st_size);
    id.mtime = st.st_mtim.tv_sec;
    id.mtimeNs = st.st_mtim.tv_nsec;
    id.ctime = st.st_ctim.tv_sec;
    id.ctimeNs = st.st_ctim.tv_nsec;
    return id;
}

bool Item::complete() const
{
    const auto done = [](Stage s) { return s == Stage::Verified || s == Stage::NotRequested; };
    return !error && done(archive) && done(editing);
}

std::uint64_t Batch::stagingBytes() const
{
    return stagingReserve(settings, items);
}

double Batch::verifiedFraction() const
{
    std::size_t total = 0;
    std::size_t done = 0;
    for (const Item &i : items) {
        total += (i.archive != Stage::NotRequested ? 1 : 0) + (i.source.editing ? 1 : 0);
        done += (i.archive == Stage::Verified ? 1 : 0)
            + (i.source.editing && i.editing == Stage::Verified ? 1 : 0);
    }
    return total == 0 ? 0. : static_cast<double>(done) / static_cast<double>(total);
}

bool Batch::safeToWipe() const
{
    return settings.workflow == Workflow::Ingest && !items.empty()
        && std::ranges::all_of(items,
            [](const Item &i) { return i.archive == Stage::Verified && i.archiveEvidence.has_value(); });
}

QString Batch::summary() const
{
    std::size_t clips = 0;
    std::size_t originals = 0;
    std::size_t failed = 0;
    std::size_t canceled = 0;
    for (const Item &i : items) {
        clips += i.complete() && i.source.editing ? 1 : 0;
        originals += i.complete() && !i.source.editing ? 1 : 0;
        failed += i.error ? 1 : 0;
        canceled += i.archive == Stage::Canceled || i.editing == Stage::Canceled ? 1 : 0;
    }
    if (settings.workflow == Workflow::Convert) {
        return QStringLiteral("%1 converted · %2 failed · %3 canceled · %4 selected")
            .arg(clips)
            .arg(failed)
            .arg(canceled)
            .arg(items.size());
    }
    return QStringLiteral(
        "%1 editing clips ready · %2 archive-only files verified · %3 failed · %4 canceled · %5 "
        "skipped · %6 selected")
        .arg(clips)
        .arg(originals)
        .arg(failed)
        .arg(canceled)
        .arg(skipped)
        .arg(items.size());
}

std::uint64_t stagingReserve(const Settings &settings, const std::vector<Item> &items)
{
    if (settings.workflow == Workflow::Convert) {
        return 0;
    }
    if (!settings.editing || settings.editing->shared) {
        return 0;
    }
    std::vector<std::uint64_t> sizes;
    for (const Item &i : items) {
        if (i.source.editing) {
            sizes.push_back(i.source.identity.size);
        }
    }
    std::ranges::sort(sizes, std::greater {});
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < sizes.size() && i < MaxInFlight; ++i) {
        total = sizes[i] > UINT64_MAX - total ? UINT64_MAX : total + sizes[i];
    }
    return total;
}

// ---- JSON ----

namespace {

Json strings(const QStringList &list)
{
    Json::Array out;
    for (const QString &s : list) {
        out.emplace_back(s);
    }
    return out;
}

/// Reads one struct's fields, remembering the first problem (serde's message).
class Fields {
public:
    Fields(const Json &json, const char *what)
        : m_json(json)
    {
        if (json.object() == nullptr) {
            m_error = QStringLiteral("invalid type: expected struct %1").arg(QLatin1String(what));
        }
    }
    [[nodiscard]] const QString &error() const { return m_error; }
    [[nodiscard]] bool ok() const { return m_error.isEmpty(); }

    const Json *field(const char *name, bool required)
    {
        if (!ok()) {
            return nullptr;
        }
        const Json *v = m_json.get(QLatin1String(name));
        if (v == nullptr && required) {
            m_error = QStringLiteral("missing field `%1`").arg(QLatin1String(name));
        }
        return v;
    }
    void wrong(const char *name, const char *expected)
    {
        if (ok()) {
            m_error = QStringLiteral("invalid type for `%1`: expected %2")
                          .arg(QLatin1String(name), QLatin1String(expected));
        }
    }

    QString text(const char *name)
    {
        const Json *v = field(name, true);
        if (v == nullptr) {
            return {};
        }
        if (auto s = v->string()) {
            return *s;
        }
        wrong(name, "a string");
        return {};
    }
    std::optional<QString> optText(const char *name)
    {
        const Json *v = field(name, false);
        if (v == nullptr || v->isNull()) {
            return std::nullopt;
        }
        if (auto s = v->string()) {
            return s;
        }
        wrong(name, "a string");
        return std::nullopt;
    }
    std::uint64_t u64(const char *name, bool required = true)
    {
        const Json *v = field(name, required);
        if (v == nullptr) {
            return 0;
        }
        if (auto n = v->u64()) {
            return *n;
        }
        wrong(name, "u64");
        return 0;
    }
    std::int64_t i64(const char *name)
    {
        const Json *v = field(name, true);
        if (v == nullptr) {
            return 0;
        }
        if (auto n = v->i64()) {
            return *n;
        }
        wrong(name, "i64");
        return 0;
    }
    bool boolean(const char *name)
    {
        const Json *v = field(name, true);
        if (v == nullptr) {
            return false;
        }
        if (auto b = v->boolean()) {
            return *b;
        }
        wrong(name, "a boolean");
        return false;
    }
    QStringList list(const char *name)
    {
        const Json *v = field(name, true);
        QStringList out;
        if (v == nullptr) {
            return out;
        }
        const auto *a = v->array();
        if (a == nullptr) {
            wrong(name, "a sequence");
            return out;
        }
        for (const Json &s : *a) {
            if (auto t = s.string()) {
                out << *t;
            } else {
                wrong(name, "a string");
            }
        }
        return out;
    }
    Stage stage(const char *name)
    {
        const QString key = text(name);
        if (!ok()) {
            return Stage::Pending;
        }
        if (auto s = stageFromKey(key)) {
            return *s;
        }
        m_error = QStringLiteral("unknown variant `%1`").arg(key);
        return Stage::Pending;
    }
    template<class T, class F> std::optional<T> optStruct(const char *name, F parse)
    {
        const Json *v = field(name, false);
        if (v == nullptr || v->isNull()) {
            return std::nullopt;
        }
        auto r = parse(*v);
        if (!r) {
            fail(r.error().message);
            return std::nullopt;
        }
        return std::move(*r);
    }
    template<class T, class F> std::vector<T> structs(const char *name, F parse)
    {
        const Json *v = field(name, true);
        std::vector<T> out;
        if (v == nullptr) {
            return out;
        }
        const auto *a = v->array();
        if (a == nullptr) {
            wrong(name, "a sequence");
            return out;
        }
        for (const Json &e : *a) {
            auto r = parse(e);
            if (!r) {
                fail(r.error().message);
                return out;
            }
            out.push_back(std::move(*r));
        }
        return out;
    }
    void fail(const QString &message)
    {
        if (ok()) {
            m_error = message;
        }
    }

private:
    const Json &m_json;
    QString m_error;
};

Result<Identity> identityFromJson(const Json &json)
{
    Fields f(json, "Identity");
    Identity id;
    id.dev = f.u64("dev");
    id.ino = f.u64("ino");
    id.size = f.u64("size");
    id.mtime = f.i64("mtime");
    id.mtimeNs = f.i64("mtime_ns");
    id.ctime = f.i64("ctime");
    id.ctimeNs = f.i64("ctime_ns");
    if (!f.ok()) {
        return fail(f.error());
    }
    return id;
}

Result<Candidate> candidateFromJson(const Json &json)
{
    Fields f(json, "Candidate");
    Candidate c;
    c.relative = f.text("relative");
    if (const Json *id = f.field("identity", true)) {
        auto r = identityFromJson(*id);
        if (r) {
            c.identity = *r;
        } else {
            f.fail(r.error().message);
        }
    }
    c.probe = f.optStruct<Probe>("probe", probeFromJson);
    // Option fields: serde reads a missing one as None.
    c.probeError = f.optText("probe_error");
    c.selected = f.boolean("selected");
    c.editing = f.boolean("editing");
    c.sidecarFor = f.optText("sidecar_for");
    if (!f.ok()) {
        return fail(f.error());
    }
    return c;
}

Result<Evidence> evidenceFromJson(const Json &json)
{
    Fields f(json, "Evidence");
    Evidence e;
    e.sha256 = f.text("sha256");
    e.bytes = f.u64("bytes");
    e.checkedAt = f.text("checked_at");
    e.checks = f.list("checks");
    if (!f.ok()) {
        return fail(f.error());
    }
    return e;
}

Result<Attempt> attemptFromJson(const Json &json)
{
    Fields f(json, "Attempt");
    Attempt a;
    a.id = f.text("id");
    a.startedAt = f.text("started_at");
    a.archivePartial = f.optText("archive_partial");
    a.editingPartial = f.optText("editing_partial");
    a.stagingPartial = f.optText("staging_partial");
    a.error = f.optText("error");
    if (!f.ok()) {
        return fail(f.error());
    }
    return a;
}

} // namespace

Json toJson(const Identity &v)
{
    return Json::Object {
        {QStringLiteral("dev"), v.dev},
        {QStringLiteral("ino"), v.ino},
        {QStringLiteral("size"), v.size},
        {QStringLiteral("mtime"), v.mtime},
        {QStringLiteral("mtime_ns"), v.mtimeNs},
        {QStringLiteral("ctime"), v.ctime},
        {QStringLiteral("ctime_ns"), v.ctimeNs},
    };
}

Json toJson(const Candidate &v)
{
    return Json::Object {
        {QStringLiteral("relative"), v.relative},
        {QStringLiteral("identity"), toJson(v.identity)},
        {QStringLiteral("probe"), v.probe ? toJson(*v.probe) : Json()},
        {QStringLiteral("probe_error"), orNull(v.probeError)},
        {QStringLiteral("selected"), v.selected},
        {QStringLiteral("editing"), v.editing},
        {QStringLiteral("sidecar_for"), orNull(v.sidecarFor)},
    };
}

Json toJson(const Evidence &v)
{
    return Json::Object {
        {QStringLiteral("sha256"), v.sha256},
        {QStringLiteral("bytes"), v.bytes},
        {QStringLiteral("checked_at"), v.checkedAt},
        {QStringLiteral("checks"), strings(v.checks)},
    };
}

Json toJson(const Attempt &v)
{
    return Json::Object {
        {QStringLiteral("id"), v.id},
        {QStringLiteral("started_at"), v.startedAt},
        {QStringLiteral("archive_partial"), orNull(v.archivePartial)},
        {QStringLiteral("editing_partial"), orNull(v.editingPartial)},
        {QStringLiteral("staging_partial"), orNull(v.stagingPartial)},
        {QStringLiteral("error"), orNull(v.error)},
    };
}

Json toJson(const Item &v)
{
    Json::Array attempts;
    for (const Attempt &a : v.attempts) {
        attempts.push_back(toJson(a));
    }
    const auto evidence = [](const std::optional<Evidence> &e) { return e ? toJson(*e) : Json(); };
    return Json::Object {
        {QStringLiteral("source"), toJson(v.source)},
        {QStringLiteral("archive_path"), v.archivePath},
        {QStringLiteral("editing_path"), orNull(v.editingPath)},
        {QStringLiteral("archive"), stageKey(v.archive)},
        {QStringLiteral("editing"), stageKey(v.editing)},
        {QStringLiteral("archive_evidence"), evidence(v.archiveEvidence)},
        {QStringLiteral("input_evidence"), evidence(v.inputEvidence)},
        {QStringLiteral("output_evidence"), evidence(v.outputEvidence)},
        {QStringLiteral("attempts"), std::move(attempts)},
        {QStringLiteral("error"), orNull(v.error)},
        {QStringLiteral("notices"), strings(v.notices)},
    };
}

Json toJson(const Batch &v)
{
    Json::Array items;
    for (const Item &i : v.items) {
        items.push_back(toJson(i));
    }
    return Json::Object {
        {QStringLiteral("schema"), static_cast<std::uint64_t>(v.schema)},
        {QStringLiteral("id"), v.id},
        {QStringLiteral("created_at"), v.createdAt},
        {QStringLiteral("settings"), toJson(v.settings)},
        {QStringLiteral("profile"), v.profile},
        {QStringLiteral("tools"), orNull(v.tools)},
        {QStringLiteral("items"), std::move(items)},
        {QStringLiteral("skipped"), v.skipped},
        {QStringLiteral("status"), v.status},
        {QStringLiteral("archive_bytes"), v.archiveBytes},
        {QStringLiteral("editing_bytes"), v.editingBytes},
        {QStringLiteral("storage_notes"), strings(v.storageNotes)},
    };
}

Result<Item> itemFromJson(const Json &json)
{
    Fields f(json, "Item");
    Item i;
    if (const Json *s = f.field("source", true)) {
        auto r = candidateFromJson(*s);
        if (r) {
            i.source = std::move(*r);
        } else {
            f.fail(r.error().message);
        }
    }
    i.archivePath = f.text("archive_path");
    i.editingPath = f.optText("editing_path");
    i.archive = f.stage("archive");
    i.editing = f.stage("editing");
    i.archiveEvidence = f.optStruct<Evidence>("archive_evidence", evidenceFromJson);
    i.inputEvidence = f.optStruct<Evidence>("input_evidence", evidenceFromJson);
    i.outputEvidence = f.optStruct<Evidence>("output_evidence", evidenceFromJson);
    i.attempts = f.structs<Attempt>("attempts", attemptFromJson);
    i.error = f.optText("error");
    i.notices = f.list("notices");
    if (!f.ok()) {
        return fail(f.error());
    }
    return i;
}

Result<Batch> batchFromJson(const Json &json)
{
    Fields f(json, "Batch");
    Batch b;
    const std::uint64_t schema = f.u64("schema");
    if (schema > UINT32_MAX) {
        f.fail(QStringLiteral("invalid value for `schema`: expected u32"));
    }
    b.schema = static_cast<std::uint32_t>(schema);
    b.id = f.text("id");
    b.createdAt = f.text("created_at");
    if (const Json *s = f.field("settings", true)) {
        auto r = settingsFromJson(*s);
        if (r) {
            b.settings = std::move(*r);
        } else {
            f.fail(r.error().message);
        }
    }
    b.profile = f.text("profile");
    b.tools = f.optText("tools");
    b.items = f.structs<Item>("items", itemFromJson);
    b.skipped = f.u64("skipped", false);
    b.status = f.text("status");
    b.archiveBytes = f.u64("archive_bytes");
    b.editingBytes = f.u64("editing_bytes");
    b.storageNotes = f.list("storage_notes");
    if (!f.ok()) {
        return fail(f.error());
    }
    return b;
}

namespace {

template<class T> Result<T> parseWith(const QByteArray &text, Result<T> (*read)(const Json &))
{
    QString error;
    const auto json = Json::parse(text, &error);
    if (!json) {
        return fail(error);
    }
    return read(*json);
}

} // namespace

Result<Item> parseItem(const QByteArray &text)
{
    return parseWith<Item>(text, itemFromJson);
}

Result<Batch> parseBatch(const QByteArray &text)
{
    return parseWith<Batch>(text, batchFromJson);
}

// ---- Lanes and events ----

Lane laneForStage(const QString &stage)
{
    if (stage.contains(QLatin1String("local"))) {
        return Lane::LocalCopy;
    }
    if (stage.contains(QLatin1String("original"))) {
        return Lane::Archive;
    }
    return Lane::Editing;
}

QString laneLabel(Lane lane)
{
    switch (lane) {
    case Lane::Archive:
        return QStringLiteral("Archive");
    case Lane::LocalCopy:
        return QStringLiteral("Local copy");
    case Lane::Editing:
        break;
    }
    return QStringLiteral("Editing");
}

void EventChannel::send(Event event)
{
    std::unique_lock lock(m_mutex);
    m_changed.wait(lock, [this] { return m_closed || m_queue.size() < m_capacity; });
    if (m_closed) {
        return;
    }
    m_queue.push_back(std::move(event));
    m_changed.notify_all();
}

void EventChannel::trySend(Event event)
{
    const std::scoped_lock lock(m_mutex);
    if (m_closed || m_queue.size() >= m_capacity) {
        return;
    }
    m_queue.push_back(std::move(event));
    m_changed.notify_all();
}

std::optional<Event> EventChannel::receive(int timeoutMs)
{
    std::unique_lock lock(m_mutex);
    const auto ready = [this] { return m_closed || !m_queue.empty(); };
    if (timeoutMs < 0) {
        m_changed.wait(lock, ready);
    } else if (!m_changed.wait_for(lock, std::chrono::milliseconds(timeoutMs), ready)) {
        return std::nullopt;
    }
    if (m_queue.empty()) {
        return std::nullopt;
    }
    Event e = std::move(m_queue.front());
    m_queue.pop_front();
    m_changed.notify_all();
    return e;
}

void EventChannel::close()
{
    const std::scoped_lock lock(m_mutex);
    m_closed = true;
    m_changed.notify_all();
}

void send(const Events &events, Event event)
{
    if (events) {
        events->send(std::move(event));
    }
}

void progress(
    const Events &events, std::size_t item, const QString &stage, std::uint64_t bytes, std::uint64_t total)
{
    if (events) {
        events->trySend(ProgressEvent {item, stage, bytes, total});
    }
}

QString now()
{
    timespec ts {};
    clock_gettime(CLOCK_REALTIME, &ts);
    tm t {};
    gmtime_r(&ts.tv_sec, &t);
    std::array<char, 32> date {};
    strftime(date.data(), date.size(), "%Y-%m-%dT%H:%M:%S", &t);
    QString out = QString::fromLatin1(date.data());
    // chrono's AutoSi: no fraction, or 3, 6 or 9 digits.
    const long ns = ts.tv_nsec;
    if (ns % 1'000'000 == 0 && ns != 0) {
        out += QStringLiteral(".%1").arg(ns / 1'000'000, 3, 10, QLatin1Char('0'));
    } else if (ns % 1'000 == 0 && ns != 0) {
        out += QStringLiteral(".%1").arg(ns / 1'000, 6, 10, QLatin1Char('0'));
    } else if (ns != 0) {
        out += QStringLiteral(".%1").arg(ns, 9, 10, QLatin1Char('0'));
    }
    return out + QStringLiteral("+00:00");
}

QString newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

} // namespace ghostrun::ingest
