#include <QAbstractItemModelTester>
#include <QTemporaryDir>
#include <QtTest>

#include "fixtures.h"

class ModelTests : public QObject {
    Q_OBJECT

private slots:
    void rolesAreTheContract() {
        Fake fake;
        const QList<QByteArray> names = fake->torrents.roleNames().values();
        for (const char *role : {"hash", "name", "state", "progress", "sizeBytes", "doneBytes", "downRate", "upRate",
                                 "eta", "errorText", "folder", "finished", "peers"})
            QVERIFY2(names.contains(role), role);
        QCOMPARE(fake->torrents.count(), 8);
    }

    void refreshesNeverResetAndKeepRows() {
        Fake fake;
        QAbstractItemModelTester tester(&fake->torrents, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy resets(&fake->torrents, &QAbstractItemModel::modelReset);
        QSignalSpy removed(&fake->torrents, &QAbstractItemModel::rowsRemoved);
        QSignalSpy inserted(&fake->torrents, &QAbstractItemModel::rowsInserted);
        QSignalSpy changed(&fake->torrents, &QAbstractItemModel::dataChanged);
        const QString hash = fake.hashIn("downloading");
        const QPersistentModelIndex index = fake->torrents.index(fake->torrents.rowOf(hash));
        const qint64 before = fake->torrents.get(hash).value("doneBytes").toLongLong();

        for (int i = 0; i < 5; ++i)
            fake.backend->tick();

        QCOMPARE(resets.size(), 0);
        QCOMPARE(removed.size(), 0);
        QCOMPARE(inserted.size(), 0);
        QVERIFY(changed.size() > 0);
        QVERIFY(index.isValid());
        QVERIFY(fake->torrents.get(hash).value("doneBytes").toLongLong() > before);
        // Only the roles that moved are announced.
        const auto roles = changed.first().at(2).value<QList<int>>();
        QVERIFY(!roles.contains(fake->torrents.roleFor("name")));
        QVERIFY(roles.contains(fake->torrents.roleFor("downRate")));
    }

    void rowsComeAndGoOneAtATime() {
        Fake fake;
        QAbstractItemModelTester tester(&fake->torrents, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy resets(&fake->torrents, &QAbstractItemModel::modelReset);
        QSignalSpy count(&fake->torrents, &RowModel::countChanged);
        const QPersistentModelIndex last = fake->torrents.index(7);

        fake->torrents.remove(fake->torrents.row(2).value("hash").toString(), false);
        QCOMPARE(fake->torrents.count(), 7);
        QCOMPARE(last.row(), 6);

        fake->engine.addMagnet("magnet:?xt=urn:btih:" + QString(40, 'A') + "&dn=Alpine+extra");
        QCOMPARE(fake->torrents.count(), 8);
        QCOMPARE(fake->torrents.get(QString(40, 'a')).value("state").toString(), QString("downloading"));
        QCOMPARE(resets.size(), 0);
        QCOMPARE(count.size(), 2);
    }

    void filtersAndSearch() {
        Fake fake;
        TorrentFilter filter;
        QAbstractItemModelTester tester(&filter, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QCOMPARE(filter.count(), 8);
        filter.setFilter(TorrentFilter::Downloading);
        QCOMPARE(filter.count(), 2);
        filter.setFilter(TorrentFilter::Seeding);
        QCOMPARE(filter.count(), 2);
        filter.setFilter(TorrentFilter::Paused);
        QCOMPARE(filter.count(), 1);
        filter.setFilter(TorrentFilter::Active);
        QCOMPARE(filter.count(), 5); // two downloading, two seeding, one checking
        filter.setFilter(TorrentFilter::All);
        filter.setSearch("  DEBIAN ");
        QCOMPARE(filter.count(), 1);
        filter.setSearch("لينكس");
        QCOMPARE(filter.count(), 1);
        filter.setSearch("nothing like this");
        QCOMPARE(filter.count(), 0);
    }

    // One having its space made doesn't vanish from the list it was in.
    void keepsWhatIsBeingPreparedUnderDownloading() {
        Fake fake("filling");
        TorrentFilter filter;
        filter.setFilter(TorrentFilter::Downloading);
        QCOMPARE(filter.count(), 3);
    }

    void filtersFollowChanges() {
        Fake fake;
        TorrentFilter filter;
        filter.setFilter(TorrentFilter::Paused);
        QSignalSpy count(&filter, &TorrentFilter::countChanged);
        fake->torrents.pause(fake.hashIn("downloading"));
        QCOMPARE(filter.count(), 2);
        fake->engine.pauseAll();
        QCOMPARE(filter.count(), 8);
        fake->engine.resumeAll();
        QCOMPARE(filter.count(), 0);
        QVERIFY(count.size() > 0);
    }

    void everyActionReportsOnce() {
        Fake fake;
        QSignalSpy result(&fake->engine, &Engine::actionFinished);
        const QString hash = fake.hashIn("downloading");
        const auto once = [&](bool ok) {
            const bool good = result.size() == 1 && result.first().at(1).toBool() == ok
                && !result.first().at(2).toString().isEmpty();
            result.clear();
            return good;
        };
        fake->torrents.pause(hash);
        QVERIFY(once(true));
        fake->torrents.resume(hash.toUpper());
        QVERIFY(once(true));
        fake->torrents.verify(hash);
        QVERIFY(once(true));
        fake->torrents.pause("feed");
        QVERIFY(once(false));
        fake->torrents.openFolder(hash);
        QTRY_COMPARE(result.size(), 1); // looked at off this thread
        QVERIFY(once(false)); // the invented folder isn't there
        fake->engine.addMagnet("https://example.org/");
        QVERIFY(once(false));
        fake->engine.addFile(QUrl::fromLocalFile("/nonexistent/x.torrent"));
        QVERIFY(once(false));
        fake->engine.setAltSpeed(true);
        QVERIFY(once(true));
        QVERIFY(fake->engine.altSpeed());
        QVERIFY(fake->torrents.magnet(hash).startsWith("magnet:?xt=urn:btih:" + hash));
        QCOMPARE(fake->torrents.magnet("feed"), QString());
    }

    void addsFilesAndRefusesTwice() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("Void Linux.torrent"), "x"));
        Fake fake("empty");
        QSignalSpy result(&fake->engine, &Engine::actionFinished);
        fake->engine.addFile(QUrl::fromLocalFile(dir.filePath("Void Linux.torrent")));
        fake->engine.addFile(QUrl::fromLocalFile(dir.filePath("Void Linux.torrent")));
        QCOMPARE(fake->torrents.count(), 1);
        QCOMPARE(result.size(), 2);
        QVERIFY(result.at(0).at(1).toBool());
        QVERIFY(!result.at(1).at(1).toBool());
    }

