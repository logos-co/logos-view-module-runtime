// logos/qt/app_route_session.hpp — Abstract C++ route session seam (`IAppRouteSession`) and
// in-process implementation (`InProcessAppRouteSession`) for Mode T1 & headless unit testing.
//
// Zero QML or replica code changes between Mode T2 (`DaemonAppRouteSession` over `basecamp.sock`)
// and Mode T1 (`InProcessAppRouteSession` in-process / embedded `liblogos_runtime`).
#ifndef LOGOS_QT_APP_ROUTE_SESSION_HPP
#define LOGOS_QT_APP_ROUTE_SESSION_HPP

#include <logos/sdk/cbor.hpp>
#include <logos/sdk/wipe.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace logos::qt {

struct CallResult {
    std::uint8_t code = 0;  // 0 == LOGOS_OK; non-zero == Layer-1 Logos ABI / transport error code
    std::string message;
    std::vector<std::uint8_t> payload_cbor;
    bool sensitive = false;

    ~CallResult() {
        if (sensitive && !payload_cbor.empty()) {
            ::logos::sdk::wipe(payload_cbor);
        }
    }
    CallResult() = default;
    CallResult(const CallResult&) = default;
    CallResult& operator=(const CallResult&) = default;
    CallResult(CallResult&& o) noexcept
        : code(o.code),
          message(std::move(o.message)),
          payload_cbor(std::move(o.payload_cbor)),
          sensitive(o.sensitive) {
        o.sensitive = false;
    }
    CallResult& operator=(CallResult&& o) noexcept {
        if (this != &o) {
            if (sensitive && !payload_cbor.empty()) ::logos::sdk::wipe(payload_cbor);
            code = o.code;
            message = std::move(o.message);
            payload_cbor = std::move(o.payload_cbor);
            sensitive = o.sensitive;
            o.sensitive = false;
        }
        return *this;
    }
};

inline std::string_view abi_error_name(std::uint8_t code) noexcept {
    switch (code) {
        case 0: return "OK";
        case 1: return "UNKNOWN_ERROR";
        case 2: return "INVALID_PARAMS";
        case 3: return "NOT_FOUND";
        case 4: return "NOT_AUTHORISED";
        case 5: return "ALREADY_EXISTS";
        case 6: return "TIMEOUT";
        case 7: return "UNAVAILABLE";
        case 8: return "NOT_READY";
        case 9: return "CANCELLED";
        case 10: return "MODULE_ERROR";
        case 11: return "TRANSPORT_ERROR";
        case 12: return "SCHEMA_MISMATCH";
        default: return "ABI_ERROR";
    }
}

class IAppRouteSession {
public:
    using CallCallback = std::function<void(CallResult)>;
    using ScopedEventCallback =
        std::function<void(std::string_view event_name, std::span<const std::uint8_t> payload_cbor)>;
    using EventCallback = std::function<void(std::span<const std::uint8_t> payload_cbor)>;
    using SessionEndedCallback = std::function<void(std::uint8_t code, std::string_view message)>;

    virtual ~IAppRouteSession() = default;

    // Submits an async CBOR method call. Returns a non-zero call_id usable with cancelCall().
    virtual std::uint64_t submitCall(std::string_view method,
                                     std::span<const std::uint8_t> params_cbor,
                                     CallCallback on_complete,
                                     ScopedEventCallback on_scoped_event = {},
                                     std::uint64_t timeout_ms = 0,
                                     bool sensitive = false) = 0;

    // Requests best-effort cancellation of an in-flight call.
    virtual void cancelCall(std::uint64_t call_id) = 0;

    // Subscribes to a backend broadcast event by full event identifier. Returns non-zero sub_id.
    virtual std::uint64_t subscribe(std::string_view event_id, EventCallback on_event) = 0;

    // Cancels an active event subscription.
    virtual void unsubscribe(std::uint64_t sub_id) = 0;

    // Registers a callback fired when the underlying backend session ends / crashes.
    virtual void setSessionEndedCallback(SessionEndedCallback cb) = 0;

    // Closes the session and releases all subscriptions.
    virtual void close() = 0;

    virtual bool isOpen() const = 0;
};

// In-process implementation of IAppRouteSession for Mode T1 (embedded liblogos_runtime) and
// headless unit/integration tests. Supports async handlers, invocation-scoped progress events,
// broadcast event fan-out, cancellation tracking, and simulated backend crash notifications.
class InProcessAppRouteSession final : public IAppRouteSession {
public:
    struct CallContext {
        std::uint64_t call_id = 0;
        std::string method;
        std::vector<std::uint8_t> params_cbor;
        std::shared_ptr<std::atomic<bool>> cancelled;
        std::function<void(std::string_view, std::span<const std::uint8_t>)> publish_scoped;
        std::function<void(CallResult)> complete;
    };

    using AsyncHandler = std::function<void(CallContext)>;
    using SyncHandler = std::function<CallResult(const CallContext&)>;

    void registerHandler(std::string method, AsyncHandler handler) {
        std::lock_guard<std::mutex> lock(mu_);
        handlers_[std::move(method)] = std::move(handler);
    }

    void registerSyncHandler(std::string method, SyncHandler handler) {
        registerHandler(std::move(method), [h = std::move(handler)](CallContext ctx) {
            CallResult res = h(ctx);
            ctx.complete(std::move(res));
        });
    }

