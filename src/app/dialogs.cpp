#include "app/dialogs.h"

#include "app/shared.h"
#include "timer/edit.h"
#include "timer/file.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>
#include <memory>

namespace ghostrun::app::dialogs {

namespace {

const QString NoDatabase = QStringLiteral("Choose or create a run database first (Settings).");
const QString Saved = QStringLiteral("Saved; the previous version is in the backups folder beside it.");

QString clipsText(std::size_t n)
{
    return n == 1 ? QStringLiteral("clip") : QStringLiteral("clips");
}

/// A picker of `names` after a "New …" choice, with a box for the new one's
/// name shown only while that's picked.
struct Pick {
    QComboBox *choice;
    QLineEdit *entry;
};
Pick pick(QWidget *form, QLayout *layout, const QString &newOne, const QStringList &names,
    const QString &what, const QString &placeholder, const QString &entryName)
{
    auto *choice = new QComboBox(form);
    choice->addItem(newOne);
    choice->addItems(names);
    choice->setAccessibleName(what);
    auto *entry = new QLineEdit(form);
    entry->setPlaceholderText(placeholder);
    entry->setAccessibleName(entryName);
    if (!names.isEmpty()) {
        // The newest first: usually the one being added to.
        choice->setCurrentIndex(1);
        entry->hide();
        layout->addWidget(choice);
    } else {
        choice->hide();
    }
    layout->addWidget(entry);
    QObject::connect(
        choice, &QComboBox::currentIndexChanged, entry, [entry](int i) { entry->setVisible(i == 0); });
    return {choice, entry};
}

} // namespace

QDialog *ask(QWidget *parent, const QString &heading, const QString &body, const QString &verb, QWidget *form,
    QWidget *focus, std::function<void()> then)
{
    auto *dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(heading);
    auto *layout = new QVBoxLayout(dialog);
    auto *text = new QLabel(body, dialog);
    text->setWordWrap(true);
    text->setMinimumWidth(360);
    layout->addWidget(text);
    if (form != nullptr) {
        form->setParent(dialog);
        layout->addWidget(form);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    QPushButton *ok = buttons->addButton(verb, QDialogButtonBox::AcceptRole);
    ok->setDefault(true);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(dialog, &QDialog::accepted, dialog, [then = std::move(then)] { then(); });
    dialog->open();
    // Typing goes into the form, not to the buttons.
    if (focus != nullptr) {
        focus->setFocus();
    }
    return dialog;
}

QDialog *tags(QWidget *parent, std::size_t clips, const std::vector<librarypage::TagState> &tags,
    std::function<void(QStringList, QStringList)> done)
{
    auto *form = new QWidget;
    auto *layout = new QVBoxLayout(form);
    layout->setContentsMargins(0, 0, 0, 0);
    auto checks = std::make_shared<std::vector<std::pair<librarypage::TagState, QCheckBox *>>>();
    if (!tags.empty()) {
        auto *grid = new QWidget;
        auto *gridLayout = new QGridLayout(grid);
        int i = 0;
        for (const auto &t : tags) {
            auto *check = new QCheckBox(t.tag, grid);
            if (t.some && !t.all) {
                check->setTristate(true);
                check->setCheckState(Qt::PartiallyChecked);
                // Once clicked, a tag is on or off for all of them.
                QObject::connect(check, &QCheckBox::clicked, check, [check] { check->setTristate(false); });
            } else {
                check->setChecked(t.all);
            }
            gridLayout->addWidget(check, i / 3, i % 3);
            checks->emplace_back(t, check);
            ++i;
        }
        auto *scroll = new QScrollArea(form);
        scroll->setWidget(grid);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setMaximumHeight(240);
        layout->addWidget(scroll);
    }
    auto *entry = new QLineEdit(form);
    entry->setPlaceholderText(QStringLiteral("New tags, e.g. gear: Fox helmet, people: Sam, wet"));
    entry->setAccessibleName(QStringLiteral("New tags"));
    layout->addWidget(entry);
    return ask(parent, QStringLiteral("Tags"),
        QStringLiteral("For the %1 ticked %2. A \"kind: \" in front (gear, people, conditions) groups tags "
                       "in the panel.")
            .arg(clips)
            .arg(clipsText(clips)),
        QStringLiteral("Apply"), form, entry, [entry, checks, done = std::move(done)] {
            QStringList add = librarypage::newTags(entry->text());
            QStringList remove;
            for (const auto &[t, check] : *checks) {
                if (check->checkState() == Qt::PartiallyChecked) {
                    continue;
                }
                if (check->isChecked() && !t.all) {
                    add.append(t.tag);
                } else if (!check->isChecked() && t.some) {
                    remove.append(t.tag);
                }
            }
            done(add, remove);
        });
}

QDialog *collection(QWidget *parent, const QStringList &names, std::function<void(QString)> done)
{
    auto *form = new QWidget;
    auto *layout = new QVBoxLayout(form);
    layout->setContentsMargins(0, 0, 0, 0);
    const Pick p = pick(form, layout, QStringLiteral("New collection"), names, QStringLiteral("Collection"),
        QStringLiteral("Name, e.g. Race build-up"), QStringLiteral("New collection's name"));
    return ask(parent, QStringLiteral("Add to a collection"),
        QStringLiteral("Collections gather clips from any ride, like a race build-up."),
        QStringLiteral("Add"), form, p.entry, [p, names, done = std::move(done)] {
            const int i = p.choice->currentIndex();
            const QString name = i == 0 ? p.entry->text().trimmed() : names.value(i - 1);
            if (!name.isEmpty()) {
                done(name);
            }
        });
}

QDialog *video(QWidget *parent, std::size_t clips,
    const std::vector<std::pair<std::int64_t, QString>> &videos,
    std::function<void(std::optional<std::int64_t>, QString)> done)
{
    auto *form = new QWidget;
    auto *layout = new QVBoxLayout(form);
    layout->setContentsMargins(0, 0, 0, 0);
    QStringList titles;
    for (const auto &v : videos) {
        titles.append(v.second);
    }
    const Pick p = pick(form, layout, QStringLiteral("New video"), titles, QStringLiteral("Video"),
        QStringLiteral("Title, e.g. Ridge laps, November"), QStringLiteral("New video's title"));
    return ask(parent, QStringLiteral("Add to a video"),
        QStringLiteral(
            "The %1 ticked %2 go on the end, whole and in the order recorded. Timed runs get their timer; "
            "switch it off on the Videos page.")
            .arg(clips)
            .arg(clipsText(clips)),
        QStringLiteral("Add"), form, p.entry, [p, videos, done = std::move(done)] {
            const int i = p.choice->currentIndex();
            if (i == 0) {
                const QString title = p.entry->text().trimmed();
                if (!title.isEmpty()) {
                    done(std::nullopt, title);
                }
                return;
            }
            const auto &[id, title] = videos.at(static_cast<std::size_t>(i - 1));
            done(id, title);
        });
}

QDialog *feature(QWidget *parent, std::size_t clips, const QStringList &names,
    std::function<void(std::optional<std::pair<QString, library::features::Outcome>>)> done)
{
    using library::features::Outcome;
    auto *form = new QWidget;
    auto *layout = new QVBoxLayout(form);
    layout->setContentsMargins(0, 0, 0, 0);
    const Pick p = pick(form, layout, QStringLiteral("New feature"), names, QStringLiteral("Feature"),
        QStringLiteral("Name, e.g. Ridge road gap"), QStringLiteral("New feature's name"));
    static const std::array<std::pair<const char *, std::optional<Outcome>>, 4> Outcomes {{
        {"Not said", Outcome::Unknown},
        {"Landed", Outcome::Landed},
        {"Crashed", Outcome::Crashed},
        {"Not an attempt at anything", std::nullopt},
    }};
    auto *outcome = new QComboBox(form);
    for (const auto &[text, how] : Outcomes) {
        outcome->addItem(QString::fromUtf8(text));
    }
    outcome->setAccessibleName(QStringLiteral("How it went"));
    layout->addWidget(outcome);
    return ask(parent, QStringLiteral("Feature attempt"),
        QStringLiteral(
            "A feature is a spot you keep trying, like a jump or a drop. The %1 ticked %2 attempts at it; a "
            "feature progression video shows them in order.")
            .arg(clips)
            .arg(clips == 1 ? QStringLiteral("clip becomes one of the") : QStringLiteral("clips become")),
        QStringLiteral("Save"), form, p.entry, [p, names, outcome, done = std::move(done)] {
            const auto how = Outcomes.at(static_cast<std::size_t>(outcome->currentIndex())).second;
            if (!how) {
                done(std::nullopt);
                return;
            }
            const int i = p.choice->currentIndex();
            const QString name = i == 0 ? p.entry->text().trimmed() : names.value(i - 1);
            if (!name.isEmpty()) {
                done(std::pair {name, *how});
            }
        });
}

QDialog *name(QWidget *parent, const QString &heading, const QString &body, const QString &current,
    std::function<void()> remove, std::function<void(QString)> done)
{
    auto *dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(heading);
    auto *layout = new QVBoxLayout(dialog);
    auto *text = new QLabel(body, dialog);
    text->setWordWrap(true);
    text->setMinimumWidth(360);
    layout->addWidget(text);
    auto *entry = new QLineEdit(current, dialog);
    entry->setAccessibleName(QStringLiteral("Name"));
    layout->addWidget(entry);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    if (remove) {
        QPushButton *del = buttons->addButton(QStringLiteral("Delete"), QDialogButtonBox::DestructiveRole);
        QObject::connect(del, &QPushButton::clicked, dialog, [dialog, remove = std::move(remove)] {
            dialog->reject();
            remove();
        });
    }
    QPushButton *ok = buttons->addButton(QStringLiteral("Rename"), QDialogButtonBox::AcceptRole);
    ok->setDefault(true);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(dialog, &QDialog::accepted, dialog,
        [entry, done = std::move(done)] { done(entry->text().trimmed()); });
    dialog->open();
    entry->setFocus();
    entry->selectAll();
    return dialog;
}

template<class T>
Result<T> edit(Shared *shared, const std::function<Result<T>(timer::TimerDatabase &)> &change)
{
    const auto &path = shared->settings().runDatabase;
    if (!path) {
        return fail(NoDatabase);
    }
    auto loaded = timer::DatabaseFile::load(*path);
    if (!loaded) {
        return fail(QStringLiteral("The run database couldn't be read: %1").arg(loaded.error().message));
    }
    auto &[file, db] = *loaded;
    timer::TimerDatabase changed = db;
    auto result = change(changed);
    if (!result) {
        return fail(QStringLiteral("Not changed: %1").arg(result.error().message));
    }
    if (auto saved = file.save(changed); !saved) {
        if (saved.error().kind == timer::SaveChangedOnDisk) {
            return fail(QStringLiteral(
                "The database changed on disk while saving, so nothing was saved: try again."));
        }
        return fail(QStringLiteral("Not saved: %1").arg(saved.error().message));
    }
    shared->notify(Change::Runs);
    return result;
}

template Result<void> edit<void>(Shared *, const std::function<Result<void>(timer::TimerDatabase &)> &);
template Result<QString> edit<QString>(
    Shared *, const std::function<Result<QString>(timer::TimerDatabase &)> &);

std::optional<timer::TimerDatabase> load(const Shared *shared)
{
    const auto &path = shared->settings().runDatabase;
    if (!path) {
        return std::nullopt;
    }
    auto db = timer::TimerDatabase::load(*path);
    if (!db) {
        return std::nullopt;
    }
    return std::move(*db);
}

void newCourse(Shared *shared, QWidget *parent, std::function<void(Result<std::pair<QString, QString>>)> done)
{
    if (!shared->settings().runDatabase) {
        done(fail(NoDatabase));
        return;
    }
    auto *form = new QWidget;
    auto *layout = new QFormLayout(form);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *name = new QLineEdit(form);
    name->setPlaceholderText(QStringLiteral("Name, e.g. Lower Whistler A-Line"));
    name->setAccessibleName(QStringLiteral("Course name"));
    auto *sectors = new QSpinBox(form);
    sectors->setRange(1, 20);
    sectors->setValue(3);
    layout->addRow(name);
    layout->addRow(QStringLiteral("Sectors"), sectors);
    ask(parent, QStringLiteral("New course"),
        QStringLiteral(
            "Sectors are the timed parts between Start, S1, S2… and Finish: 3 sectors means markers Start, "
            "S1, S2, Finish."),
        QStringLiteral("Add"), form, name, [shared, name, sectors, done = std::move(done)] {
            const QString text = name->text().trimmed();
            const std::int64_t n = sectors->value();
            auto id = edit<QString>(
                shared, [&](timer::TimerDatabase &db) { return timer::edit::addCourse(db, text, n); });
            if (!id) {
                done(std::unexpected(id.error()));
                return;
            }
            done(std::pair {*id, QStringLiteral("Added %1. %2").arg(text, Saved)});
        });
}

void renameCourse(Shared *shared, QWidget *parent, const QString &courseId, const QString &current,
    std::function<void(Result<QString>)> done)
{
    auto *entry = new QLineEdit(current);
    entry->setAccessibleName(QStringLiteral("Course name"));
    ask(parent, QStringLiteral("Rename course"),
        QStringLiteral("Its id (%1) stays the same, so runs and overlays keep pointing at it.").arg(courseId),
        QStringLiteral("Rename"), entry, entry, [shared, courseId, entry, done = std::move(done)] {
            const QString name = entry->text().trimmed();
            const auto renamed = edit<void>(shared,
                [&](timer::TimerDatabase &db) { return timer::edit::renameCourse(db, courseId, name); });
            if (!renamed) {
                done(std::unexpected(renamed.error()));
                return;
            }
            done(QStringLiteral("Renamed to %1. %2").arg(name, Saved));
        });
}

void moveRuns(Shared *shared, QWidget *parent, const QStringList &ids, const std::optional<QString> &from,
    std::function<void(Result<QString>)> done)
{
    const auto db = load(shared);
    if (!db) {
        done(fail(NoDatabase));
        return;
    }
    std::vector<std::pair<QString, QString>> others;
    for (const timer::Course &c : db->courses) {
        if (from && c.id == *from) {
            continue;
        }
        others.emplace_back(c.id,
            QStringLiteral("%1 (%2 %3)")
                .arg(c.name)
                .arg(c.sectorCount)
                .arg(c.sectorCount == 1 ? QStringLiteral("sector") : QStringLiteral("sectors")));
    }
    if (others.empty()) {
        done(fail(QStringLiteral("There's no other course to move them to: add one with New course….")));
        return;
    }
    auto *choice = new QComboBox;
    for (const auto &o : others) {
        choice->addItem(o.second);
    }
    choice->setAccessibleName(QStringLiteral("Course to move them to"));
    const auto n = static_cast<std::size_t>(ids.size());
    const QString what
        = QStringLiteral("%1 %2").arg(n).arg(n == 1 ? QStringLiteral("run") : QStringLiteral("runs"));
    ask(parent, QStringLiteral("Move %1?").arg(what),
        QStringLiteral("Their markers stay as they are, so the course must have the same number of sectors."),
        QStringLiteral("Move"), choice, nullptr, [shared, ids, others, choice, what, done = std::move(done)] {
            const auto &[id, name] = others.at(static_cast<std::size_t>(choice->currentIndex()));
            const auto moved = edit<void>(
                shared, [&](timer::TimerDatabase &d) { return timer::edit::moveRuns(d, ids, id); });
            if (!moved) {
                done(std::unexpected(moved.error()));
                return;
            }
            done(QStringLiteral("Moved %1 to %2. %3").arg(what, name, Saved));
        });
}

} // namespace ghostrun::app::dialogs
