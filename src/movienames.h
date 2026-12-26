// Film folder names:
//   Title (yyyy) (2160p) (DV)     Dolby Vision
//   Title (yyyy) (2160p) (HDR)    HDR10, HDR10+ or HLG
//   Title (yyyy) (1080p)          SDR
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace MovieNames {

// One folder name an exFAT drive accepts: no separators or forbidden
// characters, not "." or "..", no trailing dot or space.
bool validFolderName(const QString &name);
struct Parsed {
    QString title;     // tidied, without the year; empty when nothing is left
    int year = 0;      // 0 when the name has none that can be trusted
    bool range = false; // "1999-2003": several films
};
// A release name taken apart. A year in brackets wins; else the last one
// before the technical tags, between 1900 and next year.
Parsed parse(const QString &releaseName, int thisYear);
// "Title (year)" from a release name, or the tidied name when it has no year.
// A name already in Echo's form loses only its tags.
QString title(const QString &torrentName);
// "(2160p) (DV)" and the like; empty when the size is unknown.
QString tags(int width, int height, const QString &colorTransfer, bool dolbyVision);
// The same from ffprobe's JSON.
QString tagsFromProbe(const QByteArray &json);
struct Video {
    bool ok = false;
    QString tags;
    double seconds = 0;
};
// Runs ffprobe on a file, which may be anything: shut in by sandbox (bwrap)
// with no network and nothing of the user's but that file to read, and limits
// on memory and time. Without the sandbox nothing is run, and ok is false.
// Blocks: call it off the GUI thread.
inline const QString kSandbox = "/usr/bin/bwrap";
Video inspect(const QString &file, const QString &sandbox = kSandbox);
QString probe(const QString &file); // the tags alone
bool isVideo(const QString &fileName);
// The entry of names equal to name but for letter case, or empty.
QString collision(const QStringList &names, const QString &name);

} // namespace MovieNames