    // Publishes a broadcast CBOR event to all active subscribers of `event_id`.
    void emitEvent(std::string_view event_id, std::span<const std::uint8_t> payload_cbor) {
        std::vector<EventCallback> targets;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!open_) return;
            for (const auto& [sub_id, entry] : subs_) {
                if (entry.event_id == event_id && entry.cb) {
                    targets.push_back(entry.cb);
                }
            }
        }
        for (const auto& cb : targets) {
            cb(payload_cbor);
        }
    }

    // Simulates an unexpected backend crash / session drop.
    void simulateSessionEnded(std::uint8_t code, std::string_view message) {
        SessionEndedCallback cb;
        {
            std::lock_guard<std::mutex> lock(mu_);
            open_ = false;
            cb = ended_cb_;
            subs_.clear();
        }
        if (cb) cb(code, message);
    }

    std::size_t activeSubscriptionCount(std::string_view event_id) const {
        std::lock_guard<std::mutex> lock(mu_);
        std::size_t n = 0;
        for (const auto& [id, entry] : subs_) {
            if (entry.event_id == event_id) ++n;
        }
        return n;
    }

    std::uint64_t cancelledCallCount() const noexcept {
        return cancelled_count_.load(std::memory_order_acquire);
    }

    std::uint64_t submitCall(std::string_view method,
                             std::span<const std::uint8_t> params_cbor,
                             CallCallback on_complete,
                             ScopedEventCallback on_scoped_event = {},
                             std::uint64_t /*timeout_ms*/ = 0,
                             bool sensitive = false) override {
        const std::uint64_t call_id = next_id_.fetch_add(1, std::memory_order_relaxed);
        AsyncHandler handler;
        auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!open_) {
                if (on_complete) {
                    CallResult r;
                    r.code = 8;  // NOT_READY
                    r.message = "session closed";
                    on_complete(std::move(r));
                }
                return call_id;
            }
            auto it = handlers_.find(std::string(method));
            if (it == handlers_.end()) {
                // Also try bare suffix if caller passed qualified name or vice-versa
                const auto dot = method.rfind('.');
                if (dot != std::string_view::npos) {
                    it = handlers_.find(std::string(method.substr(dot + 1)));
                }
            }
            if (it != handlers_.end()) {
                handler = it->second;
            }
            if (handler) {
                inflight_[call_id] = cancel_flag;
            }
        }

        if (!handler) {
            if (on_complete) {
                CallResult r;
                r.code = 3;  // NOT_FOUND
                r.message = "no handler registered for method: " + std::string(method);
                on_complete(std::move(r));
            }
            return call_id;
        }

        auto settled = std::make_shared<std::atomic<bool>>(false);
        CallContext ctx;
        ctx.call_id = call_id;
        ctx.method = std::string(method);
        ctx.params_cbor.assign(params_cbor.begin(), params_cbor.end());
        ctx.cancelled = cancel_flag;
        ctx.publish_scoped = [scoped = std::move(on_scoped_event), cancel_flag, settled](
                                 std::string_view ev_name, std::span<const std::uint8_t> payload) {
            if (cancel_flag->load(std::memory_order_acquire) || settled->load(std::memory_order_acquire)) {
                return;
            }
            if (scoped) scoped(ev_name, payload);
        };
        ctx.complete = [this, call_id, cb = std::move(on_complete), settled, sensitive](CallResult res) {
            if (settled->exchange(true, std::memory_order_acq_rel)) return;
            {
                std::lock_guard<std::mutex> lock(mu_);
                inflight_.erase(call_id);
            }
            if (sensitive) res.sensitive = true;
            if (cb) cb(std::move(res));
        };

        handler(std::move(ctx));
        return call_id;
    }

    void cancelCall(std::uint64_t call_id) override {
        std::shared_ptr<std::atomic<bool>> flag;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = inflight_.find(call_id);
            if (it != inflight_.end()) {
                flag = it->second;
                inflight_.erase(it);
            }
        }
        if (flag && !flag->exchange(true, std::memory_order_acq_rel)) {
            cancelled_count_.fetch_add(1, std::memory_order_release);
        }
    }

    std::uint64_t subscribe(std::string_view event_id, EventCallback on_event) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (!open_) return 0;
        const std::uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
        subs_.emplace(id, SubEntry{std::string(event_id), std::move(on_event)});
        return id;
    }

    void unsubscribe(std::uint64_t sub_id) override {
        std::lock_guard<std::mutex> lock(mu_);
        subs_.erase(sub_id);
    }

    void setSessionEndedCallback(SessionEndedCallback cb) override {
        std::lock_guard<std::mutex> lock(mu_);
        ended_cb_ = std::move(cb);
    }

    void close() override {
        std::lock_guard<std::mutex> lock(mu_);
        open_ = false;
        subs_.clear();
        for (auto& [id, flag] : inflight_) {
            if (flag) flag->store(true, std::memory_order_release);
        }
        inflight_.clear();
    }

    bool isOpen() const override {
        std::lock_guard<std::mutex> lock(mu_);
        return open_;
    }

private:
    struct SubEntry {
        std::string event_id;
        EventCallback cb;
    };

    mutable std::mutex mu_;
    bool open_ = true;
    std::atomic<std::uint64_t> next_id_{1};
    std::atomic<std::uint64_t> cancelled_count_{0};
    std::unordered_map<std::string, AsyncHandler> handlers_;
    std::unordered_map<std::uint64_t, SubEntry> subs_;
    std::unordered_map<std::uint64_t, std::shared_ptr<std::atomic<bool>>> inflight_;
    SessionEndedCallback ended_cb_;
};

}  // namespace logos::qt

#endif  // LOGOS_QT_APP_ROUTE_SESSION_HPP
