#include "ingest/discovery.h"

#include "ingest/media.h"
#include "ingest/paths.h"
#include "ingest/storage.h"

#include <QFile>
#include <algorithm>
#include <filesystem>
#include <sys/stat.h>

namespace ghostrun::ingest::discovery {

Result<std::vector<Candidate>> scan(const QString &path, const Cancel &cancel)
{
    return scanWithProgress(path, cancel, false, [](std::size_t, const QString &) { });
}

namespace {

QString asciiLower(const QString &s)
{
    QString out = s;
    for (QChar &c : out) {
        if (c >= QLatin1Char('A') && c <= QLatin1Char('Z')) {
            c = QChar(c.unicode() + 32);
        }
    }
    return out;
}

QString extensionOf(const QString &path)
{
    return asciiLower(paths::extension(path).value_or(QString()));
}

bool generated(const QByteArray &name)
{
    static const QStringList Names {QStringLiteral("CacheClip"), QStringLiteral("ProxyMedia"),
        QStringLiteral("Proxy"), QStringLiteral(".gallery"), QStringLiteral("Resolve Project Backups")};
    const QString text = QString::fromUtf8(name);
    return std::ranges::any_of(Names, [&](const QString &n) { return asciiLower(n) == asciiLower(text); });
}

Error enumerateError(const QByteArray &path, int err)
{
    Error e = osError(err);
    e.message = QStringLiteral("IO error for operation on %1: %2").arg(QFile::decodeName(path), e.message);
    return context(e, QStringLiteral("Could not enumerate source. Check card access and rescan."));
}

struct Walk {
    const Root &root;
    const Cancel &cancel;
    bool excludeGenerated;
    dev_t device;
    const std::function<void(std::size_t, const QString &)> &progress;
    std::vector<Candidate> items;

    /// walkdir's order: each folder's entries sorted by name, a folder's contents right after it.
    Result<void> folder(const QByteArray &absolute, const QByteArray &relative)
    {
        std::vector<QByteArray> names;
        std::error_code ec;
        std::filesystem::directory_iterator it(absolute.toStdString(), ec);
        for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            names.push_back(QByteArray::fromStdString(it->path().filename().native()));
        }
        if (ec) {
            return std::unexpected(enumerateError(absolute, ec.value()));
        }
        std::ranges::sort(names);
        for (const QByteArray &name : names) {
            if (auto c = cancel.check(); !c) {
                return c;
            }
            const QByteArray full = absolute + '/' + name;
            const QByteArray rel = relative.isEmpty() ? name : relative + '/' + name;
            struct stat st {};
            if (::lstat(full.constData(), &st) != 0) {
                return std::unexpected(enumerateError(full, errno));
            }
            if (S_ISDIR(st.st_mode)) {
                if (excludeGenerated && generated(name)) {
                    continue;
                }
                if (st.st_dev == device) {
                    if (auto r = folder(full, rel); !r) {
                        return r;
                    }
                }
                continue;
            }
            if (!S_ISREG(st.st_mode)) {
                continue;
            }
            if (auto r = file(rel, st); !r) {
                return r;
            }
        }
        return {};
    }

    Result<void> file(const QByteArray &rel, const struct stat &st)
    {
        const QString relativePath = QFile::decodeName(rel);
        progress(items.size(), relativePath);
        Candidate c;
        c.relative = relativePath;
        if (QFile::encodeName(relativePath) != rel) {
            // Not UTF-8: listed so it can be deselected; planning refuses it.
            c.identity = Identity::of(st);
            c.probeError = QStringLiteral("File names must be UTF-8");
        } else {
            auto f = root.read(relativePath);
            if (!f) {
                return std::unexpected(f.error());
            }
            auto fst = f->stat();
            if (!fst) {
                return std::unexpected(fst.error());
            }
            c.identity = Identity::of(*fst);
            // Probe unknown files as well, so extensionless or mislabeled video is discovered.
            auto result = media::probe(*f, std::nullopt, cancel);
            if (auto k = cancel.check(); !k) {
                return k;
            }
            if (result) {
                c.probe = std::move(*result);
            } else {
                c.probeError = result.error().message;
            }
        }
        c.editing = c.probe && c.probe->video() != nullptr;
        static const QStringList Media {QStringLiteral("mp4"), QStringLiteral("mov"), QStringLiteral("mxf"),
            QStringLiteral("mts"), QStringLiteral("m2ts"), QStringLiteral("avi"), QStringLiteral("mkv"),
            QStringLiteral("lrf")};
        c.selected = c.editing || Media.contains(extensionOf(relativePath));
        items.push_back(std::move(c));
        return {};
    }
};

bool sameFolderAndStem(const QString &a, const QString &b)
{
    const auto pa = paths::parent(a);
    const auto pb = paths::parent(b);
    const bool sameParent = pa && pb ? paths::same(*pa, *pb) : pa == pb;
    return sameParent && paths::stem(a) == paths::stem(b);
}

} // namespace

Result<std::vector<Candidate>> scanWithProgress(const QString &path, const Cancel &cancel,
    bool excludeResolveGenerated, const std::function<void(std::size_t, const QString &)> &progress)
{
    auto root = withContext(
        Root::source(path), QStringLiteral("Source unavailable. Check access to the selected folder."));
    if (!root) {
        return std::unexpected(root.error());
    }
    if (auto c = cancel.check(); !c) {
        return std::unexpected(c.error());
    }
    const QByteArray top = QFile::encodeName(path);
    struct stat st {};
    if (::stat(top.constData(), &st) != 0) {
        return std::unexpected(enumerateError(top, errno));
    }
    Walk walk {*root, cancel, excludeResolveGenerated, st.st_dev, progress, {}};
    if (auto r = walk.folder(top, {}); !r) {
        return std::unexpected(r.error());
    }
    std::vector<Candidate> items = std::move(walk.items);
    const auto isLrf = [](const QString &p) { return extensionOf(p) == QLatin1String("lrf"); };
    QStringList videos;
    for (const Candidate &i : items) {
        if (i.editing && !isLrf(i.relative)) {
            videos << i.relative;
        }
    }
    const auto videoFor = [&](const QString &relative) -> std::optional<QString> {
        for (const QString &v : videos) {
            if (sameFolderAndStem(v, relative)) {
                return v;
            }
        }
        return std::nullopt;
    };
    // DJI's low-resolution .LRF beside a clip is its preview, not footage:
    // archive it with the clip, but make no editing copy of it.
    for (Candidate &i : items) {
        if (isLrf(i.relative)) {
            if (auto video = videoFor(i.relative)) {
                i.editing = false;
                i.sidecarFor = video;
            }
        }
    }
    static const QStringList Sidecars {QStringLiteral("srt"), QStringLiteral("xmp"), QStringLiteral("thm"),
        QStringLiteral("xml"), QStringLiteral("json")};
    for (Candidate &i : items) {
        if (!i.editing && Sidecars.contains(extensionOf(i.relative))) {
            i.sidecarFor = videoFor(i.relative);
            i.selected = i.sidecarFor.has_value();
        }
    }
    return items;
}

} // namespace ghostrun::ingest::discovery
