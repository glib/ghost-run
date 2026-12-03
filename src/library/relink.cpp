#include "library/relink.h"

#include "ingest/paths.h"
#include "library/proxy.h"

#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <cmath>
#include <sys/statvfs.h>

namespace ghostrun::library::relink {

namespace paths = ingest::paths;

namespace {

bool isHex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/// `~hh` byte escapes undone; anything that isn't one is kept as written.
QString unescape(const QString &name)
{
    const QByteArray bytes = name.toUtf8();
    QByteArray out;
    out.reserve(bytes.size());
    for (qsizetype i = 0; i < bytes.size();) {
        if (bytes[i] == '~' && i + 2 < bytes.size() && isHex(bytes[i + 1]) && isHex(bytes[i + 2])) {
            out += static_cast<char>(bytes.mid(i + 1, 2).toInt(nullptr, 16));
            i += 3;
        } else {
            out += bytes[i];
            ++i;
        }
    }
    QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString decoded = utf8(out);
    return utf8.hasError() ? name : decoded;
}

/// Whether `a` and `b` are the same file under two spellings.
bool sameFile(const QString &a, const QString &b)
{
    if (paths::same(a, b)) {
        return true;
    }
    const QString ca = QFileInfo(a).canonicalFilePath();
    const QString cb = QFileInfo(b).canonicalFilePath();
    return !ca.isEmpty() && !cb.isEmpty() && ca == cb;
}

/// Timecodes compared ignoring the drop-frame mark.
bool sameTimecode(QString a, QString b)
{
    return a.replace(QLatin1Char(';'), QLatin1Char(':')) == b.replace(QLatin1Char(';'), QLatin1Char(':'));
}

bool samePath(const std::optional<QString> &a, const QString &b)
{
    return a && paths::same(*a, b);
}

bool isFile(const QString &path)
{
    return QFileInfo(path).isFile();
}

/// A path's components, for a set of paths compared as Rust's `PathBuf`s.
QString key(const QString &path)
{
    QStringList parts;
    for (const auto &c : paths::components(path)) {
        parts << (c.part == paths::Part::Root ? QStringLiteral("/") : c.name);
    }
    return parts.join(QChar(0));
}

} // namespace

QString cameraName(const QString &path)
{
    QString name = paths::fileName(path).value_or(QString());
    if (name.startsWith(QLatin1String("f-"))) {
        name = name.mid(2);
    }
    name = unescape(name).toLower();
    if (name.endsWith(QLatin1String(".mov"))) {
        const QString original = name.chopped(4);
        if (original.contains(QLatin1Char('.')) && !original.endsWith(QLatin1String(".overlay"))) {
            return original;
        }
    }
    return name;
}

std::expected<const Clip *, QString> find(
    const std::vector<Clip> &clips, const Roots &roots, const PoolFile &file)
{
    const auto original = roots.originalOf(file.path);
    for (const Clip &c : clips) {
        if (paths::same(c.path, file.path) || samePath(c.local, file.path) || samePath(original, c.path)
            || samePath(roots.localCopy(c.path), file.path)) {
            return &c;
        }
    }
    for (const Clip &c : clips) {
        if (sameFile(c.path, file.path) || (c.local && sameFile(*c.local, file.path))) {
            return &c;
        }
    }
    const QString name = cameraName(file.path);
    std::vector<const Clip *> named;
    for (const Clip &c : clips) {
        if (cameraName(c.path) == name) {
            named.push_back(&c);
        }
    }
    if (named.empty()) {
        return std::unexpected(QStringLiteral("not in the Library"));
    }
    std::vector<const Clip *> fits;
    for (const Clip *c : named) {
        const auto frames = c->info ? c->info->frames : std::nullopt;
        if (file.frames && frames && std::abs(*file.frames - *frames) > 1) {
            continue;
        }
        const auto timecode = c->info ? c->info->timecode : std::nullopt;
        if (file.timecode && !file.timecode->isEmpty() && timecode
            && !sameTimecode(*file.timecode, *timecode)) {
            continue;
        }
        fits.push_back(c);
    }
    // A file only on this machine and its NAS original can both be listed;
    // the NAS one is the one to keep using.
    std::vector<const Clip *> onNas;
    for (const Clip *c : fits) {
        if (roots.onNas(c->path)) {
            onNas.push_back(c);
        }
    }
    if (fits.size() == 1) {
        return fits[0];
    }
    if (onNas.size() == 1) {
        return onNas[0];
    }
    if (fits.empty()) {
        return std::unexpected(named.size() == 1
                ? QStringLiteral("a clip of that name is in the Library, but not the same length")
                : QStringLiteral("%1 clips of that name are in the Library, none the same length")
                      .arg(named.size()));
    }
    return std::unexpected(
        QStringLiteral("%1 clips of that name and length are in the Library").arg(fits.size()));
}

QString Step::target(const Roots &roots) const
{
    return roots.localCopy(clip.path).value_or(clip.path);
}

std::optional<QString> Step::proxy(const Roots &roots) const
{
    return proxy::localPath(roots, clip);
}

bool Step::atFixedPath(const Roots &roots) const
{
    return paths::same(old, target(roots));
}

std::vector<Clip> Plan::toCopy() const
{
    std::vector<Clip> out;
    for (const Step &s : steps) {
        if (s.copy) {
            out.push_back(s.clip);
        }
    }
    return out;
}

std::uint64_t Plan::bytes() const
{
    std::uint64_t total = 0;
    for (const Clip &c : toCopy()) {
        total += copyBytes(c);
    }
    return total;
}

std::vector<const Step *> Plan::proxySteps(const Roots &roots) const
{
    std::vector<const Step *> out;
    for (const Step &s : steps) {
        if (s.copy && s.atFixedPath(roots)) {
            out.push_back(&s);
        }
    }
    return out;
}

std::uint64_t Plan::proxyBytes(const Roots &roots) const
{
    std::uint64_t total = 0;
    for (const Step *s : proxySteps(roots)) {
        const auto p = s->proxy(roots);
        if (!(p && isFile(*p))) {
            total += relink::proxyBytes(s->clip);
        }
    }
    return total;
}

bool Plan::proxiesReady(const Roots &roots) const
{
    return !steps.empty() && std::ranges::all_of(steps, [&](const Step &s) {
        const auto p = s.proxy(roots);
        return s.copy && s.atFixedPath(roots) && p && isFile(*p);
    });
}

std::uint64_t copyBytes(const Clip &clip)
{
    return clip.size + proxyBytes(clip);
}

std::uint64_t proxyBytes(const Clip &clip)
{
    if (!clip.info) {
        return 0;
    }
    const auto [w, h] = proxy::proxySize(*clip.info);
    const double pixels = static_cast<double>(w) * static_cast<double>(h);
    // ProRes 422 Proxy runs at about 0.7 bits a pixel.
    const double bytes = pixels * clip.info->fps() * 0.7 / 8.0 * clip.info->durationSeconds.value_or(0.0);
    return bytes <= 0 ? 0 : static_cast<std::uint64_t>(bytes);
}

Plan plan(const std::vector<Clip> &clips, const Roots &roots, const std::vector<PoolFile> &files)
{
    Plan out;
    QSet<QString> seen;
    for (const PoolFile &file : files) {
        const QString k = key(file.path);
        if (seen.contains(k) || cameraName(file.path).endsWith(QLatin1String(".overlay.mov"))) {
            seen.insert(k);
            continue;
        }
        seen.insert(k);
        if (file.online) {
            ++out.online;
            continue;
        }
        const QString name = paths::fileName(file.path).value_or(QString());
        const auto found = find(clips, roots, file);
        if (!found) {
            out.missing.emplace_back(name, found.error());
            continue;
        }
        const Clip &clip = **found;
        if (roots.onNas(clip.path)) {
            const auto local = roots.localCopy(clip.path);
            const bool here = local && isFile(*local);
            if (!here && !roots.nasOnline) {
                out.missing.emplace_back(name, QStringLiteral("on the NAS, which isn't mounted"));
            } else if (!here && !clip.info) {
                out.missing.emplace_back(name, QStringLiteral("on the NAS, but it couldn't be read"));
            } else {
                out.steps.push_back(Step {file.path, clip, !here});
            }
        } else if (isFile(clip.path)) {
            out.steps.push_back(Step {file.path, clip, false});
        } else {
            out.missing.emplace_back(name, QStringLiteral("in the Library, but its file is gone"));
        }
    }
    return out;
}

std::optional<std::uint64_t> freeBytes(const QString &path)
{
    std::optional<QString> dir = path;
    // `Path::ancestors`: an empty path never exists.
    while (dir && !dir->isEmpty() && !QFileInfo::exists(*dir)) {
        dir = paths::parent(*dir);
    }
    if (!dir || dir->isEmpty()) {
        return std::nullopt;
    }
    struct statvfs st {};
    if (::statvfs(QFile::encodeName(*dir).constData(), &st) != 0) {
        return std::nullopt;
    }
    return std::uint64_t {st.f_bavail} * st.f_frsize;
}

} // namespace ghostrun::library::relink
