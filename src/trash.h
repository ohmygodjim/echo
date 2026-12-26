// Moving a torrent's files to the system trash. Nothing of the user's is ever
// deleted: if the trash can't be used, the files stay where they are.
#pragma once

#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <functional>

class Trash {
    Q_DECLARE_TR_FUNCTIONS(Trash)

public:
    using Mover = std::function<bool(const QString &path, QString *pathInTrash)>;

    struct Result {
        bool ok = false;
        QString message; // why not, translated
    };

    // Moves one file or folder to the trash, if the folder it is in is really
    // inside roots. The move is made from a handle on that folder, so a folder
    // on the way swapped for a link meanwhile redirects nothing. A mover (a
    // test's) takes a path instead, and fails if something else arrives.
    static bool move(const QString &path, const QStringList &roots, const Mover &mover, QString *pathInTrash);

    // files are the torrent's, relative to directory; name is its top file or
    // folder. A folder holding nothing else goes whole, otherwise the
    // torrent's files go one by one and the rest stay. A failure part way puts
    // back what had already gone. With expectData, finding none of the files is
    // a failure. Blocks: call it off the GUI thread.
    static Result files(const QString &directory, const QString &name, const QStringList &files,
                        const Mover &mover = {}, bool expectData = false, const QStringList &roots = {});

    // A relative path that stays below its directory.
    static bool safeRelative(const QString &path);
};
