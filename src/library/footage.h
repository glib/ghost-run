#pragma once

// Where footage lives (was crates/library/src/footage.rs, decision 0005):
// each original only on the NAS, under the footage root (Import's archive
// folder), and, while it's being edited, a local editing copy at a fixed
// place under the local root (Import's editing folder): the same path with
// `.mov` added, its proxy in a `Proxy` folder beside it.

#include "ingest/settings.h"

#include <QString>
#include <QStringList>
#include <optional>

namespace ghostrun::library {

class Library;

/// The two roots, as set in Import's settings. Either may be unset.
struct Roots {
    /// The footage root on the NAS.
    std::optional<QString> nas;
    /// Whether the NAS is mounted as set up. When it isn't, its clips stay in
    /// the Library as last catalogued rather than vanishing.
    bool nasOnline = false;
    /// Where local editing copies go.
    std::optional<QString> local;
    /// Where the catalog's previews are (`preview::dir`).
    QString catalog;
    /// Where other machines sharing the catalog keep their local copies,
    /// when that isn't `local`. Only for finding a copy's original.
    QStringList otherLocals;

    bool operator==(const Roots &) const = default;

    /// The roots from Import's settings: the archive folder on the NAS (online
    /// if mounted as set up) and the editing folder.
    static Roots fromImport(const ingest::Settings &import);
    /// These roots, plus the other machines' local roots `library` has
    /// recorded. Quiet: a catalog that can't say leaves them out.
    [[nodiscard]] Roots withOthers(Library &library) const;
    /// Whether `path` is an original on the NAS.
    [[nodiscard]] bool onNas(const QString &path) const;
    /// Where `original`'s local editing copy goes (whether or not it's there):
    /// none for a clip not on the NAS, or with no local root set.
    [[nodiscard]] std::optional<QString> localCopy(const QString &original) const;
    /// The NAS original a local editing copy was made from (whether or not
    /// it's there), this machine's or another's: none for any other file.
    [[nodiscard]] std::optional<QString> originalOf(const QString &copy) const;

private:
    [[nodiscard]] std::optional<QString> originalUnder(const QString &local, const QString &copy) const;
};

} // namespace ghostrun::library
