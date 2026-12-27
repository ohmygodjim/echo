// The command line. It is read before any GUI starts, so everything but opening
// the window works without a display.
#pragma once

#include <QJsonObject>
#include <QStringList>
#include <QTextStream>

class Session;

struct Command {
    enum Kind { Gui, Status, Pause, Resume, PauseAll, ResumeAll, Eject, EngineCheck, SelfTest, Prepare, Help, Version, Invalid };
    Kind kind = Gui;
    QString hash;        // for Pause and Resume
    QStringList targets; // magnet links and absolute .torrent paths, for Gui
    QString error;       // for Invalid
};

// The arguments after the program name. Relative paths are resolved against
// directory, since a running instance they are handed to has its own.
Command parseCommandLine(const QStringList &arguments, const QString &directory);
QString usage();
QJsonObject statusJson(const Session &session);
// Runs any command but Gui and returns the exit code.
int runCommand(const Command &command, Session &session, QTextStream &out, QTextStream &err,
               int timeoutMs = 10000);
