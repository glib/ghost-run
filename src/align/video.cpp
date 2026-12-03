#include "align/video.h"

#include "render/encode.h"
#include "render/process.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QtEndian>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

namespace ghostrun::align {

namespace {

/// Bump when the frames read change, so old cache entries aren't used.
constexpr std::uint32_t CacheVersion = 1;
constexpr char Magic[] = "RTFRAMES";

template<typename T> QByteArray littleEndian(T v)
{
    QByteArray b(sizeof(T), '\0');
    qToLittleEndian(v, b.data());
    return b;
}

Result<Frames> decode(const QString &path, double fps, bool gpu)
{
    QStringList args {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error")};
    if (gpu) {
        args << QStringLiteral("-hwaccel") << QStringLiteral("auto");
    }
    args << QStringLiteral("-i") << path << QStringLiteral("-an") << QStringLiteral("-sn")
         << QStringLiteral("-dn") << QStringLiteral("-map") << QStringLiteral("0:v:0")
         << QStringLiteral("-vf")
         << QStringLiteral("scale=%1:%2:flags=area,format=gray").arg(Width).arg(Height)
         // One output frame per decoded frame, so frame numbers match the clip's.
         << QStringLiteral("-fps_mode") << QStringLiteral("passthrough") << QStringLiteral("-f")
         << QStringLiteral("rawvideo") << QStringLiteral("-");
    int e = 0;
    // stdout and stderr are read together, so a chatty ffmpeg can't stall.
    const auto done = render::run(QStringLiteral("ffmpeg"), args, &e);
    if (!done) {
        return fail(render::SpawnError,
            QStringLiteral("could not run ffmpeg: %1 (os error %2) (is ffmpeg installed and on PATH?)")
                .arg(osErrorText(e))
                .arg(e));
    }
    if (done->exitCode != 0) {
        return fail(DecodeError,
            QStringLiteral("ffmpeg could not read %1: %2").arg(path, QString::fromUtf8(done->err).trimmed()));
    }
    Frames frames {Width, Height, fps, {}};
    const qsizetype whole = done->out.size() / qsizetype(Width * Height) * qsizetype(Width * Height);
    frames.data.assign(done->out.cbegin(), done->out.cbegin() + whole);
    return frames;
}

} // namespace

Result<Frames> readFrames(const QString &path, const std::optional<QString> &cache)
{
    const auto info = render::probe(path);
    if (!info) {
        return std::unexpected(info.error());
    }
    const double fps = info->rate.fps();
    const std::optional<QString> file = cache ? cachePath(*cache, path) : std::nullopt;
    if (file) {
        if (auto frames = loadFrames(*file, fps)) {
            return std::move(*frames);
        }
    }
    // A GPU decoder is much faster for 4K, but `-hwaccel auto` can crash
    // ffmpeg outright where the GPU libraries are missing (seen in CI), so
    // fall back to decoding in software.
    auto frames = decode(path, fps, true);
    if (!frames) {
        frames = decode(path, fps, false);
    }
    if (frames && file) {
        // A cache that can't be written only costs time next run.
        saveFrames(*file, *frames);
    }
    return frames;
}

std::optional<QString> cachePath(const QString &dir, const QString &path)
{
    struct stat st {};
    if (::stat(QFile::encodeName(path).constData(), &st) != 0) {
        return std::nullopt;
    }
    // Nanoseconds since the epoch, as a little-endian u128 (Rust's as_nanos()).
    const auto nanos
        = std::uint64_t(st.st_mtim.tv_sec) * 1'000'000'000ULL + std::uint64_t(st.st_mtim.tv_nsec);
    QString absolute = QFileInfo(path).canonicalFilePath();
    if (absolute.isEmpty()) {
        absolute = path;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(absolute.toUtf8());
    hash.addData(littleEndian(std::uint64_t(st.st_size)));
    hash.addData(littleEndian(nanos));
    hash.addData(QByteArray(8, '\0')); // the u128's high half
    hash.addData(littleEndian(CacheVersion));
    const QByteArray digest = hash.result().left(12).toHex();
    return QDir(dir).filePath(QString::fromLatin1(digest) + QStringLiteral(".frames"));
}

bool saveFrames(const QString &file, const Frames &frames)
{
    if (!QDir().mkpath(QFileInfo(file).path())) {
        return false;
    }
    QByteArray bytes;
    bytes.reserve(qsizetype(frames.data.size()) + 24);
    bytes.append(Magic, 8);
    bytes += littleEndian(std::uint32_t(frames.width));
    bytes += littleEndian(std::uint32_t(frames.height));
    bytes += littleEndian(frames.fps);
    bytes.append(reinterpret_cast<const char *>(frames.data.data()), qsizetype(frames.data.size()));
    const QString tmp
        = QFileInfo(file).dir().filePath(QFileInfo(file).completeBaseName() + QStringLiteral(".tmp"));
    QFile f(tmp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size()) {
        return false;
    }
    f.close();
    return std::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(file).constData()) == 0;
}

std::optional<Frames> loadFrames(const QString &file, double fps)
{
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const QByteArray bytes = f.readAll();
    if (bytes.size() < 24 || std::memcmp(bytes.constData(), Magic, 8) != 0) {
        return std::nullopt;
    }
    const auto width = qFromLittleEndian<std::uint32_t>(bytes.constData() + 8);
    const auto height = qFromLittleEndian<std::uint32_t>(bytes.constData() + 12);
    const auto storedFps = qFromLittleEndian<double>(bytes.constData() + 16);
    if (width != Width || height != Height || storedFps != fps) {
        return std::nullopt;
    }
    Frames frames {width, height, fps, {}};
    frames.data.assign(bytes.cbegin() + 24, bytes.cend());
    return frames;
}

std::optional<QString> defaultCacheDir()
{
    QString base = qEnvironmentVariable("XDG_CACHE_HOME");
    if (base.isEmpty()) {
        const QString home = qEnvironmentVariable("HOME");
        if (home.isEmpty()) {
            return std::nullopt;
        }
        base = QDir(home).filePath(QStringLiteral(".cache"));
    }
    return QDir(base).filePath(QStringLiteral("rtimer"));
}

} // namespace ghostrun::align
