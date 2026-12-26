// Runs work that may block (anything touching a drive that can freeze) on a
// thread of its own, and hands the result back on the calling thread.
#pragma once

#include <QCoreApplication>
#include <QPointer>
#include <QThreadPool>
#include <utility>

namespace OffThread {

// Never destroyed: a thread stuck on a frozen drive must not hold up exit.
inline QThreadPool *pool() {
    static QThreadPool *const threads = [] {
        auto *created = new QThreadPool;
        // Room for several stuck jobs without holding up the quick ones.
        created->setMaxThreadCount(16);
        return created;
    }();
    return threads;
}

inline QObject *relay() {
    static QObject *const object = new QObject;
    return object;
}

// done(result) is skipped if context is gone by then. Call from the main thread.
template <class Work, class Done>
void run(QObject *context, Work work, Done done) {
    QObject *const target = relay();
    QPointer<QObject> guard(context);
    pool()->start([target, guard, work = std::move(work), done = std::move(done)]() mutable {
        auto result = work();
        QMetaObject::invokeMethod(
            target,
            [guard, done = std::move(done), result = std::move(result)]() mutable {
                if (guard)
                    done(std::move(result));
            },
            Qt::QueuedConnection);
    });
}

} // namespace OffThread
