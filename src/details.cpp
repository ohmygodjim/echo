#include "details.h"

#include "backend.h"

Details::Details(Backend *backend, Engine *engine, QObject *parent)
    : QObject(parent), m_backend(backend), m_engine(engine) {
    connect(backend, &Backend::detailsChanged, this, &Details::update);
}

void Details::setHash(const QString &hash) {
    const QString wanted = hash.toLower();
    if (wanted == m_hash)
        return;
    m_hash = wanted;
    // Never show the last torrent's files under the new one's name.
    clear();
    emit hashChanged();
    m_backend->selectDetails(m_hash);
}

void Details::clear() {
    m_files.apply({});
    m_peers.apply({});
    if (!m_info.isEmpty()) {
        m_info.clear();
        emit infoChanged();
    }
    if (!m_options.isEmpty()) {
        m_options.clear();
        emit optionsChanged();
    }
}

void Details::update(const DetailsData &details) {
    // A late answer about a torrent no longer selected is dropped.
    if (details.hash != m_hash) {
        if (details.hash.isEmpty())
            clear();
        return;
    }
    QList<QVariantMap> files;
    for (const FileData &f : details.files)
        files << QVariantMap{{"fileIndex", f.index}, {"name", f.name},     {"size", f.size},
                             {"progress", f.progress}, {"wanted", f.wanted}, {"priority", f.priority}};
    m_files.apply(files);
    QList<QVariantMap> peers;
    for (const PeerData &p : details.peers)
        peers << QVariantMap{{"address", p.address},
                             {"client", p.client},
                             {"progress", p.progress},
                             {"downRate", p.downRate},
                             {"upRate", p.upRate}};
    m_peers.apply(peers);
    if (details.info != m_info) {
        m_info = details.info;
        emit infoChanged();
    }
    if (details.options != m_options) {
        m_options = details.options;
        emit optionsChanged();
    }
}

bool Details::hasFile(int fileIndex) {
    if (m_files.rowOf(fileIndex) >= 0)
        return true;
    m_engine->report("file", false, tr("That file isn't in the torrent"));
    return false;
}

void Details::setFileWanted(int fileIndex, bool wanted) {
    if (hasFile(fileIndex))
        m_backend->setFileWanted(m_hash, fileIndex, wanted);
}

void Details::setFilePriority(int fileIndex, int priority) {
    if (hasFile(fileIndex))
        m_backend->setFilePriority(m_hash, fileIndex, qBound(-1, priority, 1));
}

void Details::setOption(const QString &key, const QVariant &value) {
    if (m_options.contains(key))
        m_backend->setOption(m_hash, key, value);
    else
        m_engine->report("option", false, tr("There is no such option: %1").arg(key));
}
