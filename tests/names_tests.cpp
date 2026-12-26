// What is taken for a film and what it is called (names.h, movienames.h).
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <sys/stat.h>

#include "fixtures.h"
#include "movienames.h"
#include "names.h"

namespace {

using Files = QList<std::pair<QString, qint64>>; // inside the folder, in MB

QString verdict(const QString &torrent, const Files &inside) {
    QList<Names::File> files;
    for (const auto &[path, mb] : inside)
        files << Names::File{torrent + "/" + path, mb << 20};
    if (files.isEmpty())
        files << Names::File{torrent, qint64(8000) << 20};
    const Names::Judgement j = Names::judge(torrent, files, 2026);
    if (j.kind == Names::Judgement::Film)
        return j.title;
    if (j.kind == Names::Judgement::Doubt)
        return "offer " + j.reason + ": " + j.title;
    return "leave";
}

const Files film{{"movie.mkv", 8000}};

} // namespace

class NamesTests : public QObject {
    Q_OBJECT

private slots:
    void judgesRealNames_data() {
        QTest::addColumn<QString>("torrent");
        QTest::addColumn<Files>("files");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char *torrent, const Files &files, const char *expected) {
            QTest::newRow(torrent) << QString::fromUtf8(torrent) << files << QString::fromUtf8(expected);
        };
        const auto folder = [&](const char *torrent, const char *expected) { row(torrent, film, expected); };
        const auto single = [&](const char *torrent, const char *expected) { row(torrent, {}, expected); };

        folder("Sintel.2026.2160p.UHD.BluRay.DV.x265-GROUP", "Sintel (2026)");
        folder("Charade.1963.1080p.WEBRip.x264-RARBG", "Charade (1963)");
        single("1917.2019.1080p.BluRay.mkv", "1917 (2019)");
        folder("2012.2009.720p.BrRip.x264", "2012 (2009)");
        folder("Blade.Runner.2049.2017.2160p", "Blade Runner 2049 (2017)");
        folder("2001.A.Space.Odyssey.1968.REMASTERED.1080p", "2001 A Space Odyssey (1968)");
        folder("Wonder Woman 1984 (2020) [1080p]", "Wonder Woman 1984 (2020)");
        folder("1922.2017.1080p.NF.WEB-DL", "1922 (2017)");
        folder("1941.1979.DVDRip.XviD", "1941 (1979)");
        folder("Class.of.1999.1990.BluRay", "Class of 1999 (1990)");
        folder("Nosferatu 1922 (2024)", "Nosferatu 1922 (2024)");
        folder("Dune.Part.Two.2024.2160p.WEB-DL.DDP5.1.Atmos", "Dune Part Two (2024)");
        folder("Harry Potter and the Deathly Hallows Part 1 (2010)", "Harry Potter and the Deathly Hallows Part 1 (2010)");
        folder("Amélie.2001.FRENCH.1080p", "Amélie (2001)");
        folder("Le Fabuleux Destin d'Amélie Poulain (2001)", "Le Fabuleux Destin d'Amélie Poulain (2001)");
        folder("千と千尋の神隠し (2001) [1080p]", "千と千尋の神隠し (2001)");
        folder("Das.Boot.1981.Directors.Cut.1080p", "Das Boot (1981)");
        folder("Crouching Tiger, Hidden Dragon (2000)", "Crouching Tiger, Hidden Dragon (2000)");
        folder("Spider-Man.No.Way.Home.2021.1080p", "Spider-Man No Way Home (2021)");
        folder("WALL-E.2008", "WALL-E (2008)");
        folder("Mission: Impossible (1996)", "Mission - Impossible (1996)");
        folder("[YTS.MX] Heat (1995)", "Heat (1995)");
        folder("www.Torrenting.com - Heat.1995.1080p", "Heat (1995)");
        folder("[REC] (2007)", "[REC] (2007)");
        folder("[REC] 2 (2009)", "[REC] 2 (2009)");
        folder("The_Thing_1982_1080p", "The Thing (1982)");
        single("Se7en.1995.REMUX.mkv", "Se7en (1995)");
        folder("L.A.Confidential.1997", "L A Confidential (1997)");
        folder("Season of the Witch (2011)", "Season of the Witch (2011)");
        folder("The.Web.2009.1080p", "The Web (2009)");
        folder("Star Wars Episode IV A New Hope (1977)", "Star Wars Episode IV A New Hope (1977)");
        folder("Sintel (2026) (2160p) (DV)", "Sintel (2026)");
        folder("Trailer Camp The Movie (2006)", "Trailer Camp The Movie (2006)");
        row("Film.With.Sample.2019.1080p", {{"film.mkv", 8000}, {"Sample/sample.mkv", 60}}, "Film With Sample (2019)");
        row("Film With Extra (2019)", {{"film.mkv", 8000}, {"Featurettes/making.mkv", 1800}},
            "Film With Extra (2019)");
        row("Film With Subs (2019)", {{"film.mkv", 8000}, {"film.en.srt", 1}, {"poster.jpg", 1}, {"info.nfo", 1}},
            "Film With Subs (2019)");

