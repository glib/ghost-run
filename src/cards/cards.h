#pragma once

// A video's cards (was crates/app/src/cards.rs): a title, an end, or a
// course's personal bests on the Tracks chart, drawn with QPainter at the
// video's size and made into a short ProRes clip by ffmpeg, so Resolve takes
// it like any other clip. Captions (`Item::caption`) are drawn the same way
// on a transparent frame, as ProRes 4444 with alpha, and go over their clip.
// Needs a QGuiApplication (for the fallback font).

#include "base/error.h"
#include "library/brand.h"
#include "library/videos.h"

#include <QImage>
#include <QRawFont>
#include <QString>
#include <cstdint>
#include <functional>
#include <optional>

class QPainter;

namespace ghostrun::cards {

using library::brand::Rgb;

/// The colours, fonts and logos cards are drawn with: a brand kit's, else
/// Ghost Run's own.
struct Look {
    Rgb background {0x15 / 255.0, 0x18 / 255.0, 0x1d / 255.0};
    Rgb text {1, 1, 1};
    Rgb secondary {0xae / 255.0, 0xb8 / 255.0, 0xc5 / 255.0};
    std::optional<Rgb> accent;
    /// Font files' fonts; invalid when there's none (cards then use a bold sans).
    QRawFont headline;
    QRawFont label;
    std::optional<QString> logo;
    std::optional<QString> logoSmall;

    /// A brand kit's look; fonts that can't be read fall back to Ghost Run's.
    static Look of(const library::brand::Brand &brand);
    /// The brand kit at `path`, if any and readable, else Ghost Run's look.
    static Look load(const std::optional<QString> &path);
};

/// Draws the chart card's chart into a `width` × `height` box at the origin,
/// in the page's units (about 960 × 540). The Tracks page gives it.
using Chart = std::function<void(QPainter &, double width, double height)>;

/// Makes `card` as a clip at `out`: `width` × `height`, `fps` (e.g.
/// `30000/1001`), as many frames as its seconds. Returns the frame count.
Result<std::int64_t> make(const library::videos::Card &card, int width, int height, const QString &fps,
    const Chart &chart, const Look &look, const QString &out);

/// How long a caption shows at the start of its clip.
inline constexpr double CaptionSeconds = 4.0;

/// Makes a caption as an overlay clip at `out`: `text` low in the frame on a
/// transparent background, for `CaptionSeconds` or `atMost` frames,
/// whichever is less. Returns the frame count.
Result<std::int64_t> makeCaption(const QString &text, int width, int height, const QString &fps,
    std::int64_t atMost, const Look &look, const QString &out);

/// The card's picture (premultiplied ARGB32).
QImage draw(const library::videos::Card &card, int width, int height, const Chart &chart, const Look &look);
/// A caption's picture: the text on a rounded panel, centred low in the frame.
QImage drawCaption(const QString &text, int width, int height, const Look &look);
/// `30000/1001` or `29.97` as a number.
std::optional<double> rate(const QString &fps);

} // namespace ghostrun::cards
