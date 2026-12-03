#include "library/hydrate.h"

#include "ingest/paths.h"
#include "library/ffmpeg.h"
#include "library/preview.h"
#include "library/probe.h"
#include "library/proxy.h"
#include "library/store.h"

#include <QFile>
#include <QFileInfo>

namespace ghostrun::library::hydrate {

namespace paths = ingest::paths;

namespace {

bool isFile(const QString &path)
{
    return QFileInfo(path).isFile();
}

std::optional<std::int64_t> positive(const Result<std::int64_t> &n)
{
    return n && *n > 0 ? std::optional<std::int64_t>(*n) : std::nullopt;
}

} // namespace

Result<QString> hydrate(
    const Clip &clip, const Roots &roots, const Cancel &cancel, const std::function<void(double)> &progress)
{
    const auto target = roots.localCopy(clip.path);
    if (!target) {
        return fail(
            QStringLiteral("only clips on the NAS have local copies (and the local folder must be set)"));
    }
    if (isFile(*target)) {
        return *target;
    }
    if (!roots.nasOnline) {
        return fail(QStringLiteral("the NAS isn't mounted, so %1 can't be copied from it").arg(clip.name()));
    }
    if (!clip.info) {
        return fail(QStringLiteral("the clip couldn't be read"));
    }
    const MediaInfo &info = *clip.info;
    const QString dir = paths::parent(*target).value_or(QString());
    GR_TRY(ffmpeg::createDirAll(dir));
    const QString partial
        = paths::join(dir, QStringLiteral(".%1.partial.mov").arg(paths::stem(*target).value_or(QString())));
    const QStringList args {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-y"),
        QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-noautorotate"),
        QStringLiteral("-i"), clip.path, QStringLiteral("-map"), QStringLiteral("0:v:0"),
        QStringLiteral("-map"), QStringLiteral("0:a?"), QStringLiteral("-map_metadata"), QStringLiteral("0"),
        QStringLiteral("-c:v"), QStringLiteral("copy"), QStringLiteral("-c:a"), QStringLiteral("pcm_s24le"),
        QStringLiteral("-progress"), QStringLiteral("pipe:1"), QStringLiteral("-nostats"),
        QStringLiteral("-f"), QStringLiteral("mov"), partial};
    if (auto r = ffmpeg::run(args, positive(probe::frames(clip.path, info)), cancel, progress); !r) {
        ffmpeg::removeFile(partial);
        return std::unexpected(r.error());
    }
    const auto checked = [&]() -> Result<void> {
        GR_LET(copy, probe::probe(partial));
        GR_LET(want, probe::frames(clip.path, info));
        GR_LET(got, probe::frames(partial, copy));
        if (want != got) {
            return fail(QStringLiteral("the copy has %1 frames, the original %2").arg(got).arg(want));
        }
        if (copy.rotation != info.rotation || copy.timecode != info.timecode) {
            return fail(QStringLiteral("the copy's rotation or timecode doesn't match the original's"));
        }
        return {};
    }();
    if (!checked) {
        ffmpeg::removeFile(partial);
        return fail(
            QStringLiteral("the local copy didn't match the original: %1").arg(checked.error().message));
    }
    GR_TRY(ffmpeg::rename(partial, *target));
    progress(1.0);
    return *target;
}

Result<std::uint64_t> dehydrate(const Clip &clip, const Roots &roots)
{
    const auto local = roots.localCopy(clip.path);
    if (!local) {
        return std::uint64_t {0};
    }
    const QString proxyFile = proxy::proxyPath(*local);
    if (!isFile(*local) && !isFile(proxyFile)) {
        return std::uint64_t {0};
    }
    if (!roots.nasOnline) {
        return fail(QStringLiteral(
            "the NAS isn't mounted: local copies are only removed while the original can be checked"));
    }
    const QFileInfo original(clip.path);
    if (!original.exists()) {
        return std::unexpected(
            context(osError(ENOENT), QStringLiteral("the original isn't on the NAS: %1").arg(clip.path)));
    }
    const auto size = static_cast<std::uint64_t>(original.size());
    if (size != clip.size) {
        return fail(QStringLiteral(
            "the original on the NAS isn't the size catalogued (%1 bytes, not %2): rescan first")
                .arg(size)
                .arg(clip.size));
    }
    // Best effort: one made here is then on the NAS for other machines.
    (void)proxy::share(roots, clip);
    std::uint64_t freed = 0;
    for (const QString &file : {proxyFile, *local}) {
        if (const QFileInfo info(file); info.exists()) {
            const auto bytes = static_cast<std::uint64_t>(info.size());
            if (!QFile::remove(file)) {
                return fail(QStringLiteral("removing %1").arg(file));
            }
            freed += bytes;
        }
    }
    return freed;
}

QString Removed::text() const
{
    QString out = QStringLiteral("Removed %1 local %2 (%3).")
                      .arg(removed)
                      .arg(removed == 1 ? QStringLiteral("copy") : QStringLiteral("copies"), sizeText(freed));
    if (!failed.isEmpty()) {
        out += QStringLiteral(" %1 not removed: %2").arg(failed.size()).arg(failed.first());
    }
    return out;
}

QString sizeText(std::uint64_t bytes)
{
    if (bytes >= 1'000'000'000) {
        return QStringLiteral("%1 GB").arg(fixedDouble(static_cast<double>(bytes) / 1e9, 1));
    }
    return QStringLiteral("%1 MB").arg((bytes + 999'999) / 1'000'000);
}

Removed removeLocalCopies(Library &library, const std::vector<Clip> &clips, const Roots &roots)
{
    Removed out;
    for (const Clip &clip : clips) {
        if (auto bytes = dehydrate(clip, roots)) {
            out.freed += *bytes;
            ++out.removed;
            Clip updated = clip;
            scan::place(updated, roots);
            if (auto r = library.upsert(updated); !r) {
                out.failed << QStringLiteral("%1: %2").arg(updated.name(), r.error().message);
            }
        } else {
            out.failed << QStringLiteral("%1: %2").arg(clip.name(), bytes.error().message);
        }
    }
    return out;
}

QString Copied::text() const
{
    QString out = proxies ? QStringLiteral("Brought %1 %2 here to edit on.")
                                .arg(copied)
                                .arg(copied == 1 ? QStringLiteral("proxy") : QStringLiteral("proxies"))
                          : QStringLiteral("Copied %1 %2 here to edit.")
                                .arg(copied)
                                .arg(copied == 1 ? QStringLiteral("clip") : QStringLiteral("clips"));
    if (!failed.isEmpty()) {
        out += QStringLiteral(" %1 failed: %2").arg(failed.size()).arg(failed.first());
    }
    if (stopped) {
        out += QStringLiteral(" Stopped.");
    }
    return out;
}

namespace {

/// Runs `each` on every clip, saving where it is after, as `copyHere` and
/// `proxiesHere` do.
Copied forEach(Library &library, const std::vector<Clip> &clips, const Roots &roots, const Cancel &cancel,
    bool proxies, const std::function<Result<void>(const Clip &, std::size_t)> &each)
{
    Copied out;
    out.proxies = proxies;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        if (cancel.requested()) {
            out.stopped = true;
            break;
        }
        const Clip &clip = clips[i];
        const auto result = each(clip, i);
        Clip updated = clip;
        scan::place(updated, roots);
        (void)library.upsert(updated);
        if (result) {
            ++out.copied;
        } else if (cancel.requested()) {
            out.stopped = true;
            break;
        } else {
            out.failed << QStringLiteral("%1: %2").arg(clip.name(), result.error().message);
        }
    }
    return out;
}

} // namespace

Copied copyHere(Library &library, const std::vector<Clip> &clips, const Roots &roots, const Cancel &cancel,
    const Status &status)
{
    const auto total = static_cast<double>(clips.size());
    return forEach(
        library, clips, roots, cancel, false, [&](const Clip &clip, std::size_t i) -> Result<void> {
            const auto step = [&](const QString &stage, double f) {
                status(
                    QStringLiteral("%1 %2 (%3 of %4)").arg(stage, clip.name()).arg(i + 1).arg(clips.size()),
                    (static_cast<double>(i) + f) / total);
            };
            GR_TRY(hydrate(clip, roots, cancel,
                [&](double f) { step(QStringLiteral("Copying from the NAS:"), f * 0.5); }));
            GR_TRY(proxy::ensure(roots, clip, 0, cancel,
                [&](double f) { step(QStringLiteral("Making the proxy of"), 0.5 + f * 0.5); }));
            return {};
        });
}

Copied proxiesHere(Library &library, const std::vector<Clip> &clips, const Roots &roots, const Cancel &cancel,
    const Status &status)
{
    const auto total = static_cast<double>(clips.size());
    return forEach(library, clips, roots, cancel, true, [&](const Clip &clip, std::size_t i) -> Result<void> {
        GR_TRY(proxy::ensure(roots, clip, 0, cancel, [&](double f) {
            status(QStringLiteral("Bringing the proxy of %1 (%2 of %3)")
                       .arg(clip.name())
                       .arg(i + 1)
                       .arg(clips.size()),
                (static_cast<double>(i) + f) / total);
        }));
        return {};
    });
}

Result<Settled> settle(const Clip &clip, const Roots &roots, bool keep, const Cancel &cancel,
    const std::function<void(const QString &, double)> &progress)
{
    if (!clip.info) {
        return fail(QStringLiteral("the clip couldn't be read"));
    }
    if (!clip.local) {
        return fail(QStringLiteral("the clip has no local copy"));
    }
    GR_TRY(withContext(
        preview::ensure(roots, clip, 0, cancel, [&](double f) { progress(QStringLiteral("preview"), f); }),
        QStringLiteral("making its preview")));
    GR_TRY(withContext(
        proxy::ensure(roots, clip, 0, cancel, [&](double f) { progress(QStringLiteral("proxy"), f); }),
        QStringLiteral("making its proxy")));
    // One made before (by the import, or by Resolve) goes up too.
    (void)proxy::share(roots, clip);
    if (keep) {
        return Settled {};
    }
    GR_LET(freed, dehydrate(clip, roots));
    return Settled {false, freed};
}

std::uint64_t localBytes(const std::vector<Clip> &clips, const Roots &roots)
{
    std::uint64_t total = 0;
    for (const Clip &c : clips) {
        if (!roots.onNas(c.path)) {
            continue;
        }
        const auto local = roots.localCopy(c.path);
        if (!local) {
            continue;
        }
        for (const QString &f : {*local, proxy::proxyPath(*local)}) {
            const QFileInfo info(f);
            if (info.exists()) {
                total += static_cast<std::uint64_t>(info.size());
            }
        }
    }
    return total;
}

} // namespace ghostrun::library::hydrate
