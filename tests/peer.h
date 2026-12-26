// A seeder and a leecher small enough to run inside a test. The daemon refuses
// loopback addresses from a tracker but accepts them when they connect to it,
// so this peer dials in.
#pragma once

#include <QCryptographicHash>
#include <QHostAddress>
#include <QTcpSocket>
#include <QTimer>
#include <QtEndian>

// A .torrent made by hand: one file, or a folder of them.
struct MadeTorrent {
    static constexpr int pieceLength = 16384;
    static constexpr int blockLength = 16384;

    QString name;
    QByteArray info;    // the bencoded info dictionary
    QByteArray content; // every file end to end

    static QByteArray text(const QByteArray &value) {
        return QByteArray::number(value.size()) + ":" + value;
    }
    // files: relative path and contents. One file named after the torrent makes
    // a single-file torrent.
    static MadeTorrent make(const QString &name, const QList<std::pair<QString, QByteArray>> &files) {
        MadeTorrent t;
        t.name = name;
        for (const auto &file : files)
            t.content += file.second;
        QByteArray hashes;
        for (qsizetype at = 0; at < t.content.size(); at += pieceLength)
            hashes += QCryptographicHash::hash(t.content.mid(at, pieceLength), QCryptographicHash::Sha1);
        t.info = "d";
        if (files.size() == 1 && files.first().first == name) {
            t.info += "6:lengthi" + QByteArray::number(t.content.size()) + "e";
        } else {
            t.info += "5:filesl";
            for (const auto &file : files) {
                t.info += "d6:lengthi" + QByteArray::number(file.second.size()) + "e4:pathl";
                for (const QString &part : file.first.split('/'))
                    t.info += text(part.toUtf8());
                t.info += "ee";
            }
            t.info += "e";
        }
        t.info += "4:name" + text(name.toUtf8()) + "12:piece lengthi" + QByteArray::number(pieceLength)
            + "e6:pieces" + text(hashes) + "e";
        return t;
    }
    QByteArray file() const { return "d4:info" + info + "e"; }
    QByteArray rawHash() const { return QCryptographicHash::hash(info, QCryptographicHash::Sha1); }
    QString hash() const { return QString::fromLatin1(rawHash().toHex()); }
    QString magnet() const { return "magnet:?xt=urn:btih:" + hash() + "&dn=" + name; }
};

// Connects to the daemon for one torrent. Seeds what it is asked for, or, as a
// leecher, fetches the first block and keeps it in got.
class Peer : public QObject {
public:
    QByteArray got;

    Peer(const MadeTorrent &torrent, int port, bool leech = false)
        : m_torrent(torrent), m_port(port), m_leech(leech) {
        // The daemon may not have the torrent running yet, or drop us: dial again.
        m_redial.setInterval(700);
        connect(&m_redial, &QTimer::timeout, this, [this] {
            if (m_socket.state() == QAbstractSocket::UnconnectedState)
                dial();
        });
        connect(&m_socket, &QTcpSocket::connected, this, [this] { greet(); });
        connect(&m_socket, &QTcpSocket::readyRead, this, [this] { read(); });
        m_redial.start();
        dial();
    }
    ~Peer() override {
        m_socket.disconnect(this);
        m_socket.abort();
    }

private:
    void dial() {
        m_buffer.clear();
        m_greeted = false;
        m_socket.connectToHost(QHostAddress::LocalHost, m_port);
    }

    void greet() {
        QByteArray reserved(8, 0);
        reserved[5] = 0x10; // the extension protocol, for metadata
        static int count = 0;
        m_socket.write(QByteArray(1, 19) + "BitTorrent protocol" + reserved + m_torrent.rawHash()
                       + QString("-DT0000-%1").arg(++count, 12, 10, QChar('0')).toLatin1());
    }

    void send(int id, const QByteArray &payload = {}) {
        QByteArray message(4, 0);
        qToBigEndian<quint32>(quint32(payload.size() + 1), message.data());
        m_socket.write(message + char(id) + payload);
    }

    static QByteArray number(quint32 value) {
        QByteArray bytes(4, 0);
        qToBigEndian<quint32>(value, bytes.data());
        return bytes;
    }

    void read() {
        m_buffer += m_socket.readAll();
        if (!m_greeted) {
            if (m_buffer.size() < 68)
                return;
            m_buffer.remove(0, 68);
            m_greeted = true;
            send(20, QByteArray(1, 0) + "d1:md11:ut_metadatai1ee13:metadata_sizei"
                     + QByteArray::number(m_torrent.info.size()) + "ee");
            if (m_leech) {
                send(2); // interested
            } else {
                const int pieces = int((m_torrent.content.size() + MadeTorrent::pieceLength - 1)
                                       / MadeTorrent::pieceLength);
                QByteArray bits((pieces + 7) / 8, 0);
                for (int i = 0; i < pieces; ++i)
                    bits[i / 8] = char(bits[i / 8] | (0x80 >> (i % 8)));
                send(5, bits);
                send(1); // unchoke
            }
        }
        while (m_buffer.size() >= 4) {
            const quint32 length = qFromBigEndian<quint32>(m_buffer.constData());
            if (m_buffer.size() < qsizetype(length) + 4)
                return;
            const QByteArray message = m_buffer.mid(4, length);
            m_buffer.remove(0, length + 4);
            if (!message.isEmpty())
                handle(message[0], message.mid(1));
        }
    }

    void handle(int id, const QByteArray &payload) {
        if (id == 1 && m_leech) { // unchoked: ask for the first block
            const quint32 length = quint32(std::min<qsizetype>(MadeTorrent::blockLength, m_torrent.content.size()));
            send(6, number(0) + number(0) + number(length));
        } else if (id == 2 && !m_leech) {
            send(1);
        } else if (id == 6 && !m_leech && payload.size() == 12) {
            const quint32 index = qFromBigEndian<quint32>(payload.constData());
            const quint32 begin = qFromBigEndian<quint32>(payload.constData() + 4);
            const quint32 length = qFromBigEndian<quint32>(payload.constData() + 8);
            send(7, payload.left(8) + m_torrent.content.mid(qsizetype(index) * MadeTorrent::pieceLength + begin, length));
        } else if (id == 7 && m_leech && payload.size() > 8) {
            got = payload.mid(8);
        } else if (id == 20 && !payload.isEmpty()) {
            extended(payload[0], payload.mid(1));
        }
    }

    static int integerAfter(const QByteArray &dictionary, const QByteArray &key) {
        const qsizetype at = dictionary.indexOf(key);
        if (at < 0)
            return -1;
        const qsizetype start = at + key.size() + 1;
        return dictionary.mid(start, dictionary.indexOf('e', start) - start).toInt();
    }

    void extended(int id, const QByteArray &payload) {
        if (id == 0) {
            m_theirMetadata = integerAfter(payload, "11:ut_metadata");
        } else if (id == 1 && integerAfter(payload, "8:msg_type") == 0 && m_theirMetadata > 0) {
            const int piece = integerAfter(payload, "5:piece");
            send(20, QByteArray(1, char(m_theirMetadata)) + "d8:msg_typei1e5:piecei" + QByteArray::number(piece)
                     + "e10:total_sizei" + QByteArray::number(m_torrent.info.size()) + "ee"
                     + m_torrent.info.mid(qsizetype(piece) * 16384, 16384));
        }
    }

    MadeTorrent m_torrent;
    int m_port;
    bool m_leech;
    bool m_greeted = false;
    int m_theirMetadata = -1;
    QByteArray m_buffer;
    QTcpSocket m_socket;
    QTimer m_redial;
};
