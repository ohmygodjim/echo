#include "session.h"

#include "instance.h"

Session::Session(std::unique_ptr<Backend> backend, QObject *parent)
    : QObject(parent), m_backend(std::move(backend)), engine(m_backend.get()), torrents(m_backend.get(), &engine),
      details(m_backend.get(), &engine), vpn(m_backend.get()), movies(m_backend.get(), &engine, &torrents),
      setup(m_backend.get()) {
    Instance<Engine>::ptr = &engine;
    Instance<Torrents>::ptr = &torrents;
    Instance<Details>::ptr = &details;
    Instance<Vpn>::ptr = &vpn;
    Instance<Movies>::ptr = &movies;
    Instance<Setup>::ptr = &setup;
    connect(m_backend.get(), &Backend::ready, this, [this] {
        m_ready = true;
        for (const QString &target : std::exchange(m_waiting, {}))
            add(target);
    });
}

Session::~Session() {
    Instance<Engine>::ptr = nullptr;
    Instance<Torrents>::ptr = nullptr;
    Instance<Details>::ptr = nullptr;
    Instance<Vpn>::ptr = nullptr;
    Instance<Movies>::ptr = nullptr;
    Instance<Setup>::ptr = nullptr;
}

void Session::open(const QStringList &targets) {
    for (const QString &target : targets) {
        // Handed over at once where the backend keeps them, so closing the
        // window early loses nothing.
        if (m_ready || m_backend->holdsEarlyAdds())
            add(target);
        else
            m_waiting << target;
    }
}

void Session::add(const QString &target) {
    if (target.startsWith("magnet:", Qt::CaseInsensitive))
        engine.addMagnet(target);
    else
        engine.addFile(target.startsWith("file:") ? QUrl(target) : QUrl::fromLocalFile(target));
}
