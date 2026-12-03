#include "app/mainwindow.h"

#include <QMenuBar>
#include <QTest>

class TestMainWindow : public QObject {
    Q_OBJECT

private slots:
    void opensAndDraws()
    {
        ghostrun::MainWindow window;
        window.resize(800, 500);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(!window.grab().isNull());
        // KXmlGui built the standard menus (File → Quit and friends).
        QVERIFY(!window.menuBar()->actions().isEmpty());
    }
};

QTEST_MAIN(TestMainWindow)
#include "test_mainwindow.moc"
