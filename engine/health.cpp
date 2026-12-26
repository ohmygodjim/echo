#include "health.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>

namespace EngineHealth {

QString binary() {
    const QString override = qEnvironmentVariable("ECHO_APP_ENGINE");
    if (!override.isEmpty())
        return override;
    const QDir here(QCoreApplication::applicationDirPath());
    for (const char *place : {"../lib/echo-torrent/echo-torrent-engine", "engine/echo-torrent-engine"}) {
        const QString path = QDir::cleanPath(here.filePath(place));
        if (QFileInfo(path).isExecutable())
            return path;
    }
    return {};
}

Result check(const QString &binary) {
    if (binary.isEmpty() || !QFileInfo(binary).isExecutable())
        return {State::Missing, {}};
    QProcess process;
    // The loader's messages in the words matched below.
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("LC_ALL", "C");
    process.setProcessEnvironment(environment);
    // Without -g the daemon looks in ~/.config/transmission-daemon, even to say
    // its version; Echo's engine looks at nothing of an installed Transmission.
    process.start(binary, {"-g", "/nonexistent", "--version"});
    if (!process.waitForStarted(5000))
        return {State::Broken, process.errorString()};
    if (!process.waitForFinished(10000)) {
        process.kill();
        process.waitForFinished(1000);
        return {State::Broken, {}};
    }
    if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
        return {};
    const QString said = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
    // "error while loading shared libraries: libssl.so.3: cannot open ..." or
    // "/usr/lib/libcrypto.so.3: version `OPENSSL_3.9' not found (required by ...)"
    // or "symbol lookup error: ...: undefined symbol: ..."
    static const QRegularExpression missing("error while loading shared libraries: ([^:\\s]+)");
    static const QRegularExpression older("([^/\\s:]+\\.so[^:\\s]*): version [`']");
    static const QRegularExpression symbol("symbol lookup error: .*undefined symbol: ([^,\\s]+)");
    for (const QRegularExpression *pattern : {&missing, &older, &symbol}) {
        const auto match = pattern->match(said);
        if (match.hasMatch())
            return {State::NeedsRebuild, match.captured(1)};
    }
    return {State::Broken, said.section('\n', 0, 0)};
}

} // namespace EngineHealth
