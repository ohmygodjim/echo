#include "builtinpalette.h"
#include "theme.h"

#include <QColor>
#include <QTemporaryDir>
#include <QtTest>

class PaletteTests : public QObject {
    Q_OBJECT

private slots:
    void requiredKeysPresentAndValid_data() {
        QTest::addColumn<bool>("light");
        QTest::newRow("dark") << false;
        QTest::newRow("light") << true;
    }

    void requiredKeysPresentAndValid() {
        QFETCH(bool, light);
        const QVariantMap map = BuiltinPalette::colors(light);
        const QStringList required = {
            "background", "lighter_background", "foreground", "dark_foreground", "accent",
            "selection_background", "selection", "muted", "red", "green", "yellow", "orange",
            "blue", "magenta", "purple", "cyan", "bg", "fg",
            "color0", "color1", "color2", "color3", "color4", "color5", "color6", "color7", "color8",
        };
        for (const QString &key : required) {
            QVERIFY2(map.contains(key), qPrintable("Missing key: " + key));
            const QColor c = map.value(key).value<QColor>();
            QVERIFY2(c.isValid(), qPrintable("Invalid QColor for key: " + key));
        }
    }

    void wcagContrast_data() {
        QTest::addColumn<bool>("light");
        QTest::newRow("dark") << false;
        QTest::newRow("light") << true;
    }

    void wcagContrast() {
        QFETCH(bool, light);
        const QVariantMap map = BuiltinPalette::colors(light);
        const QColor bg = map.value("background").value<QColor>();
        const QColor lighterBg = map.value("lighter_background").value<QColor>();
        const QColor accent = map.value("accent").value<QColor>();
        const QColor accentFg = BuiltinPalette::accentForeground(light);

        const QStringList fgKeys = {
            "foreground", "muted", "dark_foreground", "red", "green", "yellow", "orange", "blue", "magenta", "purple", "cyan",
        };
        for (const QString &key : fgKeys) {
            const QColor fg = map.value(key).value<QColor>();
            const double onBg = BuiltinPalette::contrastRatio(fg, bg);
            const double onLighterBg = BuiltinPalette::contrastRatio(fg, lighterBg);
            QVERIFY2(onBg >= 4.5, qPrintable(QString("%1 on background = %2 (< 4.5)").arg(key).arg(onBg, 0, 'f', 2)));
            QVERIFY2(onLighterBg >= 4.5, qPrintable(QString("%1 on lighter_background = %2 (< 4.5)").arg(key).arg(onLighterBg, 0, 'f', 2)));
        }

        const double onAccent = BuiltinPalette::contrastRatio(accentFg, accent);
        const double minAccent = light ? 6.5 : 7.0;
        QVERIFY2(onAccent >= minAccent,
                 qPrintable(QString("accentForeground on accent = %1 (< %2)").arg(onAccent, 0, 'f', 2).arg(minAccent)));
    }

    void envOverrideParsing() {
        const QByteArray saved = qgetenv("ECHO_APP_THEME_MODE");

        qunsetenv("ECHO_APP_THEME_MODE");
        QVERIFY(!BuiltinPalette::envLightOverride().has_value());

        qputenv("ECHO_APP_THEME_MODE", "dark");
        QCOMPARE(BuiltinPalette::envLightOverride(), std::optional<bool>(false));

        qputenv("ECHO_APP_THEME_MODE", "light");
        QCOMPARE(BuiltinPalette::envLightOverride(), std::optional<bool>(true));

        qputenv("ECHO_APP_THEME_MODE", "DARK");
        QCOMPARE(BuiltinPalette::envLightOverride(), std::optional<bool>(false));

        qputenv("ECHO_APP_THEME_MODE", "Light");
        QCOMPARE(BuiltinPalette::envLightOverride(), std::optional<bool>(true));

        qputenv("ECHO_APP_THEME_MODE", "sepia");
        QVERIFY(!BuiltinPalette::envLightOverride().has_value());

        if (saved.isEmpty())
            qunsetenv("ECHO_APP_THEME_MODE");
        else
            qputenv("ECHO_APP_THEME_MODE", saved);
    }

    void portalSchemeParsing() {
        QVERIFY(!BuiltinPalette::parsePortalColorScheme(0u).has_value());
        QCOMPARE(BuiltinPalette::parsePortalColorScheme(1u), std::optional<bool>(false));
        QCOMPARE(BuiltinPalette::parsePortalColorScheme(2u), std::optional<bool>(true));
        QVERIFY(!BuiltinPalette::parsePortalColorScheme(99u).has_value());
    }

    void themeFallbackWithoutOmarchy() {
        const QByteArray savedMode = qgetenv("ECHO_APP_THEME_MODE");
        const QByteArray savedHypr = qgetenv("HYPRLAND_INSTANCE_SIGNATURE");
        qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");

        QTemporaryDir emptyHome;
        QVERIFY(emptyHome.isValid());

        qputenv("ECHO_APP_THEME_MODE", "dark");
        {
            Theme theme(emptyHome.path());
            QCOMPARE(theme.omarchyTheme(), false);
            QCOMPARE(theme.light(), false);
            QCOMPARE(theme.background(), QColor("#111318"));
            QCOMPARE(theme.radius(), 6);
        }

        qputenv("ECHO_APP_THEME_MODE", "light");
        {
            Theme theme(emptyHome.path());
            QCOMPARE(theme.omarchyTheme(), false);
            QCOMPARE(theme.light(), true);
            QCOMPARE(theme.background(), QColor("#f5f6f9"));
            QCOMPARE(theme.radius(), 6);
        }

        if (savedMode.isEmpty())
            qunsetenv("ECHO_APP_THEME_MODE");
        else
            qputenv("ECHO_APP_THEME_MODE", savedMode);
        if (savedHypr.isEmpty())
            qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
        else
            qputenv("HYPRLAND_INSTANCE_SIGNATURE", savedHypr);
    }
};

QTEST_GUILESS_MAIN(PaletteTests)
#include "palette_tests.moc"
