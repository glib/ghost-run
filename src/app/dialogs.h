#pragma once

// The Library's organising and course dialogs (were crates/app/src/
// organise_ui.rs and courses.rs): tags, collections, videos, features and
// names (`library::organise`), and course and run edits any page can start
// (new course, rename, move runs). Each opens without blocking (`open()`)
// and calls back when it's accepted; edits to the run database load it
// fresh, change a copy, save it through `timer::DatabaseFile` (which backs
// the file up and won't write over changes made elsewhere) and tell every
// page (`Change::Runs`).

#include "app/librarystate.h"
#include "base/error.h"
#include "library/features.h"
#include "timer/database.h"

#include <QString>
#include <QStringList>
#include <functional>
#include <optional>
#include <vector>

class QDialog;
class QWidget;

namespace ghostrun::app {

class Shared;

namespace dialogs {

/// A question with a form: `heading`, `body`, the form (if any), Cancel and
/// `verb`; `then` runs on `verb`. Typing goes to `focus`. Returns the
/// dialog, already open and deleted when closed.
QDialog *ask(QWidget *parent, const QString &heading, const QString &body, const QString &verb, QWidget *form,
    QWidget *focus, std::function<void()> then);

/// Which tags the ticked clips should have: each tag in use as a check box
/// (on if all have it, part-ticked if some do), and a box for new ones
/// (comma separated). `done` gets the tags to add and to remove.
QDialog *tags(QWidget *parent, std::size_t clips, const std::vector<librarypage::TagState> &tags,
    std::function<void(QStringList add, QStringList remove)> done);
/// Which collection to add the ticked clips to: one of `names`, or a new
/// one typed in.
QDialog *collection(QWidget *parent, const QStringList &names, std::function<void(QString)> done);
/// Which video to add the ticked clips to: one of `videos` (id, title: the
/// unpublished ones, newest first, the first picked), or a new one with a
/// title typed in. `done` gets the video's id, or none and the new title.
QDialog *video(QWidget *parent, std::size_t clips,
    const std::vector<std::pair<std::int64_t, QString>> &videos,
    std::function<void(std::optional<std::int64_t>, QString)> done);
/// Which feature the ticked clips are attempts at (one of `names`, or a new
/// one typed in) and how they went. `done` gets the name and outcome, or
/// none for "not attempts at anything".
QDialog *feature(QWidget *parent, std::size_t clips, const QStringList &names,
    std::function<void(std::optional<std::pair<QString, library::features::Outcome>>)> done);
/// Asks for a new name (an empty one is allowed: "go back to the default").
/// With `remove`, a Delete button too.
QDialog *name(QWidget *parent, const QString &heading, const QString &body, const QString &current,
    std::function<void()> remove, std::function<void(QString)> done);

/// Applies `change` to the run database and saves it: the change's result,
/// or why nothing was saved.
template<class T>
Result<T> edit(Shared *shared, const std::function<Result<T>(timer::TimerDatabase &)> &change);
/// The run database as it is now, if there is one.
std::optional<timer::TimerDatabase> load(const Shared *shared);
/// Asks for a new course's name and sectors and adds it; `done` gets its id
/// and a message, or why it wasn't added.
void newCourse(
    Shared *shared, QWidget *parent, std::function<void(Result<std::pair<QString, QString>>)> done);
/// Asks for a course's new name and renames it.
void renameCourse(Shared *shared, QWidget *parent, const QString &courseId, const QString &current,
    std::function<void(Result<QString>)> done);
/// Asks which course to move runs `ids` to (any but `from`) and moves them.
void moveRuns(Shared *shared, QWidget *parent, const QStringList &ids, const std::optional<QString> &from,
    std::function<void(Result<QString>)> done);

} // namespace dialogs
} // namespace ghostrun::app
