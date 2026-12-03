#include "app/mainwindow.h"

#include <KActionCollection>
#include <KStandardActions>
#include <QApplication>
#include <QLabel>

namespace ghostrun {

MainWindow::MainWindow(QWidget *parent)
    : KXmlGuiWindow(parent)
{
    auto *placeholder
        = new QLabel(tr("Ghost Run is being rebuilt with Qt.\nPages arrive here as they're ported."), this);
    placeholder->setAlignment(Qt::AlignCenter);
    setCentralWidget(placeholder);

    KStandardActions::quit(qApp, &QApplication::closeAllWindows, actionCollection());

    setupGUI(Default, QStringLiteral(":/kxmlgui5/" GHOST_RUN_APP_NAME "/" GHOST_RUN_APP_NAME "ui.rc"));
}

} // namespace ghostrun
