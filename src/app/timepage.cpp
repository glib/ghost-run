#include "app/timepage.h"

#include "app/appearance.h"
#include "app/dialogs.h"
#include "app/libraryworker.h"
#include "app/settingsdialog.h"
#include "app/shared.h"
#include "library/preview.h"
#include "library/proxy.h"
#include "timer/commit.h"
#include "timer/file.h"

#include <KBusyIndicatorWidget>
#include <KColorScheme>
#include <KMessageWidget>
#include <QAction>
#include <QComboBox>
#include <QDebug>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSlider>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidgetAction>
#include <algorithm>
#include <cmath>

namespace ghostrun::app {

using library::Clip;
using library::Library;
using library::ProxyState;
using namespace timepage;
namespace automarkers = library::automarkers;

namespace timepage {

void FrameView::setFrame(QImage frame)
{
    m_frame = std::move(frame);
    update();
}

void FrameView::paintEvent(QPaintEvent * /*event*/)
{
    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);
    if (m_frame.isNull()) {
        return;
    }
    const QSize size = m_frame.size().scaled(this->size(), Qt::KeepAspectRatio);
    const QRect target(QPoint((width() - size.width()) / 2, (height() - size.height()) / 2), size);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(target, m_frame);
}

void FrameView::wheelEvent(QWheelEvent *event)
{
    const int notches = event->angleDelta().y() / 120;
    if (notches == 0 || !wheeled) {
        QWidget::wheelEvent(event);
        return;
    }
    // Down (towards you) goes forward, as a video editor's monitor does.
    const int each = (event->modifiers() & Qt::ShiftModifier) != 0 ? 10 : 1;
    wheeled(-notches * each);
    event->accept();
}

} // namespace timepage

namespace {

QLabel *wrapping(QWidget *parent)
{
    auto *l = new QLabel(parent);
    l->setWordWrap(true);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return l;
}

/// A label in a `KColorScheme` foreground.
void tone(QLabel *label, std::optional<KColorScheme::ForegroundRole> role)
{
    QPalette p = label->palette();
    if (role) {
        const KColorScheme scheme(QPalette::Active, KColorScheme::View);
        p.setBrush(QPalette::WindowText, scheme.foreground(*role));
    } else {
        p = QPalette();
    }
    label->setPalette(p);
}

} // namespace

