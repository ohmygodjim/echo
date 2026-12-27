// Values that must never reach the root side as they are. The app refuses them
// (contract_tests.cpp); the root helper must refuse them again on its own
// (its tests use the same lists).
#pragma once

#include <QStringList>

inline QStringList hostileInterfaceNames() {
    return {"", ".", "..", "-x", "--interface", "wg 0", "wg0;id", "wg0\nwg1", "wg0\n", "../wg0", "a/b",
            "$(id)", "`id`", "wg0'", "wg0\"", "wg0|x", "wg0&", "abcdefghijklmnop", "wg0*", "ünet",
            QString("wg0") + QChar(0)};
}

inline QStringList hostileFolders() {
    return {"", "/", "relative", "./x", "/a/../etc", "/a/./b", "/a//b", "/a/", "/home/demo/.ssh", "/.hidden",
            "/a/.config/b", "/a\nb", "/a\tb", QString("/a") + QChar(0), QString("/a") + QChar(0x202e) + "b",
            "/" + QString(5000, 'a')};
}
