// Registers the C++ objects as singletons of the QML module EchoTorrent. A wrapper
// rather than the class itself, so QML can never construct a second one.
#pragma once

#include <QJSEngine>
#include <QQmlEngine>
#include <qqmlregistration.h>

#include "details.h"
#include "engine.h"
#include "instance.h"
#include "movies.h"
#include "setup.h"
#include "theme.h"
#include "torrents.h"
#include "vpn.h"

// C++ keeps the object; the engine must not delete it.
template <class T>
T *handOut(T *instance) {
    Q_ASSERT(instance);
    QJSEngine::setObjectOwnership(instance, QJSEngine::CppOwnership);
    return instance;
}

struct EngineSingleton {
    Q_GADGET
    QML_FOREIGN(Engine)
    QML_NAMED_ELEMENT(Engine)
    QML_SINGLETON
public:
    static Engine *create(QQmlEngine *, QJSEngine *) { return handOut(Instance<Engine>::ptr); }
};

struct TorrentsSingleton {
    Q_GADGET
    QML_FOREIGN(Torrents)
    QML_NAMED_ELEMENT(Torrents)
    QML_SINGLETON
public:
    static Torrents *create(QQmlEngine *, QJSEngine *) { return handOut(Instance<Torrents>::ptr); }
};

struct DetailsSingleton {
    Q_GADGET
    QML_FOREIGN(Details)
    QML_NAMED_ELEMENT(Details)
    QML_SINGLETON
public:
    static Details *create(QQmlEngine *, QJSEngine *) { return handOut(Instance<Details>::ptr); }
};

struct VpnSingleton {
    Q_GADGET
    QML_FOREIGN(Vpn)
    QML_NAMED_ELEMENT(Vpn)
    QML_SINGLETON
public:
    static Vpn *create(QQmlEngine *, QJSEngine *) { return handOut(Instance<Vpn>::ptr); }
};

struct MoviesSingleton {
    Q_GADGET
    QML_FOREIGN(Movies)
    QML_NAMED_ELEMENT(Movies)
    QML_SINGLETON
public:
    static Movies *create(QQmlEngine *, QJSEngine *) { return handOut(Instance<Movies>::ptr); }
};

struct ThemeSingleton {
    Q_GADGET
    QML_FOREIGN(Theme)
    QML_NAMED_ELEMENT(Theme)
    QML_SINGLETON
public:
    static Theme *create(QQmlEngine *, QJSEngine *) { return handOut(Instance<Theme>::ptr); }
};

struct SetupSingleton {
    Q_GADGET
    QML_FOREIGN(Setup)
    QML_NAMED_ELEMENT(Setup)
    QML_SINGLETON
public:
    static Setup *create(QQmlEngine *, QJSEngine *) { return handOut(Instance<Setup>::ptr); }
};
