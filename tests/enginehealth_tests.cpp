// Saying why the engine can't run: stand-in binaries that fail as the loader
// does when a library is gone.
#include <QtTest>

#include "health.h"

class EngineHealthTests : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_dir;

    QString script(const QString &name, const QByteArray &body) {
        QFile file(m_dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly))
            return {};
        file.write("#!/bin/sh\n" + body + "\n");
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        return file.fileName();
    }

private slots:
    void states_data() {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<int>("state");
        QTest::addColumn<QString>("detail");
        using EngineHealth::State;
        QTest::newRow("works") << QByteArray("echo 'transmission-daemon 4.1.5' >&2") << int(State::Ok) << "";
        QTest::newRow("library gone")
            << QByteArray("echo \"x: error while loading shared libraries: libssl.so.9: cannot open shared object "
                          "file: No such file or directory\" >&2; exit 127")
            << int(State::NeedsRebuild) << "libssl.so.9";
        QTest::newRow("library too old")
            << QByteArray("echo \"x: /usr/lib/libcrypto.so.4: version \\`OPENSSL_4.9' not found (required by x)\" >&2; "
                          "exit 1")
            << int(State::NeedsRebuild) << "libcrypto.so.4";
        QTest::newRow("symbol gone")
            << QByteArray("echo 'x: symbol lookup error: x: undefined symbol: curl_new_thing' >&2; exit 127")
            << int(State::NeedsRebuild) << "curl_new_thing";
        QTest::newRow("fails otherwise") << QByteArray("echo 'no such option' >&2; exit 2") << int(State::Broken)
                                         << "no such option";
    }

    void states() {
        QFETCH(QByteArray, body);
        QFETCH(int, state);
        QFETCH(QString, detail);
        const auto result = EngineHealth::check(script(QTest::currentDataTag(), body));
        QCOMPARE(int(result.state), state);
        QCOMPARE(result.detail, detail);
    }

    void nothingThere() {
        QCOMPARE(EngineHealth::check({}).state, EngineHealth::State::Missing);
        QCOMPARE(EngineHealth::check(m_dir.filePath("absent")).state, EngineHealth::State::Missing);
    }

    void neverFromPath() {
        script("echo-torrent-engine", "exit 0");
        qputenv("PATH", m_dir.path().toUtf8() + ":" + qgetenv("PATH"));
        qunsetenv("ECHO_APP_ENGINE");
        QVERIFY(!EngineHealth::binary().startsWith(m_dir.path()));
        qputenv("ECHO_APP_ENGINE", "/somewhere/else");
        QCOMPARE(EngineHealth::binary(), QString("/somewhere/else"));
        qunsetenv("ECHO_APP_ENGINE");
    }
};

QTEST_GUILESS_MAIN(EngineHealthTests)
#include "enginehealth_tests.moc"
