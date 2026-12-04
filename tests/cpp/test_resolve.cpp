// Talking to Resolve (resolvebridge.h, resolvesend.h; ported from crates/app's
// resolve and output_page tests): where the bridge runs, reading its reply,
// the round trip with a stand-in `DaVinciResolveScript` module, what the
// replies are said as, and the requests the sends make (to a stand-in
// bridge that records them).

#include "app/resolvebridge.h"
#include "app/resolvesend.h"
#include "library/settings.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace ghostrun;
using namespace ghostrun::app::resolve;

namespace {

/// A stand-in for Resolve's scripting module.
constexpr const char *FakeResolve = "\n"
                                    "class _Timeline:\n"
                                    "    def GetName(self): return \"Edit\"\n"
                                    "class _Project:\n"
                                    "    def GetName(self): return \"Race day\"\n"
                                    "    def GetCurrentTimeline(self): return _Timeline()\n"
                                    "class _Resolve:\n"
                                    "    def GetProjectManager(self): return self\n"
                                    "    def GetCurrentProject(self): return _Project()\n"
                                    "    def GetProductName(self): return \"DaVinci Resolve Studio\"\n"
                                    "    def GetVersionString(self): return \"20.2\"\n"
                                    "def scriptapp(name):\n"
                                    "    print(\"fusionscript chatter\")\n"
                                    "    return _Resolve()\n";

constexpr const char *ProjectReply = "{\"ok\": true, \"project\": \"Ghost Run 2026-11-24 2\",\n"
                                     "                     \"timeline\": \"Ghost Run 2026-11-24 2\", "
                                     "\"placed\": 2, \"notes\": [\"c.MP4: the clip is missing\"]}";

constexpr const char *AddedReply
    = "{\"ok\": true, \"project\": \"Race day\", \"timeline\": \"Edit\", \"results\": [\n"
      "            {\"clip\": \"/v/a.mp4\", \"placed\": 1, \"already\": 0, \"note\": null},\n"
      "            {\"clip\": \"/v/b.mp4\", \"placed\": 0, \"already\": 1, \"note\": null},\n"
      "            {\"clip\": \"/v/c.mp4\", \"placed\": 0, \"already\": 0, \"note\": \"its clip is "
      "missing\"},\n"
      "            {\"clip\": \"/v/d.mp4\", \"placed\": 1, \"already\": 0, \"clip_added\": true,\n"
      "             \"proxy_note\": \"Resolve didn't take its proxy\", \"note\": null}]}";

QJsonObject json(const char *text)
{
    return QJsonDocument::fromJson(QByteArray(text)).object();
}

bool write(const QString &path, const QByteArray &text)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
}

} // namespace

class TestResolve : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

private slots:
    void initTestCase()
    {
        // The bridge script and the library go to a throwaway home, never the user's.
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
    }

    void runsInTheContainerUnlessResolveIsHere()
    {
        Bridge boxed;
        boxed.container = QStringLiteral("davincibox");
        const auto [program, args] = boxed.command(QStringLiteral("/h/bridge.py"));
        QVERIFY(program == QLatin1String("distrobox") || program == QLatin1String("distrobox-host-exec"));
        QCOMPARE(args.mid(args.size() - 6),
            QStringList({QStringLiteral("enter"), QStringLiteral("-n"), QStringLiteral("davincibox"),
                QStringLiteral("--"), QStringLiteral("python3"), QStringLiteral("/h/bridge.py")}));
        QCOMPARE(boxed.launchCommand().second.last(), QString::fromLatin1(ResolveBinary));

        const Bridge direct;
        QCOMPARE(direct.command(QStringLiteral("/h/bridge.py")),
            Command(QStringLiteral("python3"), {QStringLiteral("/h/bridge.py")}));
        QCOMPARE(direct.launchCommand(), Command(QString::fromLatin1(ResolveBinary), {}));
        // An empty container name is the default one.
        if (!QFile::exists(QString::fromLatin1(ResolveBinary))) {
            QCOMPARE(Bridge::make(QStringLiteral(" ")).container, QStringLiteral("davincibox"));
            QCOMPARE(Bridge::make(QStringLiteral("resolvebox")).container, QStringLiteral("resolvebox"));
        }
    }

    void theReplyIsTheLastJsonLine()
    {
        QCOMPARE(parseReply("Resolve says hi\n{\"partial\": \n{\"ok\": true, \"project\": \"P\"}\n\n"),
            json("{\"ok\": true, \"project\": \"P\"}"));
        QCOMPARE(parseReply("nothing"), std::nullopt);
    }

    void talksToTheBridge()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("python3")).isEmpty()) {
            QSKIP("needs python3");
        }
        QTemporaryDir fake;
        QVERIFY(write(fake.filePath(QStringLiteral("DaVinciResolveScript.py")), FakeResolve));
        Bridge bridge;
        bridge.env = {{QStringLiteral("PYTHONPATH"), fake.path()},
            {QStringLiteral("RESOLVE_SCRIPT_API"), QStringLiteral("/nonexistent")}};
        const auto reply = bridge.request(json("{\"command\": \"status\"}"));
        QVERIFY2(reply, reply ? "" : qPrintable(reply.error().message));
        QCOMPARE(describeStatus(*reply),
            QStringLiteral("DaVinci Resolve Studio 20.2: project Race day, timeline Edit"));
        const auto refused = bridge.request(json("{\"command\": \"nope\"}"));
        QVERIFY(!refused);
        QCOMPARE(refused.error().kind, int(Refused));
        // The script is written to the data dir once.
        QVERIFY(QFile::exists(library::dataDir() + QStringLiteral("/resolve_bridge.py")));
    }

    void saysWhatResolveDid()
    {
        QCOMPARE(describeStatus(json("{\"product\": \"DaVinci Resolve Studio\", \"version\": \"20.2\"}")),
            QStringLiteral("DaVinci Resolve Studio 20.2: no project open"));
        QCOMPARE(describeProject(json(ProjectReply), QStringLiteral("run"), QStringLiteral("runs")),
            QStringLiteral(
                "Made project Ghost Run 2026-11-24 2 with 2 runs on timeline Ghost Run 2026-11-24 2. "
                "c.MP4: the clip is missing."));
        QCOMPARE(describeAdded(json(AddedReply)),
            QStringLiteral(
                "Added 2 overlays to Edit in Race day (1 already there). 1 clip wasn't on the timeline, so "
                "it was added at its end. d.mp4: Resolve didn't take its proxy. Not added: c.mp4: its clip "
                "is missing."));
    }

    void aSendFailsBeforeTheBridgeWithoutItsOverlay()
    {
        // A stand-in bridge that answers ok: the send stops at the missing render first.
        const QString fake = m_home.filePath(QStringLiteral("fake-python"));
        QVERIFY(write(fake, "#!/bin/sh\ncat >/dev/null\necho '{\"ok\": true}'\n"));
        QVERIFY(QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        Bridge bridge;
        bridge.python = fake;
        QVERIFY(bridge.request(json("{\"command\": \"status\"}")));
        const auto added = addOverlays(
            bridge, {{QStringLiteral("r1"), QStringLiteral("/v/a.mp4"), QStringLiteral("/o/a.mov")}});
        QVERIFY(!added);
        QCOMPARE(added.error().message, QStringLiteral("r1's overlay isn't recorded"));
        QCOMPARE(createVideo(bridge, 99, std::nullopt, std::nullopt).error().message,
            QStringLiteral("the video isn't in the catalog any more"));
    }
};

QTEST_MAIN(TestResolve)
#include "test_resolve.moc"
