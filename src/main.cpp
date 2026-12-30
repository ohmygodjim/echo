// echo-torrent — torrents on Omarchy, with transmission-daemon as the engine.

#include <QDir>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include "cli.h"
#include "confine.h"
#include "instance.h"
#include "rpcbackend.h"
#include "session.h"
#include "singleinstance.h"
#include "theme.h"
#include "translator.h"
#include "tray.h"
#include "updater.h"

Q_IMPORT_QML_PLUGIN(EchoTorrentPlugin)

namespace {

void describe(QCoreApplication &app) {
    app.setApplicationName("echo-torrent");
    app.setApplicationVersion("1.0.1");
}

// Hidden, minimised, or no longer drawn by the compositor.
class ShowingFilter : public QObject {
public:
    explicit ShowingFilter(Session &session) : m_session(session) {}

    bool eventFilter(QObject *object, QEvent *event) override {
        auto *window = qobject_cast<QWindow *>(object);
        if (window && (event->type() == QEvent::Expose || event->type() == QEvent::Hide
                       || event->type() == QEvent::WindowStateChange))
            m_session.backend()->setVisible(window->isExposed() && window->visibility() != QWindow::Minimized);
        return false;
    }

private:
    Session &m_session;
};

} // namespace

int main(int argc, char *argv[]) {
    // The engine's unit starts the daemon through this; nothing else is needed.
    if (argc > 2 && qstrcmp(argv[1], "confine") == 0)
        return confineAndExec(argv + 2);
    if (argc > 1 && qstrcmp(argv[1], "update") == 0)
        return runUpdateCommand(argc, argv);
    if (argc > 1 && qstrcmp(argv[1], "tray") == 0)
        return EchoTray::runStandalone(argc, argv);
    QStringList arguments;
    for (int i = 1; i < argc; ++i)
        arguments << QString::fromLocal8Bit(argv[i]);
    const Command command = parseCommandLine(arguments, QDir::currentPath());
    QTextStream out(stdout), err(stderr);

    if (command.kind != Command::Gui) {
        QCoreApplication app(argc, argv);
        describe(app);
        Translator translator;
        app.installTranslator(&translator);
        // The helper starts with the session: an update cut off by a power cut
        // is verified or put back then, window or no window.
        if (command.kind == Command::Prepare)
            Update::recoverInBackground();
        QString error;
        auto backend = createBackend(&error, true);
        const bool needsBackend = command.kind != Command::Help && command.kind != Command::Version
            && command.kind != Command::Invalid && command.kind != Command::EngineCheck
            && command.kind != Command::SelfTest
            && command.kind != Command::Prepare;
        if (!backend && needsBackend) {
            err << error << Qt::endl;
            return 1;
        }
        // The session is never started for the commands that need none.
        if (!backend)
            backend = std::make_unique<RpcBackend>(RpcOptions::fromEnvironment(true));
        Session session(std::move(backend));
        return runCommand(command, session, out, err);
    }

    // Taken before QGuiApplication, which clears it from the environment.
    const QString token = qEnvironmentVariable("XDG_ACTIVATION_TOKEN");
    QGuiApplication app(argc, argv);
    describe(app);

    // A screenshot run must neither hand over to the user's window nor take
    // links meant for it.
    const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT");
    // ECHO_APP_SERVICE lets the tests use a name of their own.
    SingleInstance instance(qEnvironmentVariable("ECHO_APP_SERVICE", SingleInstance::defaultService));
    if (shot.isEmpty() && !instance.claim() && instance.handOver(command.targets, token))
        return 0;

    // Matches the window to echo-torrent.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("echo-torrent");
    app.setWindowIcon(QIcon::fromTheme("echo-torrent", QIcon(":/echo-torrent.svg")));

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    QString error;
    auto backend = createBackend(&error);
    if (!backend) {
        err << error << Qt::endl;
        return 1;
    }
    Theme theme;
    Instance<Theme>::ptr = &theme;
    Session session(std::move(backend));

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    session.start();
    session.open(command.targets);

    // A window nobody can see is polled slowly.
    ShowingFilter showing(session);
    engine.rootObjects().constFirst()->installEventFilter(&showing);

    QObject::connect(&instance, &SingleInstance::opened, &app,
                     [&](const QStringList &targets, const QString &activationToken) {
                         session.open(targets);
                         if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst())) {
                             if (!activationToken.isEmpty())
                                 qputenv("XDG_ACTIVATION_TOKEN", activationToken.toUtf8());
                             window->show();
                             window->raise();
                             window->requestActivate();
                         }
                     });

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (!shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
