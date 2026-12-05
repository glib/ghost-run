#pragma once

// The Time page (was crates/app/src/time_page.rs): step through a clip frame
// by frame, place Start, the sector splits and Finish, watch the timing
// against the course's best as you go, and commit it as a run in the run
// database.
//
// Frames come from the clip's proxy when it has one (every frame a key
// frame, so stepping is quick), else from the original. The decoder always
// works on the newest frame asked for (timeworker.h). Markers are kept in
// the library as a draft until committed, so closing the app loses nothing.
//
// It opens over the Library (double-click a clip, or Time it), with a back
// button to return.

#include "app/page.h"
#include "app/runner.h"
#include "app/timestate.h"
#include "app/timeworker.h"
#include "ingest/model.h"

#include <QImage>
#include <QWidget>
#include <functional>
#include <memory>

class KBusyIndicatorWidget;
class KMessageWidget;
class QAction;
class QComboBox;
class QFrame;
class QGridLayout;
class QLabel;
class QPushButton;
class QSlider;
class QStackedWidget;
class QVBoxLayout;

namespace ghostrun::app {

class Shared;

namespace timepage {

/// Shows a frame as large as fits, keeping its shape.
class FrameView : public QWidget {
    Q_OBJECT

public:
    using QWidget::QWidget;

    void setFrame(QImage frame);
    [[nodiscard]] const QImage &frame() const { return m_frame; }
    [[nodiscard]] QSize sizeHint() const override { return {640, 360}; }
    /// The wheel turned over the picture: one frame a notch (ten with Shift).
    std::function<void(int frames)> wheeled;

protected:
    void paintEvent(QPaintEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    QImage m_frame;
};

} // namespace timepage

class TimePage : public QWidget, public Page {
    Q_OBJECT

public:
    [[nodiscard]] QList<QAction *> toolbarActions() const override;
    [[nodiscard]] bool canReload() const override;
    void reloadPage() override;
    bool findInPage() override;

    explicit TimePage(Shared *shared, QWidget *parent = nullptr);
    ~TimePage() override;
    TimePage(const TimePage &) = delete;
    TimePage &operator=(const TimePage &) = delete;
    TimePage(TimePage &&) = delete;
    TimePage &operator=(TimePage &&) = delete;

    [[nodiscard]] const timepage::State &state() const { return m_state; }
    [[nodiscard]] QString status() const;
    /// The frame on screen (-1 before the first arrives).
    [[nodiscard]] std::int64_t shownFrame() const { return m_shown; }
    /// Opens a clip by path: from the Library if it's there, else probed now.
    void openPath(const QString &path);
    void go(const timepage::Step &step);
    /// Puts the next marker on this frame.
    void setNextMarker();
    void commitRun();
    /// The editor's keys (stepping, M, Ctrl+Return), for the window's
    /// Configure Keyboard Shortcuts.
    [[nodiscard]] const QList<QAction *> &keyActions() const { return m_keyActions; }

Q_SIGNALS:
    /// The mouse's back button: show the Library again.
    void back();
    /// A frame arrived and is shown.
    void frameShown(qint64 index);

protected:
    void mousePressEvent(QMouseEvent *event) override;

private:
    void build();
    QWidget *buildSide();
    void changed(int change);
    void openClip(library::Clip clip);
    void openNow(library::Clip clip);
    void previewNews(const QString &clip, double fraction);
    void previewReady(library::Clip clip, std::optional<QString> preview);
    void shown(const QString &path, std::int64_t index, Result<library::frames::Frame> frame);
    void loadDatabase();
    void findReference();
    void show();
    void showMarkers(const std::optional<timer::Preview> &preview);
    void showTiming(const std::optional<timer::Preview> &preview);
    void markHere();
    void seek(std::int64_t index);
    void setMarker(const QString &name, std::optional<std::int64_t> frame);
    void changeCourse(const QString &id);
    void saveDraft();
    void discardChanges();
    void startAuto(bool everyCourse);
    void autoFinished(const QString &clip, const timepage::AutoOutcome &outcome);
    void useAsReference();
    /// Makes `action`'s keys the window's while the editor shows.
    void keyAction(QAction *action);
    void say(const QString &text);

    Shared *m_shared;
    timepage::State m_state;
    std::int64_t m_shown = -1;
    std::unique_ptr<timepage::Decoder> m_decoder;
    std::unique_ptr<Runner> m_runner;
    /// Stops the preview being fetched for a clip no longer wanted.
    ingest::Cancel m_previewCancel;
    /// Set while the slider or the course list follows the state, not a click.
    bool m_following = false;

    QLabel *m_subtitle = nullptr;
    QStackedWidget *m_views = nullptr;
    QWidget *m_empty = nullptr;
    QWidget *m_editor = nullptr;
    timepage::FrameView *m_picture = nullptr;
    QLabel *m_frameError = nullptr;
    QSlider *m_scale = nullptr;
    QLabel *m_position = nullptr;
    QPushButton *m_setNext = nullptr;
    KMessageWidget *m_banner = nullptr;
    QComboBox *m_courses = nullptr;
    QPushButton *m_autoPlace = nullptr;
    QPushButton *m_findCourse = nullptr;
    KBusyIndicatorWidget *m_busy = nullptr;
    QList<QAction *> m_keyActions;
    QString m_status;
    QLabel *m_reference = nullptr;
    QPushButton *m_useReference = nullptr;
    QVBoxLayout *m_markers = nullptr;
    /// Each marker's row, by name, to show which sits on this frame.
    std::vector<std::pair<QString, QFrame *>> m_markerRows;
    QGridLayout *m_timing = nullptr;
    QLabel *m_verdict = nullptr;
    QPushButton *m_commit = nullptr;
    QPushButton *m_discard = nullptr;
};

} // namespace ghostrun::app
