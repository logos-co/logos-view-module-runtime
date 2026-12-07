#pragma once

#include <logos/qt/app_route_session.hpp>
#include <logos/qt/cbor_list_model.hpp>
#include <logos/qt/contract_desc.hpp>
#include <logos/qt/dynamic_replica.hpp>
#include <logos/qt/pending_call.hpp>

#include "LogosFileStream.h"

#include <QHash>
#include <QJSEngine>
#include <QJSValue>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <cstdint>
#include <functional>
#include <memory>

class LogosIntentRouter;

// ── LogosQmlBridge (v2 — logos-core-nim) ─────────────────────────────────────
//
// Host-shell Qt6 / QML bridge layered on `LogosSdkQt::qt` (`logos::qt`):
//   - Zero `Qt6::RemoteObjects`, zero legacy `LogosAPI` / `TokenManager`.
//   - Preserves all five Basecamp QML idioms:
//       1. `logos.module("<app>_backend")`       -> `logos::qt::DynamicReplica*`
//       2. `logos.model("<app>_backend", "m", p)` -> `logos::qt::CborListModel*`
//       3. `logos.watch(pending, onOk, onErr, onProgress)` (and `.then()` Promises)
//       4. `logos.request(intent, params, cb)` / `logos.respond(...)` (frozen intent surface)
//       5. `logos.isViewModuleReady(name)` / `onViewModuleReadyChanged` / `onViewModuleCrashed`
//   - Adds `logos.streamUpload(fileToken, moduleName, options, onOk, onErr, onProgress)` for
//     sandboxed UI backends (`storage_ui_backend`) reading host-picked files in bounded chunks.
class LogosQmlBridge : public QObject {
    Q_OBJECT
public:
    explicit LogosQmlBridge(QObject* parent = nullptr);
    ~LogosQmlBridge() override;

    // ── View module QML surface ─────────────────────────────────────────
    Q_INVOKABLE QObject* module(const QString& moduleName);

    Q_INVOKABLE QObject* model(const QString& moduleName,
                               const QString& modelName,
                               bool prefetch = false);

    Q_INVOKABLE bool isViewModuleReady(const QString& moduleName) const;

    // Watches a `LogosPendingCall*` returned by a replica method call.
    // Supports optional `onError` and `onProgress` (`publish_scoped`) callbacks.
    Q_INVOKABLE void watch(const QVariant& pendingCall,
                           QJSValue onSuccess,
                           QJSValue onError = QJSValue(),
                           QJSValue onProgress = QJSValue());

    // Chunked Powerbox file upload helper for sandboxed UI backends ([AD-7], §2.3).
    Q_INVOKABLE void streamUpload(const QString& fileToken,
                                  const QString& moduleName,
                                  const QVariantMap& options,
                                  QJSValue onSuccess,
                                  QJSValue onError = QJSValue(),
                                  QJSValue onProgress = QJSValue());

    // ── App-to-app intents — THE FROZEN SURFACE ─────────────────────────
    Q_INVOKABLE void request(const QString& intent,
                             const QVariantMap& params,
                             QJSValue callback);

    Q_INVOKABLE void respond(const QString& requestId,
                             bool ok,
                             const QVariant& data,
                             const QString& error);

    // ── Host-side API — NOT reachable from QML (no Q_INVOKABLE / slots) ─
    //
    // Registers a 1:1 scoped app route session + parsed `.lcnbd` description for
    // `moduleName` (per [BC-C2]). Replaces any prior registration for `moduleName`.
    void registerViewModule(const QString& moduleName,
                            std::shared_ptr<logos::qt::IAppRouteSession> session,
                            std::shared_ptr<logos::qt::ContractDescription> desc,
                            const QStringList& prefetchModels = QStringList());

    // Registers `aliasName` (e.g. `"delivery_demo"`) as an alias for an already-registered
    // canonical backend module (e.g. `"delivery_demo_backend"`) so both share the exact same
    // hydrated DynamicReplica, CborListModel cache, readiness state, and crash/ready signals.
    void registerViewModuleAlias(const QString& aliasName, const QString& canonicalName);

    void unregisterViewModule(const QString& moduleName);
    bool hasViewModule(const QString& moduleName) const;

    // Hydrates view state (and any configured prefetch models) before QML `setSource`.
    // `done` is called exactly once and always asynchronously.
    void prepareViewModule(const QString& moduleName,
                           int timeoutMs,
                           std::function<void(bool ok, const QString& error)> done);

    // Re-emits `viewModuleReadyChanged(name, true)` for every ready module (hot-reload).
    void replayViewModuleState();

    // Cancels all in-flight RPCs across registered replicas and bumps stream generation.
    void abandonPendingCalls();

    // Notifies QML that a view module backend crashed / session ended unexpectedly.
    void notifyViewModuleCrashed(const QString& moduleName);

    // Intent host-side API (trust boundary preserved identically from v1).
    void setIntentRouter(LogosIntentRouter* router);
    int deliverIntentRequest(const QString& requestId,
                             const QString& intent,
                             const QVariantMap& params,
                             const QString& requesterName);
    void deliverIntentResult(const QString& requestId, const QVariantMap& envelope);
    void abandonPendingIntents();
    QStringList pendingIntentRequestIds() const;

    // Host-side Powerbox file stream provider seam (NOT reachable from QML).
    void setFileStreamProvider(logos::view::IFileStreamProvider* provider);

signals:
    void viewModuleReadyChanged(const QString& moduleName, bool ready);
    void viewModuleCrashed(const QString& moduleName);

    // FROZEN intent provider signal.
    void intentRequested(const QString& requestId,
                         const QString& intent,
                         const QVariantMap& params,
                         const QString& requesterName);

private:
    struct ViewModuleEntry {
        std::shared_ptr<logos::qt::IAppRouteSession> session;
        std::shared_ptr<logos::qt::ContractDescription> desc;
        QStringList prefetch_models;
        QPointer<logos::qt::DynamicReplica> replica;
        QMap<QString, QPointer<logos::qt::CborListModel>> models;
    };

    struct PendingIntent {
        QJSValue callback;
        QPointer<QJSEngine> engine;
        quint64 generation = 0;
    };

    QString resolveModuleName(const QString& moduleName) const;
    QStringList aliasesFor(const QString& canonicalName) const;
    void dropViewModuleCaches(const QString& moduleName);
    void failIntentLocally(const QString& requestId, const QString& errorCode);
    void failStreamAsync(QJSValue onError,
                         QPointer<QJSEngine> engine,
                         quint64 gen,
                         const QString& code,
                         const QString& message);

    QMap<QString, ViewModuleEntry> m_viewModules;
    QHash<QString, QString> m_moduleAliases;

    LogosIntentRouter* m_intentRouter = nullptr;
    QHash<QString, PendingIntent> m_pendingIntents;
    quint64 m_intentGeneration = 0;

    logos::view::IFileStreamProvider* m_fileStreamProvider = nullptr;
    quint64 m_streamGeneration = 0;
};
