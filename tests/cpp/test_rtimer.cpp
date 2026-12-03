// rtimer's own pieces: the marker CSV reader and Python-style JSON.

#include "cli/markercsv.h"
#include "cli/pyjson.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace ghostrun;
using timer::Mapping;
using timer::Sequence;
using timer::Value;

class TestRtimer : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;

    QString csv(const QByteArray &body)
    {
        static int n = 0;
        const QString path = m_dir.filePath(QStringLiteral("m%1.csv").arg(n++));
        QFile f(path);
        if (f.open(QIODevice::WriteOnly)) {
            f.write(body);
        }
        return path;
    }

private slots:
    void readsMarkers()
    {
        const auto m = cli::readMarkerCsv(csv("name,frame\nStart, 100\n\nS1,+220\nFinish,\"700\"\n")).value();
        QCOMPARE(m.size(), 3U);
        QCOMPARE(m[0].name, QStringLiteral("Start"));
        QCOMPARE(m[0].frame, 100);
        QCOMPARE(m[1].frame, 220);
        QCOMPARE(m[2].frame, 700);
    }

    void errorsReadAsPython()
    {
        QCOMPARE(cli::readMarkerCsv(csv("label,frame\n")).error().message,
            QStringLiteral("marker CSV missing columns: name"));
        QCOMPARE(cli::readMarkerCsv(csv("x\n")).error().message,
            QStringLiteral("marker CSV missing columns: frame, name"));
        QString p = csv("name,frame\nStart,0\n ,5\n");
        QCOMPARE(cli::readMarkerCsv(p).error().message, p + QStringLiteral(": row 3 missing marker name"));
        p = csv("name,frame\nStart,1.5\n");
        QCOMPARE(cli::readMarkerCsv(p).error().message, p + QStringLiteral(": row 2 invalid frame '1.5'"));
        p = csv("name,frame\nStart\n");
        QCOMPARE(cli::readMarkerCsv(p).error().message, p + QStringLiteral(": row 2 invalid frame None"));
        QCOMPARE(cli::readMarkerCsv(QStringLiteral("/nonexistent/m.csv")).error().message,
            QStringLiteral(
                "could not read marker CSV /nonexistent/m.csv: [Errno 2] No such file or directory: "
                "'/nonexistent/m.csv'"));
    }

    void jsonMatchesPythonLayout()
    {
        Mapping z;
        z.insert(QStringLiteral("z"), Value());
        Mapping m;
        m.insert(QStringLiteral("b"), Sequence { Value(1), Value(2.5), Value(z) });
        m.insert(QStringLiteral("a"), QStringLiteral("é"));
        m.insert(QStringLiteral("c"), Sequence {});
        m.insert(QStringLiteral("d"), 10.0);
        QCOMPARE(cli::pythonJson(m),
            QStringLiteral(
                "{\n  \"a\": \"\\u00e9\",\n  \"b\": [\n    1,\n    2.5,\n    {\n      \"z\": null\n "
                "   }\n  ],\n  \"c\": [],\n  \"d\": 10.0\n}"));
    }
};

QTEST_GUILESS_MAIN(TestRtimer)
#include "test_rtimer.moc"
