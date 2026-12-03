#pragma once

// The jobs drawer (was the GTK app's `output_page` drawer): docked over the
// window's right edge, opened from the sidebar's Jobs row or Ctrl+J. It
// lists the pages' tasks (the Library's copies, proxies, previews and marker
// placing, the Videos page bringing footage back), each with its progress
// and Stop. The overlay render queue and sends to Resolve join it with
// Tracks (step 13 of decision 0010).

#include "app/shared.h"

#include <QString>
#include <QWidget>
#include <vector>

class QLabel;
class QProgressBar;
class QPushButton;
class QVBoxLayout;

namespace ghostrun::app {

/// The sidebar's summary: the pages' running tasks (one by its title, more
/// as "N running"), then the renders' own summary, joined by " · ".
QString combinedActivity(const std::vector<Task> &tasks, const QString &renders);

class JobsDrawer : public QWidget {
    Q_OBJECT

public:
    explicit JobsDrawer(Shared *shared, QWidget *parent = nullptr);

    /// The short summary for the sidebar's Jobs row ("" when idle).
    [[nodiscard]] QString activity() const;

signals:
    void activityChanged(const QString &text);

private:
    struct Row {
        QString key;
        TaskState state;
        QWidget *widget;
        QLabel *detail;
        QProgressBar *bar;
    };

    void showTasks();
    Row taskRow(const Task &t);

    Shared *m_shared;
    QWidget *m_tasksSection;
    QVBoxLayout *m_tasksList;
    QLabel *m_idle;
    std::vector<Row> m_rows;
};

} // namespace ghostrun::app
