// The bar widget runs inside Omarchy's shell (or plain Quickshell), which CI
// doesn't have, so everything verifiable without the compositor is checked here.
#include <QFile>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtTest>

class WidgetTests : public QObject {
    Q_OBJECT

    static QString readFile(const QString &relativePath) {
        QFile file(QStringLiteral(ECHO_APP_SOURCE_DIR "/widget/") + relativePath);
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    }

private slots:
    void pluginCoreMatchesCanonicalCoreByteForByte() {
        const QStringList files = {
            QStringLiteral("EchoCore.qml"),
            QStringLiteral("EchoGlyph.qml"),
            QStringLiteral("EchoPopupContent.qml"),
            QStringLiteral("i18n/en.json"),
        };
        for (const QString &name : files) {
            const QString canonical = readFile("core/" + name);
            const QString synced = readFile("echotorrent.bar/core/" + name);
            QVERIFY2(!canonical.isEmpty(), qPrintable("Missing widget/core/" + name));
            QCOMPARE(synced, canonical);
        }
    }

    void omarchyAdapterUsesCoreAndLiveColors() {
        const QString adapter = readFile("echotorrent.bar/BarWidget.qml");
        QVERIFY(!adapter.isEmpty());
        QVERIFY(adapter.contains("import \"core\""));
        QVERIFY(adapter.contains("moduleName: \"echotorrent.bar\""));
        QVERIFY(adapter.contains("EchoCore {"));
        QVERIFY(adapter.contains("EchoGlyph {"));
        QVERIFY(adapter.contains("EchoPopupContent {"));
        QVERIFY(adapter.contains("colors.toml"));
        QVERIFY(adapter.contains("FileView {"));
        QVERIFY(adapter.contains("themeGreen"));
    }

    void coreSupportsAllLockStatesAndAdaptiveSsd() {
        const QString core = readFile("core/EchoCore.qml");
        const QString popup = readFile("core/EchoPopupContent.qml");
        QVERIFY(!core.isEmpty() && !popup.isEmpty());

        QVERIFY(core.contains("property string cliCommand: Quickshell.env(\"ECHO_APP_BIN\") || \"echo-torrent\""));
        QVERIFY(core.contains("property bool driveRemovable: false"));
        QVERIFY(core.contains("root.vpnLockState = vpn.lockState ? String(vpn.lockState) : \"\""));
        QVERIFY(core.contains("root.driveRemovable = parsed.driveRemovable === true"));
        QVERIFY(core.contains("readonly property bool showDriveUi: driveRemovable"));

        for (const QString &state : {QStringLiteral("down"), QStringLiteral("applying"),
                                    QStringLiteral("noTraffic"), QStringLiteral("mismatch"),
                                    QStringLiteral("failed"), QStringLiteral("exposed")}) {
            QVERIFY2(core.contains("\"" + state + "\""),
                     qPrintable("Missing lockState handling: " + state));
        }

        // Green seeding bar dimmed to 0.45 when vpnDown.
        QVERIFY(popup.contains("0.45"));
        QVERIFY(popup.contains("!root.core.vpnDown"));
    }

