// What was opened and the engine hasn't taken yet: configDir/pending.json,
// shared by the window and the helper (keeper.h). Every change is made under a
// file lock, and only one process at a time may send or forget what is there.
#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>
#include <memory>

namespace PendingList {

struct Entry {
    QString hash;       // empty when the link has none
    QString name;
    QJsonObject params; // for torrent_add: a magnet link or a .torrent's contents
    QString error;      // why the engine refused it: not sent again
    // What tells two entries apart.
    QString id() const;
};

QList<Entry> read(const QString &configDir);
// setAside: an unreadable file is renamed out of the way.
bool update(const QString &configDir, const std::function<void(QList<Entry> &)> &change);
void setAside(const QString &configDir);
// Whether there is anything to send.
bool waiting(const QString &configDir);
// Held by whoever is sending or forgetting. Null if another process has it.
std::shared_ptr<void> claim(const QString &configDir);

} // namespace PendingList
