#include "render/frame.h"

#include <QFile>
#include <QHash>
#include <algorithm>
#include <cmath>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_ADVANCES_H

namespace ghostrun::render {

using timer::deltaColor;
using timer::deltaText;
using timer::duration;

namespace {

// Fusion layout (see `FusionOverlayUpdater.update_or_create`).
constexpr float LayoutScale = 0.7F;
constexpr float PanelTopMargin = 0.016F;
constexpr float PanelRightMargin = PanelTopMargin * (9.0F / 16.0F);
constexpr float PanelWidth = 0.25F;
constexpr float PanelPaddingY = 0.025F * LayoutScale;
constexpr float PanelMaxHeight = 0.82F;
constexpr float RowGap = 0.055F * LayoutScale;
constexpr float PrimaryOffsetX = -0.045F * LayoutScale;
constexpr float DeltaOffsetX = 0.09F * LayoutScale;
constexpr float LiveSize = 0.035F * LayoutScale;
constexpr float RowSize = 0.025F * LayoutScale;
constexpr float SummarySize = 0.024F * LayoutScale;
constexpr float CornerRadius = 0.035F;
constexpr float BorderWidth = 0.0015F;

constexpr Color White {1.0F, 1.0F, 1.0F, 1.0F};
constexpr Color Amber {1.0F, 0.76F, 0.18F, 1.0F};
constexpr Color PanelFill {0.04F, 0.055F, 0.08F, 0.52F};
constexpr Color PanelBorder {0.72F, 0.72F, 0.72F, 0.55F};

/// `{:<n}` and `{:>n}`.
QString left(const QString &s, int n)
{
    return s.leftJustified(n, QLatin1Char(' '));
}
QString right(const QString &s, int n)
{
    return s.rightJustified(n, QLatin1Char(' '));
}

Color premultiply(const Color &c, float alpha)
{
    return {c[0] * alpha, c[1] * alpha, c[2] * alpha, alpha};
}

/// `src` over `dst`, both premultiplied.
Color over(const Color &src, const Color &dst)
{
    const float k = 1.0F - src[3];
    return {src[0] + dst[0] * k, src[1] + dst[1] * k, src[2] + dst[2] * k, src[3] + dst[3] * k};
}

void unpremultiply(const Color &p, char *out)
{
    if (p[3] <= 0.0F) {
        std::fill_n(out, 4, char(0));
        return;
    }
    auto byte = [](float v) { return char(std::uint8_t(std::clamp(std::round(v * 255.0F), 0.0F, 255.0F))); };
    out[0] = byte(p[0] / p[3]);
    out[1] = byte(p[1] / p[3]);
    out[2] = byte(p[2] / p[3]);
    out[3] = byte(p[3]);
}

/// The empty panel: the rounded fill with its border on top.
std::vector<Color> panelBackground(const Layout &layout)
{
    const auto [px, py, pw, ph] = layout.panel;
    const auto [l, t, r, b] = layout.panelRect;
    const float cx = (l + r) / 2.0F;
    const float cy = (t + b) / 2.0F;
    const float hw = (r - l) / 2.0F;
    const float hh = (b - t) / 2.0F;
    const float radius = CornerRadius * std::min(r - l, b - t);
    const float border = std::max(BorderWidth * float(layout.width), 1.0F);
    std::vector<Color> pixels(std::size_t(pw) * ph, Color {});
    for (std::uint32_t y = 0; y < ph; ++y) {
        for (std::uint32_t x = 0; x < pw; ++x) {
            // Signed distance from the pixel centre to the rounded rectangle's edge.
            const float dx = float(px + x) + 0.5F - cx;
            const float dy = float(py + y) + 0.5F - cy;
            const float qx = std::abs(dx) - (hw - radius);
            const float qy = std::abs(dy) - (hh - radius);
            const float outside = std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F));
            const float d = outside + std::min(std::max(qx, qy), 0.0F) - radius;
            const float fill = std::clamp(0.5F - d, 0.0F, 1.0F);
            const float ring = fill - std::clamp(0.5F - (d + border), 0.0F, 1.0F);
            Color p = premultiply(PanelFill, PanelFill[3] * fill);
            p = over(premultiply(PanelBorder, PanelBorder[3] * ring), p);
            pixels[std::size_t(y) * pw + x] = p;
        }
    }
    return pixels;
}

} // namespace

