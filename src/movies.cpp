#include "movies.h"

#include "backend.h"
#include "movienames.h"
#include "torrents.h"

Movies::Movies(Backend *backend, Engine *engine, Torrents *torrents, QObject *parent)
    : QObject(parent), m_backend(backend), m_engine(engine), m_torrents(torrents) {
    connect(backend, &Backend::movieMoved, this,
            [this](const QString &hash, bool ok, const QString &targetPath, const QString &message) {
                m_movingHash.clear();
                emit movingChanged();
                if (ok)
                    emit moved(hash, targetPath);
                else
                    emit moveFailed(hash, message);
            });
    connect(backend, &Backend::movieSuggestionChanged, this, &Movies::suggestionChanged);
    connect(backend, &Backend::renamesChanged, this, [this](const QList<RenameData> &renames, bool automatic) {
        m_renames = renames;
        m_auto = automatic;
        emit renamesChanged();
    });
}

namespace {

QVariantMap asMap(const RenameData &r) {
    return {{"hash", r.hash},     {"state", r.state},   {"from", r.from},     {"to", r.to},
            {"reason", r.reason}, {"single", r.single}, {"manual", r.manual}, {"dismissed", r.dismissed}};
}

} // namespace

QVariantMap Movies::note() const {
    const RenameData *newest = nullptr;
    for (const RenameData &r : m_renames)
        if (!r.dismissed && (r.state == "renamed" || r.state == "offer") && (!newest || r.at > newest->at))
            newest = &r;
    return newest ? asMap(*newest) : QVariantMap();
}

QVariantMap Movies::renameInfo(const QString &hash) const {
    for (const RenameData &r : m_renames)
        if (r.hash == hash)
            return asMap(r);
    return {};
}

void Movies::setAutoRename(bool on) {
    if (on != m_auto)
        m_backend->setAutoRename(on);
}

void Movies::rename(const QString &hash, const QString &name) {
    if (!validFolderName(name))
        return m_engine->report("rename", false, tr("That folder name can't be used"));
    m_backend->renameTorrent(hash, name.trimmed());
}

void Movies::undoRename(const QString &hash) {
    m_backend->undoRename(hash);
}

void Movies::dismissRename(const QString &hash) {
    m_backend->dismissRename(hash);
}


bool Movies::validFolderName(const QString &name) {
    return MovieNames::validFolderName(name.trimmed());
}

QVariantMap Movies::suggest(const QString &hash, const QString &folderName) const {
    const QString found = m_torrents->get(hash).value("hash").toString();
    if (found.isEmpty())
        return {};
    const MovieSuggestion s = m_backend->suggestMovie(found, folderName);
    return {{"folderName", s.folderName}, {"targetPath", s.targetPath}, {"exists", s.exists}, {"note", s.note}};
}

void Movies::fail(const QString &hash, const QString &message) {
    m_engine->report("move", false, message);
    emit moveFailed(hash, message);
}

void Movies::move(const QString &hash, const QString &folderName) {
    const QString found = m_torrents->get(hash).value("hash").toString();
    if (found.isEmpty())
        return fail(hash, tr("That torrent isn't in the list"));
    if (!validFolderName(folderName))
        return fail(hash, tr("That folder name can't be used"));
    if (!m_movingHash.isEmpty())
        return fail(hash, tr("A move is already running"));
    m_movingHash = found;
    emit movingChanged();
    m_backend->moveMovie(found, folderName.trimmed());
}
