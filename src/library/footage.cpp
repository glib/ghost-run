#include "library/footage.h"

#include "ingest/layout.h"
#include "ingest/paths.h"
#include "ingest/storage.h"
#include "library/preview.h"
#include "library/store.h"

#include <cstdio>

namespace ghostrun::library {

namespace paths = ingest::paths;

Roots Roots::fromImport(const ingest::Settings &import)
{
    Roots r;
    r.nasOnline = import.archive && ingest::Root::destination(*import.archive).has_value();
    if (import.archive) {
        r.nas = import.archive->path;
    }
    if (import.editing) {
        r.local = import.editing->path;
    }
    r.catalog = preview::dir();
    return r;
}

Roots Roots::withOthers(Library &library) const
{
    Roots out = *this;
    auto others = library.otherLocalRoots();
    if (!others) {
        std::fprintf(
            stderr, "Other machines' local roots weren't read: %s\n", qPrintable(others.error().message));
        return out;
    }
    for (const auto &[machine, root] : *others) {
        if (root != out.local && !out.otherLocals.contains(root)) {
            out.otherLocals << root;
        }
    }
    return out;
}

bool Roots::onNas(const QString &path) const
{
    return nas && paths::startsWith(path, *nas);
}

std::optional<QString> Roots::localCopy(const QString &original) const
{
    if (!nas || !local) {
        return std::nullopt;
    }
    const auto relative = paths::stripPrefix(original, *nas);
    if (!relative) {
        return std::nullopt;
    }
    const auto copy = ingest::layout::editingPath(*relative);
    if (!copy) {
        return std::nullopt;
    }
    return paths::join(*local, *copy);
}

std::optional<QString> Roots::originalOf(const QString &copy) const
{
    if (local) {
        if (auto o = originalUnder(*local, copy)) {
            return o;
        }
    }
    for (const QString &root : otherLocals) {
        if (auto o = originalUnder(root, copy)) {
            return o;
        }
    }
    return std::nullopt;
}

std::optional<QString> Roots::originalUnder(const QString &localRoot, const QString &copy) const
{
    const auto relative = paths::stripPrefix(copy, localRoot);
    if (!relative) {
        return std::nullopt;
    }
    const auto name = paths::fileName(*relative);
    if (!name || !name->endsWith(QLatin1String(".mov"))) {
        return std::nullopt;
    }
    const QString original = name->chopped(4);
    if (!original.contains(QLatin1Char('.')) || !nas) {
        return std::nullopt;
    }
    // Batches before the day-folder layout: DATE/UUID/clips/… → originals/….
    const auto parts = paths::components(*relative);
    QString path = *relative;
    if (parts.size() >= 4 && parts[2].name == QLatin1String("clips")) {
        QStringList names {parts[0].name, parts[1].name, QStringLiteral("originals")};
        for (std::size_t i = 3; i < parts.size(); ++i) {
            names << parts[i].name;
        }
        path = names.join(QLatin1Char('/'));
    }
    return paths::join(*nas, paths::withFileName(path, original));
}

} // namespace ghostrun::library
