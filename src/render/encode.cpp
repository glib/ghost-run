#include "render/encode.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>
#include <climits>
#include <cmath>
#include <sched.h>

namespace ghostrun::render {

namespace {

/// Encoder threads one ffmpeg process can keep busy at 4K: its pad step
/// (one thread, building every full frame) manages about 90 frames a second,
/// and each ProRes thread about 11. Smaller frames pad faster.
constexpr double FedThreads4K = 8.0;

/// Frame numbers skipped each minute (but every tenth) in drop-frame timecode.
std::int64_t dropCount(FrameRate rate)
{
    return std::int64_t(rate.nominal()) / 15; // 2 at 29.97, 4 at 59.94
}

Error spawnError(const char *program, int e)
{
    return {SpawnError,
        QStringLiteral("could not run %1: %2 (is ffmpeg installed and on PATH?)")
            .arg(QLatin1String(program), osErrorText(e) + QStringLiteral(" (os error %1)").arg(e))};
}

Error failed(const QString &message)
{
    return {FailedError, QStringLiteral("ffmpeg failed: %1").arg(message)};
}

/// `MemAvailable` from `/proc/meminfo` (Linux), in bytes.
std::optional<std::uint64_t> availableMemory()
{
    QFile f(QStringLiteral("/proc/meminfo"));
    if (!f.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    for (const QByteArray &line : f.readAll().split('\n')) {
        if (line.startsWith("MemAvailable:")) {
            bool ok = false;
            const auto kb = line.mid(13).trimmed().split(' ').value(0).toULongLong(&ok);
            return ok ? std::optional<std::uint64_t>(kb * 1024) : std::nullopt;
        }
    }
    return std::nullopt;
}

/// The CPUs this process may run on (Rust's `available_parallelism`).
std::size_t availableCores()
{
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof set, &set) == 0) {
        return std::size_t(std::max(1, CPU_COUNT(&set)));
    }
    return 1;
}

} // namespace

FrameRate FrameRate::fromFps(double fps)
{
    const double ntsc = fps * 1.001;
    if (std::abs(ntsc - std::round(ntsc)) < 0.005 && std::abs(fps - std::round(fps)) > 0.001) {
        return {std::uint32_t(std::round(ntsc)) * 1000, 1001};
    }
    if (std::abs(fps - std::round(fps)) < 1e-6) {
        return {std::uint32_t(std::round(fps)), 1};
    }
    return {std::uint32_t(std::round(fps * 1000.0)), 1000};
}

std::optional<FrameRate> FrameRate::parse(const QString &s)
{
    const qsizetype slash = s.indexOf(QLatin1Char('/'));
    const QString num = slash < 0 ? s : s.left(slash);
    const QString den = slash < 0 ? QStringLiteral("1") : s.mid(slash + 1);
    bool okNum = false;
    bool okDen = false;
    const uint n = num.trimmed().toUInt(&okNum);
    const uint d = den.trimmed().toUInt(&okDen);
    if (!okNum || !okDen || n == 0 || d == 0) {
        return std::nullopt;
    }
    return FrameRate {n, d};
}

std::uint32_t FrameRate::nominal() const
{
    return std::uint32_t(std::round(fps()));
}

Result<Timecode> Timecode::parse(const QString &s, FrameRate rate)
{
    auto bad = [&] { return Error {TimecodeError, QStringLiteral("invalid timecode \"%1\"").arg(s)}; };
    const bool dropFrame = s.contains(QLatin1Char(';')) || s.contains(QLatin1Char('.'));
    static const QRegularExpression separators(QStringLiteral("[:;.]"));
    const QStringList parts = s.split(separators);
    if (parts.size() != 4) {
        return std::unexpected(bad());
    }
    std::int64_t v[4] = {};
    for (int i = 0; i < 4; ++i) {
        bool ok = false;
        v[i] = parts[i].toLongLong(&ok);
        if (!ok || parts[i].trimmed() != parts[i]) {
            return std::unexpected(bad());
        }
    }
    const auto fps = std::int64_t(rate.nominal());
    std::int64_t frames = ((v[0] * 60 + v[1]) * 60 + v[2]) * fps + v[3];
    if (dropFrame) {
        const std::int64_t minutes = v[0] * 60 + v[1];
        frames -= dropCount(rate) * (minutes - minutes / 10);
    }
    return Timecode {frames, dropFrame};
}

Timecode Timecode::plus(std::int64_t n) const
{
    return {std::max<std::int64_t>(frames + n, 0), dropFrame};
}

