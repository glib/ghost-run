#include "app/trackchart.h"

#include "app/tracksstate.h"

#include <QFontMetricsF>
#include <QHelpEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QToolTip>
#include <algorithm>
#include <array>
#include <cmath>

namespace ghostrun::app::trackchart {

using timer::tracks::Point;

Palette video()
{
    return {QColor(0x7a, 0xa2, 0xf7), QColor(0x8a, 0x94, 0xa3), QColor(0xae, 0xb8, 0xc5),
        QColor(0x15, 0x18, 0x1d), QColor(255, 255, 255, 20)};
}

Palette page(const QPalette &palette)
{
    const QColor fg = palette.color(QPalette::WindowText);
    const bool dark = palette.color(QPalette::Window).lightness() < 128;
    const auto mix = [&](double a) {
        return QColor::fromRgbF(static_cast<float>(fg.redF() * a), static_cast<float>(fg.greenF() * a),
            static_cast<float>(fg.blueF() * a));
    };
    QColor grid = fg;
    grid.setAlphaF(0.1F);
    return {palette.color(QPalette::Highlight), dark ? mix(0.62) : QColor::fromRgbF(0.45F, 0.47F, 0.5F),
        dark ? mix(0.75) : QColor::fromRgbF(0.33F, 0.35F, 0.38F),
        dark ? QColor(0x22, 0x22, 0x26) : QColor(0xfa, 0xfa, 0xfb), grid};
}

std::vector<double> ticks(double lo, double hi)
{
    static constexpr std::array Steps {1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0};
    double step = Steps.back();
    for (const double s : Steps) {
        if (std::floor((hi - lo) / s) <= 4) {
            step = s;
            break;
        }
    }
    std::vector<double> out;
    const auto first = static_cast<long long>(std::ceil(lo / step));
    for (long long n = first; static_cast<double>(n) * step <= hi; ++n) {
        out.push_back(static_cast<double>(n) * step);
    }
    return out;
}

std::vector<QPointF> draw(QPainter &painter, double width, double height, const std::vector<Point> &points,
    std::optional<double> target, const Palette &palette)
{
    std::vector<QPointF> drawn;
    if (points.empty()) {
        return drawn;
    }
    double lo = points.front().lapSeconds;
    double hi = lo;
    for (const Point &p : points) {
        lo = std::min(lo, p.lapSeconds);
        hi = std::max(hi, p.lapSeconds);
    }
    if (target) {
        lo = std::min(lo, *target);
        hi = std::max(hi, *target);
    }
    const double pad = std::max((hi - lo) * 0.1, 0.5);
    lo -= pad;
    hi += pad;
    const auto t0 = static_cast<double>(points.front().when.toSecsSinceEpoch());
    const auto t1 = static_cast<double>(points.back().when.toSecsSinceEpoch());
    const double plotW = width - Left - Right;
    const double plotH = height - Top - Bottom;
    const auto x = [&](const QDateTime &when) {
        const auto t = static_cast<double>(when.toSecsSinceEpoch());
        return t1 > t0 ? Left + (t - t0) / (t1 - t0) * plotW : Left + plotW / 2;
    };
    const auto y = [&](double lap) { return Top + (hi - lap) / (hi - lo) * plotH; };

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    QFont font = painter.font();
    font.setPixelSize(11);
    painter.setFont(font);
    const QFontMetricsF metrics(font);
    const double textHalf = metrics.ascent() / 2 - 1;

    for (const double lap : ticks(lo, hi)) {
        const double py = std::round(y(lap)) + 0.5;
        painter.setPen(QPen(palette.grid, 1));
        painter.drawLine(QPointF(Left, py), QPointF(width - Right, py));
        QString text = trackspage::time(lap);
        if (text.endsWith(QLatin1String(".000"))) {
            text.chop(4);
        }
        painter.setPen(palette.ink);
        painter.drawText(QPointF(Left - 8 - metrics.horizontalAdvance(text), py + textHalf), text);
    }

    painter.setPen(palette.ink);
    const auto day
        = [](const Point &p) { return p.when.toLocalTime().toString(QStringLiteral("yyyy-MM-dd")); };
    const QString first = day(points.front());
    painter.drawText(QPointF(Left, height - 8), first);
    if (const QString last = day(points.back()); last != first) {
        painter.drawText(QPointF(width - Right - metrics.horizontalAdvance(last), height - 8), last);
    }

    if (target) {
        const double py = std::round(y(*target)) + 0.5;
        QPen dashed(palette.ink, 1);
        dashed.setDashPattern({4, 4});
        painter.setPen(dashed);
        painter.drawLine(QPointF(Left, py), QPointF(width - Right, py));
        painter.setPen(palette.ink);
        const QString label = QStringLiteral("target");
        painter.drawText(QPointF(width - Right - metrics.horizontalAdvance(label), py - 4), label);
    }

    // The personal best as a step line: level from each new best to the next.
    std::vector<const Point *> bests;
    for (const Point &p : points) {
        if (p.newBest) {
            bests.push_back(&p);
        }
    }
    QPainterPath steps;
    for (std::size_t i = 0; i < bests.size(); ++i) {
        const double x0 = x(bests[i]->when);
        const double x1 = i + 1 < bests.size() ? x(bests[i + 1]->when) : x(points.back().when);
        const double py = y(bests[i]->lapSeconds);
        if (i == 0) {
            steps.moveTo(x0, py);
        } else {
            steps.lineTo(x0, py);
        }
        steps.lineTo(x1, py);
    }
    painter.setPen(QPen(palette.accent, 2, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(steps);

    painter.setPen(Qt::NoPen);
    for (const Point &p : points) {
        const QPointF at(x(p.when), y(p.lapSeconds));
        const double r = p.newBest ? 5 : 4;
        painter.setBrush(palette.surface);
        painter.drawEllipse(at, r + 2, r + 2);
        painter.setBrush(p.newBest ? palette.accent : palette.run);
        painter.drawEllipse(at, r, r);
        drawn.push_back(at);
    }
    painter.restore();
    return drawn;
}

Widget::Widget(QWidget *parent)
    : QWidget(parent)
{
    setMinimumHeight(180);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(tr("Lap times over time, with the personal best"));
}

void Widget::setRuns(std::vector<Point> points, std::optional<double> target)
{
    m_points = std::move(points);
    m_target = target;
    m_drawn.clear();
    update();
}

std::optional<std::size_t> Widget::pointAt(QPointF pos) const
{
    std::optional<std::size_t> best;
    double distance = Near;
    for (std::size_t i = 0; i < m_drawn.size(); ++i) {
        const QPointF d = m_drawn[i] - pos;
        if (const double h = std::hypot(d.x(), d.y()); h <= distance) {
            distance = h;
            best = i;
        }
    }
    return best;
}

void Widget::paintEvent(QPaintEvent * /*event*/)
{
    QPainter painter(this);
    m_drawn = draw(painter, width(), height(), m_points, m_target, page(palette()));
}

bool Widget::event(QEvent *event)
{
    if (event->type() == QEvent::ToolTip) {
        const auto *help = static_cast<QHelpEvent *>(event);
        if (const auto i = pointAt(help->pos()); i && *i < m_points.size()) {
            QToolTip::showText(help->globalPos(), trackspage::pointText(m_points[*i]), this);
        } else {
            QToolTip::hideText();
            event->ignore();
        }
        return true;
    }
    return QWidget::event(event);
}

} // namespace ghostrun::app::trackchart