        folder("The Collection (2012)", "offer collection: The Collection (2012)");
        folder("The.Trilogy.2019.1080p", "offer collection: The Trilogy (2019)");
        folder("Wonder.Woman.1984.1080p.WEB-DL", "offer noyear: Wonder Woman 1984");
        single("Death Race 2000.mkv", "offer noyear: Death Race 2000");
        folder("Summer.of.1984.720p", "offer noyear: Summer of 1984");
        folder("Death.Race.2000.1975.1080p", "Death Race 2000 (1975)");
        folder("Some.Film.1080p", "offer noyear: Some Film");
        folder("Blade.Runner.2049.1080p", "offer noyear: Blade Runner 2049");
        folder("2012.1080p.BluRay", "offer noyear: 2012");
        single("1917.mkv", "offer noyear: 1917");
        folder("Film From Later (2031)", "offer noyear: Film From Later (2031)");
        row("Disc Film (2010)", {{"BDMV/STREAM/00000.m2ts", 30000}, {"BDMV/STREAM/00001.m2ts", 8000}},
            "offer disc: Disc Film (2010)");
        row("Old Disc (1999)", {{"VIDEO_TS/VTS_01_1.VOB", 1000}, {"VIDEO_TS/VTS_01_2.VOB", 1000}},
            "offer disc: Old Disc (1999)");
        row("Much Extra (2019)", {{"film.mkv", 8000}, {"a.mkv", 1500}, {"b.mkv", 1500}, {"c.mkv", 1500}},
            "offer videos: Much Extra (2019)");
        folder("Star.Wars.Episode.1.The.Phantom.Menace.1999",
               "offer episode: Star Wars Episode 1 The Phantom Menace (1999)");

        folder("Show.S01E01.1080p", "leave");
        folder("Show.S01.1080p.WEB", "leave");
        folder("Show.2019.S2E3", "leave");
        single("Show.1x02.HDTV.mkv", "leave");
        folder("Show Season 2 (2019)", "leave");
        folder("Show.Complete.Series.2008", "leave");
        folder("Chernobyl.2019.Miniseries.1080p", "leave");
        folder("Show.E01-E08.2020", "leave");
        row("Show (2019)", {{"one.mkv", 900}, {"two.mkv", 950}, {"three.mkv", 920}}, "leave");
        row("Looks Like A Film (2019)", {{"Show.S01E01.mkv", 900}}, "leave");

        folder("The.Lord.of.the.Rings.Trilogy.2001-2003", "leave");
        row("Alien Anthology (1979)", {{"one.mkv", 8000}, {"two.mkv", 7000}}, "leave");
        row("James.Bond.Collection.1080p", {{"one.mkv", 8000}, {"two.mkv", 7000}}, "leave");
        folder("Toy Story 1995-2019", "leave");
        row("Two Films (2001)", {{"first.mkv", 8000}, {"second.mkv", 7000}}, "leave");
        row("Split Film (2000)", {{"film.CD1.avi", 700}, {"film.CD2.avi", 700}}, "leave");

