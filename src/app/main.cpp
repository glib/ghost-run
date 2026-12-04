#include "app/mainwindow.h"
#include "base/version.h"

#include <KAboutData>
#include <KDBusService>
#include <QApplication>
#include <QCommandLineParser>
#include <QIcon>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    KAboutData about(QStringLiteral(GHOST_RUN_APP_NAME), QStringLiteral("Ghost Run"), ghostrun::version(),
        QStringLiteral("Import, time and review your race runs, and build videos in DaVinci Resolve."),
        KAboutLicense::Unknown);
    about.setHomepage(QStringLiteral("https://github.com/glib/ghost-run"));
    about.setBugAddress(QByteArrayLiteral("https://github.com/glib/ghost-run/issues"));
    about.setProgramLogo(QIcon::fromTheme(QStringLiteral("io.github.glib.GhostRun")));
    about.setDesktopFileName(QStringLiteral(GHOST_RUN_DESKTOP_ID));
    KAboutData::setApplicationData(about);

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
