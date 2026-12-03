#pragma once

// The library database (was crates/library/src/store.rs),
// `$XDG_DATA_HOME/ghost-run/library.sqlite3`: one row per clip found in the
// footage folders, and what only Liam can say about them (marker drafts,
// course references and targets, tags, flags, collections, ride names,
// videos). What belongs to this machine alone is in a second file beside it
// (`library.machine.sqlite3`): each clip's local copy, preview and proxy, and
// the overlays rendered here. A clip under the NAS footage root is stored by
// its path in the root, so machines mounting the NAS in different places
// agree on it; any other clip by its full path, with this machine's name.

#include "base/error.h"
#include "library/db.h"
#include "library/probe.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace ghostrun::library {

/// The proxy: for an original on the NAS, its local copy's proxy.
struct ProxyState {
    enum class Kind : std::uint8_t { Missing, Ready, Failed };
    Kind kind = Kind::Missing;
    /// Ready: the proxy's path. Failed: why.
    QString text;

    static ProxyState missing() { return {}; }
    /// Checked against the clip: same frame count, rate and timecode.
    static ProxyState ready(QString path) { return {Kind::Ready, std::move(path)}; }
    static ProxyState failed(QString why) { return {Kind::Failed, std::move(why)}; }
    bool operator==(const ProxyState &) const = default;
};

struct Clip {
    QString path;
    std::uint64_t size = 0;
    /// Modification time, ns since the Unix epoch: with `size`, says whether
    /// the file changed since it was probed.
    std::int64_t modifiedNs = 0;
    /// When it was recorded, by the camera's clock (`YYYY-MM-DD HH:MM:SS`).
    std::optional<QString> recorded;
    /// Where `recorded` came from: `filename`, `metadata` or `modified`.
    QString recordedSource;
    /// None when ffprobe couldn't read it (`probeError` says why).
    std::optional<MediaInfo> info;
    std::optional<QString> probeError;
    ProxyState proxy;
    /// For an original on the NAS: its local editing copy, while there is one.
    std::optional<QString> local;
    /// For an original on the NAS: the catalog's preview, once made.
    std::optional<QString> preview;

    bool operator==(const Clip &) const = default;

    /// The file to read frames from: the proxy (every frame a key frame),
    /// else the catalog's preview, else the local copy, else the clip.
    [[nodiscard]] QString framesFrom() const;
    /// The file to edit: the local copy if there is one, else the clip.
    [[nodiscard]] QString editable() const;
    [[nodiscard]] QString name() const;
};

/// A run's rendered overlay: where it is and where it lines up with its clip.
struct Rendered {
    QString runId;
    QString clip;
    QString overlay;
    /// The clip frame the overlay's first frame goes over.
    std::int64_t firstFrame = 0;
    /// The overlay's starting timecode (the clip's at `firstFrame`).
    QString timecode;
    /// The run's markers when rendered: if they've changed since, the overlay is out of date.
    QString fingerprint;
    std::int64_t renderedMs = 0;
    bool operator==(const Rendered &) const = default;
};

/// Auto-markers' confidence under which a placed marker is worth checking by eye.
inline constexpr double CheckBelow = 0.3;

/// Markers placed on a clip but not yet committed as a run.
struct Draft {
    QString courseId;
    /// Marker name → frame.
    std::map<QString, std::int64_t> frames;
    /// Marker name → auto-markers' confidence (hand-placed markers have none).
    std::map<QString, double> confidence;
    /// `hand` or `auto`.
    QString source;

    bool operator==(const Draft &) const = default;
    /// The auto-placed markers worth checking by eye.
    [[nodiscard]] std::size_t toCheck() const;
};

/// The catalog schema: 1 clips, 2 drafts, 3 course references, 4 rendered
/// overlays, 5 course targets, 6 local copy and preview, 7 tags, flags,
/// collections and ride names, 8 videos, 9 cards, 10 features and captions,
/// 11 Strava, 12 this machine's part in its own file and clips under the
/// footage root stored by their path in it, 13 each machine's local root.
inline constexpr std::uint32_t Version = 13;
/// The machine file's: 1, clips' local copy, preview and proxy, and renders.
inline constexpr std::uint32_t MachineVersion = 1;

