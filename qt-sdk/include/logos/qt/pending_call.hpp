// logos/qt/pending_call.hpp — Non-blocking async call handle returned to QML by DynamicReplica.
//
// Supports BOTH Basecamp QML idioms seamlessly:
//   1. `logos.watch(backend.someMethod(...), onOk, onErr, onProgress)`
//   2. `backend.someMethod(...).then(onOk, onErr)` (plus `.onProgress(fn)` and `.cancel()`)
//
// Stamps `(QPointer<QJSEngine>, generation)` on every JS callback so closing an app tab or
// hot-reloading QML cancels in-flight calls and guarantees zero dangling QJSValue invocations.
#ifndef LOGOS_QT_PENDING_CALL_HPP
#define LOGOS_QT_PENDING_CALL_HPP

#include <QJSEngine>
#include <QJSValue>
#include <QObject>
#include <QPointer>
#include <QVariant>
#include <QVariantMap>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace logos::qt {

class LogosPendingCall : public QObject {
    Q_OBJECT
    Q_PROPERTY(quint64 callId READ callId CONSTANT)
    Q_PROPERTY(bool finished READ isFinished NOTIFY finishedChanged)
    Q_PROPERTY(bool succeeded READ isSucceeded NOTIFY finishedChanged)

public:
    struct State {
        std::uint64_t call_id = 0;
        std::uint64_t generation = 0;
        std::shared_ptr<std::atomic<std::uint64_t>> live_generation;
        std::function<void()> cancel_fn;

        bool finished = false;
        bool succeeded = false;
        QVariant value;
        QVariantMap error;

        struct Watcher {
            QJSValue on_success;
            QJSValue on_error;
            QJSValue on_progress;
            QPointer<QJSEngine> engine;
            std::uint64_t generation = 0;
        };
        std::vector<Watcher> watchers;
        std::vector<std::function<void(bool, const QVariant&, const QVariantMap&)>> cpp_watchers;
    };

    explicit LogosPendingCall(std::shared_ptr<State> state, QObject* parent = nullptr);
    ~LogosPendingCall() override = default;

    quint64 callId() const noexcept { return state_ ? static_cast<quint64>(state_->call_id) : 0; }
    bool isFinished() const noexcept { return state_ && state_->finished; }
    bool isSucceeded() const noexcept { return state_ && state_->finished && state_->succeeded; }
    QVariant resultValue() const { return state_ ? state_->value : QVariant(); }
    QVariantMap errorObject() const { return state_ ? state_->error : QVariantMap(); }

    // JS Promise-style `.then(onFulfilled, onRejected)`. Returns `this` for chaining `.onProgress()`.
    Q_INVOKABLE QObject* then(QJSValue onFulfilled, QJSValue onRejected = QJSValue());

    // Registers a per-call progress handler for `publish_scoped` events.
    Q_INVOKABLE QObject* onProgress(QJSValue callback);

    // Requests cancellation of the underlying RPC.
    Q_INVOKABLE void cancel();

    // Used by LogosQmlBridge::watch() to attach callbacks from the caller's QJSEngine.
    void attachWatch(QJSValue onSuccess,
                     QJSValue onError,
                     QJSValue onProgress,
                     QJSEngine* engine);

    // C++ completion observer (used internally by prepare() / C++ callers).
    void attachCppCallback(std::function<void(bool ok, const QVariant& value, const QVariantMap& error)> cb);

    // Host-side settlement methods (must be invoked on the Qt GUI thread).
    void resolve(const QVariant& value);
    void reject(const QVariantMap& error);
    void deliverProgress(const QString& eventName, const QVariant& payload);

    // Creates an already-rejected handle (e.g., pre-flight schema validation error).
    static LogosPendingCall* makeRejected(const QVariantMap& error,
                                          std::shared_ptr<std::atomic<std::uint64_t>> live_gen,
                                          QObject* parent = nullptr);

signals:
    void finishedChanged();

private:
    bool isGenerationLive(std::uint64_t gen) const noexcept;
    void scheduleInvokeWatcher(const State::Watcher& w);

    std::shared_ptr<State> state_;
};

}  // namespace logos::qt

#endif  // LOGOS_QT_PENDING_CALL_HPP
