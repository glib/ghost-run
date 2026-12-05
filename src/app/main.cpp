#include "app/mainwindow.h"
#include "base/version.h"

#include <KAboutData>
#include <KDBusService>
#include <KStyleManager>
#include <QApplication>
#include <QCommandLineParser>
#include <QIcon>
#include <QStyle>
#include <QtLogging>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    // Breeze and its icons even where Plasma's platform theme isn't
    // installed (a distrobox without plasma-integration): Qt would fall back
    // to Fusion and no icons.
    KStyleManager::initStyle();
    if (QIcon::themeName().isEmpty() || QIcon::themeName() == QLatin1String("hicolor")) {
        QIcon::setThemeName(QStringLiteral("breeze"));
    }
    if (qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains(QLatin1String("KDE"))
        && QApplication::style()->name().compare(QLatin1String("breeze"), Qt::CaseInsensitive) != 0) {
        qWarning().noquote()
            << "Not looking like the desktop: install plasma-breeze-qt6 and plasma-integration "
               "where Ghost Run runs.";
    }

    KAboutData about(QStringLiteral(GHOST_RUN_APP_NAME), QStringLiteral("Ghost Run"), ghostrun::version(),
        QStringLiteral("Import, time and review your race runs, and build videos in DaVinci Resolve."),
        KAboutLicense::MIT);
    about.setHomepage(QStringLiteral("https://github.com/glib/ghost-run"));
    about.setBugAddress(QByteArrayLiteral("https://github.com/glib/ghost-run/issues"));
    about.setProgramLogo(QIcon::fromTheme(QStringLiteral("io.github.glib.GhostRun")));
    about.setDesktopFileName(QStringLiteral(GHOST_RUN_DESKTOP_ID));
    KAboutData::setApplicationData(about);
    QApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("io.github.glib.GhostRun")));

    QCommandLineParser parser;
    about.setupCommandLine(&parser);
    parser.process(app);
    about.processCommandLine(&parser);

    // One window per user: a second launch raises the first.
    KDBusService service(KDBusService::Unique);

    auto *window = new ghostrun::app::MainWindow;
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->show();
    QObject::connect(&service, &KDBusService::activateRequested, window, [window] {
        window->show();
        window->raise();
        window->activateWindow();
    });
    return QApplication::exec();
}
