#include "torrents.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>

#include "backend.h"
#include "instance.h"
#include "offthread.h"

namespace {

QVariantMap toRow(const TorrentData &t) {
    return {{"hash", t.hash},           {"name", t.name},
            {"state", torrentStateName(t.state)},
            {"progress", t.progress},   {"sizeBytes", t.sizeBytes},
            {"doneBytes", t.doneBytes}, {"downRate", t.downRate},
            {"upRate", t.upRate},       {"eta", t.eta},
            {"errorText", t.errorText}, {"folder", t.folder},
            {"finished", t.finished},   {"peers", t.peers},
            {"magnet", t.magnet},       {"pending", t.pending},
            {"filed", t.filed},       {"video", t.video},
            {"preparedBytes", t.preparedBytes},
            {"prepareTotal", t.prepareTotal},
            {"prepareRate", t.prepareRate},
            {"prepareEta", t.prepareEta},
            {"prepareAhead", t.prepareAhead}};
}

} // namespace

Torrents::Torrents(Backend *backend, Engine *engine, QObject *parent)
    : RowModel({"hash", "name", "state", "progress", "sizeBytes", "doneBytes", "downRate", "upRate", "eta",
                "errorText", "folder", "finished", "peers", "magnet", "pending", "filed", "video",
                "preparedBytes", "prepareTotal", "prepareRate", "prepareEta", "prepareAhead"},
               parent),
      m_backend(backend), m_engine(engine) {
    connect(backend, &Backend::torrentsChanged, this, [this](const QList<TorrentData> &torrents) {
        QList<QVariantMap> rows;
        for (const TorrentData &torrent : torrents)
            rows << toRow(torrent);
        apply(rows);
    });
}

QVariantMap Torrents::get(const QString &hash) const {
    return at(rowOf(hash.toLower()));
}

QString Torrents::known(const QString &action, const QString &hash) {
    const QString found = get(hash).value("hash").toString();
    if (found.isEmpty())
        m_engine->report(action, false, tr("That torrent isn't in the list"));
    return found;
}

void Torrents::pause(const QString &hash) {
    if (const QString found = known("pause", hash); !found.isEmpty())
        m_backend->pause(found);
}

void Torrents::resume(const QString &hash) {
    if (const QString found = known("resume", hash); !found.isEmpty())
        m_backend->resume(found);
}

void Torrents::verify(const QString &hash) {
    if (const QString found = known("verify", hash); !found.isEmpty())
        m_backend->verify(found);
}

void Torrents::remove(const QString &hash, bool trashFiles) {
    if (const QString found = known("remove", hash); !found.isEmpty())
        m_backend->remove(found, trashFiles);
}

// Looking at a folder can hang on a frozen drive, and so can opening it, so the
// first happens off this thread and the second in a process of its own.
void Torrents::openFolder(const QString &hash) {
    const QString found = known("openFolder", hash);
    if (found.isEmpty())
        return;
    const QString folder = get(hash).value("folder").toString();
    if (!QDir::isAbsolutePath(folder))
        return m_engine->report("openFolder", false, tr("The folder isn't there: %1").arg(folder));
    auto answered = std::make_shared<bool>(false);
    QTimer::singleShot(5000, this, [this, folder, answered] {
        if (!std::exchange(*answered, true))
            m_engine->report("openFolder", false, tr("The drive isn't answering: %1").arg(folder));
    });
    const auto check = m_backend->folderCheck(found);
    OffThread::run(this, [folder, check] {
        return std::make_pair(QFileInfo(folder).isDir(), !check || check(folder));
    }, [this, folder, answered](const std::pair<bool, bool> &found) {
        if (std::exchange(*answered, true))
            return;
        if (!found.second)
            m_engine->report("openFolder", false, tr("The folder is outside Echo's folders: %1").arg(folder));
        else if (!found.first)
            m_engine->report("openFolder", false, tr("The folder isn't there: %1").arg(folder));
        else if (!QProcess::startDetached("xdg-open", {folder}))
            m_engine->report("openFolder", false, tr("Couldn't open %1").arg(folder));
        else
            m_engine->report("openFolder", true, tr("Opened %1").arg(folder));
    });
}

QString Torrents::magnet(const QString &hash) const {
    return get(hash).value("magnet").toString();
}

TorrentFilter::TorrentFilter(QObject *parent) : QSortFilterProxyModel(parent) {
    connect(this, &QAbstractItemModel::rowsInserted, this, &TorrentFilter::countChanged);
    connect(this, &QAbstractItemModel::rowsRemoved, this, &TorrentFilter::countChanged);
    connect(this, &QAbstractItemModel::modelReset, this, &TorrentFilter::countChanged);
    connect(this, &QAbstractItemModel::layoutChanged, this, &TorrentFilter::countChanged);
    if (Instance<Torrents>::ptr)
        setSourceModel(Instance<Torrents>::ptr);
}

void TorrentFilter::setFilter(Filter filter) {
    if (filter == m_filter)
        return;
    beginFilterChange();
    m_filter = filter;
    endFilterChange(Direction::Rows);
    emit filterChanged();
}

void TorrentFilter::setSearch(const QString &search) {
    if (search == m_search)
        return;
    beginFilterChange();
    m_search = search;
    endFilterChange(Direction::Rows);
    emit searchChanged();
}

bool TorrentFilter::isActive(const QString &state, qint64 downRate, qint64 upRate) {
    return downRate > 0 || upRate > 0 || state == "checking" || state == "preparing";
}

bool TorrentFilter::filterAcceptsRow(int row, const QModelIndex &parent) const {
    const auto *torrents = qobject_cast<const RowModel *>(sourceModel());
    if (!torrents || parent.isValid())
        return false;
    const QVariantMap &torrent = torrents->row(row);
    if (!torrent.value("name").toString().contains(m_search.trimmed(), Qt::CaseInsensitive))
        return false;
    const QString state = torrent.value("state").toString();
    switch (m_filter) {
    case All: break;
    case Active:
        return isActive(state, torrent.value("downRate").toLongLong(), torrent.value("upRate").toLongLong());
    // One whose space is being made is on its way there: not to vanish from
    // the list it was just in.
    case Downloading: return state == "downloading" || state == "preparing";
    case Seeding: return state == "seeding";
    case Paused: return state == "paused";
    }
    return true;
}
