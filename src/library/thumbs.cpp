#include "library/thumbs.h"

#include "ingest/paths.h"
#include "library/ffmpeg.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <cmath>
#include <sys/stat.h>

namespace ghostrun::library::thumbs {

namespace paths = ingest::paths;

namespace {

/// The cache key for `clip` as it is now: path, size and modification time.
Result<QString> key(const QString &clip)
{
    struct stat st {};
    if (::stat(QFile::encodeName(clip).constData(), &st) != 0) {
        return std::unexpected(context(osError(errno), QStringLiteral("reading %1").arg(clip)));
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(clip.toUtf8());
    hash.addData(QByteArray::number(static_cast<qint64>(st.st_size)) + '/'
        + QByteArray::number(st.st_mtim.tv_sec) + '.' + QByteArray::number(st.st_mtim.tv_nsec));
    return QString::fromLatin1(hash.result().left(8).toHex());
}

bool nonEmpty(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() && info.size() > 0;
}

QStringList quiet()
{
    return {QStringLiteral("-nostdin"), QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-y")};
}

} // namespace

QString cacheDir()
{
    QString base = qEnvironmentVariable("XDG_CACHE_HOME");
    if (base.isEmpty()) {
        const QString home = qEnvironmentVariable("HOME");
        base = home.isEmpty() ? QStringLiteral(".") : paths::join(home, QStringLiteral(".cache"));
    }
    return paths::join(paths::join(base, QStringLiteral("ghost-run")), QStringLiteral("thumbs"));
}

Result<QString> thumbnail(const QString &clip, const QString &cache)
{
    GR_LET(k, key(clip));
    QString out = paths::join(cache, k + QStringLiteral(".png"));
    if (QFileInfo::exists(out)) {
        return out;
    }
    GR_TRY(ffmpeg::createDirAll(cache));
    const QString tmp = paths::join(cache, QStringLiteral(".%1.partial.png").arg(k));
    // A second in, else the first frame: -ss past the end gives nothing.
    for (const char *seek : {"1", "0"}) {
        const auto ran = ffmpeg::output(QStringLiteral("ffmpeg"),
            quiet()
                + QStringList {QStringLiteral("-ss"), QString::fromLatin1(seek), QStringLiteral("-i"), clip,
                    QStringLiteral("-frames:v"), QStringLiteral("1"), QStringLiteral("-vf"),
                    QStringLiteral("scale=-2:%1").arg(Height), QStringLiteral("-f"), QStringLiteral("image2"),
                    QStringLiteral("-c:v"), QStringLiteral("png"), tmp});
        if (!ran) {
            return fail(QStringLiteral("running ffmpeg: %1").arg(ran.error().message));
        }
        if (ran->ok && nonEmpty(tmp)) {
            GR_TRY(ffmpeg::rename(tmp, out));
            return out;
        }
    }
    ffmpeg::removeFile(tmp);
    return fail(QStringLiteral("no frame could be read from %1").arg(clip));
}

Result<QString> filmstrip(const QString &clip, double seconds, const QString &cache)
{
    if (!(std::isfinite(seconds) && seconds > 0.0)) {
        return fail(QStringLiteral("%1 has no length to spread frames over").arg(clip));
    }
    GR_LET(k, key(clip));
    QString out = paths::join(cache, k + QStringLiteral("-strip.png"));
    if (QFileInfo::exists(out)) {
        return out;
    }
    GR_TRY(ffmpeg::createDirAll(cache));
    const QString tmp = paths::join(cache, QStringLiteral(".%1-strip.partial.png").arg(k));
    QStringList args = quiet();
    // Never within a second of the end: a seek past the last frame gives
    // that input nothing, and the strip with it.
    const double latest = std::max(seconds - 1.0, 0.0);
    for (std::size_t i = 0; i < StripFrames; ++i) {
        const double at
            = std::min(seconds * (static_cast<double>(i) + 0.5) / static_cast<double>(StripFrames), latest);
        args << QStringLiteral("-ss") << fixedDouble(at, 3) << QStringLiteral("-i") << clip;
    }
    // Each input's first frame, scaled to one height (and square pixels), then side by side.
    QString graph;
    for (std::size_t i = 0; i < StripFrames; ++i) {
        graph += QStringLiteral("[%1:v:0]trim=end_frame=1,setpts=PTS-STARTPTS,scale=-2:%2,setsar=1[f%1];")
                     .arg(i)
                     .arg(Height);
    }
    for (std::size_t i = 0; i < StripFrames; ++i) {
        graph += QStringLiteral("[f%1]").arg(i);
    }
    graph += QStringLiteral("hstack=inputs=%1[out]").arg(StripFrames);
    args << QStringLiteral("-filter_complex") << graph << QStringLiteral("-map") << QStringLiteral("[out]")
         << QStringLiteral("-frames:v") << QStringLiteral("1") << QStringLiteral("-f")
         << QStringLiteral("image2") << QStringLiteral("-c:v") << QStringLiteral("png") << tmp;
    const auto ran = ffmpeg::output(QStringLiteral("ffmpeg"), args);
    if (!ran) {
        return fail(QStringLiteral("running ffmpeg: %1").arg(ran.error().message));
    }
    if (ran->ok && nonEmpty(tmp)) {
        GR_TRY(ffmpeg::rename(tmp, out));
        return out;
    }
    ffmpeg::removeFile(tmp);
    return fail(QStringLiteral("no filmstrip could be made from %1").arg(clip));
}

} // namespace ghostrun::library::thumbs
