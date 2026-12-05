#pragma once

// What the window asks of each page (the Library, Time, Inbox, Videos and
// Tracks pages): the actions its main toolbar shows while the page does,
// and what the window's own View → Reload (F5) and Edit → Find (Ctrl+F) do
// there. The window owns those keys, so they work wherever focus is and show
// in Configure Keyboard Shortcuts.

#include <QList>

class QAction;

namespace ghostrun::app {

class Page {
public:
    Page() = default;
    virtual ~Page() = default;
    Page(const Page &) = delete;
    Page &operator=(const Page &) = delete;
    Page(Page &&) = delete;
    Page &operator=(Page &&) = delete;

    /// The main toolbar's actions while this page shows, in order (a
    /// separator is an action with `isSeparator()`).
    [[nodiscard]] virtual QList<QAction *> toolbarActions() const = 0;
    /// Whether View → Reload does anything here.
    [[nodiscard]] virtual bool canReload() const = 0;
    /// View → Reload (F5).
    virtual void reloadPage() = 0;
    /// Edit → Find (Ctrl+F): focuses the page's search; false if it has none.
    virtual bool findInPage() = 0;
};

} // namespace ghostrun::app
