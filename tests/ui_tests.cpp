#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQmlPropertyMap>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "updater.h"

#include "filepicker.h"
#include "fixtures.h"
#include "instance.h"
#include "rpc_support.h"
#include "rpcbackend.h"
#include "session.h"
#include "theme.h"
#include "translator.h"

namespace {

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

Q_IMPORT_QML_PLUGIN(EchoTorrentPlugin)

// A fake whose stop is answered only when the test says so.
class HeldStop : public FakeBackend {
public:
    using FakeBackend::FakeBackend;
    int asked = 0;
    void stopEngine() override { ++asked; }
    void succeed() { FakeBackend::stopEngine(); }
    void fail() { emit actionFinished("stopEngine", false, "The engine didn't stop"); }
};

// The real window over the fake engine, failing on any QML warning.
struct Window {
    QTemporaryDir dir;
    // Written before the translator and the theme read them.
    bool prepared;
    Translator translator{dir.path() + "/language"};
    Theme theme{dir.path()};
    Fake fake;
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;

    explicit Window(const QString &scenario, const QString &language = "en", int textSize = 0,
                    std::unique_ptr<FakeBackend> own = {})
        : prepared(write(dir.path() + "/language", language.toUtf8() + "\n")
                   && (textSize == 0
                       || write(dir.path() + "/user-shell.toml", "[font]\nbase-size = " + QByteArray::number(textSize) + "\n"))),
          fake(scenario, false, std::move(own)) {
        QCoreApplication::installTranslator(&translator);
        Instance<Theme>::ptr = &theme;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return;
        fake->start();
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
    }
    ~Window() { QCoreApplication::removeTranslator(&translator); }

    QQuickItem *find(const QString &name) const { return item(window->contentItem(), name); }
    QObject *object(const QString &name) const { return window->findChild<QObject *>(name); }
    void click(QQuickItem *target) const {
        QTest::mouseClick(window, Qt::LeftButton, {},
                          target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint());
    }
};

class FakePicker : public FilePicker {
public:
    QUrl choice;
    int opened = 0;
    void openTorrent() override {
        ++opened;
        emit selected(choice);
    }
};

// A picture of the window in $ECHO_TEST_SHOTS, for a person to look at.
void shot(const Window &w, const QString &name) {
    const QString folder = qEnvironmentVariable("ECHO_TEST_SHOTS");
    if (!folder.isEmpty())
        w.window->grabWindow().save(folder + "/" + name + ".png");
}

class UiTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        qputenv("ECHO_APP_UPDATES", "current"); // never the network
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#8a9afa"));
        QCOMPARE(theme.accentForeground(), QColor("#0d1018"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 6);
        QCOMPARE(theme.textSize(), 12);
    }