    void whatIsOpenedWaitsForTheEngine() {
        Fake fake("empty", false);
        fake->open({"magnet:?xt=urn:btih:" + QString(40, 'b') + "&dn=Gentoo"});
        QCOMPARE(fake->torrents.count(), 0);
        fake->start();
        QCOMPARE(fake->torrents.count(), 1);
    }

    void detailsFollowTheHash() {
        Fake fake;
        const QString hash = fake.hashIn("downloading");
        QAbstractItemModelTester files(fake->details.files(), QAbstractItemModelTester::FailureReportingMode::QtTest);
        fake->details.setHash(hash);
        QCOMPARE(fake->details.info().value("hash").toString(), hash);
        QCOMPARE(fake->details.files()->count(), 3);
        QVERIFY(fake->details.peers()->count() > 0);
        QVERIFY(fake->details.options().contains("sequential"));

        QSignalSpy resets(fake->details.files(), &QAbstractItemModel::modelReset);
        QSignalSpy removed(fake->details.files(), &QAbstractItemModel::rowsRemoved);
        fake.backend->tick();
        fake->details.setFileWanted(1, false);
        QVERIFY(!fake->details.files()->at(1).value("wanted").toBool());
        fake->details.setFilePriority(1, 9);
        QCOMPARE(fake->details.files()->at(1).value("priority").toInt(), 1);
        fake->details.setOption("sequential", true);
        QVERIFY(fake->details.options().value("sequential").toBool());
        QCOMPARE(resets.size(), 0);
        QCOMPARE(removed.size(), 0);

        fake->torrents.remove(hash, true);
        QCOMPARE(fake->details.files()->count(), 0);
        QVERIFY(fake->details.info().isEmpty());
        fake->details.setHash({});
        QCOMPARE(fake->details.peers()->count(), 0);
    }

    void moviesSuggestAndMove() {
        Fake fake;
        QString hash;
        for (int i = 0; i < fake->torrents.count(); ++i)
            if (fake->torrents.row(i).value("name").toString().startsWith("The.Paper"))
                hash = fake->torrents.row(i).value("hash").toString();
        const QVariantMap suggestion = fake->movies.suggest(hash);
        QCOMPARE(suggestion.value("folderName").toString(), QString("The Paper Lighthouse (2019)"));
        QVERIFY(suggestion.value("targetPath").toString().endsWith("/The Paper Lighthouse (2019)"));
        QVERIFY(!suggestion.value("exists").toBool());

        QSignalSpy failed(&fake->movies, &Movies::moveFailed);
        fake->movies.move(hash, "../escape");
        fake->movies.move(hash, "..");
        QCOMPARE(failed.size(), 2);

        QSignalSpy moved(&fake->movies, &Movies::moved);
        fake->movies.move(hash, "The Paper Lighthouse (2019)");
        QCOMPARE(fake->movies.movingHash(), hash);
        QTRY_COMPARE(moved.size(), 1);
        QCOMPARE(fake->movies.movingHash(), QString());
        QVERIFY(fake->movies.suggest(hash).value("exists").toBool());
        fake->movies.move(hash, "The Paper Lighthouse (2019)");
        QTRY_COMPARE(failed.size(), 3);
    }

    void vpnConnectsOnlyWhenAsked() {
        Fake fake("vpn-down");
        QVERIFY(!fake->vpn.connected());
        QCOMPARE(fake->engine.downRate(), 0);
        fake.backend->tick();
        QVERIFY(!fake->vpn.connected());
        fake->vpn.connectVpn();
        QVERIFY(fake->vpn.connecting());
        QTRY_VERIFY(fake->vpn.connected());
        QVERIFY(fake->engine.downRate() > 0);
    }

    void stoppedEngineStarts() {
        Fake fake("engine-stopped");
        QCOMPARE(fake->engine.state(), Engine::Stopped);
        fake->engine.startEngine();
        QCOMPARE(fake->engine.state(), Engine::Starting);
        QTRY_COMPARE(fake->engine.state(), Engine::Ready);
        QCOMPARE(fake->torrents.count(), 8);
    }
};

QTEST_GUILESS_MAIN(ModelTests)
#include "model_tests.moc"