TimePage::TimePage(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
{
    build();
    m_decoder = std::make_unique<Decoder>(
        [this](QString path, std::int64_t index, Result<library::frames::Frame> frame) {
            QMetaObject::invokeMethod(
                this,
                [this, path = std::move(path), index, frame = std::move(frame)]() mutable {
                    shown(path, index, std::move(frame));
                },
                Qt::QueuedConnection);
        });
    m_runner = std::make_unique<Runner>();
    connect(m_shared, &Shared::changed, this,
        [this](Shared::Change change) { changed(static_cast<int>(change)); });
    loadDatabase();
    show();
}

TimePage::~TimePage()
{
    // Stop the jobs and wait for them before the page goes.
    m_previewCancel.request();
    m_runner.reset();
    m_decoder.reset();
}

QString TimePage::status() const
{
    return m_status;
}

void TimePage::build()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    // The clip's name over it (Back is the toolbar's, Alt+Left or Escape).
    m_subtitle = heading(QString(), this);
    m_subtitle->setContentsMargins(style()->pixelMetric(QStyle::PM_LayoutLeftMargin),
        style()->pixelMetric(QStyle::PM_LayoutTopMargin), style()->pixelMetric(QStyle::PM_LayoutRightMargin),
        0);
    layout->addWidget(m_subtitle);

    m_views = new QStackedWidget(this);
    m_empty = new QWidget(m_views);
    {
        auto *v = new QVBoxLayout(m_empty);
        v->addStretch();
        auto *icon = new QLabel(m_empty);
        icon->setPixmap(QIcon::fromTheme(QStringLiteral("chronometer"))
                .pixmap(style()->pixelMetric(QStyle::PM_LargeIconSize) * 2));
        icon->setAlignment(Qt::AlignCenter);
        v->addWidget(icon);
        auto *what = heading(tr("No clip open"), m_empty);
        what->setAlignment(Qt::AlignCenter);
        v->addWidget(what);
        auto *how = new QLabel(
            tr("Go back to the Library and double-click a clip (or tick one and press Time It)."), m_empty);
        how->setAlignment(Qt::AlignCenter);
        how->setWordWrap(true);
        dim(how);
        v->addWidget(how);
        v->addStretch();
    }
    m_views->addWidget(m_empty);

    m_editor = new QWidget(m_views);
    auto *editor = new QHBoxLayout(m_editor);
    editor->setContentsMargins(0, 0, 0, 0);
    auto *split = new QSplitter(Qt::Horizontal, m_editor);
    split->setChildrenCollapsible(false);
    editor->addWidget(split);

    // The viewer: the frame, a scrub bar and the transport buttons.
    auto *viewerPane = new QWidget(split);
    auto *viewer = new QVBoxLayout(viewerPane);
    m_picture = new FrameView(m_editor);
    m_picture->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_picture->setAccessibleName(tr("Frame"));
    m_picture->setFocusPolicy(Qt::ClickFocus);
    m_picture->wheeled = [this](int frames) { go(Step::frames(frames)); };
    viewer->addWidget(m_picture, 1);
    m_frameError = wrapping(m_editor);
    tone(m_frameError, KColorScheme::NegativeText);
    m_frameError->hide();
    viewer->addWidget(m_frameError);
    m_scale = new QSlider(Qt::Horizontal, m_editor);
    m_scale->setAccessibleName(tr("Position in the clip"));
    m_scale->setFocusPolicy(Qt::NoFocus);
    viewer->addWidget(m_scale);
    auto *transport = new QHBoxLayout;
    transport->addStretch();
    m_position = new QLabel(m_editor);
    m_position->setAlignment(Qt::AlignCenter);
    m_position->setMinimumWidth(m_position->fontMetrics().horizontalAdvance(QLatin1Char('0')) * 18);
    m_position->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const std::array<std::tuple<const char *, const char *, Step>, 8> steps {{
        {QT_TRANSLATE_NOOP("TimePage", "First"), QT_TRANSLATE_NOOP("TimePage", "First frame (Home)"),
            Step::first()},
        {QT_TRANSLATE_NOOP("TimePage", "−1 s"), QT_TRANSLATE_NOOP("TimePage", "Back one second (Page Up)"),
            Step::secondsBy(-1)},
        {"−10", QT_TRANSLATE_NOOP("TimePage", "Back ten frames (Shift+Left)"), Step::frames(-10)},
        {"−1", QT_TRANSLATE_NOOP("TimePage", "Back one frame (Left)"), Step::frames(-1)},
        {"+1", QT_TRANSLATE_NOOP("TimePage", "Forward one frame (Right)"), Step::frames(1)},
        {"+10", QT_TRANSLATE_NOOP("TimePage", "Forward ten frames (Shift+Right)"), Step::frames(10)},
        {QT_TRANSLATE_NOOP("TimePage", "+1 s"),
            QT_TRANSLATE_NOOP("TimePage", "Forward one second (Page Down)"), Step::secondsBy(1)},
        {QT_TRANSLATE_NOOP("TimePage", "Last"), QT_TRANSLATE_NOOP("TimePage", "Last frame (End)"),
            Step::last()},
    }};
    // Each step's action, by name in Configure Keyboard Shortcuts, and its keys.
    const std::array<const char *, 8> names {"time_first_frame", "time_back_second", "time_back_ten",
        "time_back_frame", "time_forward_frame", "time_forward_ten", "time_forward_second",
        "time_last_frame"};
    const std::array<QList<QKeySequence>, 8> keys {{
        {QKeySequence(Qt::Key_Home)},
        {QKeySequence(Qt::Key_PageUp)},
        {QKeySequence(Qt::SHIFT | Qt::Key_Left)},
        {QKeySequence(Qt::Key_Left)},
        {QKeySequence(Qt::Key_Right)},
        {QKeySequence(Qt::SHIFT | Qt::Key_Right)},
        {QKeySequence(Qt::Key_PageDown)},
        {QKeySequence(Qt::Key_End)},
    }};
    int i = 0;
    for (const auto &[text, tip, step] : steps) {
        if (i == 4) {
            transport->addWidget(m_position);
        }
        auto *a = new QAction(tr(text), m_editor);
        a->setObjectName(QString::fromLatin1(names.at(static_cast<std::size_t>(i))));
        a->setToolTip(tr(tip));
        // The ends and the seconds have icons (their words when the theme has none).
        const bool seconds = step.kind == Step::Kind::By && step.seconds;
        if (step.kind != Step::Kind::By) {
            a->setIcon(
                QIcon::fromTheme(step.kind == Step::Kind::First ? QStringLiteral("media-skip-backward")
                                                                : QStringLiteral("media-skip-forward")));
        } else if (seconds) {
            a->setIcon(QIcon::fromTheme(
                step.by < 0 ? QStringLiteral("media-seek-backward") : QStringLiteral("media-seek-forward")));
        }
        a->setShortcuts(keys.at(static_cast<std::size_t>(i)));
        connect(a, &QAction::triggered, this, [this, step] { go(step); });
        keyAction(a);
        auto *b = new QToolButton(m_editor);
        b->setDefaultAction(a);
        b->setToolButtonStyle(
            step.kind == Step::Kind::By && !seconds ? Qt::ToolButtonTextOnly : Qt::ToolButtonIconOnly);
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        transport->addWidget(b);
        ++i;
    }
    transport->addStretch();
    viewer->addLayout(transport);
    m_setNext
        = new QPushButton(QIcon::fromTheme(QStringLiteral("bookmark-new")), tr("Set Start Here"), m_editor);
    viewer->addWidget(m_setNext, 0, Qt::AlignHCenter);
    auto *markNext = new QAction(tr("Set Next Marker"), m_editor);
    markNext->setObjectName(QStringLiteral("time_set_marker"));
    markNext->setShortcut(QKeySequence(Qt::Key_M));
    connect(markNext, &QAction::triggered, this, [this] { setNextMarker(); });
    keyAction(markNext);
    m_setNext->setToolTip(tr("Put the next marker on this frame (M)"));

    auto *side = new QScrollArea(split);
    side->setWidgetResizable(true);
    side->setFrameShape(QFrame::NoFrame);
    side->setWidget(buildSide());
    // As wide as its rows need (they scroll sideways only if the window is
    // narrower still), with room for the scroll bar.
    side->setMinimumWidth(
        side->widget()->minimumSizeHint().width() + style()->pixelMetric(QStyle::PM_ScrollBarExtent));
    split->addWidget(viewerPane);
    split->addWidget(side);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    m_views->addWidget(m_editor);
    layout->addWidget(m_views, 1);

    connect(m_scale, &QSlider::valueChanged, this, [this](int value) {
        if (!m_following) {
            seek(value);
        }
    });
    connect(m_setNext, &QPushButton::clicked, this, [this] { setNextMarker(); });
}

