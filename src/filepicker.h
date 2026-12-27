// The file dialog the window asks for, behind an interface so a test can stand
// in for it.
#pragma once

#include <QObject>
#include <QUrl>

class FilePicker : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    virtual void openTorrent() = 0;
    // For one of Echo's folders.
    virtual void openFolder() { emit failed({}); }

signals:
    // Once for each file chosen.
    void selected(const QUrl &url);
    void folderSelected(const QUrl &url);
    void failed(const QString &message);
};