        single("Film.2019.iso", "leave");
        single("ubuntu-26.04-desktop-amd64.iso", "leave");
        single("Arch Linux 2026.12.01 x86_64.iso", "leave");
        row("Some.App.2024.x64", {{"setup.exe", 800}, {"intro.mp4", 40}}, "leave");
        row("Some Game (2023)", {{"game.bin", 9000}, {"game.cue", 1}, {"trailer.mp4", 50}}, "leave");
        row("Editor 2025", {{"Editor.dmg", 400}, {"guide.mp4", 90}}, "leave");

        row("Artist - Album (1999) [FLAC]", {{"01.flac", 40}, {"02.flac", 40}}, "leave");
        row("Original Soundtrack 2010", {{"01.mp3", 9}, {"video.mp4", 3}}, "leave");
        row("Author - A Book (2015)", {{"book.epub", 3}}, "leave");
        row("Concert (2019)", {{"concert.mkv", 4000}, {"audio.flac", 3000}}, "leave");
        row("Papers (2020)", {{"a.pdf", 3}, {"b.pdf", 3}}, "leave");
        folder("   ", "leave");
    }

    void judgesRealNames() {
        QFETCH(QString, torrent);
        QFETCH(Files, files);
        QFETCH(QString, expected);
        QCOMPARE(verdict(torrent, files), expected);
        // Whatever is proposed is a name an exFAT drive takes, in either form.
        const QString said = verdict(torrent, files);
        if (said != "leave")
            QVERIFY(MovieNames::validFolderName(said.mid(said.indexOf(": ") < 0 ? 0 : said.indexOf(": ") + 2)));
    }

    void capitalisesOnlyNamesWithNoCapitals_data() {
        QTest::addColumn<QString>("release");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char *release, const char *expected) {
            QTest::newRow(release) << QString::fromUtf8(release) << QString::fromUtf8(expected);
        };
        row("night-of-the-living-dead_1968", "Night of the Living Dead (1968)");
        row("night_of_the_living_dead_1968", "Night of the Living Dead (1968)");
        row("night.of.the.living.dead.1968.480p", "Night of the Living Dead (1968)");
        row("night-of-the-living-dead.1968", "Night of the Living Dead (1968)");
        row("the_thing (1982)", "The Thing (1982)");
        row("spider-man.2002", "Spider-Man (2002)");
        row("spider-man_2002", "Spider-Man (2002)");
        row("spider-man.no.way.home.2021", "Spider-Man No Way Home (2021)");
        row("x-men.2000", "X-Men (2000)");
        row("rocky.ii.1979", "Rocky II (1979)");
        row("what.we.are.looking.for.2010", "What We Are Looking For (2010)");
        row("amélie.2001", "Amélie (2001)");
        // Somebody's capitals: as they are.
        row("WALL-E.2008", "WALL-E (2008)");
        row("eXistenZ.1999", "eXistenZ (1999)");
        row("Spider-Man.2002", "Spider-Man (2002)");
        row("X-Men.2000", "X-Men (2000)");
        row("Night-of-the-Living-Dead.1968", "Night-of-the-Living-Dead (1968)");
        row("the.Thing.1982", "the Thing (1982)");
    }
    void capitalisesOnlyNamesWithNoCapitals() {
        QFETCH(QString, release);
        QFETCH(QString, expected);
        QCOMPARE(MovieNames::title(release), expected);
    }

    void refusesWhatCantBeSeen() {
        for (const char32_t c : {0x202eU, 0x202aU, 0x2066U, 0x2069U, 0x200eU, 0x200fU, 0x061cU, 0x0085U, 0x009bU,
                                 0x200bU, 0x2060U, 0xfeffU, 0x00adU, 0x2028U, 0xe0041U})
            QVERIFY2(!MovieNames::validFolderName("Film" + (c < 0x10000 ? QString(QChar(char16_t(c))) : QString::fromUcs4(&c, 1)) + "gpj (2001)"),
                     qPrintable(QString::number(c, 16)));
        QVERIFY(MovieNames::validFolderName(QString::fromUtf8("می\u200cخواهم (2001)")));
        QVERIFY(MovieNames::validFolderName(QString::fromUtf8("क्\u200dष (2001)")));
        QVERIFY(MovieNames::validFolderName(QString::fromUtf8("Amélie 🎬 (2001)")));
    }

    void hostileNamesStayInOneFolder() {
        for (const char *name : {"../../etc/passwd (2001)", "a/b (2001)", "..", "CON<>:\"|?* (2001)",
                                 "Evil\u202Egpj (2001)", "Line\nBreak (2001)"}) {
            const MovieNames::Parsed parsed = MovieNames::parse(QString::fromUtf8(name), 2026);
            const QString made = parsed.title.isEmpty()
                ? QString() : parsed.title + " (" + QString::number(parsed.year) + ")";
            QVERIFY2(made.isEmpty() || MovieNames::validFolderName(made), name);
            QVERIFY(!made.contains(QChar(0x202e)));
        }
    }

    // Anything may be in a file with a film's name.
    void probesOnlyTheFilmAndOnlyShutIn() {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg isn't here");
        // Only in CI, whose container may not allow namespaces: anywhere else a
        // bwrap that can't start fails below.
        if (qEnvironmentVariableIsSet("CI")
            && QProcess::execute(MovieNames::kSandbox, {"--unshare-all", "--ro-bind", "/", "/", "true"}) != 0)
            QSKIP("bwrap can't start in this CI container, so ffprobe can't be shut in");
        QTemporaryDir dir;
        const QString film = dir.filePath("film.mkv");
        QProcess ffmpeg;
        ffmpeg.start("ffmpeg", {"-v", "error", "-f", "lavfi", "-i", "color=c=black:s=1280x720:d=1", "-c:v", "libx264",
                                "-preset", "ultrafast", film});
        QVERIFY(ffmpeg.waitForFinished(60000) && ffmpeg.exitCode() == 0);
        QCOMPARE(MovieNames::inspect(film).tags, QString("(720p)"));

        // A script that names its neighbour: not read as one.
        for (const char *script : {"ffconcat version 1.0\nfile film.mkv\n",
                                   "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,\nfilm.mkv\n#EXT-X-ENDLIST\n"}) {
            QFile file(dir.filePath("script.mkv"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(script);
            file.close();
            QVERIFY(!MovieNames::inspect(file.fileName()).ok);
        }
        QVERIFY(QFile::link(film, dir.filePath("link.mkv")));
        QVERIFY(!MovieNames::inspect(dir.filePath("link.mkv")).ok);
        // No sandbox, or one that fails: nothing is run.
        QVERIFY(!MovieNames::inspect(film, "/nonexistent/bwrap").ok);
        QVERIFY(!MovieNames::inspect(film, "/usr/bin/false").ok);
    }

    // For tests/system/names.sh: a film on a real drive, from a unit like the
    // helper's.
    void probesTheFilmAskedFor() {
        const QString film = qEnvironmentVariable("ECHO_TEST_FILM");
        if (film.isEmpty())
            QSKIP("no film asked for");
        const MovieNames::Video seen = MovieNames::inspect(film);
        QVERIFY(seen.ok);
        QVERIFY(seen.seconds > 0);
    }

    void keepsItsStateAcrossReadsAndLocks() {
        QTemporaryDir dir;
        const Names::Store store(dir.path());
        QVERIFY(store.read().enabled);
        QVERIFY(store.update([](Names::State &s) {
            s.enabled = false;
            s.since = 5;
            s.torrents.insert("h", {"renamed", "/p", "a", "b", "", true, true, true, 7});
            s.journal = {"h", "/p", "a", "b", true, true, true};
        }));
        const Names::State s = store.read();
        QVERIFY(!s.enabled && s.since == 5 && s.torrents.value("h").manual && s.journal.restart && s.journal.undo);
        const auto held = Names::hold(dir.path(), false);
        QVERIFY(held);
        QVERIFY(!Names::hold(dir.path(), false));
        // A pipe in the file's place is neither waited on nor read.
        QVERIFY(QFile::remove(store.file()));
        QCOMPARE(::mkfifo(QFile::encodeName(store.file()).constData(), 0600), 0);
        QVERIFY(store.read().torrents.isEmpty());
    }
};

QTEST_GUILESS_MAIN(NamesTests)
#include "names_tests.moc"