    // Runs the label's own JavaScript, so the sums are checked, not the wording.
    void barLabelShowsOnlyThePercentageWhileDownloading_data() {
        QTest::addColumn<QString>("state");
        QTest::addColumn<QString>("label");
        const auto row = [](const char *name, const QString &torrents, const char *label, const char *more = "") {
            QTest::newRow(name) << QString("{torrents: %1, %2}").arg(torrents, more) << QString(label);
        };
        const QString one = "[{state: 'downloading', sizeBytes: 1000, doneBytes: 999}]";
        row("floored", one, "99%");
        row("by size", "[{state: 'downloading', sizeBytes: 900, doneBytes: 0},"
                       " {state: 'downloading', sizeBytes: 100, doneBytes: 100},"
                       " {state: 'seeding', sizeBytes: 5000, doneBytes: 5000}]", "10%");
        row("one size unknown", "[{state: 'downloading', sizeBytes: 0, doneBytes: 0},"
                                " {state: 'downloading', sizeBytes: 100, doneBytes: 50}]", "50%");
        row("no size at all", "[{state: 'downloading', sizeBytes: 0, doneBytes: 0}]", "");
        row("older app", "[{state: 'downloading', progress: 0.999}, {state: 'downloading', progress: 0.5}]", "74%");
        row("exact percent", "[{state: 'downloading', sizeBytes: 100, doneBytes: 29}]", "29%");
        row("no done bytes", "[{state: 'downloading', sizeBytes: 100, progress: 0.29}]", "29%");
        row("older app exact percent", "[{state: 'downloading', progress: 0.29}]", "29%");
        row("older app single precision", "[{state: 'downloading', progress: 0.28999999165534973}]", "29%");
        row("older app nearly there", "[{state: 'downloading', progress: 0.996}]", "99%");
        row("older app last byte", "[{state: 'downloading', progress: 0.999999999999}]", "99%");
        row("no done bytes last byte", "[{state: 'downloading', sizeBytes: 1000000000000, progress: 0.999999999999}]", "99%");
        row("last byte", "[{state: 'downloading', sizeBytes: 1000000000000, doneBytes: 999999999999}]", "99%");
        row("checking", "[{state: 'checking', sizeBytes: 100, doneBytes: 50}]", "");
        row("preparing", "[{state: 'preparing', progress: 0}]", "");
        row("vpn", one, "label.vpn", "vpnExposed: true");
        row("drive", one, "label.drive", "driveMissing: true");
    }

    void barLabelShowsOnlyThePercentageWhileDownloading() {
        QFETCH(QString, state);
        QFETCH(QString, label);
        const QString core = readFile("core/EchoCore.qml");
        const QString opening = "readonly property string barLabel: {";
        const int start = core.indexOf(opening), end = core.indexOf("\n    }\n", start);
        QVERIFY(start >= 0 && end > start);
        const QString body = core.mid(start + opening.size(), end - start - opening.size());

        QJSEngine engine;
        const QJSValue result = engine.evaluate(
            "(function() {"
            " var s = Object.assign({vpnConfigured: true, vpnPendingApply: false, vpnExposed: false, vpnDown: false,"
            "  driveMissing: false, engineRunning: true, hasTorrents: true,"
            "  tr: function(key) { return key }}, " + state + ");"
            " s.downloadingCount = s.torrents.filter(function(t) { return t.state === 'downloading' }).length;"
            " with (s) {" + body + "} })()");
        QVERIFY2(!result.isError(), qPrintable(result.toString()));
        QCOMPARE(result.toString(), label);
    }

    void omarchyUnderlineFollowsTheLabel() {
        QVERIFY(readFile("echotorrent.bar/BarWidget.qml").contains("openPanelIndicatorWidth"));
    }

    void showsEveryPopupTextAsPlain() {
        const QString source = readFile("core/EchoPopupContent.qml");
        const int texts = source.count(QRegularExpression("\\bText \\{"));
        QVERIFY(texts > 0);
        QCOMPARE(source.count("textFormat: Text.PlainText"), texts);
    }

    void plainQuickshellAdapterHasNoOmarchyImports() {
        const QString source = readFile("quickshell/EchoBarItem.qml");
        QVERIFY(!source.isEmpty());
        QVERIFY(!source.contains("qs.Commons"));
        QVERIFY(!source.contains("qs.Ui"));
        QVERIFY(source.contains("EchoCore {"));
        QVERIFY(source.contains("EchoGlyph {"));
        QVERIFY(source.contains("EchoPopupContent {"));
    }

    void vpnStatusSaysOn() {
        const QJsonObject catalog = QJsonDocument::fromJson(readFile("core/i18n/en.json").toUtf8()).object();
        QCOMPARE(catalog.value("meta.vpnLocked").toString(), QString("%1 ON"));
    }
};

QTEST_MAIN(WidgetTests)
#include "widget_tests.moc"
