// The one object behind each QML singleton. C++ creates and owns it; the
// wrappers in qmlsingletons.h hand it to the QML engine.
#pragma once

template <class T>
struct Instance {
    static inline T *ptr = nullptr;
};