QString Timecode::format(FrameRate rate) const
{
    const auto fps = std::int64_t(rate.nominal());
    std::int64_t n = frames;
    if (dropFrame) {
        const std::int64_t drop = dropCount(rate);
        const std::int64_t perMinute = fps * 60 - drop;
        const std::int64_t perTen = perMinute * 10 + drop;
        const std::int64_t tens = n / perTen;
        const std::int64_t rest = n % perTen;
        n += 9 * drop * tens;
        if (rest > drop) {
            n += drop * ((rest - drop) / perMinute);
        }
    }
    const std::int64_t f = n % fps;
    const std::int64_t s = n / fps % 60;
    const std::int64_t m = n / (fps * 60) % 60;
    const std::int64_t h = n / (fps * 3600) % 24;
    auto two = [](std::int64_t x) { return QStringLiteral("%1").arg(x, 2, 10, QLatin1Char('0')); };
    return two(h) + QLatin1Char(':') + two(m) + QLatin1Char(':') + two(s) + QLatin1Char(dropFrame ? ';' : ':')
        + two(f);
}

Plan plan(std::uint32_t width, std::uint32_t height)
{
    return planFor(width, height, availableCores(), availableMemory());
}

Plan planFor(
    std::uint32_t width, std::uint32_t height, std::size_t cores, std::optional<std::uint64_t> available)
{
    cores = std::max<std::size_t>(cores, 1);
    // A 10-bit 4:4:4 frame with alpha, as ffmpeg holds it.
    const std::uint64_t frame = std::uint64_t(width) * height * 8;
    const std::uint64_t perJob = frame * 10;
    const std::uint64_t perThread = frame * 7 / 2;
    const std::uint64_t budget = available ? *available / 2 : UINT64_MAX;
    const double fed
        = std::max(FedThreads4K * (3840.0 * 2160.0) / double(std::max<std::uint64_t>(frame / 8, 1)), 1.0);
    Plan best;
    std::tuple<double, std::size_t, std::size_t> bestKey {0.0, 0, 0};
    for (std::size_t jobs = 1; jobs <= cores; ++jobs) {
        for (std::size_t threads = 1; threads <= cores / jobs; ++threads) {
            const std::uint64_t memory = jobs * (perJob + threads * perThread);
            if (memory > budget && !(jobs == 1 && threads == 1)) {
                continue;
            }
            // Frames a second, in threads' worth; then fewer threads, fewer jobs.
            const double speed = double(jobs) * std::min(double(threads), fed);
            const std::tuple key {speed, SIZE_MAX - jobs * threads, SIZE_MAX - jobs};
            if (key > bestKey) {
                bestKey = key;
                best = {jobs, threads};
            }
        }
    }
    return best;
}

Result<SourceInfo> probe(const QString &path)
{
    int e = 0;
    const auto output = run(QStringLiteral("ffprobe"),
        {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-select_streams"),
            QStringLiteral("v:0"), QStringLiteral("-show_entries"),
            QStringLiteral("stream=width,height,r_frame_rate,nb_frames:stream_tags=timecode:"
                           "format_tags=timecode"),
            QStringLiteral("-of"), QStringLiteral("json"), path},
        &e);
    if (!output) {
        return std::unexpected(spawnError("ffprobe", e));
    }
    auto err = [&](const QString &message) {
        return Error {ProbeError, QStringLiteral("could not read %1: %2").arg(path, message)};
    };
    if (output->exitCode != 0) {
        return std::unexpected(err(QString::fromUtf8(output->err).trimmed()));
    }
    QJsonParseError parseError {};
    const QJsonDocument doc = QJsonDocument::fromJson(output->out, &parseError);
    if (doc.isNull()) {
        return std::unexpected(err(parseError.errorString()));
    }
    const QJsonObject json = doc.object();
    const QJsonObject stream = json.value(QStringLiteral("streams")).toArray().at(0).toObject();
    SourceInfo info;
    for (auto [key, target] : {std::pair {"width", &info.width}, std::pair {"height", &info.height}}) {
        const QJsonValue v = stream.value(QLatin1String(key));
        if (!v.isDouble() || v.toDouble() < 0) {
            return std::unexpected(err(QStringLiteral("no video %1").arg(QLatin1String(key))));
        }
        *target = std::uint32_t(v.toInteger());
    }
    const auto rate = FrameRate::parse(stream.value(QStringLiteral("r_frame_rate")).toString());
    if (!rate) {
        return std::unexpected(err(QStringLiteral("no frame rate")));
    }
    info.rate = *rate;
    bool ok = false;
    const auto frames = stream.value(QStringLiteral("nb_frames")).toString().toLongLong(&ok);
    if (ok) {
        info.frames = frames;
    }
    auto tag = [](const QJsonObject &o) -> std::optional<QString> {
        const QJsonValue v = o.value(QStringLiteral("tags")).toObject().value(QStringLiteral("timecode"));
        return v.isString() ? std::optional<QString>(v.toString()) : std::nullopt;
    };
    info.timecode = tag(stream);
    if (!info.timecode) {
        info.timecode = tag(json.value(QStringLiteral("format")).toObject());
    }
    return info;
}

