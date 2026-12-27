#include "held.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include "drive.h"
#include "prepare.h"
#include "probe.h"
#include "safefile.h"
#include "torrentfile.h"

namespace Held {
namespace {

// A value of the dictionary at the top of a resume file: where it starts and
// ends, or {-1, -1}.
std::pair<qsizetype, qsizetype> find(const QByteArray &data, const QByteArray &key) {
    const QByteArray wanted = QByteArray::number(key.size()) + ':' + key;
    for (qsizetype i = 1; data.startsWith('d') && i < data.size() && data[i] != 'e';) {
        const qsizetype value = TorrentFile::skip(data, i);
        const qsizetype next = TorrentFile::skip(data, value);
        if (value < 0 || next < 0)
            break;
        if (data.mid(i, value - i) == wanted)
            return {value, next};
        i = next;
    }
    return {-1, -1};
}

QByteArray text(const QByteArray &data, const QByteArray &key) {
    const auto [from, to] = find(data, key);
    const qsizetype colon = from < 0 ? -1 : data.indexOf(':', from);
    return colon < 0 || colon >= to ? QByteArray() : data.mid(colon + 1, to - colon - 1);
}

bool write(const QString &path, const QByteArray &data) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

} // namespace

QString listFile(const QString &engineDir) {
    return engineDir + "/held-for-drive.json";
}

bool hold(const RpcOptions &options) {
    const Prepare::State state = Prepare::Store(options.configDir).read();
    QHash<QString, QString> checked;
    // The mount point a folder needs and doesn't have, or nothing.
    // Where the unit binds folders in one by one, the drive itself isn't to be
    // seen: the folder bound from it tells instead.
    QStringList bound;
    if (QFile list(options.allowedFile); options.foldersBound && list.open(QIODevice::ReadOnly))
        for (const QJsonValue &root : QJsonDocument::fromJson(list.read(1 << 20)).object().value("writable").toArray())
            bound << root.toString();
    const auto away = [&](const QString &folder) {
        QString mount;
        for (const QString &known : {options.downloadMount, options.moviesMount})
            if (!known.isEmpty() && (folder == known || folder.startsWith(known + "/")))
                mount = known;
        if (mount.isEmpty())
            mount = Probe::requiredMount(folder);
        if (mount.isEmpty())
            return QString();
        if (!checked.contains(mount)) {
            QString seen = mount;
            for (const QString &root : std::as_const(bound))
                if (folder == root || folder.startsWith(root + "/"))
                    seen = root;
            const Drive::Mount drive = Drive::at(seen, options.mountTable);
            const QString uuid = state.known.value(mount);
            checked.insert(mount, drive.usable && (uuid.isEmpty() || uuid == drive.uuid) ? QString() : mount);
        }
        return checked.value(mount);
    };

    QHash<QString, QStringList> held;
    bool whole = true;
    const QString resumeDir = options.engineDir + "/resume";
    const auto pause = [&](const QString &hash, const QString &mount, const QByteArray &data) {
        if (!write(resumeDir + "/" + hash + ".resume", data))
            whole = false;
        held[mount] << hash;
    };

    static const QRegularExpression name("^([0-9a-f]{40})\\.(torrent|magnet)$");
    const QString defaultMount = away(options.downloadDir);
    for (const QString &entry : QDir(options.engineDir + "/torrents").entryList(QDir::Files)) {
        const QRegularExpressionMatch match = name.match(entry);
        if (!match.hasMatch())
            continue;
        const QString hash = match.captured(1);
        QFile file(resumeDir + "/" + hash + ".resume");
        if (!file.exists()) {
            // Added just before a crash: it would start, in the download folder.
            if (!defaultMount.isEmpty()) {
                QDir().mkpath(resumeDir);
                pause(hash, defaultMount, "d6:pausedi1ee");
            }
            continue;
        }
        QByteArray data;
        if (!SafeFile::read(file.fileName(), 1 << 26, &data)) {
            whole = whole && defaultMount.isEmpty();
            continue;
        }
        QString folder = QString::fromUtf8(text(data, "destination"));
        const QString mount = away(folder.isEmpty() ? options.downloadDir : folder);
        if (mount.isEmpty())
            continue;
        const auto [from, to] = find(data, "paused");
        if (from >= 0 && data.mid(from, to - from) != "i0e")
            continue; // paused already, by you or by an earlier start
        if (from >= 0)
            data.replace(from, to - from, "i1e");
        else if (data.endsWith('e'))
            data.insert(data.size() - 1, "6:pausedi1e");
        pause(hash, mount, data);
    }
    if (held.isEmpty())
        return whole;

    // Kept with what an earlier start listed and the helper hasn't taken yet.
    QJsonObject all;
    QByteArray listed;
    if (SafeFile::read(listFile(options.engineDir), 1 << 22, &listed))
        all = QJsonDocument::fromJson(listed).object();
    for (auto it = held.constBegin(); it != held.constEnd(); ++it) {
        QJsonArray hashes = all.value(it.key()).toArray();
        for (const QString &hash : it.value())
            if (!hashes.contains(hash))
                hashes << hash;
        all.insert(it.key(), hashes);
    }
    return write(listFile(options.engineDir), QJsonDocument(all).toJson()) && whole;
}

QString driveToEject(const RpcOptions &options) {
    const QString mount = options.downloadMount.isEmpty() ? options.moviesMount : options.downloadMount;
    return !mount.isEmpty() && Drive::at(mount, options.mountTable).usable ? mount : QString();
}

qint64 askEject(const RpcOptions &options) {
    const QString mount = driveToEject(options);
    if (mount.isEmpty())
        return 0;
    const qint64 id = QDateTime::currentMSecsSinceEpoch();
    Prepare::Store(options.configDir).update([&](Prepare::State &state) {
        state.eject = {id, "asked", QFileInfo(mount).fileName(), {}, id / 1000};
    });
    return id;
}

} // namespace Held
