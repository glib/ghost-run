#include "cards/cards.h"

#include "base/json.h"
#include "ingest/paths.h"
#include "library/ffmpeg.h"

#include <QFile>
#include <QFont>
#include <QGlyphRun>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QSvgRenderer>
#include <algorithm>
#include <cmath>
#include <csignal>
#include <sys/prctl.h>

namespace ghostrun::cards {

using library::videos::Card;
using library::videos::CardKind;

namespace {

QColor qcolour(const Rgb &c, double alpha = 1.0)
{
    return QColor::fromRgbF(
        static_cast<float>(c.r), static_cast<float>(c.g), static_cast<float>(c.b), static_cast<float>(alpha));
}

QRawFont fontFile(const std::optional<QString> &path)
{
    if (!path) {
        return {};
    }
    QRawFont f(*path, 12.0);
    return f.isValid() ? f : QRawFont();
}

/// `font` at `size` pixels, or a bold sans when there's no font file.
QRawFont sized(const QRawFont &font, double size)
{
    QRawFont out = font;
    if (!out.isValid()) {
        QFont sans(QStringLiteral("Sans"));
        sans.setBold(true);
        sans.setPixelSize(std::max(static_cast<int>(std::lround(size)), 1));
        out = QRawFont::fromFont(sans);
        if (!out.isValid()) {
            // No system fonts (a bare container): the overlay's own font.
            QFile f(QStringLiteral(":/ghostrun/render/JetBrainsMonoNL-Medium.ttf"));
            if (f.open(QIODevice::ReadOnly)) {
                out.loadFromData(f.readAll(), size, QFont::PreferDefaultHinting);
            }
        }
    }
    out.setPixelSize(std::max(size, 0.01));
    return out;
}

struct Laid {
    QRawFont font;
    QList<quint32> glyphs;
    QList<QPointF> positions;
    double width = 0;
};

Laid layout(const QRawFont &font, const QString &text, double size)
{
    Laid l;
    l.font = sized(font, size);
    l.glyphs = l.font.glyphIndexesForString(text);
    const QList<QPointF> advances = l.font.advancesForGlyphIndexes(l.glyphs);
    for (const QPointF &a : advances) {
        l.positions << QPointF(l.width, 0);
        l.width += a.x();
    }
    return l;
}

/// Draws `text` from `x` on the baseline `y`.
void line(QPainter &p, const Laid &l, double x, double y, const Rgb &colour)
{
    if (l.glyphs.isEmpty()) {
        return;
    }
    QGlyphRun run;
    run.setRawFont(l.font);
    run.setGlyphIndexes(l.glyphs);
    run.setPositions(l.positions);
    p.setPen(qcolour(colour));
    p.drawGlyphRun(QPointF(x, y), run);
}

/// Draws `text` centred at height `y`, shrunk to fit 90% of the width;
/// returns its width.
double centred(QPainter &p, const QRawFont &font, const QString &text, double size, double w, double y,
    const Rgb &colour)
{
    Laid l = layout(font, text, size);
    if (l.width > w * 0.9) {
        l = layout(font, text, size * w * 0.9 / l.width);
    }
    line(p, l, (w - l.width) / 2.0, y, colour);
    return l.width;
}

/// Draws the SVG at `path` up to `width` wide (and no taller than an eighth
/// of a 16:9 frame), centred, its top at `top`. One that can't be read is
/// left out.
void drawSvg(QPainter &p, const QString &path, double w, double width, double top)
{
    QSvgRenderer svg(path);
    if (!svg.isValid()) {
        return;
    }
    const QSizeF size = svg.defaultSize();
    if (size.width() <= 0 || size.height() <= 0) {
        return;
    }
    const double tallest = w * 9.0 / 16.0 / 8.0;
    const double scale = std::min(width / size.width(), tallest / size.height());
    const double drawn = size.width() * scale;
    svg.render(&p, QRectF((w - std::ceil(drawn)) / 2.0, top, drawn, size.height() * scale));
}

QImage canvas(int width, int height)
{
    QImage image(std::max(width, 1), std::max(height, 1), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    return image;
}

/// One still `image` repeated for `frames` frames as ProRes: 422 Proxy, or
/// 4444 keeping the alpha.
Result<void> encode(
    const QImage &image, const QString &fps, std::int64_t frames, bool alpha, const QString &out)
{
    if (const auto dir = ingest::paths::parent(out); dir && !dir->isEmpty()) {
        GR_TRY(library::ffmpeg::createDirAll(*dir));
    }
    const QStringList args {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-y"),
        QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-f"),
        QStringLiteral("rawvideo"), QStringLiteral("-pix_fmt"), QStringLiteral("bgra"), QStringLiteral("-s"),
        QStringLiteral("%1x%2").arg(image.width()).arg(image.height()), QStringLiteral("-framerate"), fps,
        QStringLiteral("-i"), QStringLiteral("pipe:0"), QStringLiteral("-vf"),
        QStringLiteral("loop=loop=%1:size=1:start=0").arg(frames - 1), QStringLiteral("-frames:v"),
        QString::number(frames), QStringLiteral("-r"), fps, QStringLiteral("-c:v"),
        QStringLiteral("prores_ks"), QStringLiteral("-profile:v"), QLatin1StringView(alpha ? "4" : "0"),
        QStringLiteral("-pix_fmt"), QLatin1StringView(alpha ? "yuva444p10le" : "yuv422p10le"), out};
    QProcess p;
    p.setChildProcessModifier([] { ::prctl(PR_SET_PDEATHSIG, SIGKILL); });
    p.start(QStringLiteral("ffmpeg"), args);
    if (!p.waitForStarted(-1)) {
        return fail(QStringLiteral("couldn't run ffmpeg"));
    }
    // Rows of BGRA with no padding: ARGB32 in little-endian memory.
    const QByteArray pixels(reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes());
    p.write(pixels);
    while (p.bytesToWrite() > 0 && p.state() == QProcess::Running) {
        p.waitForBytesWritten(100);
    }
    p.closeWriteChannel();
    p.waitForFinished(-1);
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        return fail(QStringLiteral("ffmpeg couldn't make the card: %1")
                .arg(QString::fromUtf8(p.readAllStandardError()).trimmed()));
    }
    return {};
}

std::int64_t framesFor(double seconds, double rate)
{
    return std::max<std::int64_t>(static_cast<std::int64_t>(std::round(seconds * rate)), 1);
}

} // namespace

Look Look::of(const library::brand::Brand &brand)
{
    Look l;
    l.background = brand.background;
    l.text = brand.text;
    l.secondary = brand.neutral;
    l.accent = brand.accent;
    l.headline = fontFile(brand.headline);
    l.label = fontFile(brand.label);
    l.logo = brand.logo;
    l.logoSmall = brand.logoSmall;
    return l;
}

Look Look::load(const std::optional<QString> &path)
{
    if (path) {
        if (auto b = library::brand::Brand::load(*path)) {
            return of(*b);
        }
    }
    return {};
}

std::optional<double> rate(const QString &fps)
{
    double r = 0;
    bool ok = false;
    if (const qsizetype slash = fps.indexOf(QLatin1Char('/')); slash >= 0) {
        bool ok2 = false;
        const double n = fps.left(slash).trimmed().toDouble(&ok);
        const double d = fps.mid(slash + 1).trimmed().toDouble(&ok2);
        ok = ok && ok2;
        r = n / d;
    } else {
        r = fps.trimmed().toDouble(&ok);
    }
    if (!ok || !std::isfinite(r) || r <= 0) {
        return std::nullopt;
    }
    return r;
}

QImage draw(const Card &card, int width, int height, const Chart &chart, const Look &look)
{
    QImage image = canvas(width, height);
    QPainter p(&image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
    const double w = image.width();
    const double h = image.height();
    p.fillRect(image.rect(), qcolour(look.background));
    if (card.kind == CardKind::Chart) {
        centred(p, look.headline, card.text, h / 16.0, w, h * 0.12, look.text);
        if (chart) {
            // The page's chart is drawn for about 960 × 540; scaled up.
            const double scale = h / 540.0;
            const double top = h * 0.18;
            p.save();
            p.translate(w * 0.06, top);
            p.scale(scale, scale);
            chart(p, w * 0.88 / scale, (h - top - h * 0.08) / scale);
            p.restore();
        }
        return image;
    }
    const double size = h / 9.0;
    const bool hasSubtitle = !card.subtitle.isEmpty();
    const double y = hasSubtitle ? h * 0.48 : h * 0.55;
    const double titleW = centred(p, look.headline, card.text, size, w, y, look.text);
    if (look.accent) {
        const double bar = std::min(titleW, w * 0.3);
        p.fillRect(
            QRectF((w - bar) / 2.0, y + size * 0.34, bar, std::max(h / 180.0, 2.0)), qcolour(*look.accent));
    }
    if (hasSubtitle) {
        centred(p, look.label, card.subtitle, h / 22.0, w, h * 0.6 + (look.accent ? h * 0.02 : 0.0),
            look.secondary);
    }
    // The brand's logo: the full one over a title, the small one under an end.
    const bool title = card.kind == CardKind::Title;
    if (const auto &logo = title ? look.logo : look.logoSmall) {
        drawSvg(p, *logo, w, title ? w * 0.22 : w * 0.16, title ? h * 0.1 : h * 0.8);
    }
    return image;
}

QImage drawCaption(const QString &text, int width, int height, const Look &look)
{
    QImage image = canvas(width, height);
    QPainter p(&image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
    const double w = image.width();
    const double h = image.height();
    double size = h / 20.0;
    Laid l = layout(look.label, text, size);
    if (l.width > w * 0.8) {
        size *= w * 0.8 / l.width;
        l = layout(look.label, text, size);
    }
    const double pad = size * 0.6;
    const double bw = l.width + 2.0 * pad;
    const double bh = size + 2.0 * pad;
    const double x = (w - bw) / 2.0;
    const double y = h * 0.86 - bh;
    QPainterPath panel;
    panel.addRoundedRect(QRectF(x, y, bw, bh), bh * 0.2, bh * 0.2);
    p.fillPath(panel, qcolour(look.background, 0.82));
    line(p, l, x + pad, y + pad + size * 0.82, look.text);
    return image;
}

Result<std::int64_t> make(const Card &card, int width, int height, const QString &fps, const Chart &chart,
    const Look &look, const QString &out)
{
    const auto r = rate(fps);
    if (!r) {
        return fail(QStringLiteral("the frame rate couldn't be read"));
    }
    const std::int64_t frames = framesFor(card.seconds, *r);
    GR_TRY(encode(draw(card, width, height, chart, look), fps, frames, false, out));
    return frames;
}

Result<std::int64_t> makeCaption(const QString &text, int width, int height, const QString &fps,
    std::int64_t atMost, const Look &look, const QString &out)
{
    const auto r = rate(fps);
    if (!r) {
        return fail(QStringLiteral("the frame rate couldn't be read"));
    }
    const std::int64_t frames = std::max<std::int64_t>(std::min(framesFor(CaptionSeconds, *r), atMost), 1);
    GR_TRY(encode(drawCaption(text, width, height, look), fps, frames, true, out));
    return frames;
}

} // namespace ghostrun::cards
