#pragma once

// A course's trend (was in crates/app/src/tracks_view.rs): each counted run's
// lap over time, the personal best as a step line, the target dashed, a few
// grid lines on round seconds. Drawn with QPainter, so the Tracks page and the
// video chart card (`cards::Chart`, in the video palette) share it.

#include "timer/tracks.h"

#include <QColor>
#include <QPointF>
#include <QWidget>
#include <optional>
#include <vector>

class QPainter;
class QPalette;

namespace ghostrun::app::trackchart {

/// Margins around the plot: room for the times on the left and days below.
inline constexpr double Left = 70;
inline constexpr double Right = 16;
inline constexpr double Top = 12;
inline constexpr double Bottom = 26;
/// How near (px) the pointer must be to a run for its tooltip.
inline constexpr double Near = 14;

struct Palette {
    QColor accent;
    QColor run;
    QColor ink;
    QColor surface;
    QColor grid;
};

/// The chart on a video card: fixed colours on the card's dark surface.
Palette video();
/// The chart on the page, from its colours (`accent` is the highlight).
Palette page(const QPalette &palette);

/// Lap times for the grid lines between `lo` and `hi`: at most four, on the
/// first round step that allows it.
std::vector<double> ticks(double lo, double hi);

/// Draws the chart in `width`×`height`; returns where each point went.
std::vector<QPointF> draw(QPainter &painter, double width, double height,
    const std::vector<timer::tracks::Point> &points, std::optional<double> target, const Palette &palette);

/// The chart as a widget, with a tooltip on each run.
class Widget : public QWidget {
    Q_OBJECT

public:
    explicit Widget(QWidget *parent = nullptr);
    void setRuns(std::vector<timer::tracks::Point> points, std::optional<double> target);
    [[nodiscard]] const std::vector<timer::tracks::Point> &points() const { return m_points; }
    /// The point drawn nearest `pos`, if within `Near`.
    [[nodiscard]] std::optional<std::size_t> pointAt(QPointF pos) const;

protected:
    void paintEvent(QPaintEvent *event) override;
    bool event(QEvent *event) override;

private:
    std::vector<timer::tracks::Point> m_points;
    std::optional<double> m_target;
    std::vector<QPointF> m_drawn;
};

} // namespace ghostrun::app::trackchart
