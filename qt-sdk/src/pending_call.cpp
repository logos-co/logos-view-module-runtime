#include <logos/qt/pending_call.hpp>

#include <QMetaObject>
#include <QQmlEngine>

namespace logos::qt {

LogosPendingCall::LogosPendingCall(std::shared_ptr<State> state, QObject* parent)
    : QObject(parent)
    , state_(std::move(state)) {}

bool LogosPendingCall::isGenerationLive(std::uint64_t gen) const noexcept {
    if (!state_ || !state_->live_generation) return true;
    return state_->live_generation->load(std::memory_order_acquire) == gen;
}

void LogosPendingCall::scheduleInvokeWatcher(const State::Watcher& w) {
    if (!state_ || !state_->finished) return;
    if (!isGenerationLive(w.generation)) return;

    const bool ok = state_->succeeded;
    const QVariant val = state_->value;
    const QVariantMap err = state_->error;
    auto state = state_;
    QPointer<LogosPendingCall> self(this);

    QMetaObject::invokeMethod(
        this,
        [self, state, w, ok, val, err]() {
            if (!state) return;
            if (state->live_generation &&
                state->live_generation->load(std::memory_order_acquire) != w.generation) {
                return;
            }
            if (w.engine.isNull()) return;
            QJSEngine* eng = w.engine.data();
            if (ok) {
                if (w.on_success.isCallable()) {
                    QJSValue cb = w.on_success;
                    cb.call(QJSValueList() << eng->toScriptValue(val));
                }
            } else {
                if (w.on_error.isCallable()) {
                    QJSValue cb = w.on_error;
                    cb.call(QJSValueList() << eng->toScriptValue(QVariant(err)));
                }
            }
        },
        Qt::QueuedConnection);
}

QObject* LogosPendingCall::then(QJSValue onFulfilled, QJSValue onRejected) {
    attachWatch(std::move(onFulfilled), std::move(onRejected), QJSValue(), qjsEngine(this));
    return this;
}

QObject* LogosPendingCall::onProgress(QJSValue callback) {
    attachWatch(QJSValue(), QJSValue(), std::move(callback), qjsEngine(this));
    return this;
}

void LogosPendingCall::cancel() {
    if (!state_ || state_->finished) return;
    if (state_->cancel_fn) {
        auto fn = std::move(state_->cancel_fn);
        fn();
    }
    QVariantMap err;
    err.insert(QStringLiteral("kind"), QStringLiteral("runtime"));
    err.insert(QStringLiteral("code"), QStringLiteral("CANCELLED"));
    err.insert(QStringLiteral("code_num"), 9);
    err.insert(QStringLiteral("message"), QStringLiteral("call cancelled"));
    reject(err);
}

void LogosPendingCall::attachWatch(QJSValue onSuccess,
                                   QJSValue onError,
                                   QJSValue onProgress,
                                   QJSEngine* engine) {
    if (!state_) return;
    if (engine == nullptr) engine = qjsEngine(this);

    State::Watcher w;
    w.on_success = std::move(onSuccess);
    w.on_error = std::move(onError);
    w.on_progress = std::move(onProgress);
    w.engine = engine;
    w.generation = state_->live_generation
                       ? state_->live_generation->load(std::memory_order_acquire)
                       : state_->generation;

    if (state_->finished) {
        if (w.on_success.isCallable() || w.on_error.isCallable()) {
            scheduleInvokeWatcher(w);
        }
        return;
    }
    state_->watchers.push_back(std::move(w));
}

void LogosPendingCall::attachCppCallback(
    std::function<void(bool, const QVariant&, const QVariantMap&)> cb) {
    if (!state_ || !cb) return;
    if (state_->finished) {
        const bool ok = state_->succeeded;
        const QVariant val = state_->value;
        const QVariantMap err = state_->error;
        QMetaObject::invokeMethod(
            this,
            [cb = std::move(cb), ok, val, err]() { cb(ok, val, err); },
            Qt::QueuedConnection);
        return;
    }
    state_->cpp_watchers.push_back(std::move(cb));
}

void LogosPendingCall::resolve(const QVariant& value) {
    if (!state_ || state_->finished) return;
    state_->finished = true;
    state_->succeeded = true;
    state_->value = value;
    state_->cancel_fn = nullptr;

    auto js_watchers = std::move(state_->watchers);
    state_->watchers.clear();
    auto cpp_watchers = std::move(state_->cpp_watchers);
    state_->cpp_watchers.clear();

    emit finishedChanged();

    for (const auto& cb : cpp_watchers) {
        if (cb) cb(true, value, QVariantMap());
    }
    for (const auto& w : js_watchers) {
        if (w.on_success.isCallable()) {
            scheduleInvokeWatcher(w);
        }
    }
}

void LogosPendingCall::reject(const QVariantMap& error) {
    if (!state_ || state_->finished) return;
    state_->finished = true;
    state_->succeeded = false;
    state_->error = error;
    state_->cancel_fn = nullptr;

    auto js_watchers = std::move(state_->watchers);
    state_->watchers.clear();
    auto cpp_watchers = std::move(state_->cpp_watchers);
    state_->cpp_watchers.clear();

    emit finishedChanged();

    for (const auto& cb : cpp_watchers) {
        if (cb) cb(false, QVariant(), error);
    }
    for (const auto& w : js_watchers) {
        if (w.on_error.isCallable()) {
            scheduleInvokeWatcher(w);
        }
    }
}

void LogosPendingCall::deliverProgress(const QString& eventName, const QVariant& payload) {
    if (!state_ || state_->finished) return;
    const auto watchers_copy = state_->watchers;
    for (const auto& w : watchers_copy) {
        if (!w.on_progress.isCallable()) continue;
        if (!isGenerationLive(w.generation)) continue;
        if (w.engine.isNull()) continue;
        QJSEngine* eng = w.engine.data();
        QJSValue cb = w.on_progress;
        cb.call(QJSValueList() << eng->toScriptValue(payload) << QJSValue(eventName));
    }
}

LogosPendingCall* LogosPendingCall::makeRejected(
    const QVariantMap& error,
    std::shared_ptr<std::atomic<std::uint64_t>> live_gen,
    QObject* parent) {
    auto st = std::make_shared<State>();
    st->live_generation = std::move(live_gen);
    st->generation = st->live_generation ? st->live_generation->load(std::memory_order_acquire) : 0;
    st->finished = true;
    st->succeeded = false;
    st->error = error;
    return new LogosPendingCall(std::move(st), parent);
}

}  // namespace logos::qt
