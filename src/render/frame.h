#pragma once

// Draws the timer overlay into transparent video frames: the panel in the
// top-right corner with the live timer, a row per sector and the lap as each
// is reached (green faster, red slower than the comparison), and the best and
// optimal laps. With `Style::ghost`, a row under the live timer shows the gap
// to the comparison lap as it happens (`OverlayPayload::ghostGap`).
//
// The layout is the Resolve Fusion overlay's, in the same units: positions as
// fractions of the frame (x of its width, y of its height, from the bottom),
// text sizes as fractions of its height. The panel is a plain translucent
// fill. Frames are straight (not premultiplied) RGBA, which is what ProRes
// 4444 stores and Resolve expects.
//
// Was crates/timer-render/src/lib.rs, ported number for number (f32 maths, the
// same compositing); glyphs are FreeType's (fontdue's before), so only their
// anti-aliasing can differ (decision 0010).

#include "timer/overlay.h"

#include <QByteArray>
#include <array>
#include <cstdint>
#include <memory>
#include <tuple>
#include <vector>

namespace ghostrun::render {

/// How the overlay looks, beyond its payload.
struct Style {
    /// A live row with the gap to the comparison lap ("the ghost"), when
    /// every sector has one to compare with.
    bool ghost = false;
};

using Color = std::array<float, 4>;
using PixelRect = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t>;

/// Where everything goes on a `width` × `height` frame, in pixels from the top left.
struct Layout {
    enum class Text { Fixed, Live, Ghost };
    /// One piece of text on the panel, shown from clip frame `from`.
    struct Label {
        Text kind = Text::Fixed;
        QString text;
        float x = 0;
        float y = 0;
        float size = 0;
        Color color {};
        std::int64_t from = 0;
    };

    Layout(const timer::OverlayPayload &payload, std::uint32_t width, std::uint32_t height, Style style = {});

    std::uint32_t width;
    std::uint32_t height;
    /// The panel's pixel bounds: x, y, width, height.
    PixelRect panel;
    /// left, top, right, bottom (px, fractional)
    std::array<float, 4> panelRect {};
    std::vector<Label> labels;
    std::int64_t startFrame;
};

/// Draws frames for one payload. Only the panel's pixels ever change, so
/// `render` rewrites just those. One per thread.
class FrameRenderer {
public:
    FrameRenderer(timer::OverlayPayload payload, std::uint32_t width, std::uint32_t height, Style style = {});
    ~FrameRenderer();
    FrameRenderer(const FrameRenderer &) = delete;
    FrameRenderer &operator=(const FrameRenderer &) = delete;

    [[nodiscard]] const Layout &layout() const { return m_layout; }
    /// A transparent frame (all zero), `width × height × 4` bytes.
    [[nodiscard]] QByteArray blankFrame() const;
    /// A transparent panel-sized buffer, for `renderPanel`.
    [[nodiscard]] QByteArray blankPanel() const;
    /// Draws clip frame `frame` into `out`, a whole frame from `blankFrame`
    /// (pixels outside the panel are left as they are).
    void render(std::int64_t frame, QByteArray &out);
    /// Draws just the panel's pixels of clip frame `frame` into `out` (from
    /// `blankPanel`); the rest of every frame is transparent, so the encoder
    /// can pad the panel out to the full frame itself.
    void renderPanel(std::int64_t frame, QByteArray &out);

private:
    struct Glyph;
    struct Font;
    void drawText(const QString &text, const Layout::Label &label, const Color &color);
    const Glyph &glyph(char16_t c, std::uint32_t key, float pxSize);

    timer::OverlayPayload m_payload;
    Layout m_layout;
    std::unique_ptr<Font> m_font;
    /// The empty panel, premultiplied RGBA (0–1), panel-sized.
    std::vector<Color> m_background;
    std::vector<Color> m_work;
    QByteArray m_panelBuffer;
};

} // namespace ghostrun::render