QWidget *TimePage::buildSide()
{
    auto *side = new QWidget;
    auto *v = new QVBoxLayout(side);
    m_banner = new KMessageWidget(side);
    m_banner->setMessageType(KMessageWidget::Information);
    m_banner->setWordWrap(true);
    m_banner->setCloseButtonVisible(false);
    auto *choose = new QAction(tr("Choose database…"), m_banner);
    auto *create = new QAction(tr("New database…"), m_banner);
    m_banner->addAction(choose);
    m_banner->addAction(create);
    m_banner->hide();
    v->addWidget(m_banner);

    v->addWidget(heading(tr("Course"), side));
    auto *courseRow = new QHBoxLayout;
    m_courses = new QComboBox(side);
    m_courses->setAccessibleName(tr("Course"));
    m_courses->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    courseRow->addWidget(m_courses, 1);
    auto *addCourse = new QToolButton(side);
    addCourse->setIcon(QIcon::fromTheme(QStringLiteral("list-add")));
    addCourse->setToolTip(tr("New course…"));
    addCourse->setAccessibleName(tr("New course"));
    courseRow->addWidget(addCourse);
    v->addLayout(courseRow);

    auto *autoRow = new QHBoxLayout;
    m_autoPlace = new QPushButton(tr("Auto-place"), side);
    m_autoPlace->setToolTip(
        tr("Place the markers by matching this clip's footage with the course's reference run"));
    m_findCourse = new QPushButton(tr("Find the course"), side);
    m_findCourse->setToolTip(tr("Match this clip against every course's reference run and use the best"));
    m_busy = new KBusyIndicatorWidget(side);
    m_busy->hide();
    autoRow->addWidget(m_autoPlace);
    autoRow->addWidget(m_findCourse);
    autoRow->addWidget(m_busy);
    autoRow->addStretch();
    v->addLayout(autoRow);
    m_reference = wrapping(side);
    m_reference->setForegroundRole(QPalette::PlaceholderText);
    v->addWidget(m_reference);
    m_useReference = new QPushButton(tr("Use this run as the reference"), side);
    m_useReference->setToolTip(tr("Place other clips' markers on this course from this run"));
    v->addWidget(m_useReference, 0, Qt::AlignLeft);

    v->addWidget(heading(tr("Markers"), side));
    m_markers = new QVBoxLayout;
    m_markers->setSpacing(0);
    v->addLayout(m_markers);

    v->addWidget(heading(tr("Timing"), side));
    m_timing = new QGridLayout;
    m_timing->setHorizontalSpacing(style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing) * 2);
    v->addLayout(m_timing);
    m_verdict = wrapping(side);
    v->addWidget(m_verdict);

    auto *actions = new QHBoxLayout;
    m_discard = new QPushButton(tr("Discard Changes"), side);
    m_discard->setToolTip(tr("Forget the markers placed since the run was last committed"));
    m_commit = new QPushButton(QIcon::fromTheme(QStringLiteral("document-save")), tr("Commit Run"), side);
    m_commit->setToolTip(tr("Save this run to the run database (Ctrl+Return)"));
    auto *commitKey = new QAction(tr("Commit Run"), m_editor);
    commitKey->setObjectName(QStringLiteral("time_commit"));
    commitKey->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
    connect(commitKey, &QAction::triggered, this, [this] {
        if (m_commit->isEnabled()) {
            commitRun();
        }
    });
    keyAction(commitKey);
    actions->addWidget(m_discard);
    actions->addWidget(m_commit, 1);
    v->addLayout(actions);
    v->addStretch();

    connect(
        choose, &QAction::triggered, this, [this] { SettingsDialog::chooseDatabase(m_shared, this, false); });
    connect(
        create, &QAction::triggered, this, [this] { SettingsDialog::chooseDatabase(m_shared, this, true); });
    connect(addCourse, &QToolButton::clicked, this, [this] {
        dialogs::newCourse(m_shared, this, [this](const Result<std::pair<QString, QString>> &result) {
            if (!result) {
                say(result.error().message);
                return;
            }
            changeCourse(result->first);
            say(result->second);
        });
    });
    connect(m_courses, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (m_following || index < 0) {
            return;
        }
        changeCourse(m_courses->itemData(index).toString());
    });
    connect(m_commit, &QPushButton::clicked, this, [this] { commitRun(); });
    connect(m_discard, &QPushButton::clicked, this, [this] { discardChanges(); });
    connect(m_autoPlace, &QPushButton::clicked, this, [this] { startAuto(false); });
    connect(m_findCourse, &QPushButton::clicked, this, [this] { startAuto(true); });
    connect(m_useReference, &QPushButton::clicked, this, [this] { useAsReference(); });
    return side;
}

