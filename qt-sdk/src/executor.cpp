#include <logos/qt/executor.hpp>

#include <QCoreApplication>
#include <QMetaObject>
#include <QThread>

#include <memory>

namespace logos::qt {

QtMainExecutor::QtMainExecutor(QObject* target) noexcept
    : target_(target != nullptr ? target : QCoreApplication::instance()) {}

QtMainExecutor::~QtMainExecutor() {
    close();
}

bool QtMainExecutor::post(::logos::sdk::Closure fn) noexcept {
    if (!fn || closed_.load(std::memory_order_acquire)) {
        return false;
    }
    QObject* dst = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (closed_.load(std::memory_order_acquire)) return false;
        dst = target_.data();
        if (dst == nullptr) dst = QCoreApplication::instance();
    }
    if (dst == nullptr) {
        return false;
    }

    // Wrap move-only Closure in a shared_ptr because QMetaObject::invokeMethod requires
    // copyable functors on some Qt 6 builds.
    auto box = std::make_shared<::logos::sdk::Closure>(std::move(fn));
    const bool ok = QMetaObject::invokeMethod(
        dst,
        [box = std::move(box)]() mutable {
            if (box && *box) {
                (*box)();
            }
        },
        Qt::QueuedConnection);
    return ok;
}

bool QtMainExecutor::runs_on_this_thread() const noexcept {
    QObject* dst = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        dst = target_.data();
        if (dst == nullptr) dst = QCoreApplication::instance();
    }
    if (dst == nullptr) return false;
    return QThread::currentThread() == dst->thread();
}

void QtMainExecutor::close() noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    closed_.store(true, std::memory_order_release);
    target_.clear();
}

}  // namespace logos::qt