Layout::Layout(const timer::OverlayPayload &payload, std::uint32_t w, std::uint32_t h, Style style)
    : width(w)
    , height(h)
    , startFrame(payload.startFrame)
{
    const auto rows = payload.rows();
    const bool ghost = style.ghost && payload.ghostGap(payload.startFrame).has_value();
    const std::size_t lead = ghost ? 2 : 1;
    QStringList summaries;
    if (payload.bestLapSeconds) {
        summaries << QStringLiteral("BEST       ") + right(duration(*payload.bestLapSeconds), 8);
    }
    if (payload.optimalLapSeconds) {
        summaries << QStringLiteral("OPTIMAL    ") + right(duration(*payload.optimalLapSeconds), 8);
    }

    const float panelRight = 1.0F - PanelRightMargin;
    const float centerX = panelRight - PanelWidth / 2.0F;
    const float topY = 1.0F - PanelTopMargin - PanelPaddingY;
    const std::size_t totalRows = lead + rows.size() + std::size_t(summaries.size());
    const float bottomY = topY - float(totalRows - 1) * RowGap;
    const float panelHeight = std::min(PanelMaxHeight, topY - bottomY + PanelPaddingY * 2.0F);
    const float centerY = (topY + bottomY) / 2.0F;
    const float primaryX = centerX + PrimaryOffsetX;
    const float deltaX = centerX + DeltaOffsetX;

    labels.push_back({Text::Live, {}, centerX, topY, LiveSize, White, payload.startFrame});
    if (ghost) {
        // Like a sector's row: the name where the times are, the live gap
        // where the deltas are.
        labels.push_back({Text::Fixed, left(QStringLiteral("GHOST"), 19), primaryX, topY - RowGap, RowSize,
            White, payload.startFrame});
        labels.push_back({Text::Ghost, {}, deltaX, topY - RowGap, RowSize, White, payload.startFrame});
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto &row = rows[i];
        const float y = topY - float(i + lead) * RowGap;
        const QString value = row.label == u"LAP"
            ? QStringLiteral("LAP        ") + right(duration(row.durationSeconds), 8)
            : left(row.label, 11) + right(duration(row.durationSeconds), 8);
        labels.push_back({Text::Fixed, value, primaryX, y, RowSize, White, row.revealFrame});
        labels.push_back({Text::Fixed, deltaText(row.deltaSeconds), deltaX, y, RowSize,
            deltaColor(row.deltaSeconds), row.revealFrame});
    }
    for (qsizetype i = 0; i < summaries.size(); ++i) {
        labels.push_back(
            {Text::Fixed, summaries[i], primaryX, topY - float(lead + rows.size() + std::size_t(i)) * RowGap,
                SummarySize, Amber, payload.startFrame});
    }

    const float fw = float(w);
    const float fh = float(h);
    panelRect = {(centerX - PanelWidth / 2.0F) * fw, (1.0F - centerY - panelHeight / 2.0F) * fh,
        (centerX + PanelWidth / 2.0F) * fw, (1.0F - centerY + panelHeight / 2.0F) * fh};
    // Rust's saturating float-to-int casts.
    auto toU32 = [](float v) { return v <= 0.0F ? 0U : std::uint32_t(v); };
    const std::uint32_t x0 = toU32(std::floor(panelRect[0]));
    const std::uint32_t y0 = toU32(std::floor(panelRect[1]));
    const std::uint32_t x1 = std::min(toU32(std::ceil(panelRect[2])), w);
    const std::uint32_t y1 = std::min(toU32(std::ceil(panelRect[3])), h);
    panel = {x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0};
}

/// A rasterised glyph, placed as fontdue's metrics place it: `xmin` from the
/// pen, `ymin` from the baseline (upwards), rows top first.
struct FrameRenderer::Glyph {
    int xmin = 0;
    int ymin = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> coverage;
};

/// The bundled JetBrains Mono (SIL OFL), one FreeType face per renderer.
struct FrameRenderer::Font {
    QByteArray data;
    FT_Library library = nullptr;
    FT_Face face = nullptr;
    std::uint32_t sizeKey = 0;
    QHash<std::pair<char16_t, std::uint32_t>, Glyph> glyphs;

    Font()
    {
        QFile f(QStringLiteral(":/ghostrun/render/JetBrainsMonoNL-Medium.ttf"));
        if (f.open(QIODevice::ReadOnly)) {
            data = f.readAll();
        }
        Q_ASSERT_X(!data.isEmpty(), "FrameRenderer", "bundled font is missing");
        FT_Init_FreeType(&library);
        FT_New_Memory_Face(
            library, reinterpret_cast<const FT_Byte *>(data.constData()), FT_Long(data.size()), 0, &face);
    }
    ~Font()
    {
        FT_Done_Face(face);
        FT_Done_FreeType(library);
    }
    Font(const Font &) = delete;
    Font &operator=(const Font &) = delete;

    /// `metrics(c, px).advance_width` as fontdue gives it (unhinted).
    float advance(char16_t c, float pxSize) const
    {
        FT_Fixed units = 0;
        FT_Get_Advance(face, FT_Get_Char_Index(face, c), FT_LOAD_NO_SCALE, &units);
        return float(units) * (pxSize / float(face->units_per_EM));
    }
};

FrameRenderer::FrameRenderer(
    timer::OverlayPayload payload, std::uint32_t width, std::uint32_t height, Style style)
    : m_payload(std::move(payload))
    , m_layout(m_payload, width, height, style)
    , m_font(std::make_unique<Font>())
    , m_background(panelBackground(m_layout))
    , m_work(m_background)
{
}

FrameRenderer::~FrameRenderer() = default;

QByteArray FrameRenderer::blankFrame() const
{
    return {qsizetype(m_layout.width) * m_layout.height * 4, '\0'};
}

