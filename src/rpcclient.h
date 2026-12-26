// Transmission's RPC: JSON-RPC 2.0 over HTTP on a Unix socket, asynchronous.
// One connection per request. The 409 session-id handshake is handled here.
#pragma once

#include <QJsonObject>
#include <QObject>
#include <functional>

struct RpcReply {
    enum Kind {
        Ok,
        Unreachable, // nothing listens: the request was not sent
        Timeout,     // sent, no answer yet: it may still be carried out
        Broken,      // the connection dropped before a full answer
        Malformed,   // an answer that isn't JSON-RPC
        Refused,     // the daemon answered with an error
    };
    Kind kind = Unreachable;
    QString message; // for Refused and Malformed; untrusted text
    QJsonObject result;

    bool ok() const { return kind == Ok; }
    // True when the request may have taken effect although there is no answer.
    bool uncertain() const { return kind == Timeout || kind == Broken || kind == Malformed; }
};

class RpcClient : public QObject {
    Q_OBJECT

public:
    using Handler = std::function<void(const RpcReply &)>;
    using QObject::QObject;

    void setSocketPath(const QString &path) { m_socketPath = path; }
    QString socketPath() const { return m_socketPath; }

    // The handler is called exactly once, never from inside call(), and not at
    // all if the client is destroyed first.
    void call(const QString &method, const QJsonObject &params, int timeoutMs, Handler handler);

    // Larger answers than this are treated as malformed.
    static constexpr qsizetype maxReplyBytes = 64 * 1024 * 1024;

private:
    friend class RpcCall;

    QString m_socketPath;
    QByteArray m_sessionId;
    qint64 m_nextId = 1;
};
