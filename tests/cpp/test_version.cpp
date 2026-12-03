#include "base/version.h"

#include <QRegularExpression>
#include <QTest>

class TestVersion : public QObject {
    Q_OBJECT

private slots:
    void fromDescribe_data()
    {
        QTest::addColumn<QString>("describe");
        QTest::addColumn<QString>("expected");
        // Cases from crates/app/build.rs.
        QTest::newRow("release commit") << "v1.2.3-0-gabc1234" << "1.2.3";
        QTest::newRow("later commit") << "v1.2.3-4-gabc1234" << "1.2.3+4.gabc1234";
        QTest::newRow("dirty release") << "v1.2.3-0-gabc1234-dirty" << "1.2.3+dirty";
        QTest::newRow("dirty later") << "v1.2.3-4-gabc1234-dirty" << "1.2.3+4.gabc1234.dirty";
        QTest::newRow("dashed tag") << "v2.0.0-rc.1-2-gdef" << "2.0.0-rc.1+2.gdef";
    }

    void fromDescribe()
    {
        QFETCH(QString, describe);
        QFETCH(QString, expected);
        const auto got = ghostrun::versionFromDescribe(describe);
        QVERIFY(got.has_value());
        QCOMPARE(got.value_or(QString()), expected);
    }

    void notADescribe_data()
    {
        QTest::addColumn<QString>("describe");
        QTest::newRow("empty") << "";
        QTest::newRow("bare hash") << "abc1234";
        QTest::newRow("no count") << "v1.2.3-gabc";
        QTest::newRow("count not a number") << "v1.2.3-x-gabc";
    }

    void notADescribe()
    {
        QFETCH(QString, describe);
        QVERIFY(!ghostrun::versionFromDescribe(describe).has_value());
    }

    void versionIsSemver()
    {
        static const QRegularExpression semver(QStringLiteral(R"(^\d+\.\d+\.\d+([-+].*)?$)"));
        QVERIFY2(semver.match(ghostrun::version()).hasMatch(), qPrintable(ghostrun::version()));
    }
};

QTEST_GUILESS_MAIN(TestVersion)
#include "test_version.moc"