QByteArray FrameRenderer::blankPanel() const
{
    const auto [px, py, pw, ph] = m_layout.panel;
    return {qsizetype(pw) * ph * 4, '\0'};
}

void FrameRenderer::render(std::int64_t frame, QByteArray &out)
{
    const auto [px, py, pw, ph] = m_layout.panel;
    const qsizetype stride = qsizetype(m_layout.width) * 4;
    const qsizetype rowBytes = qsizetype(pw) * 4;
    m_panelBuffer.resize(rowBytes * ph);
    renderPanel(frame, m_panelBuffer);
    char *dst = out.data();
    for (std::uint32_t row = 0; row < ph; ++row) {
        std::copy_n(m_panelBuffer.constData() + row * rowBytes, rowBytes,
            dst + (qsizetype(py) + row) * stride + qsizetype(px) * 4);
    }
}

void FrameRenderer::renderPanel(std::int64_t frame, QByteArray &out)
{
    if (frame < m_layout.startFrame) {
        out.fill('\0');
        return;
    }
    m_work = m_background;
    const QString live = QStringLiteral("LIVE        ") + duration(m_payload.elapsedSeconds(frame));
    const auto gap = m_payload.ghostGap(frame);
    const QString ghost = deltaText(gap);
    for (const auto &label : m_layout.labels) {
        if (frame < label.from) {
            continue;
        }
        switch (label.kind) {
        case Layout::Text::Fixed:
            drawText(label.text, label, label.color);
            break;
        case Layout::Text::Live:
            drawText(live, label, label.color);
            break;
        case Layout::Text::Ghost:
            drawText(ghost, label, deltaColor(gap));
            break;
        }
    }
    char *dst = out.data();
    for (std::size_t i = 0; i < m_work.size(); ++i) {
        unpremultiply(m_work[i], dst + i * 4);
    }
}

/// Text centred on the label's point, as Fusion's Text+ places it.
void FrameRenderer::drawText(const QString &text, const Layout::Label &label, const Color &color)
{
    const float h = float(m_layout.height);
    const float pxSize = label.size * h;
    const auto key = std::uint32_t(std::round(pxSize * 64.0F));
    const float advance = m_font->advance(u'0', pxSize);
    const float cap = float(glyph(u'H', key, pxSize).height);
    const float width = advance * float(text.size());
    const float leftEdge = label.x * float(m_layout.width) - width / 2.0F;
    const float baseline = (1.0F - label.y) * h + cap / 2.0F;
    const auto [ox, oy, pw, ph] = m_layout.panel;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const char16_t c = text[i].unicode();
        if (c == u' ') {
            continue;
        }
        const Glyph &g = glyph(c, key, pxSize);
        const std::int64_t gx
            = std::int64_t(std::round(leftEdge + float(i) * advance)) + g.xmin - std::int64_t(ox);
        const std::int64_t gy = std::int64_t(std::round(baseline)) - (g.height + g.ymin) - std::int64_t(oy);
        for (int row = 0; row < g.height; ++row) {
            const std::int64_t y = gy + row;
            if (y < 0 || y >= std::int64_t(ph)) {
                continue;
            }
            for (int col = 0; col < g.width; ++col) {
                const std::int64_t x = gx + col;
                if (x < 0 || x >= std::int64_t(pw)) {
                    continue;
                }
                const float a = float(g.coverage[std::size_t(row) * std::size_t(g.width) + std::size_t(col)])
                    / 255.0F * color[3];
                if (a > 0.0F) {
                    Color &p = m_work[std::size_t(y) * pw + std::size_t(x)];
                    p = over(premultiply(color, a), p);
                }
            }
        }
    }
}

const FrameRenderer::Glyph &FrameRenderer::glyph(char16_t c, std::uint32_t key, float /*pxSize*/)
{
    const auto k = std::pair(c, key);
    if (auto it = m_font->glyphs.constFind(k); it != m_font->glyphs.cend()) {
        return *it;
    }
    Font &f = *m_font;
    if (f.sizeKey != key) {
        // 26.6 points at 72 dpi: the pixel size in 64ths (the cache key).
        FT_Set_Char_Size(f.face, 0, FT_F26Dot6(key), 72, 72);
        f.sizeKey = key;
    }
    Glyph g;
    if (FT_Load_Char(f.face, c, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP | FT_LOAD_RENDER) == 0) {
        const FT_GlyphSlot slot = f.face->glyph;
        const FT_Bitmap &bm = slot->bitmap;
        g.width = int(bm.width);
        g.height = int(bm.rows);
        g.xmin = slot->bitmap_left;
        g.ymin = slot->bitmap_top - g.height;
        g.coverage.resize(std::size_t(g.width) * std::size_t(g.height));
        for (int row = 0; row < g.height; ++row) {
            const unsigned char *src = bm.buffer + std::ptrdiff_t(row) * bm.pitch;
            std::copy_n(src, g.width, g.coverage.begin() + std::ptrdiff_t(row) * g.width);
        }
    }
    return *f.glyphs.insert(k, g);
}

} // namespace ghostrun::render