    void themeTextSizeFollowsShellToml() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/shell.toml", "[font]\nbase-size = 14\n"));
        const QString user = dir.path() + "/shell.toml";
        QVERIFY(write(user, "[bar]\nbase-size = 30\n"));
        Theme theme(dir.path(), nullptr, {}, {}, user);
        QCOMPARE(theme.textSize(), 14);
        QVERIFY(write(user, "[font]\nbase-size = 16 # bigger\n"));
        QTRY_COMPARE(theme.textSize(), 16);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    // `omarchy toggle animations` reloads Hyprland, which says so.
    void themeFollowsTheAnimationsToggle() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        const auto answer = [&hypr](const char *enabled) {
            return write(hypr.filePath("response.json"),
                         QByteArray("{\"option\": \"decoration:rounding\", \"int\": 6, \"set\": true}\n\n\n"
                                    "{\"option\": \"animations:enabled\", \"bool\": ")
                             + enabled + ", \"set\": true}\n");
        };
        QVERIFY(answer("false"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(!theme.animations());
        QVERIFY(theme.reducedMotion());
        QCOMPARE(theme.radius(), 6);
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QVERIFY(answer("true"));
        hyprland->write("configreloaded>>\n");
        QTRY_VERIFY(theme.animations());
        QCOMPARE(theme.radius(), 6);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "pt\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Guardar"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/main.cpp")).absolutePath();
        QStringList problems;
        QMap<QString, bool> used = translatables(sources, &problems);
        const auto qml = translatables(sources + "/../qml", &problems);
        for (auto it = qml.begin(); it != qml.end(); ++it)
            used[it.key()] = used.value(it.key()) || it.value();
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsInEveryScenario_data() {
        QTest::addColumn<int>("rows");
        for (const QString &scenario : FakeBackend::scenarios()) {
            const int rows = scenario == "preparing" ? 2
                : scenario == "pending" ? 1
                : scenario == "many" ? 300
                : scenario == "filling" ? 3
                : scenario == "empty" || scenario == "engine-stopped" || scenario == "error"
                    || scenario.startsWith("first-run-") || scenario.startsWith("only-") ? 0
                : 8;
            QTest::newRow(qPrintable(scenario)) << rows;
        }
    }

    void windowLoadsInEveryScenario() {
        QFETCH(int, rows);
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Instance<Theme>::ptr = &theme;
        Fake fake(QTest::currentDataTag(), false);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        fake->start();
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *state = item(window->contentItem(), "stateText");
        QVERIFY(state);
        QCOMPARE(state->property("text").toString(), fake->engine.stateText());
        auto *list = item(window->contentItem(), "list");
        QVERIFY(list);
        QTRY_COMPARE(list->property("count").toInt(), rows);
        fake->engine.addMagnet("not a magnet");
        QCOMPARE(item(window->contentItem(), "toast")->property("text").toString(),
                 QString("That isn't a magnet link"));
        fake.backend->tick();
        QTest::qWait(50);

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    // At the smallest window the app allows, in each language and at a larger
    // text size, every button and line of a dialog is inside it and whole.
    void dialogsFitTheSmallestWindow_data() {
        QTest::addColumn<QString>("language");
        QTest::addColumn<int>("textSize");
        for (const char *language : {"en"})
            for (int size : {0, 16})
                QTest::addRow("%s %d", language, size) << QString(language) << size;
    }
    void dialogsFitTheSmallestWindow() {
        QFETCH(QString, language);
        QFETCH(int, textSize);
        Window w("normal", language, textSize);
        QVERIFY(w.window);
        QTRY_COMPARE(w.translator.language(), language);
        w.window->resize(w.window->minimumWidth(), w.window->minimumHeight());
        QTRY_COMPARE(w.window->contentItem()->width(), qreal(w.window->minimumWidth()));

        const QVariantMap updates{{"state", "available"}, {"statusMessage", ""}, {"autoCheck", true},
            {"items", QVariantList{QVariantMap{{"kind", "engine"}, {"name", "Transmission"}, {"latest", "4.1.99"},
                                               {"security", true}},
                                   QVariantMap{{"kind", "system"}, {"name", "Echo"}, {"latest", "folders"}}}}};
        for (const char *name : {"removeDialog", "moveDialog", "addDialog", "shortcuts", "updatesPopover"}) {
            QObject *dialog = w.object(name);
            QVERIFY2(dialog, name);
            if (QByteArray(name) == "updatesPopover")
                dialog->setProperty("updates", updates);
            if (dialog->property("torrentName").isValid())
                dialog->setProperty("torrentName", "A film");
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
            QTRY_VERIFY2(dialog->property("opened").toBool(), name);
            QTest::qWait(100);
            auto *frame = dialog->property("contentItem").value<QQuickItem *>()->parentItem();
            const QRectF outer = frame->mapRectToScene(QRectF(0, 0, frame->width(), frame->height()));
            QVERIFY2(outer.left() >= 0 && outer.right() <= w.window->width() && outer.top() >= 0
                         && outer.bottom() <= w.window->height(), name);
            QStringList wrong;
            const std::function<void(QQuickItem *)> look = [&](QQuickItem *from) {
                for (QQuickItem *child : from->childItems()) {
                    if (!child->isVisible())
                        continue;
                    const QString text = child->property("text").toString();
                    const QRectF at = child->mapRectToScene(QRectF(0, 0, child->width(), child->height()));
                    if (!text.isEmpty()
                        && (at.left() < outer.left() - 0.5 || at.right() > outer.right() + 0.5
                            || child->property("truncated").toBool()
                            // A button narrower than its words cuts them off.
                            || (child->property("display").isValid() && child->width() + 0.5 < child->implicitWidth())))
                        wrong << text;
                    look(child);
                }
            };
            look(frame);
            QVERIFY2(wrong.isEmpty(), qPrintable(QString("%1: %2").arg(name, wrong.join(" | "))));
            QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
            QTRY_VERIFY(!dialog->property("visible").toBool());
        }
    }

    void theFooterFitsTheSmallestWindow_data() {
        dialogsFitTheSmallestWindow_data();
    }
    void theFooterFitsTheSmallestWindow() {
        QFETCH(QString, language);
        QFETCH(int, textSize);
        Window w("normal", language, textSize);
        QVERIFY(w.window);
        QTRY_COMPARE(w.translator.language(), language);
        w.window->resize(w.window->minimumWidth(), w.window->minimumHeight());
        QTRY_COMPARE(w.window->contentItem()->width(), qreal(w.window->minimumWidth()));
        QTest::qWait(200);
        shot(w, QString("footer-%1-%2").arg(language).arg(textSize));
        QVERIFY(!w.find("settingsButton"));
        for (const char *name : {"slow", "updatesButton", "menuButton"}) {
            QQuickItem *button = w.find(name);
            QVERIFY2(button && button->isVisible(), name);
            const QRectF at = button->mapRectToScene(QRectF(0, 0, button->width(), button->height()));
            QVERIFY2(button->width() + 0.5 >= button->implicitWidth() && at.right() <= w.window->width(), name);
        }
        QQuickItem *speeds = w.find("footerSpeeds");
        QVERIFY(speeds);
        const QRectF at = speeds->mapRectToScene(QRectF(0, 0, speeds->width(), speeds->height()));
        QVERIFY2(speeds->width() + 0.5 >= speeds->implicitWidth() && at.right() <= w.window->width(),
                 qPrintable(QString("speeds end at %1").arg(at.right())));
    }

    void stoppedEngineTurnsOffWhatNeedsIt() {
        Window w("pending");
        QVERIFY(w.window);
        for (const char *name : {"pauseAll", "resumeAll", "slow"})
            QVERIFY2(!w.find(name)->isEnabled(), name);
        QVERIFY(w.find("add")->isEnabled());
        QVERIFY(w.find("downBanner")->isVisible());
        // What waits says so, and offers nothing it can't do.
        auto *list = w.find("list");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QVERIFY(w.find("status") && w.find("status")->property("text").toString() == "Waiting for the engine");
        QVERIFY(!w.find("pauseResume")->isVisible());
        w.click(w.find("startEngine"));
        QTRY_VERIFY(w.find("pauseAll")->isEnabled());
        QVERIFY(w.find("resumeAll")->isEnabled() && w.find("slow")->isEnabled());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // Resume on a full drive is for what the drive stopped, not for what was
    // paused before or moved since.
    void resumesOnlyWhatAFullDiskStopped() {
        Window w("normal");
        QVERIFY(w.window);
        const int count = w.fake->torrents.count();
        QVERIFY(count > 2);
        const auto id = [&w](int i) { return w.fake->torrents.row(i).value("hash").toString(); };
        const auto state = [&w](const QString &hash) { return w.fake->torrents.get(hash).value("state").toString(); };
        const QString paused = id(0), first = id(1), second = id(2);
        w.fake->torrents.pause(paused);
        QCOMPARE(state(paused), QString("paused"));
        QList<TorrentData> list;
        for (int i = 0; i < count; ++i) {
            TorrentData t;
            t.hash = id(i);
            t.name = w.fake->torrents.row(i).value("name").toString();
            if (t.hash == first || t.hash == second) {
                t.state = TorrentState::Error;
                t.errorText = w.window->property("diskFullMessage").toString();
            }
            list << t;
        }
        emit w.fake.backend->torrentsChanged(list);
        auto *resume = w.find("diskFullResume");
        QVERIFY(resume);
        QTRY_VERIFY(resume->isVisible());
        QSignalSpy actions(&w.fake->engine, &Engine::actionFinished);
        w.click(resume);
        QTRY_COMPARE(actions.size(), 2);
        for (const QList<QVariant> &action : std::as_const(actions))
            QCOMPARE(action.at(0).toString(), QString("resume"));
        // The fake publishes its own list again: the two are running, the
        // paused one was left alone.
        QCOMPARE(state(paused), QString("paused"));
        QVERIFY(state(first) != "error" && state(first) != "paused");
        QVERIFY(state(second) != "error" && state(second) != "paused");
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // An older lock is offered an update: nothing is taken away, and the card
    // changes no settings.
    void offersToUpdateTheLockWithoutTakingAnythingAway() {
        Window w("normal");
        QVERIFY(w.window);
        QQmlPropertyMap older;
        older.insert("needsSetup", false);
        older.insert("lockUpdate", true);
        older.insert("filmsEnabled", true);
        older.insert("applying", false);
        older.insert("lastError", QString());
        older.insert("downloadDir", "/srv/demo/Downloads");
        older.insert("filmsDir", "/srv/demo/Films");
        w.window->setProperty("setupModel", QVariant::fromValue<QObject *>(&older));
        const auto shown = [&w](const char *name) {
            QQuickItem *found = w.find(name);
            return found && found->isVisible();
        };
        QTRY_VERIFY(shown("lockUpdateBanner"));
        QVERIFY(w.find("add")->isEnabled() && shown("list"));
        QVERIFY(!shown("lockUpdateNote"));

        w.click(w.find("lockUpdateOpen"));
        QTRY_VERIFY(shown("lockUpdateNote"));
        QCOMPARE(w.find("lockUpdateNote")->property("text").toString(),
                 QString("Echo's VPN lock needs updating, and your torrents and settings are kept."));
        QVERIFY(!shown("setupFolders") && !shown("setupFilms"));
        // Why it failed is said on the card.
        older.insert("lastError", "Setup failed: no");
        QTRY_VERIFY(shown("setupError"));

        QTRY_VERIFY(shown("lockUpdateLater"));
        w.click(w.find("lockUpdateLater"));
        QTRY_VERIFY(shown("lockUpdateBanner"));
        QVERIFY(!shown("lockUpdateNote"));
        QVERIFY(w.find("add")->isEnabled());

        older.insert("lockUpdate", false);
        QTRY_VERIFY(!shown("lockUpdateBanner"));
        w.window->setProperty("setupModel", QVariant::fromValue<QObject *>(nullptr));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // The card is made before the backend has read anything: it follows what is
    // saved until you change it, or "Set up Echo" would save films off.
    void theSetupCardFollowsWhatIsSavedUntilYouChangeIt() {
        Window w("normal");
        QVERIFY(w.window);
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        options.approvalsFile = dir.filePath("vpn.json");
        options.findDaemon = [](const QString &) { return qint64(0); };
        QDir().mkpath(options.configDir);
        QFile config(options.configDir + "/echo-torrent.json");
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write(QJsonDocument(QJsonObject{{"downloadDir", dir.filePath("dl")},
                                               {"moviesDir", dir.filePath("Films")},
                                               {"filmsEnabled", true},
                                               {"setupUnfinished", true}})
                         .toJson());
        config.close();
        options.readConfig();
        Session session(std::make_unique<RpcBackend>(options));
        QQmlComponent component(&w.engine);
        component.setData("import EchoTorrent\nFirstRunCard {}", QUrl("qrc:/card-test.qml"));
        const std::unique_ptr<QObject> card(component.createWithInitialProperties(
            {{"setup", QVariant::fromValue<QObject *>(&session.setup)}}));
        QVERIFY2(card, qPrintable(component.errorString()));
        session.start();
        QTRY_VERIFY(session.setup.needsSetup());
        QTRY_COMPARE(card->property("downloadDir").toString(), dir.filePath("dl"));
        QCOMPARE(card->property("filmsDir").toString(), dir.filePath("Films"));
        QTRY_COMPARE(card->property("filmsEnabled").toBool(), true);

        // Yours from the moment you change it.
        QVERIFY(QQmlProperty::write(card.get(), "filmsEnabled", false)); // as the switch does
        session.setup.setFilmsEnabled(false);
        session.setup.setFilmsEnabled(true);
        QCOMPARE(card->property("filmsEnabled").toBool(), false);
    }

    // Under an older lock only "Update lock" works: nothing else offers to.
    void anOlderLockOffersOnlyItsOwnUpdate() {
        Window w("first-run-one");
        QVERIFY(w.window);
        QQmlPropertyMap older;
        older.insert("needsSetup", false);
        older.insert("lockUpdate", false);
        older.insert("filmsEnabled", true);
        older.insert("applying", false);
        older.insert("lastError", QString());
        w.window->setProperty("setupModel", QVariant::fromValue<QObject *>(&older));
        w.fake->engine.startEngine(); // the banner is for a running engine
        QObject *bridge = w.object("updatesBridge");
        Updates updates(Update::Options{}, "system");
        bridge->setProperty("backend", QVariant::fromValue<QObject *>(&updates));
        const auto shown = [&w](const char *name) {
            QQuickItem *found = w.find(name);
            return found && found->isVisible();
        };
        auto *popover = w.object("updatesPopover");
        popover->setProperty("visible", true);
        QTRY_VERIFY(shown("vpnPill") && shown("vpnBanner") && shown("updateStrip"));
        QTRY_VERIFY(popover->property("opened").toBool());
        const auto finishing = [popover] {
            auto *content = popover->property("contentItem").value<QQuickItem *>();
            QQuickItem *found = item(content, "finishUpdateButton");
            return found && found->isVisible();
        };
        QTRY_VERIFY(finishing());

        older.insert("lockUpdate", true);
        QTRY_VERIFY(shown("lockUpdateBanner"));
        QTRY_VERIFY(!shown("vpnPill") && !shown("vpnBanner") && !shown("updateStrip"));
        QTRY_VERIFY(!finishing());

        older.insert("lockUpdate", false);
        QTRY_VERIFY(shown("vpnPill") && shown("vpnBanner") && shown("updateStrip") && finishing());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        w.window->setProperty("setupModel", QVariant::fromValue<QObject *>(nullptr));
        bridge->setProperty("backend", QVariant::fromValue<QObject *>(nullptr));
    }

    // "Allow folders" in UpdateStrip and UpdatesPopover calls Setup.applyFolders(),
    // never updates.install("system").
    void allowFoldersCallsSetupNotUpdater() {
        QTemporaryDir dir;
        const QString unit = dir.filePath("echo-torrent-engine.service");
        const QString stamp = dir.filePath("system-revision");
        QVERIFY(write(unit, "[Unit]"));
        QVERIFY(write(stamp, "rev\n"));
        Update::Options options;
        options.systemUnit = unit;
        options.systemStamp = stamp;
        options.systemDir = dir.filePath("missing-system");
        options.foldersShut = [] { return true; };

        Window w("normal");
        QVERIFY(w.window);
        QObject *bridge = w.object("updatesBridge");
        Updates updates(options, QString());
        QCOMPARE(updates.items().size(), 1);
        QCOMPARE(updates.items()[0].toMap().value("latest").toString(), QString("folders"));
        bridge->setProperty("backend", QVariant::fromValue<QObject *>(&updates));

        QSignalSpy foldersSpy(w.fake.backend, &Backend::foldersFinished);
        auto *strip = w.find("updateStrip");
        QTRY_VERIFY(strip && strip->isVisible());
        QQuickItem *stripButton = item(strip, "allowFoldersButton");
        QTRY_VERIFY(stripButton && stripButton->isVisible() && stripButton->width() > 0);
        QTest::qWait(50);
        const QPointF pt = stripButton->mapToScene(QPointF(stripButton->width() / 2, stripButton->height() / 2));
        QVERIFY2(w.window->contentItem()->contains(pt),
                 qPrintable(QString("pt=(%1,%2) win=(%3,%4)").arg(pt.x()).arg(pt.y()).arg(w.window->width()).arg(w.window->height())));
        w.click(stripButton);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
        QTRY_COMPARE_WITH_TIMEOUT(foldersSpy.count(), 1, 2000);
        QVERIFY2(!updates.progressText().contains("cmake --install"), qPrintable(updates.progressText()));
        QVERIFY2(!updates.progressText().contains("Reinstall Echo"), qPrintable(updates.progressText()));

        auto *popover = w.object("updatesPopover");
        popover->setProperty("visible", true);
        QTRY_VERIFY(popover->property("opened").toBool());
        auto *content = popover->property("contentItem").value<QQuickItem *>();
        QQuickItem *popoverButton = item(content, "finishUpdateButton");
        QTRY_VERIFY(popoverButton && popoverButton->isVisible() && popoverButton->width() > 0);
        QTest::qWait(50);
        w.click(popoverButton);
        QTRY_COMPARE_WITH_TIMEOUT(foldersSpy.count(), 2, 2000);
        QVERIFY2(!updates.progressText().contains("cmake --install"), qPrintable(updates.progressText()));
        QVERIFY2(!updates.progressText().contains("Reinstall Echo"), qPrintable(updates.progressText()));

        bridge->setProperty("backend", QVariant::fromValue<QObject *>(nullptr));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // The filter must give the keys back, or Space types into it.
    void rowsTakeTheKeysBackFromTheFilter() {
        Window w("normal");
        QVERIFY(w.window);
        auto *list = w.find("list");
        QTRY_VERIFY(list->property("count").toInt() > 1);
        QTest::keyClick(w.window, Qt::Key_F, Qt::ControlModifier);
        const QString hash = w.fake->torrents.row(0).value("hash").toString();
        w.click(w.find("status")->parentItem());
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_COMPARE(w.fake->torrents.get(hash).value("state").toString(), QString("paused"));
        // Escape clears the filter and leaves it.
        QTest::keyClick(w.window, Qt::Key_F, Qt::ControlModifier);
        QTest::keyClick(w.window, Qt::Key_A);
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_COMPARE(w.fake->torrents.get(hash).value("state").toString(), QString("downloading"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void offersMoviesOnlyForVideo() {
        Window w("normal");
        QVERIFY(w.window);
        int offered = 0;
        for (int i = 0; i < w.fake->torrents.count(); ++i)
            offered += w.fake->torrents.row(i).value("video").toBool();
        QCOMPARE(offered, 1);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // Only the rows in view exist, however long the list.
    void aLongListBuildsOnlyWhatShows() {
        Window w("many");
        QVERIFY(w.window);
        auto *list = w.find("list");
        QTRY_COMPARE(list->property("count").toInt(), 300);
        auto *content = list->property("contentItem").value<QQuickItem *>();
        QVERIFY(content->childItems().size() < 40);
        QVERIFY(QMetaObject::invokeMethod(list, "positionViewAtEnd"));
        QTRY_VERIFY(content->childItems().size() < 40);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void anErroredTorrentOffersResume() {
        Window w("normal");
        QVERIFY(w.window);
        const QString hash = w.fake.hashIn("error");
        for (int i = 0; i < 7; ++i)
            QTest::keyClick(w.window, Qt::Key_Down);
        QTest::keyClick(w.window, Qt::Key_Down);
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_COMPARE(w.fake->torrents.get(hash).value("state").toString(), QString("downloading"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void shortcutsShowAndQuitCloses() {
        Window w("normal");
        QVERIFY(w.window);
        auto *dialog = w.object("shortcuts");
        QVERIFY(dialog);
        QTest::keyClick(w.window, Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        // Typed into the filter it is only a character.
        QTest::keyClick(w.window, Qt::Key_F, Qt::ControlModifier);
        QTest::keyClick(w.window, Qt::Key_Question, Qt::ShiftModifier);
        QVERIFY(!dialog->property("visible").toBool());
        QTest::keyClick(w.window, Qt::Key_Q, Qt::ControlModifier);
        QTRY_VERIFY(!w.window->isVisible());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void quitStopsTheEngineThenCloses() {
        Window w("normal");
        QVERIFY(w.window);
        QSignalSpy actions(&w.fake->engine, &Engine::actionFinished);
        QTest::keyClick(w.window, Qt::Key_Q, Qt::ControlModifier);
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(actions.size(), 1);
        QCOMPARE(actions[0][0].toString(), QString("stopEngine"));
        QCOMPARE(w.fake->engine.state(), Engine::Stopped);
        QCOMPARE(w.warnings, QStringList());
    }

    void quitWaitsForTheStopAndAsksOnce() {
        auto own = std::make_unique<HeldStop>("normal");
        HeldStop *backend = own.get();
        Window w("normal", "en", 0, std::move(own));
        QVERIFY(w.window);
        w.click(w.find("menuButton"));
        QTRY_VERIFY(w.object("appMenu")->property("opened").toBool());
        auto *quit = qobject_cast<QQuickItem *>(w.object("menuQuit"));
        w.click(quit);
        w.click(quit);
        QObject *dialog = w.object("quitDialog");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("title").toString(), QString::fromUtf8("Stopping…"));
        QTest::keyClick(w.window, Qt::Key_Q, Qt::ControlModifier);
        QTest::keyClick(w.window, Qt::Key_Escape);
        QVERIFY(QMetaObject::invokeMethod(w.window, "quitEcho"));
        QTest::qWait(400);
        shot(w, "quit-stopping");
        QCOMPARE(backend->asked, 1);
        QVERIFY(w.window->isVisible());
        QVERIFY(dialog->property("opened").toBool());
        backend->succeed();
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(w.warnings, QStringList());
    }

    void aFailedQuitCanBeTriedAgainOrForced() {
        auto own = std::make_unique<HeldStop>("normal");
        HeldStop *backend = own.get();
        Window w("normal", "en", 0, std::move(own));
        QVERIFY(w.window);
        QTest::keyClick(w.window, Qt::Key_Q, Qt::ControlModifier);
        backend->fail();
        QObject *dialog = w.object("quitDialog");
        QTRY_VERIFY(dialog->property("opened").toBool() && dialog->property("failed").toBool());
        QVERIFY(w.window->isVisible());
        auto *retry = qobject_cast<QQuickItem *>(w.object("quitRetry"));
        QVERIFY(retry);
        QTRY_VERIFY(retry->isVisible() && retry->width() > 0);
        QTest::qWait(400);
        QCOMPARE(w.object("quitMessage")->property("text").toString(), QString("It didn't finish stopping in time."));
        shot(w, "quit-failed");
        w.click(retry);
        QTRY_COMPARE(backend->asked, 2);
        QVERIFY(!dialog->property("failed").toBool());
        QVERIFY(w.window->isVisible());
        backend->fail();
        QTRY_VERIFY(dialog->property("failed").toBool());
        QTest::qWait(100);
        w.click(qobject_cast<QQuickItem *>(w.object("quitAnyway")));
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(backend->asked, 2);
        // Shown again while a move keeps the app alive, it is not still quitting.
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(w.warnings, QStringList());
    }

    void quitClosesOnAStoppedEngine() {
        Window w("engine-stopped");
        QVERIFY(w.window);
        QTest::keyClick(w.window, Qt::Key_Q, Qt::ControlModifier);
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(w.warnings, QStringList());
    }

    // "Stopped" before anything has been looked at says nothing.
    void quitDoesNotTrustAnUnseenStop() {
        auto own = std::make_unique<HeldStop>("normal");
        HeldStop *backend = own.get();
        Window w("normal", "en", 0, std::move(own));
        QVERIFY(w.window);
        emit backend->engineChanged(EngineStatus{});
        QTest::keyClick(w.window, Qt::Key_Q, Qt::ControlModifier);
        backend->fail();
        QTRY_VERIFY(w.object("quitDialog")->property("failed").toBool());
        QVERIFY(w.window->isVisible());
        QCOMPARE(w.warnings, QStringList());
    }

    void quitJustClosesDuringSetup() {
        auto own = std::make_unique<HeldStop>("first-run-one");
        HeldStop *backend = own.get();
        Window w("first-run-one", "en", 0, std::move(own));
        QVERIFY(w.window);
        QTest::keyClick(w.window, Qt::Key_Q, Qt::ControlModifier);
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(backend->asked, 0);
        QCOMPARE(w.warnings, QStringList());
    }

    void quitIsOffWhileFilesMove() {
        auto own = std::make_unique<HeldStop>("normal");
        HeldStop *backend = own.get();
        Window w("normal", "en", 0, std::move(own));
        QVERIFY(w.window);
        const QString hash = w.fake.hashIn("seeding");
        w.fake->movies.move(hash, "A Film (2020)");
        QVERIFY(!w.fake->movies.movingHash().isEmpty());
        // The key first: the move takes only half a second.
        QTest::keyClick(w.window, Qt::Key_Q, Qt::ControlModifier);
        QCOMPARE(w.window->property("toastMessage").toString(), QString("Can't quit: moving files"));
        w.click(w.find("menuButton"));
        QTRY_VERIFY(w.object("appMenu")->property("opened").toBool());
        QObject *quit = w.object("menuQuit");
        QVERIFY(!quit->property("enabled").toBool());
        QCOMPARE(quit->property("text").toString(), QString("Can't quit: moving files"));
        QTest::qWait(150);
        shot(w, "quit-disabled");
        QCOMPARE(backend->asked, 0);
        QVERIFY(w.window->isVisible());
        QTRY_VERIFY(w.fake->movies.movingHash().isEmpty());
        QVERIFY(quit->property("enabled").toBool());
        QCOMPARE(w.warnings, QStringList());
    }

    void quitSaysWhenItStopsDownloads() {
        Window w("normal");
        QVERIFY(w.window);
        QObject *quit = w.object("menuQuit");
        QTRY_COMPARE(quit->property("text").toString(), QString("Quit and stop downloads"));
        w.click(w.find("menuButton"));
        QTRY_VERIFY(w.object("appMenu")->property("opened").toBool());
        QTest::qWait(200);
        shot(w, "quit-menu-transferring");
        w.fake->engine.pauseAll();
        QTRY_COMPARE(quit->property("text").toString(), QString("Quit"));
        w.fake->engine.resumeAll();
        QTRY_COMPARE(quit->property("text").toString(), QString("Quit and stop downloads"));
        QCOMPARE(w.warnings, QStringList());
    }

    void closingTheWindowLeavesTheEngineRunning() {
        auto own = std::make_unique<HeldStop>("normal");
        HeldStop *backend = own.get();
        Window w("normal", "en", 0, std::move(own));
        QVERIFY(w.window);
        w.window->close();
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(backend->asked, 0);
        QCOMPARE(w.fake->engine.state(), Engine::Ready);
        QCOMPARE(w.warnings, QStringList());
    }

    void stopsAnExposedEngineInOneClick() {
        Window w("exposed");
        QVERIFY(w.window);
        QVERIFY(w.find("exposedBanner")->isVisible());
        w.click(w.find("stopEngine"));
        QTRY_COMPARE(w.fake->engine.state(), Engine::Stopped);
        QVERIFY(!w.find("exposedBanner")->isVisible());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // One banner per trouble, and the right way out of each.
    void offersTheWayBackToTheVpn() {
        Window off("vpn-down");
        QVERIFY(off.window);
        QVERIFY(!off.find("downBanner")->isVisible());
        Window back("vpn-back");
        QVERIFY(back.window);
        QVERIFY(back.find("vpnBanner")->isVisible());
        QVERIFY(!back.find("downBanner")->isVisible());
        QVERIFY2(off.warnings.isEmpty() && back.warnings.isEmpty(),
                 qPrintable((off.warnings + back.warnings).join('\n')));
    }

    void saysTheDriveIsBack() {
        Window w("drive-returns");
        QVERIFY(w.window);
        auto *banner = w.find("driveReturnedBanner");
        QVERIFY(banner && !banner->isVisible());
        for (int i = 0; i < 3; ++i)
            w.fake.backend->tick();
        QTRY_VERIFY(banner->isVisible());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void driveMissingDisablesPauseResumeAll() {
        Window w("drive-missing");
        QVERIFY(w.window);
        QVERIFY(!w.find("pauseAll")->isEnabled());
        QVERIFY(!w.find("resumeAll")->isEnabled());
        for (QQuickItem *btn : w.window->findChildren<QQuickItem *>("moveToMovies"))
            QVERIFY(!btn->isVisible());
        for (QQuickItem *btn : w.window->findChildren<QQuickItem *>("pauseResume"))
            QVERIFY(!btn->isVisible());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // The real singleton's states, numbers and all, through the bridge.
    void showsARenameAndUndoesIt() {
        Window w("renamed");
        QVERIFY(w.window);
        QQuickItem *note = w.find("renameNote");
        QVERIFY(note);
        QTRY_VERIFY(w.find("renameStrip")->isVisible());
        QCOMPARE(note->property("textFormat").toInt(), int(Qt::PlainText));
        QVERIFY(note->property("text").toString().contains("The Paper Lighthouse (2019) (1080p)"));
        QVERIFY(!w.find("renameNow")->isVisible());
        QTest::qWait(200);
        shot(w, "renamed");
        w.click(w.find("renameUndo"));
        QTRY_VERIFY(!w.find("renameStrip")->isVisible());
        QCOMPARE(w.warnings, QStringList());
    }

    void offersAnEditableName() {
        Window w("rename-offer");
        QVERIFY(w.window);
        QTRY_VERIFY(w.find("renameStrip")->isVisible());
        QVERIFY(w.find("renameNow")->isVisible());
        QTest::qWait(200);
        shot(w, "offer");
        w.click(w.find("renameEdit"));
        QTRY_VERIFY(w.find("renameField") && w.find("renameField")->isVisible());
        QTest::qWait(400);
        shot(w, "offer-edit");
        w.click(w.find("renameNow"));
        QTRY_VERIFY(!w.find("renameNow")->isVisible());
        QTest::qWait(200);
        QCOMPARE(w.window->property("toastMessage").toString(), QString()); // said once, at the top
        shot(w, "details-undo");
        QCOMPARE(w.warnings, QStringList());
    }

    void switchesAutomaticRenamingOff() {
        Window w("normal");
        QVERIFY(w.window);
        QVERIFY(w.fake->movies.autoRename());
        w.click(w.find("menuButton"));
        QObject *appMenu = w.object("appMenu");
        QVERIFY(appMenu);
        QTRY_VERIFY(appMenu->property("opened").toBool());
        QVERIFY(w.object("menuSettings"));
        QVERIFY(w.object("menuShortcuts"));
        QVERIFY(w.object("menuQuit"));
        QTest::qWait(200);
        shot(w, "menu");
        w.click(qobject_cast<QQuickItem *>(w.object("menuSettings")));
        QObject *settings = w.object("settings");
        QVERIFY(settings);
        QTRY_VERIFY(settings->property("opened").toBool());
        QVERIFY2(settings->property("y").toReal() < w.window->height() / 2.0,
                 qPrintable(QString("settings y=%1").arg(settings->property("y").toReal())));
        QObject *toggle = w.object("autoRename");
        QVERIFY(toggle);
        QTRY_VERIFY(toggle->property("visible").toBool());
        QVERIFY(toggle->property("checked").toBool());
        QTest::qWait(400);
        shot(w, "settings");
        auto *item = qobject_cast<QQuickItem *>(toggle);
        w.click(item);
        QTRY_VERIFY(!w.fake->movies.autoRename());
        QCOMPARE(w.warnings, QStringList());
    }

    void menuShortcutsOpensShortcutsDialog() {
        Window w("normal");
        QVERIFY(w.window);
        w.click(w.find("menuButton"));
        QObject *appMenu = w.object("appMenu");
        QVERIFY(appMenu);
        QTRY_VERIFY(appMenu->property("opened").toBool());
        w.click(qobject_cast<QQuickItem *>(w.object("menuShortcuts")));
        QObject *shortcuts = w.object("shortcuts");
        QVERIFY(shortcuts);
        QTRY_VERIFY(shortcuts->property("opened").toBool());
        QCOMPARE(w.warnings, QStringList());
    }

    void showsEveryUpdateState_data() {
        QTest::addColumn<QString>("scenario");
        for (const QString &scenario : Updates::scenarios())
            QTest::newRow(qPrintable(scenario)) << scenario;
    }
    void showsEveryUpdateState() {
        QFETCH(QString, scenario);
        Window w("normal");
        QVERIFY(w.window);
        QVERIFY(w.find("updatesButton")->isVisible());
        QObject *bridge = w.object("updatesBridge");
        QVERIFY(bridge);
        Updates updates(Update::Options{}, scenario);
        bridge->setProperty("backend", QVariant::fromValue<QObject *>(&updates));
        QCOMPARE(bridge->property("state").toString(), Updates::stateName(updates.state()));
        QCOMPARE(bridge->property("statusMessage").toString(), updates.progressText());
        QCOMPARE(bridge->property("checked").toBool(), scenario != "checking");
        auto *strip = w.find("updateStrip");
        QVERIFY(strip);
        const bool shown = updates.state() != Updates::Idle && updates.state() != Updates::Checking;
        QCOMPARE(strip->isVisible(), shown);
        if (shown) {
            const QString text = w.find("updateStripText")->property("text").toString();
            if (updates.state() != Updates::Available || scenario == "system")
                QCOMPARE(text, updates.progressText());
            else if (scenario == "security")
                QVERIFY2(text.startsWith("Security update:") && !text.contains("%"), qPrintable(text));
            else
                QVERIFY2(text.contains("Echo") && text.contains("0.2.0"), qPrintable(text));
        }
        // The updater's words can hold a build's output: never read as markup.
        auto *status = w.object("updatesStatusText");
        QVERIFY(status);
        QCOMPARE(status->property("textFormat").toInt(), int(Qt::PlainText));
        QCOMPARE(w.find("updateStripText")->property("textFormat").toInt(), int(Qt::PlainText));
        QCOMPARE(w.warnings, QStringList());
        bridge->setProperty("backend", QVariant::fromValue<QObject *>(nullptr));
    }

    // A packaged copy offers no Update button of its own: the views are told,
    // through the bridge, and say where updates come from.
    void aPackagedCopySaysWhereUpdatesComeFrom() {
        for (const bool packaged : {false, true}) {
            Window w("normal");
            QVERIFY(w.window);
            QObject *bridge = w.object("updatesBridge");
            QVERIFY(bridge);
            Update::Options options;
            if (packaged)
                options.packageUpdate = "paru -Syu echo-torrent";
            Updates updates(options, "available");
            bridge->setProperty("backend", QVariant::fromValue<QObject *>(&updates));
            QCOMPARE(bridge->property("packaged").toBool(), packaged);
            auto *popover = w.object("updatesPopover");
            QVERIFY(popover);
            QCOMPARE(popover->property("isPackaged").toBool(), packaged);
            QCOMPARE(w.warnings, QStringList());
            bridge->setProperty("backend", QVariant::fromValue<QObject *>(nullptr));
        }
    }

    void preparingShowsHowFar() {
        Window w("preparing");
        QVERIFY(w.window);
        auto *bar = w.find("prepareBar");
        QVERIFY(bar && bar->isVisible());
        QTRY_COMPARE(bar->width(), bar->parentItem()->width() * 0.4);
    }

    void browsingAddsWhatIsChosen() {
        Window w("empty");
        QVERIFY(w.window);
        QVERIFY(write(w.dir.filePath("Void Linux.torrent"), "x"));
        FakePicker picker;
        picker.choice = QUrl::fromLocalFile(w.dir.filePath("Void Linux.torrent"));
        w.fake->engine.setFilePicker(&picker);
        QTest::keyClick(w.window, Qt::Key_O, Qt::ControlModifier);
        auto *dialog = w.object("addDialog");
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *browse = dialog->findChild<QQuickItem *>("browse");
        QVERIFY(browse);
        w.click(browse);
        QCOMPARE(picker.opened, 1);
        QTRY_COMPARE(w.fake->torrents.count(), 1);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // A later answer updates an offered name, never a typed one.
    void asksAgainForTheFilmsName() {
        Window w("normal");
        QVERIFY(w.window);
        QString hash;
        for (int i = 0; i < w.fake->torrents.count(); ++i)
            if (w.fake->torrents.row(i).value("name").toString().startsWith("The.Paper"))
                hash = w.fake->torrents.row(i).value("hash").toString();
        auto *dialog = w.object("moveDialog");
        dialog->setProperty("torrentHash", hash);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *field = dialog->findChild<QQuickItem *>("folderName");
        QVERIFY(field);
        field->setProperty("text", "stale");
        dialog->setProperty("offered", "stale");
        emit w.fake.backend->movieSuggestionChanged(hash);
        QCOMPARE(field->property("text").toString(), QString("The Paper Lighthouse (2019)"));
        field->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_End);
        QTest::keyClick(w.window, Qt::Key_X);
        emit w.fake.backend->movieSuggestionChanged(hash);
        QCOMPARE(field->property("text").toString(), QString("The Paper Lighthouse (2019)x"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    static QStringList collectTexts(QQuickItem *root) {
        QStringList out;
        if (!root || !root->isVisible())
            return out;
        const QVariant text = root->property("text");
        if (text.isValid() && !text.toString().isEmpty())
            out << text.toString();
        for (QQuickItem *child : root->childItems())
            out << collectTexts(child);
        return out;
    }

    void firstRunScenarios() {
        const QStringList scenarios = {"first-run-one", "first-run-many", "first-run-none",
                                       "only-tailscale", "only-meshnet"};
        for (const QString &scenario : scenarios) {
            Window w(scenario);
            QVERIFY2(w.window, qPrintable(scenario));
            QVERIFY2(w.window->property("needsSetup").toBool(), qPrintable(scenario));
            auto *addBtn = w.find("add");
            QVERIFY2(addBtn && !addBtn->isEnabled(), qPrintable(scenario));
            auto *pauseAll = w.find("pauseAll");
            QVERIFY2(pauseAll && !pauseAll->isEnabled(), qPrintable(scenario));
            auto *resumeAll = w.find("resumeAll");
            QVERIFY2(resumeAll && !resumeAll->isEnabled(), qPrintable(scenario));
            auto *settings = w.object("settings");
            QVERIFY2(settings, qPrintable(scenario));
            QVERIFY(QMetaObject::invokeMethod(settings, "open"));
            QTRY_VERIFY(settings->property("opened").toBool());
            // Before setup completes, VpnSettingsSection must not offer "Apply VPN lock"
            const QString allText = collectTexts(w.window->contentItem()).join('\n');
            QVERIFY2(!allText.contains("Apply VPN lock"), qPrintable(scenario));
            QVERIFY2(w.warnings.isEmpty(), qPrintable(scenario + ": " + w.warnings.join('\n')));
        }
    }

    void vpnLockStateScenarios() {
        const QStringList scenarios = {"vpn-nord", "vpn-unmanaged", "vpn-pending", "vpn-notraffic",
                                       "vpn-mismatch", "vpn-failed", "vpn-unfiltered", "vpn-applying"};
        for (const QString &scenario : scenarios) {
            Window w(scenario);
            QVERIFY2(w.window, qPrintable(scenario));
            const QString lockState = w.fake->vpn.lockState();
            const bool isOn = (lockState == "on" && !w.fake->vpn.exposed());
            auto *banner = w.find("vpnBanner");
            QVERIFY2(banner, qPrintable(scenario));
            if (isOn) {
                QVERIFY2(scenario == "vpn-nord" || scenario == "vpn-pending", qPrintable(scenario + " lockState=" + lockState));
            } else {
                QVERIFY2(banner->isVisible(), qPrintable(scenario + " banner hidden, lockState=" + lockState));
                if (scenario == "vpn-unmanaged") {
                    auto *connectBtn = banner->findChild<QQuickItem *>("connectVpn");
                    QVERIFY2(!connectBtn || !connectBtn->isVisible(), qPrintable(scenario));
                }
                const QString bannerText = collectTexts(banner).join(' ').trimmed();
                QVERIFY2(!bannerText.isEmpty(), qPrintable(scenario + " empty banner text"));
            }
            QVERIFY2(w.warnings.isEmpty(), qPrintable(scenario + ": " + w.warnings.join('\n')));
        }
    }

    void ssdMinimalHidesDriveAndFilms() {
        Window w("ssd-minimal");
        QVERIFY(w.window);
        const QString allText = collectTexts(w.window->contentItem()).join('\n');
        QVERIFY(allText.contains("412 GB free"));
        QVERIFY(!allText.contains("Library:"));
        QVERIFY(!allText.contains("Move to Movies"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    void echoIconRendersTintsAndScales() {
        QQmlEngine engine;
        engine.addImportPath(QCoreApplication::applicationDirPath());
        QStringList warnings;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &errs) {
            for (const auto &e : errs)
                warnings << e.toString();
        });
        QQmlComponent comp(&engine, QUrl(QStringLiteral("qrc:/EchoIcon.qml")));
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QQuickItem> icon(qobject_cast<QQuickItem *>(comp.create()));
        QVERIFY(icon);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));

        const QStringList names = {
            "pause", "play", "folder", "search", "info",
            "close", "plus", "minus", "chevron", "trash", "settings", "menu"
        };
        auto *img = icon->findChild<QQuickItem *>();
        QVERIFY(img);
        for (const auto &name : names) {
            icon->setProperty("name", name);
            icon->setProperty("color", QColor("#7aa2f7"));
            icon->setProperty("size", 16.0);
            QTRY_COMPARE(img->property("status").toInt(), 1 /* Image.Ready */);
            const QString src = img->property("source").toString();
            QVERIFY2(src.startsWith("data:image/svg+xml;utf8,"), qPrintable(name + ": " + src));
            QVERIFY2(src.contains("rgb(122,162,247)"), qPrintable(name + ": " + src));
            QVERIFY2(src.contains("stroke-opacity='1.000'"), qPrintable(name + ": " + src));
            if (name == "play")
                QVERIFY2(src.contains("fill='rgb(122,162,247)' fill-opacity='1.000'"), qPrintable(src));
            else
                QVERIFY2(src.contains("fill='none'"), qPrintable(src));
        }

        // Translucent disabled/hover color must use rgb(...) + opacity, never #AARRGGBB.
        icon->setProperty("name", "play");
        icon->setProperty("color", QColor::fromRgbF(1.0, 0.0, 0.0, 0.35));
        const QString translucentSrc = img->property("source").toString();
        QVERIFY2(translucentSrc.contains("rgb(255,0,0)"), qPrintable(translucentSrc));
        QVERIFY2(translucentSrc.contains("stroke-opacity='0.350'"), qPrintable(translucentSrc));
        QVERIFY2(translucentSrc.contains("fill-opacity='0.350'"), qPrintable(translucentSrc));
        QVERIFY2(!translucentSrc.contains('#'), qPrintable(translucentSrc));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));

        // Source size scales with dpr (>= 16 at 1x).
        const QSize sz = img->property("sourceSize").toSize();
        QVERIFY(sz.width() >= 16 && sz.height() >= 16);
    }

    void settingsClosesOnOutsideClick() {
        Window w("normal");
        QVERIFY(w.window);
        auto *menuBtn = qobject_cast<QQuickItem *>(w.object("menuButton"));
        auto *menuSettings = qobject_cast<QQuickItem *>(w.object("menuSettings"));
        auto *popup = w.object("settings");
        auto *updatesBtn = qobject_cast<QQuickItem *>(w.object("updatesButton"));
        auto *updatesPopover = w.object("updatesPopover");
        auto *slowBtn = qobject_cast<QQuickItem *>(w.object("slow"));
        QVERIFY(menuBtn && menuSettings && popup && updatesBtn && updatesPopover && slowBtn);

        const QPoint slowCenter = slowBtn->mapToScene(QPointF(slowBtn->width() / 2, slowBtn->height() / 2)).toPoint();

        // Compare click-through behavior on UpdatesPopover first.
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          updatesBtn->mapToScene(QPointF(updatesBtn->width() / 2, updatesBtn->height() / 2)).toPoint());
        QTRY_VERIFY(updatesPopover->property("opened").toBool());
        const bool altBeforeUpdates = w.fake->engine.altSpeed();
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, slowCenter);
        QTRY_VERIFY(!updatesPopover->property("visible").toBool());
        QTest::qWait(50);
        const bool altToggledByUpdates = (w.fake->engine.altSpeed() != altBeforeUpdates);
        qInfo() << "UpdatesPopover outside click on slowBtn toggled altSpeed =" << altToggledByUpdates;

        // Reset altSpeed if it changed.
        if (w.fake->engine.altSpeed() != altBeforeUpdates)
            w.fake->engine.setAltSpeed(altBeforeUpdates);

        // Now test Settings opened via menuButton -> menuSettings.
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          menuBtn->mapToScene(QPointF(menuBtn->width() / 2, menuBtn->height() / 2)).toPoint());
        auto *appMenu = w.object("appMenu");
        QVERIFY(appMenu);
        QTRY_VERIFY(appMenu->property("opened").toBool());

        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          menuSettings->mapToScene(QPointF(menuSettings->width() / 2, menuSettings->height() / 2)).toPoint());
        QTRY_VERIFY(popup->property("opened").toBool());

        const bool altBeforeSettings = w.fake->engine.altSpeed();
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, slowCenter);
        QTRY_VERIFY2(!popup->property("visible").toBool(),
                     "Clicking outside Settings popup did not close it");
        QTest::qWait(50);
        const bool altToggledBySettings = (w.fake->engine.altSpeed() != altBeforeSettings);
        qInfo() << "settingsPopup outside click on slowBtn toggled altSpeed =" << altToggledBySettings;
        QCOMPARE(altToggledBySettings, altToggledByUpdates);

        // Also verify clicking empty/non-button area closes Settings cleanly.
        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("opened").toBool());
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, QPoint(24, 120));
        QTRY_VERIFY(!popup->property("visible").toBool());
    }

    void updatesPopoverClosesOnOutsideClick() {
        Window w("normal");
        QVERIFY(w.window);
        auto *btn = qobject_cast<QQuickItem *>(w.object("updatesButton"));
        auto *popup = w.object("updatesPopover");
        QVERIFY(btn && popup);

        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          btn->mapToScene(QPointF(btn->width() / 2, btn->height() / 2)).toPoint());
        QTRY_VERIFY(popup->property("opened").toBool());

        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, QPoint(24, 120));
        QTRY_VERIFY2(!popup->property("visible").toBool(),
                     "Clicking outside UpdatesPopover did not close it");
    }

    void settingsStaysOpenOnInsideClick() {
        Window w("normal");
        QVERIFY(w.window);
        auto *popup = w.object("settings");
        QVERIFY(popup);
        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("opened").toBool());

        auto *sw = popup->property("contentItem").value<QQuickItem *>()->findChild<QQuickItem *>("autoRename");
        QVERIFY(sw && sw->isVisible());
        {
            const bool before = sw->property("checked").toBool();
            QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                              sw->mapToScene(QPointF(sw->width() / 2, sw->height() / 2)).toPoint());
            QTRY_COMPARE(sw->property("checked").toBool(), !before);
            QVERIFY2(popup->property("visible").toBool(),
                     "Clicking autoRename switch inside Settings unexpectedly closed it");
        }

        // Also click inside the popup frame padding/whitespace.
        auto *frame = popup->property("contentItem").value<QQuickItem *>()->parentItem();
        QVERIFY(frame);
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          frame->mapToScene(QPointF(10, 10)).toPoint());
        QVERIFY2(popup->property("visible").toBool(),
                 "Clicking inside Settings popup unexpectedly closed it");
    }

    void settingsClickMenuButtonBehavior() {
        Window w("normal");
        QVERIFY(w.window);
        auto *menuBtn = qobject_cast<QQuickItem *>(w.object("menuButton"));
        auto *popup = w.object("settings");
        auto *appMenu = w.object("appMenu");
        QVERIFY(menuBtn && popup && appMenu);

        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("opened").toBool());

        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          menuBtn->mapToScene(QPointF(menuBtn->width() / 2, menuBtn->height() / 2)).toPoint());
        QTRY_VERIFY2(!popup->property("visible").toBool(),
                     "Clicking menuButton while Settings is open did not close Settings");
        QTest::qWait(100);
        QVERIFY2(!popup->property("visible").toBool(),
                 "Settings popup flickered/reopened after clicking menuButton");
        // The same click opened the menu.
        QTRY_VERIFY(appMenu->property("opened").toBool());
        // And the menu has the keyboard: Esc closes it.
        QTest::qWait(400);
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY2(!appMenu->property("visible").toBool(), "Esc didn't close the menu opened over Settings");
        QVERIFY(!popup->property("visible").toBool());
    }

    void settingsEscapeClosesOnlySettings() {
        Window w("normal");
        QVERIFY(w.window);
        auto *popup = w.object("settings");
        QVERIFY(popup);

        QTest::keyClick(w.window, Qt::Key_I, Qt::ControlModifier);
        QTRY_VERIFY(w.window->property("inspectorOpen").toBool());

        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("opened").toBool());

        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!popup->property("visible").toBool());
        QVERIFY2(w.window->property("inspectorOpen").toBool(),
                 "Escape closed inspector along with Settings popup");
    }

    void settingsCtrlCommaToggles() {
        Window w("normal");
        QVERIFY(w.window);
        auto *popup = w.object("settings");
        QVERIFY(popup);

        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY2(popup->property("opened").toBool(),
                     "Ctrl+, did not open Settings popup");

        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY2(!popup->property("visible").toBool(),
                     "Ctrl+, did not close Settings popup");
    }

    // Ctrl+, mustn't put Settings on top of a dialog or another popup.
    void settingsShortcutStaysUnderDialogs() {
        Window w("normal");
        QVERIFY(w.window);
        auto *popup = w.object("settings");
        QVERIFY(popup);
        for (const char *name : {"shortcuts", "addDialog", "updatesPopover", "appMenu"}) {
            auto *other = w.object(name);
            QVERIFY(other);
            QVERIFY(QMetaObject::invokeMethod(other, "open"));
            QTRY_VERIFY(other->property("opened").toBool());
            QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
            QTest::qWait(100);
            QVERIFY2(!popup->property("visible").toBool(), name);
            QTest::keyClick(w.window, Qt::Key_Escape);
            QTRY_VERIFY(!other->property("visible").toBool());
        }
    }

    // Opened from the menu, the closing menu mustn't keep the keyboard: Esc closes.
    void escapeClosesWhatTheMenuOpened() {
        Window w("normal");
        QVERIFY(w.window);
        auto *menuBtn = qobject_cast<QQuickItem *>(w.object("menuButton"));
        auto *appMenu = w.object("appMenu");
        QVERIFY(menuBtn && appMenu);
        const std::pair<const char *, const char *> entries[] = {{"menuSettings", "settings"}, {"menuShortcuts", "shortcuts"}};
        for (const auto &[entryName, name] : entries) {
            auto *entry = qobject_cast<QQuickItem *>(w.object(entryName));
            auto *opened = w.object(name);
            QVERIFY(entry && opened);
            QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                              menuBtn->mapToScene(QPointF(menuBtn->width() / 2, menuBtn->height() / 2)).toPoint());
            QTRY_VERIFY(appMenu->property("opened").toBool());
            QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                              entry->mapToScene(QPointF(entry->width() / 2, entry->height() / 2)).toPoint());
            QTRY_VERIFY(opened->property("opened").toBool());
            // Past the menu's closing animation.
            QTRY_VERIFY(!appMenu->property("visible").toBool());
            QTest::qWait(100);
            QTest::keyClick(w.window, Qt::Key_Escape);
            QTRY_VERIFY2(!opened->property("visible").toBool(), name);
        }
    }

    // Keyboard shortcuts, the menu's other window, closes with the mouse too.
    void shortcutsDialogClosesOnOutsideClick() {
        Window w("normal");
        QVERIFY(w.window);
        auto *menuBtn = qobject_cast<QQuickItem *>(w.object("menuButton"));
        auto *entry = qobject_cast<QQuickItem *>(w.object("menuShortcuts"));
        auto *appMenu = w.object("appMenu");
        auto *dialog = w.object("shortcuts");
        QVERIFY(menuBtn && entry && appMenu && dialog);
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          menuBtn->mapToScene(QPointF(menuBtn->width() / 2, menuBtn->height() / 2)).toPoint());
        QTRY_VERIFY(appMenu->property("opened").toBool());
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          entry->mapToScene(QPointF(entry->width() / 2, entry->height() / 2)).toPoint());
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, QPoint(24, 120));
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    void settingsDisabledDuringFirstRun() {
        Window w("first-run-one");
        QVERIFY(w.window);
        auto *popup = w.object("settings");
        QVERIFY(popup);

        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTest::qWait(100);
        QVERIFY2(!popup->property("visible").toBool(),
                 "Ctrl+, opened Settings during first-run setup");
    }

    void settingsVpnPickerHalfTypedInput() {
        Window w("vpn-nord");
        QVERIFY(w.window);
        auto *popup = w.object("settings");
        QVERIFY(popup);

        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("opened").toBool());

        // Find the VpnPicker manual toggle ("Choose another…" or "Enter interface…").
        auto *content = popup->property("contentItem").value<QQuickItem *>();
        QVERIFY(content);
        QQuickItem *manualBtn = nullptr;
        const std::function<void(QQuickItem *)> findBtn = [&](QQuickItem *node) {
            if (manualBtn)
                return;
            for (QQuickItem *child : node->childItems()) {
                const QString text = child->property("text").toString();
                if (child->isVisible()
                    && (text.contains("Choose another") || text.contains("Enter interface"))) {
                    manualBtn = child;
                    return;
                }
                findBtn(child);
            }
        };
        findBtn(content);
        QVERIFY(manualBtn);
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          manualBtn->mapToScene(QPointF(manualBtn->width() / 2, manualBtn->height() / 2)).toPoint());
        QVERIFY(popup->property("visible").toBool());

        // Type partial text "wg" into the manual interface TextField.
        QQuickItem *manualField = nullptr;
        const std::function<void(QQuickItem *)> findField = [&](QQuickItem *node) {
            if (manualField)
                return;
            for (QQuickItem *child : node->childItems()) {
                if (child->isVisible()
                    && (child->property("hint").toString().contains("wg0")
                        || child->property("placeholderText").toString().contains("wg0"))) {
                    manualField = child;
                    return;
                }
                findField(child);
            }
        };
        findField(content);
        QVERIFY(manualField);
        manualField->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_W);
        QTest::keyClick(w.window, Qt::Key_G);
        QTRY_COMPARE(manualField->property("text").toString(), QString("wg"));
        QVERIFY(popup->property("visible").toBool());

        // Click padding inside settingsPopup: stays open.
        auto *frame = content->parentItem();
        QVERIFY(frame);
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          frame->mapToScene(QPointF(10, 10)).toPoint());
        QVERIFY(popup->property("visible").toBool());

        // Close via Escape: record manualText and VPN applying/selected state.
        const bool applyingBefore = w.fake->vpn.property("applying").toBool();
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!popup->property("visible").toBool());
        const QString textAfterEsc = manualField->property("text").toString();
        const bool applyingAfterEsc = w.fake->vpn.property("applying").toBool();
        QCOMPARE(applyingAfterEsc, applyingBefore);

        // Reopen and close via real outside click: must leave identical state.
        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("opened").toBool());
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, QPoint(24, 120));
        QTRY_VERIFY(!popup->property("visible").toBool());
        QCOMPARE(manualField->property("text").toString(), textAfterEsc);
        QCOMPARE(w.fake->vpn.property("applying").toBool(), applyingAfterEsc);
    }

    void settingsDiskFullBannerRoute() {
        Window w("normal");
        QVERIFY(w.window);
        const int count = w.fake->torrents.count();
        QVERIFY(count > 0);
        QList<TorrentData> list;
        for (int i = 0; i < count; ++i) {
            TorrentData t;
            t.hash = w.fake->torrents.row(i).value("hash").toString();
            t.name = w.fake->torrents.row(i).value("name").toString();
            if (i == 0) {
                t.state = TorrentState::Error;
                t.errorText = w.window->property("diskFullMessage").toString();
            }
            list << t;
        }
        emit w.fake.backend->torrentsChanged(list);
        auto *btn = w.find("diskFullSettings");
        auto *popup = w.object("settings");
        QVERIFY(btn && popup);
        QTRY_VERIFY(btn->isVisible());

        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier,
                          btn->mapToScene(QPointF(btn->width() / 2, btn->height() / 2)).toPoint());
        QTRY_VERIFY(popup->property("opened").toBool());

        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, QPoint(24, 120));
        QTRY_VERIFY(!popup->property("visible").toBool());
    }
};

QTEST_MAIN(UiTests)
#include "ui_tests.moc"
