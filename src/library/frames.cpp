#include "library/frames.h"

#include "library/ffmpeg.h"

#include <algorithm>
#include <cmath>

namespace ghostrun::library::frames {

std::pair<std::uint32_t, std::uint32_t> displaySize(const MediaInfo &info, std::uint32_t maxHeight)
{
    const bool sideways = ((info.rotation % 180) + 180) % 180 == 90;
    const std::uint32_t w = sideways ? info.height : info.width;
    const std::uint32_t h = sideways ? info.width : info.height;
    const std::uint32_t outH = std::min(h, std::max<std::uint32_t>(maxHeight, 2)) / 2 * 2;
    const double scaled = std::round(static_cast<double>(w) * static_cast<double>(outH)
        / static_cast<double>(std::max<std::uint32_t>(h, 1)));
    const auto n = scaled <= 0   ? 0U
        : scaled >= 4294967295.0 ? 4294967295U
                                 : static_cast<std::uint32_t>(scaled);
    return {std::max<std::uint32_t>(n / 2 * 2, 2), outH};
}

Result<Frame> readFrame(
    const QString &path, const MediaInfo &info, std::int64_t index, std::uint32_t maxHeight)
{
    if (index < 0) {
        return fail(QStringLiteral("no frame %1").arg(index));
    }
    const auto [w, h] = displaySize(info, maxHeight);
    // Seek a quarter frame before the frame's start: ffmpeg then decodes from
    // the key frame before and returns the first frame at or after that point.
    const double seconds = std::max((static_cast<double>(index) - 0.25) / info.fps(), 0.0);
    GR_LET(output,
        ffmpeg::output(QStringLiteral("ffmpeg"),
            {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-loglevel"),
                QStringLiteral("error"), QStringLiteral("-ss"), fixedDouble(seconds, 6), QStringLiteral("-i"),
                path, QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-frames:v"),
                QStringLiteral("1"), QStringLiteral("-an"), QStringLiteral("-vf"),
                QStringLiteral("scale=%1:%2:flags=bilinear").arg(w).arg(h), QStringLiteral("-f"),
                QStringLiteral("rawvideo"), QStringLiteral("-pix_fmt"), QStringLiteral("rgba"),
                QStringLiteral("-")}));
    if (!output.ok) {
        return fail(QString::fromUtf8(output.err).trimmed());
    }
    const qsizetype want = static_cast<qsizetype>(w) * static_cast<qsizetype>(h) * 4;
    if (output.out.size() < want) {
        return fail(QStringLiteral("frame %1 is past the end of the clip").arg(index));
    }
    output.out.truncate(want);
    return Frame {index, w, h, std::move(output.out)};
}

} // namespace ghostrun::library::frames
