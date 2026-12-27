// The bar widget runs inside Omarchy's shell (or plain Quickshell), which CI
// doesn't have, so everything verifiable without the compositor is checked here.
#include <QFile>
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
