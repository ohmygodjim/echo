// The bar widget runs inside Omarchy's shell, which CI doesn't have, so what
// can be checked without it is checked here.
#include <QFile>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtTest>

class WidgetTests : public QObject {
    Q_OBJECT

    static QString read(const QString &path) {
        QFile file(QStringLiteral(ECHO_APP_SOURCE_DIR "/widget/echotorrent.bar/") + path);
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    }

private slots:
    void listsExactlyTheStringsItShows() {
        const QString source = read("BarWidget.qml");
        const QJsonObject catalog = QJsonDocument::fromJson(read("i18n/en.json").toUtf8()).object();
        QVERIFY(!source.isEmpty() && !catalog.isEmpty());
        QSet<QString> used;
        const QRegularExpression call("strings\\.t\\(([^()]*)\\)");
        // A key is what the call starts with, or either side of its ?:
        const QRegularExpression key("(?:^|[?:])\\s*\"([^\"]+)\"");
        for (auto calls = call.globalMatch(source); calls.hasNext();) {
            const QString argument = calls.next().captured(1);
            for (auto keys = key.globalMatch(argument); keys.hasNext();)
                used << keys.next().captured(1);
        }
        const QStringList listed = catalog.keys();
        QCOMPARE(used, QSet<QString>(listed.begin(), listed.end()));
    }

    // Torrent names are untrusted: nothing may be read as markup.
    void showsEveryTextAsPlain() {
        const QString source = read("BarWidget.qml");
        const int texts = source.count(QRegularExpression("\\bText \\{"));
        QVERIFY(texts > 0);
        QCOMPARE(source.count("textFormat: Text.PlainText"), texts);
    }

    // A row says what the window's row says while the VPN holds it.
    void rowsWaitWhileTheVpnHoldsThem() {
        const QString source = read("BarWidget.qml");
        const QString function = QRegularExpression("function torrentMeta\\(item\\) \\{.*?\\n  \\}",
                                                    QRegularExpression::DotMatchesEverythingOption)
                                     .match(source).captured();
        QVERIFY(!function.isEmpty());
        QJSEngine engine;
        engine.evaluate("var strings = { t: function(key) { return key } };"
                        "var vpnDown = true, cutOff = false;"
                        "function formatRate(v) { return 'rate' } function formatEta(v) { return '' }");
        const QJSValue meta = engine.evaluate("(" + function + ")");
        const auto row = [&](const QString &state) {
            QJSValue item = engine.newObject();
            item.setProperty("state", state);
            item.setProperty("progress", 0.5);
            return meta.call({item}).toString();
        };
        QCOMPARE(row("seeding"), QString("state.heldVpn"));
        QCOMPARE(row("downloading"), QStringLiteral("state.heldVpn \u00B7 50%"));
        QVERIFY(row("paused").startsWith("state.paused"));
        engine.globalObject().setProperty("cutOff", true);
        QCOMPARE(row("seeding"), QString("state.waitingEngine"));
        engine.globalObject().setProperty("vpnDown", false);
        QVERIFY(row("seeding").startsWith("state.seeding"));
    }

    void takesTheMarkupOutOfTooltipText() {
        const QString source = read("BarWidget.qml");
        const QString function = QRegularExpression("function plain\\(value\\) \\{.*?\\n  \\}",
                                                    QRegularExpression::DotMatchesEverythingOption)
                                     .match(source).captured();
        QVERIFY(!function.isEmpty());
        QJSEngine engine;
        const QJSValue plain = engine.evaluate("(" + function + ")");
        const QString shown = plain.call({QString("<img src=x>") + QString(100, 'a')}).toString();
        QVERIFY(!shown.contains('<') && !shown.contains('>'));
        QCOMPARE(shown.size(), 60);
    }

    // "Safe to unplug" is never shown beside a drive that is mounted.
    void forgetsSafeToUnplugWhenTheDriveIsMounted() {
        const QString source = read("BarWidget.qml");
        const QString function = QRegularExpression("function setDriveMounted\\(mounted\\) \\{.*?\\n  \\}",
                                                    QRegularExpression::DotMatchesEverythingOption)
                                     .match(source).captured();
        QVERIFY(!function.isEmpty());
        QJSEngine engine;
        engine.evaluate("var root = { driveMounted: false, driveReturned: false, actionNotice: 'Safe' };"
                        "var returnedTimer = { restart: function() {} };");
        QJSValue set = engine.evaluate("(" + function + ")");
        set.call({false});
        QCOMPARE(engine.evaluate("root.actionNotice").toString(), QString("Safe"));
        set.call({true});
        QCOMPARE(engine.evaluate("root.actionNotice").toString(), QString());
        // Nor while the answer has arrived and the status hasn't caught up.
        QVERIFY(source.contains("visible: root.actionNotice !== \"\" && !root.driveMounted"));
    }

    void vpnStatusSaysOn() {
        const QJsonObject catalog = QJsonDocument::fromJson(read("i18n/en.json").toUtf8()).object();
        QCOMPARE(catalog.value("meta.vpnLocked").toString(), QString("VPN On"));
    }

    void seedingBarUsesGreen() {
        const QString source = read("BarWidget.qml");
        QVERIFY(source.contains("rowDelegate.rowState === \"downloading\" && !root.vpnDown"));
        QVERIFY(source.contains("rowDelegate.rowState === \"seeding\" && !root.vpnDown ? root.successColor"));
        QVERIFY(source.contains("opacity: (rowDelegate.isPaused || (root.vpnDown && (rowDelegate.rowState === \"downloading\" || rowDelegate.rowState === \"seeding\"))) ? 0.45 : 1.0"));
    }

    void hidesActionsWhenVpnDownOrDriveMissing() {
        const QString source = read("BarWidget.qml");
        QVERIFY(source.contains("if (vpnDown) return"));
        QVERIFY(source.contains("if (resumable && (vpnExposed || driveMissing)) return"));
        QVERIFY(source.contains("!root.vpnDown && !(rowDelegate.resumable && (root.vpnExposed || root.driveMissing))"));
        QVERIFY(source.contains("!root.vpnDown && !root.vpnExposed && !root.driveMissing && (root.anyActiveTransfer || root.anyResumable)"));
    }

    // The shell has no green, so the widget reads the theme's, as the app does.
    void takesTheGreenFromTheTheme() {
        const QString source = read("BarWidget.qml");
        const QString function = QRegularExpression("function greenOf\\(colors\\) \\{.*?\\n  \\}",
                                                    QRegularExpression::DotMatchesEverythingOption)
                                     .match(source).captured();
        QVERIFY(!function.isEmpty());
        QJSEngine engine;
        const QJSValue greenOf = engine.evaluate("(" + function + ")");
        const auto green = [&](const QString &colors) { return greenOf.call({colors}).toString(); };
        QCOMPARE(green("color2 = \"#111111\"\ngreen = \"#92a593\"\n"), QString("#92a593"));
        QCOMPARE(green("color2 = '#40a02b' # the theme's\n"), QString("#40a02b"));
        QCOMPARE(green("bright_green = \"#c4cfc4\"\n"), QString("#4ade80"));
        // Given a string, readable() mixes NaNs and the colour is lost.
        QVERIFY(source.contains("property color themeGreen"));
        QVERIFY(!source.contains("readable(\""));
    }
};

QTEST_GUILESS_MAIN(WidgetTests)
#include "widget_tests.moc"