QStringList encoderArgs(const Output &out)
{
    const auto [x, y, w, h] = out.region;
    const bool isMov = QFileInfo(out.path).suffix().compare(u"mov", Qt::CaseInsensitive) == 0;
    QStringList args {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-y"), QStringLiteral("-f"), QStringLiteral("rawvideo"), QStringLiteral("-pix_fmt"),
        QStringLiteral("rgba"), QStringLiteral("-s"), QStringLiteral("%1x%2").arg(w).arg(h),
        QStringLiteral("-framerate"), out.rate.arg(), QStringLiteral("-i"), QStringLiteral("-")};
    QStringList filters;
    if (isMov) {
        // Convert only the region, before padding it out.
        filters << QStringLiteral("format=yuva444p10le");
    }
    if (w != out.width || h != out.height) {
        filters
            << QStringLiteral("pad=%1:%2:%3:%4:color=black@0").arg(out.width).arg(out.height).arg(x).arg(y);
    }
    if (!filters.isEmpty()) {
        args << QStringLiteral("-vf") << filters.join(QLatin1Char(','));
    }
    if (isMov) {
        // ProRes 4444 (profile 4, `ap4h`) keeps the alpha. prores_aw is
        // about 4x faster than prores_ks at 4K, for the same size.
        args << QStringLiteral("-c:v") << QStringLiteral("prores_aw") << QStringLiteral("-profile:v")
             << QStringLiteral("4") << QStringLiteral("-pix_fmt") << QStringLiteral("yuva444p10le")
             << QStringLiteral("-vendor") << QStringLiteral("apl0") << QStringLiteral("-threads")
             << QString::number(std::max<std::size_t>(out.threads, 1));
        if (out.timecode) {
            args << QStringLiteral("-timecode") << *out.timecode;
        }
    } else if (out.path.contains(QLatin1Char('%'))) {
        args << QStringLiteral("-start_number") << QString::number(out.first);
    }
    args << out.path;
    return args;
}

Result<Encoder> Encoder::start(const Output &out)
{
    int e = 0;
    auto process = Process::start(QStringLiteral("ffmpeg"), encoderArgs(out), true, &e);
    if (!process) {
        return std::unexpected(spawnError("ffmpeg", e));
    }
    Encoder encoder;
    encoder.m_process = std::move(process);
    encoder.m_frameBytes = qsizetype(std::get<2>(out.region)) * std::get<3>(out.region) * 4;
    return encoder;
}

Result<void> Encoder::writeFrame(const QByteArray &rgba)
{
    Q_ASSERT(rgba.size() == m_frameBytes);
    if (!m_process) {
        return finish();
    }
    if (!m_process->write(rgba.constData(), std::size_t(rgba.size()))) {
        // ffmpeg exited early; finish says why.
        return finish();
    }
    return {};
}

Result<void> Encoder::finish()
{
    if (!m_process) {
        return {};
    }
    const auto done = m_process->finish();
    m_process.reset();
    if (done.exitCode == 0) {
        return {};
    }
    return std::unexpected(failed(QString::fromUtf8(done.err).trimmed()));
}

Result<void> concat(const QStringList &parts, const QString &out, const std::optional<QString> &timecode)
{
    if (parts.isEmpty()) {
        return std::unexpected(failed(QStringLiteral("no parts to join")));
    }
    const QString list = QFileInfo(parts.first()).dir().filePath(QStringLiteral("parts.txt"));
    QByteArray body;
    for (const QString &p : parts) {
        QString path = QFileInfo(p).canonicalFilePath();
        if (path.isEmpty()) {
            path = p;
        }
        // The concat list quotes paths in '...'; a ' inside is written '\''.
        body += "file '" + path.replace(QStringLiteral("'"), QStringLiteral("'\\''")).toUtf8() + "'\n";
    }
    QFile f(list);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(body) != body.size()) {
        return std::unexpected(failed(QStringLiteral("could not write %1: %2").arg(list, f.errorString())));
    }
    f.close();
    QStringList args {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-y"), QStringLiteral("-f"), QStringLiteral("concat"), QStringLiteral("-safe"),
        QStringLiteral("0"), QStringLiteral("-i"), list, QStringLiteral("-map"), QStringLiteral("0:v"),
        QStringLiteral("-c"), QStringLiteral("copy")};
    if (timecode) {
        args << QStringLiteral("-timecode") << *timecode;
    }
    args << out;
    int e = 0;
    const auto done = run(QStringLiteral("ffmpeg"), args, &e);
    if (!done) {
        return std::unexpected(spawnError("ffmpeg", e));
    }
    if (done->exitCode != 0) {
        return std::unexpected(failed(QString::fromUtf8(done->err).trimmed()));
    }
    return {};
}

} // namespace ghostrun::render