class Library {
public:
    /// A library with no footage root: every clip stored by its full path.
    static Result<Library> open(const QString &path);
    /// A library whose clips under `nas` are stored by their path in it. Its
    /// machine file is beside it (`<name>.machine.sqlite3`).
    static Result<Library> openIn(const QString &path, const std::optional<QString> &nas);
    /// The library in the data folder, with Import's archive folder as the
    /// footage root: the shared catalog if this machine shares it
    /// (`library/shared.h`, where this is defined), else its own.
    static Result<Library> openDefault();
    /// A library with its machine file at `machineFile`, as machine `machine`.
    static Result<Library> openWith(const QString &path, const QString &machineFile,
        const std::optional<QString> &nas, const QString &machine);
    /// A library on a catalog opened elsewhere (the shared catalog), with this
    /// machine's file at `machineFile`.
    static Result<Library> assemble(
        Db db, const QString &machineFile, const std::optional<QString> &nas, const QString &machine);

    /// Whether the catalog is shared between machines.
    [[nodiscard]] bool isShared() const { return m_db.isPostgres() || m_db.readOnly().has_value(); }
    /// Why the catalog can't be changed now, if it can't.
    [[nodiscard]] const std::optional<QString> &readOnly() const { return m_db.readOnly(); }

    /// The text a clip's path is stored as: its path in the footage root, or the whole path.
    [[nodiscard]] QString stored(const QString &path) const;
    /// The path a stored clip path stands for on this machine.
    [[nodiscard]] QString unstored(const QString &text) const;
    /// Stores clips under the footage root by their path in it, where they
    /// were stored whole; how many changed.
    Result<std::size_t> rekey();

    /// Every clip on the NAS or on this machine, newest recording first.
    Result<std::vector<Clip>> clips();
    Result<std::optional<Clip>> get(const QString &path);
    /// Saves a clip. While the catalog is read-only, only this machine's part.
    Result<void> upsert(const Clip &clip);
    Result<void> setPreview(const QString &path, const std::optional<QString> &preview);
    Result<void> setProxy(const QString &path, const ProxyState &proxy);
    /// Removes clips that aren't in `keep` (of those `clips` lists); how many went.
    Result<std::size_t> retain(const QSet<QString> &keep);
    /// Writes a consistent copy of the catalog to `path`, which must not exist yet.
    Result<void> copyTo(const QString &path);

    Result<std::optional<Rendered>> rendered(const QString &runId);
    /// Every rendered overlay, by run id.
    Result<QHash<QString, Rendered>> renders();
    Result<void> setRendered(const Rendered &r);

    Result<std::optional<Draft>> draft(const QString &clip);
    Result<void> setDraft(const QString &clip, const Draft &draft);
    Result<void> clearDraft(const QString &clip);
    /// Every clip's draft.
    Result<QHash<QString, Draft>> drafts();
    /// The run chosen as `courseId`'s reference for auto-markers, if one was.
    Result<std::optional<QString>> reference(const QString &courseId);
    Result<void> setReference(const QString &courseId, const QString &runId);
    /// The lap time Liam is chasing on a course, if one is set.
    Result<std::optional<double>> target(const QString &courseId);
    /// Sets (or with none clears) a course's target lap time.
    Result<void> setTarget(const QString &courseId, std::optional<double> seconds);

    /// Records where this machine keeps its local copies, for the other
    /// machines sharing the catalog. Writes only when it changed, and not at
    /// all while the catalog is read-only.
    Result<void> noteLocalRoot(const std::optional<QString> &local);
    /// The other machines' local roots, by machine name.
    Result<std::vector<std::pair<QString, QString>>> otherLocalRoots();

    /// The catalog and the machine file.
    Db &db() { return m_db; }
    Db &local() { return m_local; }
    [[nodiscard]] const QString &machine() const { return m_machine; }

private:
    Library(Db db, Db local, std::optional<QString> nas, QString machine);
    [[nodiscard]] QString owner(const QString &stored) const;
    Result<void> saveState(const QString &stored, const Clip &clip);
    Result<Clip> clipRow(const Row &r, const ProxyState &proxy, const std::optional<QString> &local,
        const std::optional<QString> &preview) const;

    Db m_db;
    Db m_local;
    std::optional<QString> m_nas;
    QString m_machine;
};

/// The machine file beside a library: `library.sqlite3` → `library.machine.sqlite3`.
QString machinePath(const QString &library);

/// Each later schema's own tables, as `Library::open` makes them (their
/// modules come with step 7).
Result<void> createOrganiseTables(sqlite::Database &db);
Result<void> createVideoTables(sqlite::Database &db);
Result<void> createFeatureTables(sqlite::Database &db);
Result<void> createStravaTables(sqlite::Database &db);
/// Schema 11's own tables, as later ones changed them.
Result<void> createTablesBefore12(sqlite::Database &db);

} // namespace ghostrun::library