void TimePage::keyAction(QAction *action)
{
    // The window's while the editor shows, wherever the focus is (the window
    // lists them in Configure Keyboard Shortcuts); typing in a field keeps its keys.
    action->setShortcutContext(Qt::WindowShortcut);
    m_editor->addAction(action);
    m_keyActions.append(action);
}

void TimePage::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::BackButton) {
        emit back();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TimePage::changed(int value)
{
    switch (static_cast<Shared::Change>(value)) {
    case Shared::Change::TimeClip:
        if (const auto path = m_shared->takeClipToTime()) {
            openPath(*path);
        }
        break;
    case Shared::Change::Settings:
    case Shared::Change::Runs:
        loadDatabase();
        show();
        break;
    default:
        break;
    }
}

void TimePage::say(const QString &text)
{
    m_status = text;
    m_shared->say(text);
}

void TimePage::openPath(const QString &path)
{
    std::optional<Clip> known;
    if (auto library = Library::openDefault()) {
        if (auto got = library->get(path); got && *got && (*got)->info) {
            known = std::move(**got);
        }
    }
    if (!known) {
        auto info = library::probe::probe(path);
        if (!info) {
            say(tr("%1 can't be read: %2").arg(path, info.error().message));
            return;
        }
        Clip clip;
        clip.path = path;
        const QString proxy = library::proxy::proxyPath(path);
        clip.proxy
            = library::proxy::verify(path, *info, proxy) ? ProxyState::ready(proxy) : ProxyState::missing();
        clip.info = std::move(*info);
        known = std::move(clip);
    }
    openClip(std::move(*known));
}

void TimePage::openClip(Clip clip)
{
    // A NAS clip with neither a proxy nor a preview on this machine gets its
    // preview first (from the NAS, else made now), so it reads a small local
    // file rather than the full-size original over the network.
    m_previewCancel.request();
    m_previewCancel = ingest::Cancel();
    const library::Roots roots = librarypage::roots();
    const bool wanted = roots.onNas(clip.path) && clip.proxy.kind != ProxyState::Kind::Ready
        && !library::preview::here(roots, clip.path, clip.size) && clip.info
        && (roots.nasOnline || clip.local.has_value());
    if (!wanted) {
        m_state.waiting.reset();
        openNow(std::move(clip));
        return;
    }
    m_state.waiting = clip.path;
    say(tr("Getting the preview of %1…").arg(clip.name()));
    m_runner->run([this, clip = std::move(clip), roots, cancel = m_previewCancel](const std::stop_token &) {
        const QString path = clip.path;
        auto preview = librarypage::neededPreview(clip, roots, cancel, [this, path](double f) {
            QMetaObject::invokeMethod(this, [this, path, f] { previewNews(path, f); }, Qt::QueuedConnection);
        });
        if (preview) {
            if (auto library = Library::openDefault()) {
                (void)library->setPreview(path, preview);
            }
        }
        QMetaObject::invokeMethod(
            this, [this, clip, preview] { previewReady(clip, preview); }, Qt::QueuedConnection);
    });
}

void TimePage::previewNews(const QString &clip, double fraction)
{
    if (m_state.waiting != clip) {
        return;
    }
    say(tr("Making the preview of %1 (it's kept on the NAS for next time): %2%")
            .arg(QFileInfo(clip).fileName())
            .arg(std::llround(fraction * 100.0)));
}

void TimePage::previewReady(Clip clip, std::optional<QString> preview)
{
    if (m_state.waiting != clip.path) {
        return;
    }
    m_state.waiting.reset();
    const QString note = preview
        ? QString()
        : tr("No preview could be had for %1: reading the original, which is slower.").arg(clip.name());
    if (preview) {
        clip.preview = std::move(preview);
    }
    openNow(std::move(clip));
    if (!note.isEmpty()) {
        say(note);
    }
}

void TimePage::openNow(Clip clip)
{
    if (!clip.info) {
        return;
    }
    const library::MediaInfo info = *clip.info;
    // The proxy, else the catalog's preview, else the local copy, else the clip.
    QString view = clip.framesFrom();
    library::MediaInfo viewInfo = info;
    if (view != clip.path) {
        if (auto probed = library::probe::probe(view)) {
            viewInfo = std::move(*probed);
        } else {
            view = clip.path;
        }
    }
    const double fps = info.fps();
    std::int64_t frames = 1;
    if (info.frames) {
        frames = *info.frames;
    } else if (info.durationSeconds) {
        frames = static_cast<std::int64_t>(std::floor(*info.durationSeconds * fps));
    }
    frames = std::max<std::int64_t>(frames, 1);

    std::optional<library::Draft> draft;
    if (auto library = Library::openDefault()) {
        if (auto d = library->draft(clip.path)) {
            draft = std::move(*d);
        }
    }
    const timer::ClipInfo clipInfo = timer::ClipInfo::forFile(clip.path, fps);
    const timer::RunRecord *run = m_state.db ? timer::existingRun(*m_state.db, clipInfo) : nullptr;
    m_subtitle->setText(clip.name());
    m_picture->setFrame({});
    m_shown = -1;
    const std::int64_t start = opened(
        m_state, Open {std::move(clip), info, std::move(view), std::move(viewInfo), frames}, draft, run);
    findReference();

    m_following = true;
    m_scale->setRange(0, static_cast<int>(std::max<std::int64_t>(frames - 1, 1)));
    m_scale->setSingleStep(1);
    m_scale->setPageStep(static_cast<int>(std::max<std::int64_t>(1, std::llround(fps))));
    m_following = false;
    m_views->setCurrentIndex(1);
    say(openedStatus(m_state, draft.has_value()));
    show();
    seek(start);
    m_picture->setFocus();
}

void TimePage::shown(const QString &path, std::int64_t index, Result<library::frames::Frame> frame)
{
    if (!m_state.open || m_state.open->view != path) {
        return;
    }
    if (frame) {
        const QImage image(reinterpret_cast<const uchar *>(frame->rgba.constData()),
            static_cast<int>(frame->width), static_cast<int>(frame->height),
            static_cast<qsizetype>(frame->width) * 4, QImage::Format_RGBA8888);
        m_picture->setFrame(image.copy());
        m_frameError->hide();
        m_shown = index;
        Q_EMIT frameShown(index);
    } else if (index == m_state.position) {
        m_frameError->setText(tr("Frame %1 couldn't be read: %2").arg(index).arg(frame.error().message));
        m_frameError->show();
    }
}

void TimePage::loadDatabase()
{
    const auto &path = m_shared->settings().runDatabase;
    std::optional<QString> problem;
    m_state.db.reset();
    if (!path) {
        problem = tr("Choose your run database (timer_db.yaml) to pick a course and commit runs.");
    } else if (auto db = timer::TimerDatabase::load(*path)) {
        m_state.db = std::move(*db);
    } else {
        problem = tr("The run database couldn't be read: %1").arg(db.error().message);
    }
    m_banner->setText(problem.value_or(QString()));
    m_banner->setVisible(problem.has_value());
    m_state.course = keepCourse(m_state.db ? &*m_state.db : nullptr, m_state.course);
    // The clip's run may have been committed, moved or deleted elsewhere.
    if (m_state.open) {
        const auto clipInfo = timer::ClipInfo::forFile(m_state.open->clip.path, m_state.open->info.fps());
        const timer::RunRecord *run = m_state.db ? timer::existingRun(*m_state.db, clipInfo) : nullptr;
        m_state.runId = run != nullptr ? std::optional(run->id) : std::nullopt;
    }
    findReference();
}

void TimePage::findReference()
{
    m_state.reference.reset();
    const timer::Course *c = course(m_state);
    if (c == nullptr) {
        return;
    }
    auto found = Library::openDefault().and_then([&](Library library) {
        return library.clips().and_then([&](const std::vector<Clip> &clips) {
            return automarkers::reference(*m_state.db, *c, library, clips);
        });
    });
    if (found) {
        m_state.reference = std::move(*found);
    } else {
        qWarning().noquote() << "No reference:" << found.error().message;
    }
}

void TimePage::show()
{
    if (!m_state.open) {
        m_views->setCurrentWidget(m_empty);
        return;
    }

    // Courses.
    m_following = true;
    m_courses->clear();
    if (m_state.db) {
        for (const timer::Course &c : m_state.db->courses) {
            m_courses->addItem(courseLabel(c), c.id);
        }
    }
    m_courses->setCurrentIndex(m_state.course ? m_courses->findData(*m_state.course) : -1);
    m_courses->setEnabled(m_courses->count() > 0);
    m_following = false;

    const auto preview = currentPreview(m_state);
    showMarkers(preview);
    showTiming(preview);

    // Buttons.
    m_setNext->setText(nextLabel(preview));
    m_setNext->setEnabled(preview && preview->next);
    m_commit->setText(commitLabel(m_state));
    m_commit->setToolTip(commitTip(m_state));
    m_commit->setEnabled(canCommit(m_state, preview));
    m_commit->setDefault(canCommit(m_state, preview));
    m_discard->setText(discardLabel(m_state));
    m_discard->setEnabled(m_state.unsaved && !m_state.autoBusy);
    m_reference->setText(referenceText(m_state));
    m_autoPlace->setEnabled(m_state.reference && !m_state.autoBusy);
    m_findCourse->setEnabled(m_state.db && !m_state.db->courses.empty() && !m_state.autoBusy);
    m_busy->setVisible(m_state.autoBusy);
    m_useReference->setVisible(canUseAsReference(m_state));
}

void TimePage::showMarkers(const std::optional<timer::Preview> &preview)
{
    while (QLayoutItem *item = m_markers->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    m_markerRows.clear();
    if (!preview) {
        return;
    }
    QWidget *side = m_markers->parentWidget();
    for (const QString &name : preview->names) {
        auto *row = new QFrame(side);
        row->setAutoFillBackground(true);
        auto *h = new QHBoxLayout(row);
        auto *texts = new QVBoxLayout;
        texts->setSpacing(0);
        texts->addWidget(heading(name, row));
        const MarkerText text = markerText(m_state, name);
        auto *subtitle = new QLabel(text.subtitle, row);
        tone(subtitle,
            text.check ? std::optional(KColorScheme::NeutralText)
                       : std::optional(KColorScheme::InactiveText));
        texts->addWidget(subtitle);
        h->addLayout(texts, 1);
        const bool set = m_state.markers.contains(name);
        auto *put = new QToolButton(row);
        put->setText(tr("Set"));
        put->setIcon(QIcon::fromTheme(QStringLiteral("bookmark-new")));
        put->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        put->setAutoRaise(true);
        put->setToolTip(tr("Put %1 on this frame").arg(name));
        auto *goTo = new QToolButton(row);
        goTo->setIcon(QIcon::fromTheme(QStringLiteral("go-jump")));
        goTo->setToolTip(tr("Go to %1").arg(name));
        goTo->setAccessibleName(tr("Go to %1").arg(name));
        auto *clear = new QToolButton(row);
        clear->setIcon(QIcon::fromTheme(QStringLiteral("edit-delete-remove")));
        clear->setToolTip(tr("Clear %1").arg(name));
        clear->setAccessibleName(tr("Clear %1").arg(name));
        for (QToolButton *b : {goTo, clear}) {
            b->setAutoRaise(true);
            b->setEnabled(set);
        }
        h->addWidget(put);
        h->addWidget(goTo);
        h->addWidget(clear);
        connect(put, &QToolButton::clicked, this, [this, name] { setMarker(name, m_state.position); });
        connect(goTo, &QToolButton::clicked, this, [this, name] {
            if (const auto at = m_state.markers.find(name); at != m_state.markers.end()) {
                seek(at->second);
            }
        });
        connect(clear, &QToolButton::clicked, this, [this, name] { setMarker(name, std::nullopt); });
        m_markers->addWidget(row);
        m_markerRows.emplace_back(name, row);
    }
    markHere();
}

void TimePage::showTiming(const std::optional<timer::Preview> &preview)
{
    while (QLayoutItem *item = m_timing->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if (!preview) {
        m_verdict->clear();
        return;
    }
    QWidget *side = m_timing->parentWidget();
    const QFont fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    int r = 0;
    for (const TimingRow &row : timingRows(*preview)) {
        auto *name = new QLabel(row.name, side);
        auto *time = new QLabel(row.time, side);
        time->setFont(fixed);
        if (row.fastest) {
            QFont bold = fixed;
            bold.setBold(true);
            time->setFont(bold);
            tone(time, KColorScheme::PositiveText);
            time->setToolTip(tr("Fastest on this course"));
        }
        auto *delta = new QLabel(row.delta, side);
        delta->setFont(fixed);
        delta->setToolTip(tr("Against the course's best lap"));
        if (row.deltaValue && *row.deltaValue < 0) {
            tone(delta, KColorScheme::PositiveText);
        } else if (row.deltaValue && *row.deltaValue > 0) {
            tone(delta, KColorScheme::NeutralText);
        }
        m_timing->addWidget(name, r, 0);
        m_timing->addWidget(time, r, 1);
        m_timing->addWidget(delta, r, 2);
        ++r;
    }
    m_timing->setColumnStretch(2, 1);
    m_verdict->setText(verdict(*preview));
}

void TimePage::markHere()
{
    // Which marker (if any) sits on this frame.
    // The row on this frame in the scheme's "active" tint, an auto-placed
    // one worth checking in its "neutral" one, as the GTK page's were.
    const KColorScheme scheme(QPalette::Active, KColorScheme::Window);
    for (const auto &[name, row] : m_markerRows) {
        const auto at = m_state.markers.find(name);
        const bool here = at != m_state.markers.end() && at->second == m_state.position;
        QPalette p = row->palette();
        if (here) {
            p.setBrush(QPalette::Window, scheme.background(KColorScheme::ActiveBackground));
        } else if (markerText(m_state, name).check) {
            p.setBrush(QPalette::Window, scheme.background(KColorScheme::NeutralBackground));
        } else {
            p.setBrush(QPalette::Window, row->parentWidget()->palette().brush(QPalette::Window));
        }
        row->setPalette(p);
        row->setAccessibleDescription(here ? tr("On this frame") : QString());
    }
}

void TimePage::go(const Step &step)
{
    if (!m_state.open) {
        return;
    }
    seek(target(step, m_state.position, m_state.open->frames, m_state.open->info.fps()));
}

void TimePage::seek(std::int64_t index)
{
    if (!m_state.open) {
        return;
    }
    const Open &open = *m_state.open;
    index = std::clamp<std::int64_t>(index, 0, open.frames - 1);
    if (index == m_state.position) {
        return;
    }
    m_decoder->ask({open.view, open.viewInfo, index});
    m_state.position = index;
    m_position->setText(tr("Frame %1 of %2 · %3")
            .arg(index)
            .arg(open.frames - 1)
            .arg(clock(static_cast<double>(index) / open.info.fps())));
    m_following = true;
    m_scale->setValue(static_cast<int>(index));
    m_following = false;
    markHere();
}

void TimePage::setNextMarker()
{
    const auto preview = currentPreview(m_state);
    if (preview && preview->next) {
        setMarker(*preview->next, m_state.position);
    }
}

void TimePage::setMarker(const QString &name, std::optional<std::int64_t> frame)
{
    if (!m_state.open) {
        return;
    }
    timepage::setMarker(m_state, name, frame);
    saveDraft();
    show();
}

void TimePage::changeCourse(const QString &id)
{
    if (!timepage::changeCourse(m_state, id)) {
        return;
    }
    findReference();
    saveDraft();
    show();
}

void TimePage::saveDraft()
{
    if (!m_state.open || !m_state.course) {
        return;
    }
    const QString &clip = m_state.open->clip.path;
    const auto draft = draftToKeep(m_state);
    auto saved = Library::openDefault().and_then(
        [&](Library library) { return draft ? library.setDraft(clip, *draft) : library.clearDraft(clip); });
    if (!saved) {
        say(tr("The draft couldn't be kept: %1").arg(saved.error().message));
    }
}

void TimePage::discardChanges()
{
    if (!m_state.open) {
        return;
    }
    Clip clip = m_state.open->clip;
    auto cleared
        = Library::openDefault().and_then([&](Library library) { return library.clearDraft(clip.path); });
    if (!cleared) {
        say(tr("Not discarded: %1").arg(cleared.error().message));
        return;
    }
    const bool hadRun = m_state.runId.has_value();
    openClip(std::move(clip));
    say(hadRun ? tr("Back to the committed markers.") : tr("Markers cleared."));
}

void TimePage::commitRun()
{
    const auto &path = m_shared->settings().runDatabase;
    if (!path || !m_state.open || !m_state.course) {
        return;
    }
    const QString clipPath = m_state.open->clip.path;
    const auto clipInfo = timer::ClipInfo::forFile(clipPath, m_state.open->info.fps());
    const auto summary = currentPreview(m_state);

    auto loaded = timer::DatabaseFile::load(*path);
    if (!loaded) {
        say(tr("Not committed: the run database couldn't be read: %1").arg(loaded.error().message));
        return;
    }
    auto &[file, db] = *loaded;
    auto id = timer::commit(db, *m_state.course, clipInfo, m_state.markers, timer::utcNow());
    if (!id) {
        say(tr("Not committed: %1").arg(id.error().message));
        return;
    }
    if (auto saved = file.save(db); !saved) {
        if (saved.error().kind == timer::SaveChangedOnDisk) {
            say(tr(
                "The run database changed while committing (the Resolve script?). Nothing was saved; press "
                "Commit again."));
        } else {
            say(tr("Not committed: %1").arg(saved.error().message));
        }
        return;
    }
    if (auto cleared = Library::openDefault().and_then([&](Library l) { return l.clearDraft(clipPath); });
        !cleared) {
        qWarning().noquote() << "Draft not cleared:" << cleared.error().message;
    }
    m_state.db = std::move(db);
    m_state.runId = *id;
    m_state.unsaved = false;
    say(commitStatus(*id, summary));
    show();
    m_shared->notify(Shared::Change::Runs);
}

void TimePage::startAuto(bool everyCourse)
{
    if (!m_state.open || m_state.autoBusy) {
        return;
    }
    const QString clip = m_state.open->clip.path;
    const QString footage = m_state.open->view;
    std::vector<automarkers::Reference> references;
    if (everyCourse) {
        if (!m_state.db) {
            return;
        }
        auto all = Library::openDefault().and_then([&](Library library) {
            return library.clips().and_then([&](const std::vector<Clip> &clips) {
                return automarkers::references(*m_state.db, library, clips);
            });
        });
        if (!all) {
            say(all.error().message);
            return;
        }
        references = std::move(*all);
    } else if (m_state.reference) {
        references.push_back(*m_state.reference);
    } else {
        return;
    }
    std::map<QString, QString> names;
    if (m_state.db) {
        for (const timer::Course &c : m_state.db->courses) {
            names.emplace(c.id, c.name);
        }
    }
    m_state.autoBusy = true;
    say(everyCourse ? tr("Matching the clip against each course's reference run…")
                    : tr("Placing markers from the reference run…"));
    show();
    m_runner->run([this, everyCourse, clip, footage, references = std::move(references),
                      names = std::move(names)](const std::stop_token &) {
        const auto cache = automarkers::cacheDir();
        AutoOutcome outcome = everyCourse
            ? matched(automarkers::matchCourses(references, footage, cache), names)
            : placed(automarkers::place(references.front(), footage, cache));
        QMetaObject::invokeMethod(
            this, [this, clip, outcome = std::move(outcome)] { autoFinished(clip, outcome); },
            Qt::QueuedConnection);
    });
}

void TimePage::autoFinished(const QString &clip, const AutoOutcome &outcome)
{
    m_state.autoBusy = false;
    if (!outcome.use) {
        say(outcome.note);
        show();
        return;
    }
    if (!m_state.open || m_state.open->clip.path != clip) {
        // Another clip was opened meanwhile.
        show();
        return;
    }
    const bool courseChanged = m_state.course != outcome.use->courseId;
    const auto start = usePlacement(m_state, *outcome.use);
    if (courseChanged) {
        findReference();
    }
    saveDraft();
    show();
    if (start) {
        seek(*start);
    }
    say(placedStatus(outcome.note, *outcome.use));
}

void TimePage::useAsReference()
{
    if (!m_state.course || !m_state.runId) {
        return;
    }
    const QString course = *m_state.course;
    const QString run = *m_state.runId;
    auto set
        = Library::openDefault().and_then([&](Library library) { return library.setReference(course, run); });
    if (set) {
        findReference();
        say(tr("%1 is now this course's reference: other clips' markers are placed from it.").arg(run));
    } else {
        say(tr("Not changed: %1").arg(set.error().message));
    }
    show();
}

QList<QAction *> TimePage::toolbarActions() const
{
    return {};
}

bool TimePage::canReload() const
{
    return false;
}

void TimePage::reloadPage()
{
    (void)this;
}

bool TimePage::findInPage()
{
    return false;
}

} // namespace ghostrun::app
