#pragma once

// Work off the UI thread (was `catalog_ui::in_background`): `work` runs on
// Qt's thread pool, then `done` gets its result on `context`'s thread,
// unless `context` has gone by then.

#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QThreadPool>
#include <functional>
#include <memory>
#include <utility>

namespace ghostrun::app {

template<class T> void inBackground(QObject *context, std::function<T()> work, std::function<void(T)> done)
{
    QPointer<QObject> guard(context);
    QThreadPool::globalInstance()->start([guard, work = std::move(work), done = std::move(done)]() mutable {
        auto result = std::make_shared<T>(work());
        if (guard == nullptr) {
            return;
        }
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, result, done = std::move(done)] {
                if (guard != nullptr) {
                    done(std::move(*result));
                }
            },
            Qt::QueuedConnection);
    });
}

} // namespace ghostrun::app
