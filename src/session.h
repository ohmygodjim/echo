// One backend and the objects in front of it, used alike by the window, the
// command line and the tests.
#pragma once

#include <QStringList>

#include "backend.h"
#include "details.h"
#include "engine.h"
#include "movies.h"
#include "setup.h"
#include "torrents.h"
#include "vpn.h"

class Session : public QObject {
    Q_OBJECT

public:
    explicit Session(std::unique_ptr<Backend> backend, QObject *parent = nullptr);
    ~Session() override;

    void start() { m_backend->start(); }
    bool isReady() const { return m_ready; }
    Backend *backend() { return m_backend.get(); }

    // Adds magnet links and .torrent files (paths or file: URLs), holding them
    // until the backend is ready.
    void open(const QStringList &targets);

private:
    std::unique_ptr<Backend> m_backend;

public:
    Engine engine;
    Torrents torrents;
    Details details;
    Vpn vpn;
    Movies movies;
    Setup setup;

private:
    void add(const QString &target);

    bool m_ready = false;
    QStringList m_waiting;
};
