#include "rpcclient.h"

#include <QJsonDocument>
#include <QLocalSocket>
#include <QTimer>

#include <unistd.h>

#include "safefile.h"

// One request and its answer; deletes itself once it has reported.
class RpcCall : public QObject {
public:
    RpcCall(RpcClient *client, const QString &method, const QJsonObject &params, int timeoutMs,
            RpcClient::Handler handler)
        : QObject(client), m_client(client), m_handler(std::move(handler)), m_id(client->m_nextId++) {
        QJsonObject request{{"jsonrpc", "2.0"}, {"id", m_id}, {"method", method}};
        if (!params.isEmpty())
            request.insert("params", params);
        m_body = QJsonDocument(request).toJson(QJsonDocument::Compact);
        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, [this] {
            finish(m_sent ? RpcReply::Timeout : RpcReply::Unreachable);
        });
        m_timer.start(timeoutMs);
        // Queued, so a failure to connect can't call back into the caller.
        QMetaObject::invokeMethod(this, [this] { send(); }, Qt::QueuedConnection);
    }

private:
    void send() {
        if (m_done)
            return;
        if (m_socket) {
            m_socket->disconnect(this);
            m_socket->abort();
            m_socket->deleteLater();
        }
        m_buffer.clear();
        m_sent = false;
        m_socket = new QLocalSocket(this);
        connect(m_socket, &QLocalSocket::connected, this, [this] {
            QByteArray request = "POST /transmission/rpc HTTP/1.1\r\n"
                                 "Host: localhost\r\n"
                                 "Connection: close\r\n"
                                 "Content-Type: application/json\r\n"
                                 "X-Transmission-Session-Id: " + m_client->m_sessionId + "\r\n"
                                 "Content-Length: " + QByteArray::number(m_body.size()) + "\r\n\r\n";
            m_sent = true;
            m_socket->write(request + m_body);
        });
        connect(m_socket, &QLocalSocket::readyRead, this, [this] { read(false); });
        connect(m_socket, &QLocalSocket::disconnected, this, [this] { read(true); });
        connect(m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError error) {
            // The daemon closing after its answer is not an error.
            if (error == QLocalSocket::PeerClosedError)
                return;
            finish(m_sent ? RpcReply::Broken : RpcReply::Unreachable);
        });
        if (m_client->m_socketPath.isEmpty())
            return finish(RpcReply::Unreachable);
        // The socket is in a folder the engine writes: a link planted there is
        // not followed to some other service's.
        QString through;
        const int held = SafeFile::openSocket(m_client->m_socketPath, &through);
        if (held < 0)
            return finish(RpcReply::Unreachable);
        m_socket->connectToServer(through);
        ::close(held);
    }

    // Reports once the whole answer is in; closed says no more will come.
    void read(bool closed) {
        if (m_done)
            return;
        m_buffer += m_socket->readAll();
        if (m_buffer.size() > RpcClient::maxReplyBytes)
            return finish(RpcReply::Malformed, "The answer is too large");
        const qsizetype end = m_buffer.indexOf("\r\n\r\n");
        if (end < 0) {
            if (closed)
                finish(RpcReply::Broken);
            return;
        }
        const QList<QByteArray> lines = m_buffer.left(end).split('\n');
        const QList<QByteArray> status = lines.value(0).simplified().split(' ');
        const int code = status.size() > 1 ? status[1].toInt() : 0;
        qint64 length = -1;
        QByteArray sessionId;
        for (const QByteArray &line : lines) {
            const qsizetype colon = line.indexOf(':');
            if (colon < 0)
                continue;
            const QByteArray name = line.left(colon).trimmed().toLower();
            const QByteArray value = line.mid(colon + 1).trimmed();
            if (name == "content-length")
                length = value.toLongLong();
            else if (name == "x-transmission-session-id")
                sessionId = value;
        }
        if (code == 409) {
            // The daemon did nothing with the request, so it is safe to resend.
            if (sessionId.isEmpty() || sessionId.size() > 128 || m_retried)
                return finish(RpcReply::Malformed, "The session handshake failed");
            m_client->m_sessionId = sessionId;
            m_retried = true;
            QMetaObject::invokeMethod(this, [this] { send(); }, Qt::QueuedConnection);
            m_socket->disconnect(this);
            return;
        }
        const qsizetype have = m_buffer.size() - end - 4;
        if (length < 0 && !closed)
            return;
        if (length >= 0 && have < length) {
            if (closed)
                finish(RpcReply::Broken);
            return;
        }
        if (code != 200)
            return finish(RpcReply::Malformed, QString("HTTP %1").arg(code));
        parse(m_buffer.mid(end + 4, length < 0 ? have : length));
    }

    void parse(const QByteArray &body) {
        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(body, &error);
        const QJsonObject reply = document.object();
        if (error.error != QJsonParseError::NoError || reply.value("jsonrpc").toString() != "2.0"
            || reply.value("id").toInteger(-1) != m_id)
            return finish(RpcReply::Malformed, "Not a JSON-RPC answer");
        if (reply.contains("error")) {
            const QJsonObject problem = reply.value("error").toObject();
            QString text = problem.value("data").toObject().value("error_string").toString();
            if (text.isEmpty())
                text = problem.value("message").toString();
            return finish(RpcReply::Refused, text.left(300));
        }
        // Methods with nothing to say may answer with an empty result.
        if (!reply.contains("result"))
            return finish(RpcReply::Malformed, "No result");
        finish(RpcReply::Ok, {}, reply.value("result").toObject());
    }

    void finish(RpcReply::Kind kind, const QString &message = {}, const QJsonObject &result = {}) {
        if (m_done)
            return;
        m_done = true;
        m_timer.stop();
        if (m_socket) {
            m_socket->disconnect(this);
            m_socket->abort();
        }
        deleteLater();
        const RpcClient::Handler handler = std::move(m_handler);
        handler({kind, message, result});
    }

    RpcClient *m_client;
    RpcClient::Handler m_handler;
    qint64 m_id;
    QByteArray m_body;
    QByteArray m_buffer;
    QLocalSocket *m_socket = nullptr;
    QTimer m_timer;
    bool m_sent = false;
    bool m_retried = false;
    bool m_done = false;
};

void RpcClient::call(const QString &method, const QJsonObject &params, int timeoutMs, Handler handler) {
    new RpcCall(this, method, params, timeoutMs, std::move(handler));
}
