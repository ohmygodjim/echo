// Shared by the test binaries. Every session made here is the fake one. The
// real backend is tested against stand-in servers and throwaway daemons only
// (rpc_tests.cpp, daemon_tests.cpp), never the user's.
#pragma once

#include <QFile>
#include <QSignalSpy>
#include <QTest>
#include <memory>

#include "fakebackend.h"
#include "session.h"

inline bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

struct Fake {
    FakeBackend *backend;
    std::unique_ptr<Session> session;

    // own: a test's subclass of the fake, instead of a plain one.
    explicit Fake(const QString &scenario = "normal", bool start = true, std::unique_ptr<FakeBackend> own = {}) {
        auto owned = own ? std::move(own) : std::make_unique<FakeBackend>(scenario);
        backend = owned.get();
        session = std::make_unique<Session>(std::move(owned));
        if (start)
            session->start();
    }
    Session *operator->() const { return session.get(); }

    // The hash of the first torrent in this state.
    QString hashIn(const QString &state) const {
        for (int i = 0; i < session->torrents.count(); ++i)
            if (session->torrents.row(i).value("state") == state)
                return session->torrents.row(i).value("hash").toString();
        return {};
    }
};
