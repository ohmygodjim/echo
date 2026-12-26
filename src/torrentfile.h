// The info hash of a magnet link or a .torrent file, so that after a request
// that got no answer the list can be read for it.
#pragma once

#include <QByteArray>
#include <QString>

namespace TorrentFile {

// The position after the bencoded value starting at i, or -1.
qsizetype skip(const QByteArray &data, qsizetype i);

// Lowercase hex; empty when the link has no v1 hash.
QString hashOfMagnet(const QString &magnet);
// Lowercase hex SHA-1 of the info dictionary; empty if it isn't a torrent.
QString hashOfMetainfo(const QByteArray &metainfo);

} // namespace TorrentFile
