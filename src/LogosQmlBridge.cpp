#include "LogosQmlBridge.h"

#include <QLocalSocket>

#include <QLoggingCategory>
#include "LogosIntent.h"
#include "LogosIntentRouter.h"

#include <QUuid>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QJSEngine>
#include <QQmlEngine>
#include <QRemoteObjectNode>
#include <QRemoteObjectReplica>
#include <QMetaType>
#include <QRemoteObjectPendingCall>
#include <QAbstractItemModelReplica>
#include <QRemoteObjectDynamicReplica>
#include <QQmlContext>
#include <QMetaEnum>
#include <QTimer>
#include <QPointer>
#include <QDebug>
#include <memory>

#include "logos_api.h"
#include "logos_api_client.h"
#include "logos_call_error.h"
#include "logos_object.h"
#include "token_manager.h"
#include "logos_json_convert.h"  // logos::qvariantToNlohmann (canonical result serialization)
#include "ReplicaRowRefill.h"

// One switch for this file. Debug is off by default; the warnings below still
// show. Enable with QT_LOGGING_RULES="logos.qmlbridge.debug=true".
Q_LOGGING_CATEGORY(lcQmlBridge, "logos.qmlbridge", QtWarningMsg)

namespace {

// How long the SYNCHRONOUS callModule() will wait for a module that is still
// coming up, before answering with an error.
//
// Not a tuning knob so much as a bound on a hazard. The default acquire budget
// is 20 s and it is paid twice (the token handshake tries capability_module
// first) on the GUI thread; ~417 s was measured in Basecamp with a dependency
// absent. A module that is genuinely starting arms in roughly 50-150 ms, since
// QtRO retries its endpoint every 250 ms — so this covers the real race several
// times over while capping the pathological case at something a first paint can
// absorb. callModuleAsync() does not use it: it can wait properly.
constexpr int kStartupCallBudgetMs = 1500;

// How long callModuleAsync waits for a module when the caller passed no
// deadline of its own. Bounds only the WAIT, never the method — it exists so
// that "no timeout" cannot become "no callback".
constexpr int kReadinessFallbackMs = 30000;

QString makeErrorPayload(const QString& error,
                         const QString& module = QString(),
                         const QString& method = QString(),
                         const QString& detail = QString())
{
    QJsonObject obj;
    obj.insert(QStringLiteral("error"), error);
    if (!module.isEmpty()) obj.insert(QStringLiteral("module"), module);
    if (!method.isEmpty()) obj.insert(QStringLiteral("method"), method);
    if (!detail.isEmpty()) obj.insert(QStringLiteral("message"), detail);
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

// A provider that refused the call answers {code, message, origin} as its RESULT;
// fold the closed code set every other consumer folds into an error payload.
bool refusalPayload(const QVariant& result, const QString& module, const QString& method,
                    QString* payload)
{
    QVariantMap m;
    if (result.userType() == QMetaType::QVariantMap) m = result.toMap();
    else if (result.userType() == QMetaType::QJsonObject) m = result.toJsonObject().toVariantMap();
    else return false;
    if (m.size() != 3) return false;
    const QVariant code = m.value(QStringLiteral("code"));
    const QVariant message = m.value(QStringLiteral("message"));
    const QVariant origin = m.value(QStringLiteral("origin"));
    if (code.userType() != QMetaType::QString || message.userType() != QMetaType::QString
        || origin.userType() != QMetaType::QString)
        return false;
    const QString c = code.toString();
    if (c != QLatin1String("unknown_method") && c != QLatin1String("invalid_args")
        && c != QLatin1String("dispatch_failed"))
        return false;
    *payload = makeErrorPayload(c == QLatin1String("unknown_method")
                                    ? QStringLiteral("Method not found")
                                    : QStringLiteral("Call refused"),
                                module, method, message.toString());
    return true;
}

} // namespace

LogosQmlBridge::LogosQmlBridge(LogosAPI* api, QObject* parent)
    : QObject(parent)
    , m_logosAPI(api)
{
}

LogosQmlBridge* LogosQmlBridge::forConsumer(const logos::ConsumerIdentity& consumer,
                                            QObject* parent)
{
    // Bail before allocating the bridge: a bridge whose m_logosAPI is null
    // answers every call with {"error":"LogosAPI not available"}, which is
    // indistinguishable in the QML from a module that is merely down, and would
    // hide the refusal.
    if (!consumer) {
        qWarning() << "LogosQmlBridge::forConsumer: the consumer was not admitted"
                      " - refusing to build a bridge that would fall back to the"
                      " host's authority";
        return nullptr;
    }

    auto* bridge = new LogosQmlBridge(consumer.api, parent);
    // Reparent AFTER construction: the bridge owns the api, so the two die
    // together and callers keep deleting exactly one object.
    consumer.api->setParent(bridge);
    return bridge;
}

// QML apps are to reach logos core only through their backend module. A
// bridge built without a LogosAPI (a view whose backend is a module) never
// gets here. Once per bridge, i.e. per app; the flag is a dynamic property so
// the class layout (ABI) is unchanged.
void LogosQmlBridge::warnCoreAccessDeprecated(const char* call)
{
    static const char* const kWarned = "_logosWarnedCoreAccess";
    if (property(kWarned).toBool()) return;
    setProperty(kWarned, true);
    qCWarning(lcQmlBridge).noquote()
        << QStringLiteral("DEPRECATED: %1 calls logos core from QML (logos.%2). Move the call "
                          "into a backend module (\"backend\": \"module\" in metadata.json); "
                          "QML access to logos core is removed in the next breaking release.")
               .arg(identity().isEmpty() ? QStringLiteral("this app") : identity(),
                    QLatin1String(call));
}

QString LogosQmlBridge::identity() const
{
    return m_logosAPI ? m_logosAPI->moduleName() : QString();
}

TokenManager* LogosQmlBridge::tokenStore() const
{
    return m_logosAPI ? m_logosAPI->getTokenManager() : nullptr;
}

LogosQmlBridge::~LogosQmlBridge()
{
    // Never invoke a callback from a destructor: the QML engine may already be
    // partway through its own teardown, and a JS frame entered from here has
    // nowhere safe to return to. Pending requests are dropped silently; the
    // router is told the bridge is gone and is responsible for failing anything
    // it was still tracking.
    m_pendingIntents.clear();

    if (m_intentRouter) {
        LogosIntentRouter* router = m_intentRouter;
        m_intentRouter = nullptr;   // exactly once, even if the call re-enters
        router->bridgeDestroyed(this);
    }

    // Here rather than as children in ~QObject, which would delete each node
    // before its replica (see dropViewModuleCaches()).
    const QStringList modules = m_replicaNodes.keys();
    for (const QString& moduleName : modules)
        dropViewModuleCaches(moduleName);
}

// ── App-to-app intents ───────────────────────────────────────────────────────

void LogosQmlBridge::setIntentRouter(LogosIntentRouter* router)
{
    m_intentRouter = router;
}

QJSValue LogosQmlBridge::toJsValue(const QVariant& v) const
{
    if (auto* engine = qjsEngine(this))
        return engine->toScriptValue(v);
    return QJSValue(v.toString());
}

void LogosQmlBridge::failIntentLocally(const QString& requestId, const QString& errorCode)
{
    deliverIntentResult(requestId,
                        logos::intent::makeEnvelope(false, QVariant(), errorCode));
}

void LogosQmlBridge::request(const QString& intent,
                             const QVariantMap& params,
                             QJSValue callback)
{
    // Braces stripped so the id drops into JSON or a log line unquoted.
    const QString requestId =
        QUuid::createUuid().toString(QUuid::WithoutBraces);

    // RECORD BEFORE ROUTING: the router may answer synchronously, and an answer
    // for an unrecorded id would be dropped.
    PendingIntent pending;
    pending.callback = callback;
    pending.engine = qjsEngine(this);
    pending.generation = m_intentGeneration;
    m_pendingIntents.insert(requestId, pending);

    // No validation here, deliberately — it is all policy. See LogosIntentRouter.
    if (!m_intentRouter) {
        // Must be indistinguishable from a shell with no matching provider.
        failIntentLocally(requestId, logos::intent::errUnavailable());
        return;
    }

    m_intentRouter->routeIntent(this, requestId, intent, params);
}

// A QJSValue belongs to the engine that made it. Handing one to another app's
// engine yields null there, so anything crossing the intent boundary has to be
// flattened to plain Qt containers first.
//
// This bites `respond` and not `request` only because request's params are typed
// QVariantMap, which moc converts on the way in; `data` is an untyped QVariant,
// so QML hands over the QJSValue wrapper untouched.
static QVariant flattenForCrossEngine(const QVariant& v)
{
    if (v.userType() == qMetaTypeId<QJSValue>())
        return v.value<QJSValue>().toVariant();
    return v;
}

void LogosQmlBridge::respond(const QString& requestId,
                             bool ok,
                             const QVariant& data,
                             const QString& error)
{
    // Verbatim, unvalidated, no ownership check — mirroring the no-policy shape
    // of callModule's guard. The router is the single enforcement point for
    // "does this endpoint own this request", and it enforces on POINTER
    // identity, not on a name, because a reloaded app is a different endpoint.
    if (!m_intentRouter)
        return;

    m_intentRouter->routeIntentResponse(this, requestId, ok,
                                        flattenForCrossEngine(data), error);
}

int LogosQmlBridge::deliverIntentRequest(const QString& requestId,
                                         const QString& intent,
                                         const QVariantMap& params,
                                         const QString& requesterName)
{
    // Synchronous emit so the receiver count is meaningful on return. A
    // provider that declared `provides` but shipped no Connections block is
    // otherwise indistinguishable from a slow one, and the frozen surface has
    // no fourth symbol meaning "I am listening".
    //
    // The count is TOTAL receivers, so any C++ connection to intentRequested
    // — including a QSignalSpy in a test — inflates it. A host must therefore
    // not connect to this signal itself, or it destroys the one signal that
    // distinguishes "not listening" from "slow".
    const int receivers = this->receivers(SIGNAL(intentRequested(QString,QString,QVariantMap,QString)));

    emit intentRequested(requestId, intent, params, requesterName);

    // No log for receivers == 0: the count IS the report, and the host logs it
    // with the provider name attached, which this side does not know.
    return receivers;
}

void LogosQmlBridge::deliverIntentResult(const QString& requestId,
                                         const QVariantMap& envelope)
{
    auto it = m_pendingIntents.find(requestId);
    if (it == m_pendingIntents.end())
        return;   // unknown or already delivered — both are no-ops

    // ERASE BEFORE INVOKING: fire-once becomes a property of the container,
    // not a guard flag a future edit could forget.
    const PendingIntent pending = it.value();
    m_pendingIntents.erase(it);

    if (!pending.callback.isCallable())
        return;   // nothing to invoke — a C++ caller, or an app that passed a non-function

    if (pending.engine.isNull()) {
        // Hot reload swapped the engine between request and result.
        qCWarning(lcQmlBridge) << "intent result dropped, engine gone" << requestId;
        return;
    }

    // ALWAYS QUEUED: makes "never fires synchronously" unconditional, and stops
    // a provider's respond() re-entering the requester's JS on the same stack.
    //
    // The generation check is what makes abandonment reach this far. The entry
    // left m_pendingIntents above, so abandonPendingIntents() clearing the map
    // cannot cancel what is already queued here; comparing generations can.
    // Without it a hot reload between this line and the next event-loop turn
    // would run a callback against torn-down JS, which is exactly what
    // "drop every pending callback uninvoked" promises will not happen.
    QMetaObject::invokeMethod(this, [this, envelope, pending]() {
        if (pending.generation != m_intentGeneration) return;
        if (pending.engine.isNull()) return;
        if (!pending.callback.isCallable()) return;

        // The callback's OWN engine, not qjsEngine(this). We recorded the
        // engine per-request precisely because a reload can rebind the bridge
        // to a new one; building the argument from the bridge's current engine
        // would then hand an old-engine callback a new-engine value, which is
        // the cross-engine class of bug flattenForCrossEngine exists to avoid.
        QJSEngine* engine = pending.engine.data();
        QJSValue cb = pending.callback;
        cb.call(QJSValueList() << engine->toScriptValue(QVariant(envelope)));
    }, Qt::QueuedConnection);
}

void LogosQmlBridge::abandonPendingIntents()
{
    ++m_intentGeneration;

    if (m_pendingIntents.isEmpty())
        return;

    const QStringList ids = m_pendingIntents.keys();
    m_pendingIntents.clear();   // clear first: nothing below may invoke them

    if (m_intentRouter)
        m_intentRouter->intentsAbandoned(this, ids);
}

QStringList LogosQmlBridge::pendingIntentRequestIds() const
{
    QStringList ids = m_pendingIntents.keys();
    ids.sort();   // deterministic for tests and logs
    return ids;
}

QString LogosQmlBridge::callModule(const QString& module,
                                   const QString& method,
                                   const QVariantList& args)
{
    if (m_viewModuleSockets.contains(module)) {
        qCWarning(lcQmlBridge) << "callModule:" << module
                   << "is a view module — use logos.module(\"" << module
                   << "\")." << method << "(...) instead.";
        return QStringLiteral("{\"error\":\"view modules must be called via logos.module()\"}");
    }

    if (!m_logosAPI)
        return QStringLiteral("{\"error\":\"LogosAPI not available\"}");
    warnCoreAccessDeprecated("callModule");

    LogosAPIClient* client = m_logosAPI->getClient(module);
    if (!client)
        return makeErrorPayload(QStringLiteral("Module not connected"), module);

    // No isConnected() guard. It asked "is the module there RIGHT NOW", and QML
    // asks from Component.onCompleted -- the one moment the answer is no --
    // which turned a startup call into a permanent error payload for a view
    // that will never retry. Deleting it alone is not the fix either: the
    // default acquire budget is 20 s, paid TWICE because the token handshake
    // tries capability_module first, and this runs on the GUI thread.
    //
    // So the wait is bounded instead of refused. A module that is coming up
    // arms in roughly 50-150 ms (QtRO retries its endpoint every 250 ms), so
    // this covers the real startup race several times over while capping the
    // worst case at something a first paint can absorb -- against ~417 s
    // measured on macOS with the old default.
    //
    // A synchronous call cannot do better than this: it must return a value
    // now, so it cannot wait for the module the way callModuleAsync() does.
    // That is why the error below names callModuleAsync rather than just
    // reporting failure -- for a view whose first paint depends on the answer,
    // the async form is the correct tool, not a longer timeout here.
    // One Timeout caps BOTH the acquire and the method's execution
    // (logos_api_consumer.cpp passes timeout.ms to acquireCachedObject and then
    // to callMethod), so a blanket startup budget here would also cap every
    // legitimately slow method — a network fetch, a package install, a chain
    // RPC — and old QML shipped inside a .lgx cannot opt out, because
    // callModule takes no timeout argument. So the short budget applies only
    // when the module is NOT reachable, which is the case it exists for;
    // a reachable module keeps the full default budget it always had.
    const int budgetMs = client->isConnected() ? Timeout().ms : kStartupCallBudgetMs;

    logos::CallError err;
    QVariant result = client->invokeRemoteMethod(module, method, args,
                                                 Timeout(budgetMs), &err);
    if (!err.ok() || !result.isValid()) {
        // "Still starting" and "answered badly" are different problems with
        // different fixes, and the module being absent surfaces as EITHER an
        // acquire CallError or an invalid result depending on transport and
        // timing. So the reachability question is asked once, ahead of both,
        // rather than being inferred from which failure shape came back — that
        // inference is what made a startup race look like a broken module.
        if (!client->isConnected())
            return makeErrorPayload(
                QStringLiteral("Module not reachable yet"), module, method,
                QStringLiteral("still not reachable after %1 ms; if this call happens at "
                               "startup use logos.callModuleAsync(), which waits for the "
                               "module instead of giving up")
                    .arg(kStartupCallBudgetMs));
        if (!err.ok())
            return makeErrorPayload(QStringLiteral("Module source unavailable"),
                                    module, method,
                                    QString::fromStdString(err.message));
        return makeErrorPayload(QStringLiteral("Invalid response"), module, method);
    }

    QString refused;
    if (refusalPayload(result, module, method, &refused)) return refused;
    return LogosQmlBridge::serializeResultForTesting(result);
}

void LogosQmlBridge::callModuleAsync(const QString& module,
                                     const QString& method,
                                     const QVariantList& args,
                                     QJSValue callback,
                                     int timeoutMs)
{
    auto fired = std::make_shared<bool>(false);
    auto invokeCallback = [callback, fired](const QString& payload) mutable {
        if (*fired) return;
        *fired = true;
        if (callback.isCallable()) {
            callback.call(QJSValueList() << QJSValue(payload));
        }
    };

    if (m_viewModuleSockets.contains(module)) {
        qCWarning(lcQmlBridge) << "callModuleAsync:" << module
                   << "is a view module — use logos.module() instead.";
        invokeCallback("{\"error\":\"view modules must be called via logos.module()\"}");
        return;
    }

    if (!m_logosAPI) {
        invokeCallback("{\"error\":\"LogosAPI not available\"}");
        return;
    }
    warnCoreAccessDeprecated("callModuleAsync");

    LogosAPIClient* client = m_logosAPI->getClient(module);
    if (!client) {
        invokeCallback(makeErrorPayload(QStringLiteral("Module not connected"), module));
        return;
    }

    if (timeoutMs > 0) {
        QTimer::singleShot(timeoutMs, this, [invokeCallback, module, method]() mutable {
            invokeCallback(makeErrorPayload(QStringLiteral("timeout"), module, method));
        });
    }

    // The dispatch, once the module is known to be reachable.
    QPointer<LogosQmlBridge> self(this);
    // The caller's deadline caps the call itself too; without it the SDK's
    // 20 s default cuts off a method the caller allowed longer.
    const Timeout callTimeout = timeoutMs > 0 ? Timeout(timeoutMs) : Timeout();
    auto dispatch = [self, client, module, method, args, invokeCallback, callTimeout]() mutable {
        if (!self) return;
        client->invokeRemoteMethodAsync(
        module, method, args,
        LogosAPIClient::AsyncResultErrorCallback(
            [invokeCallback, module, method](QVariant result, const logos::CallError& err) mutable {
                if (!err.ok()) {
                    invokeCallback(makeErrorPayload(
                        QStringLiteral("Module source unavailable"),
                        module, method,
                        QString::fromStdString(err.message)));
                    return;
                }
                if (!result.isValid()) {
                    invokeCallback(makeErrorPayload(
                        QStringLiteral("Invalid response"), module, method));
                    return;
                }
                QString refused;
                if (refusalPayload(result, module, method, &refused)) {
                    invokeCallback(refused);
                    return;
                }
                invokeCallback(LogosQmlBridge::serializeResultForTesting(result));
            }),
        callTimeout);
    };

    // Unlike the synchronous twin, this one can WAIT — it owes the caller a
    // callback, not a return value. So a module that is merely still starting
    // is no longer an error: the call is held until the module is reachable and
    // dispatched then. Nothing blocks; the deadline the caller already passes
    // (timeoutMs) is what bounds it, and the timer above fires the timeout
    // payload if the module never shows up.
    //
    // whenObjectAvailable() answers immediately when the module is already
    // there, so the ready path costs at most one event-loop turn.
    // `timeoutMs <= 0` means "no deadline on the CALL" ("pass 0 to disable").
    // It cannot also mean "no deadline on waiting for the module": with no
    // timer, a module that never appears would never call back, and the
    // documented contract is that the callback fires. Nor can it mean
    // "dispatch immediately" — that reaches the synchronous acquire inside
    // invokeRemoteMethodAsync and blocks this thread for the full default
    // budget, which is the GUI-thread stall this whole area exists to remove,
    // smuggled back in through the one path that opted out of deadlines.
    //
    // So the wait itself gets a deadline even when the call does not. It is
    // used ONLY to guarantee a callback, never to cap the method.
    const int readinessBudgetMs = timeoutMs > 0 ? timeoutMs : kReadinessFallbackMs;
    if (timeoutMs <= 0) {
        QTimer::singleShot(readinessBudgetMs, this, [invokeCallback, module, method]() mutable {
            invokeCallback(makeErrorPayload(QStringLiteral("timeout"), module, method));
        });
    }

    client->whenObjectAvailable(module, [self, dispatch, invokeCallback, module, fired](bool ready) mutable {
        if (!self) return;
        // The deadline may already have answered the caller. Dispatching now
        // would send a method the view has been told failed — and a call is not
        // idempotent, so an install/send/transfer could execute minutes after
        // the UI reported a timeout. Holding a call is only at-most-once if the
        // hold is abandoned when the caller stops waiting.
        if (*fired) return;
        if (!ready) {
            // The transport proved it impossible — say so rather than letting
            // the caller sit until timeoutMs with no explanation.
            invokeCallback(makeErrorPayload(
                QStringLiteral("Module not reachable"), module, QString(),
                QStringLiteral("the transport reported this module permanently unavailable")));
            return;
        }
        dispatch();
    });
}

void LogosQmlBridge::watch(const QVariant& pendingCall,
                           QJSValue onSuccess,
                           QJSValue onError)
{
    // Convert QtRO's returnValue (a QVariant) to a JS value preserving its
    // type (int → number, bool → bool, QString → string, QVariantMap → object,
    // …).
    auto toJs = [this](const QVariant& v) -> QJSValue { return toJsValue(v); };

    // Not a pending call? Then it is already the value — deliver it.
    //
    // Without this the failure is silent: .value<QRemoteObjectPendingCall>() on
    // a type mismatch default-constructs one, whose error is InvalidMessage, and
    // isFinished() is `error != InvalidMessage` — never true. The watcher below
    // then never fires, so neither callback runs and nothing is logged.
    //
    // canConvert, NOT a metatype comparison: repc slots return
    // QRemoteObjectPendingReply<T>, a SUBCLASS with its own metatype, and repc
    // registers a converter to QRemoteObjectPendingCall. Comparing metatypes for
    // identity is therefore false for every real replica call.
    //
    // Delivering the raw value is also correct for an in-process backend, whose
    // slots return values rather than pending calls.
    if (!pendingCall.canConvert<QRemoteObjectPendingCall>()) {
        if (!pendingCall.isValid()) {
            qWarning() << "LogosQmlBridge::watch: called with an invalid value —"
                          " the backend slot probably does not exist, or the"
                          " module is not available";
            if (onError.isCallable())
                onError.call(QJSValueList() << QJSValue(QStringLiteral("call failed")));
            return;
        }
        if (onSuccess.isCallable())
            onSuccess.call(QJSValueList() << toJs(pendingCall));
        return;
    }

    auto call = pendingCall.value<QRemoteObjectPendingCall>();

    if (call.isFinished()) {
        if (onSuccess.isCallable()) {
            onSuccess.call(QJSValueList() << toJs(call.returnValue()));
        }
        return;
    }

    auto* watcher = new QRemoteObjectPendingCallWatcher(call, this);
    connect(watcher, &QRemoteObjectPendingCallWatcher::finished, this,
        [onSuccess, onError, watcher, toJs]() mutable {
            QVariant rv = watcher->returnValue();
            if (rv.isValid() && onSuccess.isCallable()) {
                onSuccess.call(QJSValueList() << toJs(rv));
            } else if (!rv.isValid() && onError.isCallable()) {
                onError.call(QJSValueList() << QJSValue(QStringLiteral("call failed")));
            }
            watcher->deleteLater();
        });
}

// ── View module API ─────────────────────────────────────────────────────────

QObject* LogosQmlBridge::module(const QString& moduleName)
{
    auto it = m_replicas.constFind(moduleName);
    if (it != m_replicas.cend() && it.value()) {
        QQmlEngine::setObjectOwnership(it.value(), QQmlEngine::CppOwnership);
        return it.value();
    }

    auto* node = getOrCreateNode(moduleName);
    if (!node) return nullptr;

    // Dynamic, never typed: a typed replica is compiled code from the module,
    // which would have to be loaded into this process and could then never be
    // replaced by a reinstall.
    const QString sourceName = m_viewModuleSources.value(moduleName, moduleName);

    QRemoteObjectDynamicReplica* replica = node->acquireDynamic(sourceName);
    if (!replica) {
        qCWarning(lcQmlBridge) << "module: acquireDynamic failed for" << moduleName
                               << "(source" << sourceName << ")";
        return nullptr;
    }
    replica->setParent(this);
    m_replicas[moduleName] = replica;
    QQmlEngine::setObjectOwnership(replica, QQmlEngine::CppOwnership);

    // Forward replica readiness as a signal QML can bind to.
    QPointer<LogosQmlBridge> self(this);
    QObject::connect(replica, &QRemoteObjectReplica::stateChanged, this,
        [self, moduleName, sourceName](QRemoteObjectReplica::State newState,
                                       QRemoteObjectReplica::State /*old*/) {
            if (!self) return;
            const bool ready = (newState == QRemoteObjectReplica::Valid);
            if (ready) registerEnumType(sourceName);
            emit self->viewModuleReadyChanged(moduleName, ready);
        });
    if (replica->state() == QRemoteObjectReplica::Valid) {
        registerEnumType(sourceName);
        emit viewModuleReadyChanged(moduleName, true);
    }

    return replica;
}

void LogosQmlBridge::prepareViewModule(const QString& moduleName, int timeoutMs,
                                       std::function<void(bool, const QString&)> done)
{
    auto finish = std::make_shared<std::function<void(bool, const QString&)>>(std::move(done));
    auto finishLater = [this, finish](bool ok, const QString& error) {
        QMetaObject::invokeMethod(this, [finish, ok, error]() {
            if (!*finish) return;
            auto callback = std::move(*finish);
            *finish = nullptr;
            callback(ok, error);
        }, Qt::QueuedConnection);
    };

    module(moduleName);
    // Never qobject_cast a dynamic replica before it is Valid: that asks for
    // its metaobject, which does not exist yet and logs a warning.
    QRemoteObjectReplica* replica = m_replicas.value(moduleName);
    if (!replica) {
        finishLater(false, QStringLiteral("could not acquire the backend of ") + moduleName);
        return;
    }
    if (replica->state() == QRemoteObjectReplica::Valid) {
        finishLater(true, QString());
        return;
    }

    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    auto conn = std::make_shared<QMetaObject::Connection>();
    *conn = connect(replica, &QRemoteObjectReplica::stateChanged, this,
        [finishLater, timer, conn](QRemoteObjectReplica::State state,
                                   QRemoteObjectReplica::State) {
            if (state != QRemoteObjectReplica::Valid) return;
            QObject::disconnect(*conn);
            timer->deleteLater();
            finishLater(true, QString());
        });
    connect(timer, &QTimer::timeout, this, [finishLater, timer, conn, moduleName, timeoutMs]() {
        QObject::disconnect(*conn);
        timer->deleteLater();
        finishLater(false, QStringLiteral("the backend of %1 did not become ready within %2 ms")
                               .arg(moduleName).arg(timeoutMs));
    });
    // The replica dying first (a crash drops the caches) must not leave the
    // caller waiting for the deadline.
    connect(replica, &QObject::destroyed, timer, [finishLater, timer, conn, moduleName]() {
        QObject::disconnect(*conn);
        timer->deleteLater();
        finishLater(false, QStringLiteral("the backend of %1 went away").arg(moduleName));
    });
    timer->start(timeoutMs);
}

namespace {

// QML type names must start upper-case; anything else (the moduleName that
// ui-host publishes a .rep-less backend under, e.g. "counter_ui") gets no type.
bool isQmlTypeName(const QString& name)
{
    if (name.isEmpty() || !name.at(0).isUpper()) return false;
    for (const QChar c : name)
        if (!c.isLetterOrNumber() && c != QLatin1Char('_')) return false;
    return true;
}

} // namespace

void LogosQmlBridge::registerEnumType(const QString& sourceName)
{
    if (!isQmlTypeName(sourceName)) return;

    // Registered once and never replaced: the callback holds no module state,
    // only the name, so a reinstalled module needs no re-registration — its
    // next engine simply builds its instance from the new replica.
    static QSet<QString> registered;
    if (registered.contains(sourceName)) return;
    registered.insert(sourceName);

    const QByteArray uri = QByteArrayLiteral("Logos.") + sourceName.toUtf8();
    const QByteArray typeName = sourceName.toUtf8();
    qmlRegisterSingletonType(uri.constData(), 1, 0, typeName.constData(),
        [sourceName](QQmlEngine* qmlEngine, QJSEngine* jsEngine) -> QJSValue {
            auto* bridge = qobject_cast<LogosQmlBridge*>(
                qmlEngine->rootContext()->contextProperty(QStringLiteral("logos"))
                    .value<QObject*>());
            if (!bridge) {
                qCWarning(lcQmlBridge) << "Logos." << sourceName
                                       << "imported by an engine with no logos bridge";
                return jsEngine->newObject();
            }
            return bridge->enumsFor(sourceName, jsEngine);
        });
}

QJSValue LogosQmlBridge::enumsFor(const QString& sourceName, QJSEngine* engine) const
{
    QJSValue result = engine->newObject();

    const QRemoteObjectReplica* replica = nullptr;
    for (auto it = m_replicas.cbegin(); it != m_replicas.cend(); ++it) {
        if (it.value() && m_viewModuleSources.value(it.key(), it.key()) == sourceName) {
            replica = it.value();
            break;
        }
    }
    if (!replica || replica->state() != QRemoteObjectReplica::Valid) {
        // Built once per engine, so values missing now stay missing for this
        // view — which is why hosts create the view after prepareViewModule().
        qCWarning(lcQmlBridge) << "Logos." << sourceName
                               << "enums read before its backend was ready; they will be undefined";
        return result;
    }

    // Foo.Active, as the typed registration offered, and Foo.State.Active.
    const QMetaObject* mo = replica->metaObject();
    for (int i = mo->enumeratorOffset(); i < mo->enumeratorCount(); ++i) {
        const QMetaEnum metaEnum = mo->enumerator(i);
        QJSValue scoped = engine->newObject();
        for (int k = 0; k < metaEnum.keyCount(); ++k) {
            const QString key = QString::fromUtf8(metaEnum.key(k));
            scoped.setProperty(key, metaEnum.value(k));
            result.setProperty(key, metaEnum.value(k));
        }
        result.setProperty(QString::fromUtf8(metaEnum.enumName()), scoped);
    }
    return result;
}

QObject* LogosQmlBridge::model(const QString& moduleName, const QString& modelName,
                                bool prefetch)
{
    const QString key = moduleName + QLatin1Char('/') + modelName;
    auto it = m_modelReplicas.constFind(key);
    if (it != m_modelReplicas.cend()) {
        if (auto* obj = static_cast<QObject*>(it.value())) {
            QQmlEngine::setObjectOwnership(obj, QQmlEngine::CppOwnership);
        }
        return static_cast<QObject*>(it.value());
    }

    auto* node = getOrCreateNode(moduleName);
    if (!node) {
        qCWarning(lcQmlBridge) << "model: no node for" << moduleName;
        return nullptr;
    }

    const auto initialAction = prefetch ? QtRemoteObjects::PrefetchData
                                        : QtRemoteObjects::FetchRootSize;
    QAbstractItemModelReplica* m = node->acquireModel(key, initialAction);
    if (!m) {
        qCWarning(lcQmlBridge) << "model: acquireModel failed for" << key;
        return nullptr;
    }
    m_modelReplicas[key] = m;
    // A prefetched model is wanted whole: rows its fetches missed are asked
    // for again, or their delegates stay empty.
    if (prefetch)
        logos::refillReplicaRows(m);

    QObject* asObj = static_cast<QObject*>(m);
    QQmlEngine::setObjectOwnership(asObj, QQmlEngine::CppOwnership);
    return asObj;
}

bool LogosQmlBridge::isViewModuleReady(const QString& moduleName) const
{
    auto it = m_replicas.constFind(moduleName);
    if (it == m_replicas.cend() || !it.value()) return false;
    return it.value()->state() == QRemoteObjectReplica::Valid;
}

void LogosQmlBridge::replayViewModuleState()
{
    for (auto it = m_replicas.cbegin(); it != m_replicas.cend(); ++it) {
        if (it.value() && it.value()->state() == QRemoteObjectReplica::Valid)
            emit viewModuleReadyChanged(it.key(), true);
    }
}

void LogosQmlBridge::setViewModuleSocket(const QString& moduleName,
                                         const QString& socketName,
                                         const QString& sourceName)
{
    setViewModuleSocket(moduleName, socketName, sourceName, QString());
}

void LogosQmlBridge::setViewModuleSocket(const QString& moduleName,
                                         const QString& socketName,
                                         const QString& sourceName,
                                         const QString& secret)
{
    const QString source = sourceName.isEmpty() ? moduleName : sourceName;
    auto currentIt = m_viewModuleSockets.constFind(moduleName);
    if (currentIt != m_viewModuleSockets.cend() && currentIt.value() == socketName
        && m_viewModuleSources.value(moduleName) == source
        && m_viewModuleSecrets.value(moduleName) == secret) {
        return;
    }
    dropViewModuleCaches(moduleName);
    m_viewModuleSockets[moduleName] = socketName;
    m_viewModuleSources[moduleName] = source;
    m_viewModuleSecrets[moduleName] = secret;
}

void LogosQmlBridge::notifyViewModuleCrashed(const QString& moduleName)
{
    qCWarning(lcQmlBridge) << "view module crashed" << moduleName;
    dropViewModuleCaches(moduleName);
    emit viewModuleReadyChanged(moduleName, false);
    emit viewModuleCrashed(moduleName);
}

bool LogosQmlBridge::onModuleEvent(const QString& moduleName, const QString& eventName)
{
    // This runs from Component.onCompleted, i.e. while the QML view is being
    // built — which in Basecamp is immediately after PluginLoader has *spawned*
    // the core dependency's host process, and well before that process has
    // called listen(). It therefore must not ask "is the module connected?"
    // and must not block waiting for a replica.
    //
    // It used to do both: `if (!client->isConnected()) return false;` followed
    // by a blocking requestObject(). Once logos-protocol 1238316 made
    // isConnected() truthful, that guard started refusing every subscription
    // made at view-construction time, one shot, with nothing recorded and no
    // retry — so QML events never arrived while method calls kept working
    // (calls reach the replica by a path that never asks). Reverting 1238316 is
    // not the answer; it removed ~417 s (macOS) / 361 s (Linux) of blocked GUI
    // thread at startup. The subscription becomes deferrable instead.
    if (!m_logosAPI) {
        qCWarning(lcQmlBridge) << "onModuleEvent: LogosAPI not available";
        return false;
    }
    warnCoreAccessDeprecated("onModuleEvent");
    if (moduleName.isEmpty() || eventName.isEmpty()) {
        qCWarning(lcQmlBridge) << "onModuleEvent: empty module or event name"
                   << moduleName << eventName;
        return false;
    }
    if (m_viewModuleSockets.contains(moduleName)) {
        // A view module's signals come off its typed replica, not the IPC event
        // channel; subscribing here would wait forever for something that never
        // publishes on that name.
        // One formatted string, not a stream of operands: QDebug quotes each
        // QString it is given and separates operands with a space, which turns
        // the QML snippet below into logos.module(" "chat_module" ") — the one
        // part of this message a reader is meant to copy.
        qCWarning(lcQmlBridge).noquote()
            << QStringLiteral("LogosQmlBridge::onModuleEvent: %1 is a VIEW module -- "
                              "use logos.module(\"%1\") and a Connections block for "
                              "its signals").arg(moduleName);
        return false;
    }

    LogosAPIClient* client = m_logosAPI->getClient(moduleName);
    if (!client) {
        qCWarning(lcQmlBridge) << "onModuleEvent: no client for" << moduleName;
        return false;
    }

    // Idempotent: QML may re-run Component.onCompleted. But CHECK the record
    // against the registry rather than trusting it — a subscription this bridge
    // believes is live may have been dropped underneath it, and short-circuiting
    // on a stale record would turn a legitimate re-subscribe into a silent
    // success that never arms. Unknown means the registry is not tracking that
    // id at all, so fall through and subscribe again.
    const QPair<QString, QString> key(moduleName, eventName);
    auto known = m_eventSubscriptions.constFind(key);
    if (known != m_eventSubscriptions.constEnd()) {
        if (client->eventSubscriptionState(known.value()) != LogosSubscriptionState::Unknown)
            return true;
        qCDebug(lcQmlBridge) << "stale subscription, re-subscribing"
                             << moduleName << "::" << eventName;
        m_eventSubscriptions.remove(key);
    }

    QPointer<LogosQmlBridge> self(this);
    const QString mod = moduleName;
    // Non-blocking by construction: no isConnected() probe, no requestObject(),
    // no nested event loop on this path. The subscription is armed by the
    // transport when the module becomes reachable, and the layer below owns the
    // diagnostics (warn once on deferral, log on arm, warn loudly if it ever
    // becomes impossible).
    const quint64 id = client->onEventWhenAvailable(
        moduleName, eventName,
        [self, mod](const QString& event, const QVariantList& data) {
            if (self)
                emit self->moduleEventReceived(mod, event, data);
        },
        [self, key](bool armed) {
            // Abandoned subscriptions must not linger in the de-dupe set, or a
            // later retry from QML would be swallowed as a duplicate.
            if (self && !armed)
                self->m_eventSubscriptions.remove(key);
        });
    if (!id) {
        qCWarning(lcQmlBridge) << "onModuleEvent: subscription refused for"
                   << moduleName << "::" << eventName;
        return false;
    }
    m_eventSubscriptions.insert(key, id);

    return true;
}

QStringList LogosQmlBridge::pendingEventSubscriptions() const
{
    if (!m_logosAPI) return QStringList();
    QStringList out;
    QSet<QString> seen;
    for (auto it = m_eventSubscriptions.keyBegin(), end = m_eventSubscriptions.keyEnd();
         it != end; ++it) {
        const QString& module = (*it).first;
        if (seen.contains(module)) continue;
        seen.insert(module);
        if (LogosAPIClient* client = m_logosAPI->getClient(module))
            out += client->pendingEventSubscriptions();
    }
    return out;
}

// ── Helpers ─────────────────────────────────────────────────────────────────

QString LogosQmlBridge::serializeResultForTesting(const QVariant& result)
{
    if (!result.isValid()) return QStringLiteral("null");

    // Serialize with logos-protocol's canonical QVariant->JSON converter, the
    // same one every transport (lp/std/cdylib) already uses, so ALL types
    // round-trip to QML/JS identically: scalars as bare literals, containers
    // preserved, integers kept as integers (not degraded to double), bytes in
    // the tagged {"_bytes":...} form, and the custom LogosResult metatype as
    // {success, value, error}. QJsonValue::fromVariant (used previously) could
    // not convert a LogosResult — it silently degraded a `result`-type return
    // to the literal "null" — and lost int64 precision.
    return QString::fromStdString(logos::qvariantToNlohmann(result).dump());
}

QRemoteObjectNode* LogosQmlBridge::getOrCreateNode(const QString& moduleName)
{
    auto it = m_replicaNodes.constFind(moduleName);
    if (it != m_replicaNodes.cend()) return it.value();

    auto socketIt = m_viewModuleSockets.constFind(moduleName);
    if (socketIt == m_viewModuleSockets.cend()) {
        qCWarning(lcQmlBridge) << "no socket registered for view module" << moduleName;
        return nullptr;
    }

    auto* node = new QRemoteObjectNode(this);
    const QString secret = m_viewModuleSecrets.value(moduleName);
    if (secret.isEmpty()) {
        node->connectToNode(QUrl(QStringLiteral("local:") + socketIt.value()));
    } else {
        auto* socket = new QLocalSocket(node);
        QObject::connect(socket, &QLocalSocket::connected, socket, [socket, secret]() {
            socket->write(secret.toUtf8() + '\n');
        });
        QObject::connect(socket, &QLocalSocket::readyRead, socket, [this, socket, node, moduleName]() {
            if (socket->bytesAvailable() < 3) return;
            const QByteArray ack = socket->read(3);
            QObject::disconnect(socket, &QLocalSocket::readyRead, socket, nullptr);
            if (ack != "ok\n") {
                qCWarning(lcQmlBridge) << "view module" << moduleName << "refused the connection";
                socket->abort();
                return;
            }
            node->addClientSideConnection(socket);
            QPointer<QRemoteObjectNode> current(node);
            QObject::connect(socket, &QLocalSocket::disconnected, this, [this, current, moduleName]() {
                QMetaObject::invokeMethod(this, [this, current, moduleName]() {
                    if (current && m_replicaNodes.value(moduleName) == current.data())
                        notifyViewModuleCrashed(moduleName);
                }, Qt::QueuedConnection);
            });
        });
        socket->connectToServer(socketIt.value());
    }
    m_replicaNodes[moduleName] = node;
    return node;
}

bool LogosQmlBridge::hasViewModuleSocket(const QString& moduleName) const
{
    return m_viewModuleSockets.contains(moduleName);
}

QString LogosQmlBridge::viewModuleSocket(const QString& moduleName) const
{
    return m_viewModuleSockets.value(moduleName);
}

QString LogosQmlBridge::viewModuleSource(const QString& moduleName) const
{
    return m_viewModuleSources.value(moduleName);
}

void LogosQmlBridge::dropViewModuleCaches(const QString& moduleName)
{
    if (auto repIt = m_replicas.find(moduleName); repIt != m_replicas.end()) {
        delete repIt.value();
        m_replicas.erase(repIt);
    }

    const QString prefix = moduleName + QLatin1Char('/');
    for (auto mIt = m_modelReplicas.begin(); mIt != m_modelReplicas.end(); ) {
        if (mIt.key().startsWith(prefix)) {
            delete reinterpret_cast<QObject*>(mIt.value());
            mIt = m_modelReplicas.erase(mIt);
        } else {
            ++mIt;
        }
    }

    // The node last, and now rather than deleteLater(). Deleting the node
    // unregisters the enum types its replica registered process-wide as
    // "<Source>::<Enum>"; a replica destroyed after that registers them again,
    // and the next connection to the backend is then refused them — QtRO
    // skips an enum whose name is taken — so its QML enums read undefined.
    if (auto nodeIt = m_replicaNodes.find(moduleName); nodeIt != m_replicaNodes.end()) {
        delete nodeIt.value();
        m_replicaNodes.erase(nodeIt);
    }
}
