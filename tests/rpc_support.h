// A stand-in daemon for the RPC tests: a Unix-socket HTTP server that answers
// as the test tells it to.
#pragma once

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <functional>

#include "rpcoptions.h"

class StandIn : public QObject {
public:
    struct Request {
        QString method;
        QJsonObject params;
        qint64 id = 0;
        QByteArray sessionId;
    };
    // Returns the whole HTTP answer; an empty one leaves the caller waiting.
    using Answer = std::function<QByteArray(const Request &)>;

    QByteArray sessionId = "first";
    Answer answer = [](const Request &r) { return result(r, {}); };
    QList<Request> requests;

    bool listen(const QString &path) {
        m_server = std::make_unique<QLocalServer>();
        connect(m_server.get(), &QLocalServer::newConnection, this, [this] { accept(); });
        return m_server->listen(path);
    }
    // As a daemon that has gone: nothing listens and held calls drop.
    void stop() { m_server.reset(); }

    int count(const QString &method) const {
        int found = 0;
        for (const Request &r : requests)
            found += r.method == method;
        return found;
    }

    static QByteArray http(const QByteArray &body, const QByteArray &status = "200 OK",
                           const QByteArray &headers = {}) {
        return "HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n" + headers
            + "\r\n" + body;
    }
    static QByteArray result(const Request &request, const QJsonObject &value) {
        return http(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", request.id}, {"result", value}})
                        .toJson(QJsonDocument::Compact));
    }

private:
    void accept() {
        while (QLocalSocket *socket = m_server->nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer] {
                *buffer += socket->readAll();
                const qsizetype end = buffer->indexOf("\r\n\r\n");
                if (end < 0)
                    return;
                qsizetype length = -1;
                QByteArray session;
                for (const QByteArray &line : buffer->left(end).split('\n')) {
                    if (line.startsWith("Content-Length:"))
                        length = line.mid(15).trimmed().toLongLong();
                    if (line.startsWith("X-Transmission-Session-Id:"))
                        session = line.mid(26).trimmed();
                }
                if (buffer->size() - end - 4 < length)
                    return;
                if (session != sessionId) {
                    socket->write(http("", "409 Conflict", "X-Transmission-Session-Id: " + sessionId + "\r\n"));
                } else {
                    const QJsonObject body = QJsonDocument::fromJson(buffer->mid(end + 4)).object();
                    const Request request{body.value("method").toString(), body.value("params").toObject(),
                                          body.value("id").toInteger(), session};
                    requests << request;
                    const QByteArray reply = answer(request);
                    if (reply.isEmpty())
                        return;
                    socket->write(reply);
                }
                buffer->clear();
                socket->disconnectFromServer();
            });
        }
    }

    std::unique_ptr<QLocalServer> m_server;
};

// Options that reach nothing of the user's: everything under directory.
inline RpcOptions throwawayOptions(const QString &directory) {
    RpcOptions o;
    o.configDir = directory + "/c";
    o.engineDir = directory + "/c/engine";
    o.downloadDir = directory + "/dl";
    o.moviesDir = directory + "/Movies";
    o.socketPath = directory + "/s";
    o.progressFile = directory + "/progress.json";
    o.vpnInterface = "lo";
    o.bindV4 = "127.0.0.1";
    o.bindV6 = "::1";
    o.vpnStateFile = directory + "/vpn.json";
    o.pollVisibleMs = 100;
    o.pollHiddenMs = 500;
    o.silentAfterMs = 300;
    o.requestTimeoutMs = 20000;
    o.actionTimeoutMs = 1500;
    o.graceMs = 1500;
    o.reprobeMs = 0;
    o.moveDeadlineMs = 10000;
    // Nothing of the host's tunnels or NetworkManager.
    o.snapshot = [] { return VpnDetect::Snapshot(); };
    o.programs = {{}, {}, {}};
    return o;
}
