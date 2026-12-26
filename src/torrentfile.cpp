#include "torrentfile.h"

#include <QCryptographicHash>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

namespace {

qsizetype skipFrom(const QByteArray &data, qsizetype i, int depth) {
    if (i < 0 || i >= data.size() || depth > 64)
        return -1;
    const char c = data[i];
    if (c == 'i') {
        const qsizetype end = data.indexOf('e', i);
        return end < 0 ? -1 : end + 1;
    }
    if (c == 'l' || c == 'd') {
        ++i;
        while (i < data.size() && data[i] != 'e') {
            i = skipFrom(data, i, depth + 1);
            if (i < 0)
                return -1;
        }
        return i < data.size() ? i + 1 : -1;
    }
    const qsizetype colon = data.indexOf(':', i);
    bool ok = false;
    const qlonglong length = colon < 0 ? -1 : data.mid(i, colon - i).toLongLong(&ok);
    if (!ok || length < 0 || length > data.size() - colon - 1)
        return -1;
    return colon + 1 + length;
}

QByteArray base32(const QByteArray &text) {
    QByteArray bytes;
    quint64 bits = 0;
    int count = 0;
    for (const char c : text.toUpper()) {
        const int value = c >= 'A' && c <= 'Z' ? c - 'A' : c >= '2' && c <= '7' ? c - '2' + 26 : -1;
        if (value < 0)
            return {};
        bits = (bits << 5) | quint64(value);
        count += 5;
        if (count >= 8) {
            count -= 8;
            bytes += char((bits >> count) & 0xff);
        }
    }
    return bytes;
}

} // namespace

namespace TorrentFile {

qsizetype skip(const QByteArray &data, qsizetype i) {
    return skipFrom(data, i, 0);
}

QString hashOfMagnet(const QString &magnet) {
    const QUrlQuery query{QUrl(magnet)};
    for (const QString &xt : query.allQueryItemValues("xt")) {
        if (!xt.startsWith("urn:btih:", Qt::CaseInsensitive))
            continue;
        const QString hash = xt.mid(9);
        static const QRegularExpression hex("^[0-9a-fA-F]{40}$");
        if (hex.match(hash).hasMatch())
            return hash.toLower();
        if (hash.size() == 32)
            return QString::fromLatin1(base32(hash.toLatin1()).toHex());
    }
    return {};
}

QString hashOfMetainfo(const QByteArray &metainfo) {
    if (!metainfo.startsWith('d'))
        return {};
    for (qsizetype i = 1; i >= 0 && i < metainfo.size() && metainfo[i] != 'e';) {
        const qsizetype value = skip(metainfo, i);
        const qsizetype next = skip(metainfo, value);
        if (value < 0 || next < 0)
            break;
        if (metainfo.mid(i, value - i) == "4:info")
            return QString::fromLatin1(
                QCryptographicHash::hash(metainfo.mid(value, next - value), QCryptographicHash::Sha1).toHex());
        i = next;
    }
    return {};
}

} // namespace TorrentFile
