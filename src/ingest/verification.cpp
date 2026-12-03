#include "ingest/verification.h"

#include <QCryptographicHash>
#include <cmath>
#include <vector>

namespace ghostrun::ingest::verification {

Result<Evidence> hash(
    const Fd &file, const Cancel &cancel, const Events &events, std::size_t index, const QString &stage)
{
    auto st = file.stat();
    if (!st) {
        return std::unexpected(st.error());
    }
    const auto total = static_cast<std::uint64_t>(st->st_size);
    std::uint64_t bytes = 0;
    QCryptographicHash sha(QCryptographicHash::Sha256);
    std::vector<char> buffer(std::size_t {1024} * 1024);
    while (true) {
        if (auto c = cancel.check(); !c) {
            return std::unexpected(c.error());
        }
        auto n = file.read(buffer);
        if (!n) {
            return std::unexpected(n.error());
        }
        if (*n == 0) {
            break;
        }
        sha.addData(QByteArrayView(buffer.data(), static_cast<qsizetype>(*n)));
        bytes += *n;
        progress(events, index, stage, bytes, total);
    }
    if (bytes != total) {
        return fail(QStringLiteral("File size changed while hashing"));
    }
    Evidence e;
    e.sha256 = QString::fromLatin1(sha.result().toHex());
    e.bytes = bytes;
    e.checkedAt = now();
    e.checks << QStringLiteral("SHA-256 readback through client filesystem");
    return e;
}

Result<void> compareHash(const Evidence &actual, const Evidence &expected)
{
    if (actual.bytes != expected.bytes || actual.sha256 != expected.sha256) {
        return fail(
            QStringLiteral("Checksum mismatch. Preserve the files and investigate storage/source changes "
                           "before retrying."));
    }
    return {};
}

namespace {

std::optional<QString> channelLayout(const Stream &stream)
{
    if (stream.channelLayout) {
        return stream.channelLayout;
    }
    if (stream.channels == 1U) {
        return QStringLiteral("mono");
    }
    if (stream.channels == 2U) {
        return QStringLiteral("stereo");
    }
    return std::nullopt;
}

Result<void> compareTiming(
    const std::optional<QString> &a, const std::optional<QString> &b, double tolerance, const QString &label)
{
    if (const auto x = number(a)) {
        const auto y = number(b);
        if (!y) {
            return fail(QStringLiteral("Missing output %1").arg(label));
        }
        if (!(*y > 0. && std::fabs(*x - *y) <= tolerance + 0.005)) {
            return fail(
                QStringLiteral("Unexpected %1: %2 → %3").arg(label, displayDouble(*x), displayDouble(*y)));
        }
    }
    return {};
}

std::optional<Json> rotation(const Stream &s)
{
    if (const auto *list = s.sideDataList.array()) {
        for (const Json &v : *list) {
            if (const Json *r = v.get(u"rotation")) {
                return *r;
            }
        }
    }
    return std::nullopt;
}

} // namespace

Result<QStringList> structure(const Probe &source, const Probe &output)
{
    const Stream *video = source.video();
    if (video == nullptr) {
        return fail(QStringLiteral("No source motion video"));
    }
    const Stream *dest = output.video();
    if (dest == nullptr) {
        return fail(QStringLiteral("Editing copy has no motion video"));
    }
    if (std::ranges::count_if(
            output.streams, [](const Stream &s) { return s.codecType == QLatin1String("video"); })
        != 1) {
        return fail(QStringLiteral("Unexpected video stream count"));
    }
    if (video->codecName != dest->codecName || video->width != dest->width || video->height != dest->height
        || video->pixFmt != dest->pixFmt) {
        return fail(QStringLiteral("Video format changed unexpectedly"));
    }
    const auto sourceRate = video->avgFrameRate ? rate(*video->avgFrameRate) : std::nullopt;
    const double frame = sourceRate && *sourceRate > 0. ? 1. / *sourceRate : 1. / 24.;
    const auto destRate = dest->avgFrameRate ? rate(*dest->avgFrameRate) : std::nullopt;
    if (sourceRate && destRate && !(std::fabs(*sourceRate - *destRate) < 0.02)) {
        return fail(QStringLiteral("Video frame rate changed"));
    }
    if (video->colorRange != dest->colorRange || video->colorSpace != dest->colorSpace
        || video->colorTransfer != dest->colorTransfer || video->colorPrimaries != dest->colorPrimaries) {
        return fail(QStringLiteral("Video color metadata changed"));
    }
    const auto audios = source.audio();
    const auto outputs = output.audio();
    if (audios.size() != outputs.size()) {
        return fail(QStringLiteral("Audio stream count differs from expected manifest"));
    }
    double tolerance = frame * 2.;
    for (std::size_t i = 0; i < audios.size(); ++i) {
        const Stream &a = *audios[i];
        const Stream &b = *outputs[i];
        if (!(b.codecName == QLatin1String("pcm_s24le") && a.sampleRate == b.sampleRate
                && a.channels == b.channels && channelLayout(a) == channelLayout(b))) {
            return fail(QStringLiteral("PCM audio format/sample rate/channel layout mismatch"));
        }
        const double sr = number(a.sampleRate).value_or(48000.);
        const double audioTolerance = a.codecName == QLatin1String("aac") ? 2048. / sr : 2. / sr;
        tolerance = std::max(tolerance, audioTolerance);
        if (auto r
            = compareTiming(a.duration, b.duration, audioTolerance + frame, QStringLiteral("audio duration"));
            !r) {
            return std::unexpected(r.error());
        }
        const double sourceOffset = number(a.startTime).value_or(0.) - number(video->startTime).value_or(0.);
        const double outputOffset = number(b.startTime).value_or(0.) - number(dest->startTime).value_or(0.);
        if (!(std::fabs(sourceOffset - outputOffset) <= audioTolerance + frame)) {
            return fail(QStringLiteral("A/V timestamp offset changed"));
        }
    }
    if (!(output.duration() > 0.)) {
        return fail(QStringLiteral("Empty editing output"));
    }
    if (!(source.duration() > 0. && std::fabs(source.duration() - output.duration()) <= tolerance + 0.005)) {
        return fail(QStringLiteral("Unexpectedly truncated or extended editing copy"));
    }
    if (auto r = compareTiming(video->duration, dest->duration, frame * 2., QStringLiteral("video duration"));
        !r) {
        return std::unexpected(r.error());
    }
    QStringList notices;
    if (!(video->tags["timecode"] == dest->tags["timecode"])) {
        notices << QStringLiteral(
            "Editing metadata differs: video timecode. Original retains source metadata.");
    }
    if (rotation(*video) != rotation(*dest)) {
        return fail(QStringLiteral("Video rotation metadata changed"));
    }
    return notices;
}

} // namespace ghostrun::ingest::verification
