#include "pending.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "engine.h"
#include "safefile.h"

namespace PendingList {
namespace {

constexpr qint64 kLimit = 512 * 1024 * 1024;

QString file(const QString &configDir) {
    return configDir + "/pending.json";
}

bool parse(const QString &configDir, QList<Entry> *entries) {
    QByteArray data;
    if (!SafeFile::read(file(configDir), kLimit, &data))
        return !QFile::exists(file(configDir));
    const QJsonDocument document = QJsonDocument::fromJson(data);
    if (!document.isArray())
        return false;
    for (const QJsonValue &value : document.array()) {
        const QJsonObject stored = value.toObject();
        Entry entry;
        entry.hash = stored.value("hash").toString();
        entry.name = stored.value("name").toString();
        entry.error = stored.value("error").toString();
        const QString magnet = stored.value("magnet").toString();
        const QString metainfo = stored.value("metainfo").toString();
        // Only what Echo itself would have sent: never a path or an address
        // for the daemon to fetch.
        if (Engine::isMagnet(magnet))
            entry.params = {{"filename", magnet}};
        else if (!metainfo.isEmpty())
            entry.params = {{"metainfo", metainfo}};
        else
            continue;
        *entries << entry;
    }
    return true;
}

std::shared_ptr<void> lock(const QString &path, int operation) {
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        return {};
    int result;
    while ((result = ::flock(fd, operation)) != 0 && errno == EINTR) {
    }
    if (result != 0) {
        ::close(fd);
        return {};
    }
    // Not a null pointer, which would read as not held.
    return std::shared_ptr<void>(new int(fd), [](void *held) {
        ::close(*static_cast<int *>(held));
        delete static_cast<int *>(held);
    });
}

} // namespace

QString Entry::id() const {
    if (!hash.isEmpty())
        return hash;
    return params.value("filename").toString() + params.value("metainfo").toString();
}

QList<Entry> read(const QString &configDir) {
    QList<Entry> entries;
    parse(configDir, &entries); // replaced atomically, so no lock
    return entries;
}

void setAside(const QString &configDir) {
    QList<Entry> entries;
    if (!parse(configDir, &entries))
        QFile::rename(file(configDir), file(configDir) + ".broken");
}

bool update(const QString &configDir, const std::function<void(QList<Entry> &)> &change) {
    QDir().mkpath(configDir);
    const auto held = lock(configDir + "/pending.lock", LOCK_EX);
    if (!held)
        return false;
    setAside(configDir); // rather than written over
    QList<Entry> entries;
    parse(configDir, &entries);
    change(entries);
    if (entries.isEmpty())
        return !QFile::exists(file(configDir)) || QFile::remove(file(configDir));
    QJsonArray list;
    for (const Entry &entry : std::as_const(entries)) {
        QJsonObject stored{{"hash", entry.hash}, {"name", entry.name}};
        if (entry.params.contains("filename"))
            stored.insert("magnet", entry.params.value("filename"));
        else
            stored.insert("metainfo", entry.params.value("metainfo"));
        if (!entry.error.isEmpty())
            stored.insert("error", entry.error);
        list << stored;
    }
    const QByteArray json = QJsonDocument(list).toJson(QJsonDocument::Compact);
    QSaveFile out(file(configDir));
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly))
        return false;
    out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    return out.write(json) == json.size() && out.commit();
}

bool waiting(const QString &configDir) {
    for (const Entry &entry : read(configDir))
        if (entry.error.isEmpty())
            return true;
    return false;
}

std::shared_ptr<void> claim(const QString &configDir) {
    QDir().mkpath(configDir);
    return lock(configDir + "/pending.send.lock", LOCK_EX | LOCK_NB);
}

} // namespace PendingList
