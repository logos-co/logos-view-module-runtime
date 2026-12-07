// logos/qt/executor.hpp — `QtMainExecutor : public logos::sdk::Executor` marshaling posted
// completions onto a Qt QObject's thread via `QMetaObject::invokeMethod(..., Qt::QueuedConnection)`.
#ifndef LOGOS_QT_EXECUTOR_HPP
#define LOGOS_QT_EXECUTOR_HPP

#include <logos/sdk/executor.hpp>

#include <QObject>
#include <QPointer>

#include <atomic>
#include <mutex>

namespace logos::qt {

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
#endif

class QtMainExecutor final : public ::logos::sdk::Executor {
public:
    explicit QtMainExecutor(QObject* target = nullptr) noexcept;
    QtMainExecutor(const QtMainExecutor&) = delete;
    QtMainExecutor& operator=(const QtMainExecutor&) = delete;
    ~QtMainExecutor() override;

    // Posts `fn` via `Qt::QueuedConnection` onto `target`'s thread (never inline).
    // Returns false and drops `fn` on the calling thread if closed or `target` is gone (G440).
    bool post(::logos::sdk::Closure fn) noexcept override;

    bool runs_on_this_thread() const noexcept override;

    // Marks the executor closed so subsequent posts are refused immediately. Idempotent.
    void close() noexcept;

private:
    QPointer<QObject> target_;
    std::atomic<bool> closed_{false};
    mutable std::mutex mu_;
};

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

}  // namespace logos::qt

#endif  // LOGOS_QT_EXECUTOR_HPP
