#include "LogosQmlBridge.h"

#include "LogosIntent.h"
#include "LogosIntentRouter.h"

#include <QLoggingCategory>
#include <QMetaObject>
#include <QQmlEngine>
#include <QUuid>

#include <algorithm>
#include <memory>

Q_LOGGING_CATEGORY(lcQmlBridge, "logos.qmlbridge", QtWarningMsg)

namespace {

QVariant flattenForCrossEngine(const QVariant& v) {
    if (v.userType() == qMetaTypeId<QJSValue>()) {
        return v.value<QJSValue>().toVariant();
    }
    return v;
}

}  // namespace

LogosQmlBridge::LogosQmlBridge(QObject* parent)
    : QObject(parent) {}

LogosQmlBridge::~LogosQmlBridge() {
    m_pendingIntents.clear();
    ++m_streamGeneration;

    if (m_intentRouter) {
        LogosIntentRouter* router = m_intentRouter;
        m_intentRouter = nullptr;
        router->bridgeDestroyed(this);
    }

    const QStringList modules = m_viewModules.keys();
    for (const QString& mod : modules) {
        dropViewModuleCaches(mod);
    }
    m_viewModules.clear();
}

// ── View Module Registration & Lifecycle (Host-Side) ─────────────────────────

void LogosQmlBridge::registerViewModule(const QString& moduleName,
                                        std::shared_ptr<logos::qt::IAppRouteSession> session,
                                        std::shared_ptr<logos::qt::ContractDescription> desc,
                                        const QStringList& prefetchModels) {
    if (moduleName.isEmpty() || !session || !desc) {
        qCWarning(lcQmlBridge) << "registerViewModule: invalid arguments for" << moduleName;
        return;
    }

    dropViewModuleCaches(moduleName);

    ViewModuleEntry entry;
    entry.session = session;
    entry.desc = std::move(desc);
    entry.prefetch_models = prefetchModels;

    QPointer<LogosQmlBridge> self(this);
    const QString mod = moduleName;
    session->setSessionEndedCallback([self, mod](std::uint8_t /*code*/, std::string_view /*msg*/) {
        if (self.isNull()) return;
        QMetaObject::invokeMethod(
            self.data(),
            [self, mod]() {
                if (self && self->m_viewModules.contains(mod)) {
                    self->notifyViewModuleCrashed(mod);
                }
            },
            Qt::QueuedConnection);
    });

    m_viewModules.insert(moduleName, std::move(entry));
}

void LogosQmlBridge::registerViewModuleAlias(const QString& aliasName, const QString& canonicalName) {
    if (aliasName.isEmpty() || canonicalName.isEmpty() || aliasName == canonicalName) return;
    if (!m_viewModules.contains(canonicalName)) {
        qCWarning(lcQmlBridge) << "registerViewModuleAlias: canonical module not registered:" << canonicalName;
        return;
    }
    m_moduleAliases.insert(aliasName, canonicalName);
}

QString LogosQmlBridge::resolveModuleName(const QString& moduleName) const {
    auto it = m_moduleAliases.constFind(moduleName);
    if (it != m_moduleAliases.cend()) return it.value();
    return moduleName;
}

QStringList LogosQmlBridge::aliasesFor(const QString& canonicalName) const {
    QStringList out;
    for (auto it = m_moduleAliases.cbegin(); it != m_moduleAliases.cend(); ++it) {
        if (it.value() == canonicalName) out.append(it.key());
    }
    return out;
}

void LogosQmlBridge::unregisterViewModule(const QString& moduleName) {
    const QString canonical = resolveModuleName(moduleName);
    dropViewModuleCaches(canonical);
    m_viewModules.remove(canonical);
    for (const QString& alias : aliasesFor(canonical)) {
        m_moduleAliases.remove(alias);
    }
}

bool LogosQmlBridge::hasViewModule(const QString& moduleName) const {
    return m_viewModules.contains(resolveModuleName(moduleName));
}

void LogosQmlBridge::dropViewModuleCaches(const QString& moduleName) {
    auto it = m_viewModules.find(moduleName);
    if (it == m_viewModules.end()) return;

    for (auto mIt = it->models.begin(); mIt != it->models.end(); ++mIt) {
        if (!mIt.value().isNull()) {
            delete mIt.value().data();
        }
    }
    it->models.clear();

    if (!it->replica.isNull()) {
        delete it->replica.data();
        it->replica.clear();
    }
}

QObject* LogosQmlBridge::module(const QString& moduleName) {
    const QString canonical = resolveModuleName(moduleName);
    auto it = m_viewModules.find(canonical);
    if (it == m_viewModules.end()) {
        qCWarning(lcQmlBridge) << "module: no registered view module" << moduleName;
        return nullptr;
    }
    if (it->replica.isNull()) {
        auto* rep = new logos::qt::DynamicReplica(it->session, it->desc, this);
        QQmlEngine::setObjectOwnership(rep, QQmlEngine::CppOwnership);
        it->replica = rep;
    }
    QQmlEngine::setObjectOwnership(it->replica.data(), QQmlEngine::CppOwnership);
    return it->replica.data();
}

QObject* LogosQmlBridge::model(const QString& moduleName, const QString& modelName, bool prefetch) {
    const QString canonical = resolveModuleName(moduleName);
    auto it = m_viewModules.find(canonical);
    if (it == m_viewModules.end()) {
        qCWarning(lcQmlBridge) << "model: no registered view module" << moduleName;
        return nullptr;
    }

    auto mIt = it->models.find(modelName);
    if (mIt != it->models.end() && !mIt.value().isNull()) {
        QQmlEngine::setObjectOwnership(mIt.value().data(), QQmlEngine::CppOwnership);
        return mIt.value().data();
    }

    const auto* mdesc = it->desc->find_model(modelName.toUtf8().toStdString());
    if (!mdesc) {
        qCWarning(lcQmlBridge) << "model: unknown model" << modelName << "in module" << moduleName;
        return nullptr;
    }

    auto* listModel = new logos::qt::CborListModel(it->session, it->desc, *mdesc, this);
    QQmlEngine::setObjectOwnership(listModel, QQmlEngine::CppOwnership);
    it->models.insert(modelName, listModel);
    listModel->start(prefetch);
    return listModel;
}

bool LogosQmlBridge::isViewModuleReady(const QString& moduleName) const {
    auto it = m_viewModules.constFind(resolveModuleName(moduleName));
    if (it == m_viewModules.cend() || it->replica.isNull()) return false;
    return it->replica->isReady();
}

void LogosQmlBridge::prepareViewModule(const QString& moduleName,
                                       int timeoutMs,
                                       std::function<void(bool ok, const QString& error)> done) {
    const QString canonical = resolveModuleName(moduleName);
    auto it = m_viewModules.find(canonical);
    if (it == m_viewModules.end()) {
        if (done) {
            QMetaObject::invokeMethod(
                this,
                [done = std::move(done), moduleName]() {
                    done(false, QStringLiteral("view module not registered: ") + moduleName);
                },
                Qt::QueuedConnection);
        }
        return;
    }

    auto* rep = qobject_cast<logos::qt::DynamicReplica*>(module(canonical));
    if (!rep) {
        if (done) {
            QMetaObject::invokeMethod(
                this,
                [done = std::move(done)]() { done(false, QStringLiteral("failed to construct replica")); },
                Qt::QueuedConnection);
        }
        return;
    }

    // Acquire any prefetch models so their snapshots run concurrently with get_view_state.
    QList<logos::qt::CborListModel*> prefetch_list;
    for (const QString& mname : it->prefetch_models) {
        if (auto* lm = qobject_cast<logos::qt::CborListModel*>(model(canonical, mname, true))) {
            prefetch_list.append(lm);
        }
    }

    struct JoinState {
        int remaining = 0;
        bool failed = false;
        QString first_error;
        bool emitted = false;
    };
    auto join = std::make_shared<JoinState>();
    join->remaining = 1 + static_cast<int>(prefetch_list.size());

    QPointer<LogosQmlBridge> self(this);
    auto finish_one = [self, canonical, join, done](bool ok, const QString& err) {
        if (join->emitted) return;
        if (!ok && !join->failed) {
            join->failed = true;
            join->first_error = err;
        }
        if (--join->remaining == 0) {
            join->emitted = true;
            if (!join->failed && self) {
                emit self->viewModuleReadyChanged(canonical, true);
                for (const QString& alias : self->aliasesFor(canonical)) {
                    emit self->viewModuleReadyChanged(alias, true);
                }
            }
            if (done) done(!join->failed, join->first_error);
        }
    };

    rep->prepare(timeoutMs, finish_one);
    for (logos::qt::CborListModel* lm : prefetch_list) {
        lm->whenReady(finish_one);
    }
}

void LogosQmlBridge::replayViewModuleState() {
    for (auto it = m_viewModules.cbegin(); it != m_viewModules.cend(); ++it) {
        if (!it->replica.isNull() && it->replica->isReady()) {
            emit viewModuleReadyChanged(it.key(), true);
            for (const QString& alias : aliasesFor(it.key())) {
                emit viewModuleReadyChanged(alias, true);
            }
        }
    }
}

void LogosQmlBridge::abandonPendingCalls() {
    ++m_streamGeneration;
    for (auto it = m_viewModules.begin(); it != m_viewModules.end(); ++it) {
        if (!it->replica.isNull()) {
            it->replica->invalidateGeneration();
        }
    }
}

void LogosQmlBridge::notifyViewModuleCrashed(const QString& moduleName) {
    const QString canonical = resolveModuleName(moduleName);
    qCWarning(lcQmlBridge) << "view module crashed:" << canonical;
    dropViewModuleCaches(canonical);
    emit viewModuleReadyChanged(canonical, false);
    emit viewModuleCrashed(canonical);
    for (const QString& alias : aliasesFor(canonical)) {
        emit viewModuleReadyChanged(alias, false);
        emit viewModuleCrashed(alias);
    }
}

// ── Async Watch & Chunked File Stream Upload ─────────────────────────────────

void LogosQmlBridge::watch(const QVariant& pendingCall,
                           QJSValue onSuccess,
                           QJSValue onError,
                           QJSValue onProgress) {
    QObject* obj = nullptr;
    if (pendingCall.userType() == qMetaTypeId<QJSValue>()) {
        obj = pendingCall.value<QJSValue>().toQObject();
    } else {
        obj = pendingCall.value<QObject*>();
    }

    auto* call = qobject_cast<logos::qt::LogosPendingCall*>(obj);
    if (!call) {
        if (onError.isCallable()) {
            QPointer<QJSEngine> eng = qjsEngine(this);
            QMetaObject::invokeMethod(
                this,
                [onError, eng]() mutable {
                    if (eng.isNull()) return;
                    QVariantMap err;
                    err.insert(QStringLiteral("kind"), QStringLiteral("runtime"));
                    err.insert(QStringLiteral("code"), QStringLiteral("INVALID_PARAMS"));
                    err.insert(QStringLiteral("message"),
                               QStringLiteral("logos.watch: argument is not a LogosPendingCall"));
                    onError.call(QJSValueList() << eng->toScriptValue(QVariant(err)));
                },
                Qt::QueuedConnection);
        }
        return;
    }

    QJSEngine* eng = qjsEngine(this);
    if (!eng) eng = qjsEngine(call);
    call->attachWatch(std::move(onSuccess), std::move(onError), std::move(onProgress), eng);
}

void LogosQmlBridge::setFileStreamProvider(logos::view::IFileStreamProvider* provider) {
    m_fileStreamProvider = provider;
}

void LogosQmlBridge::failStreamAsync(QJSValue onError,
                                     QPointer<QJSEngine> engine,
                                     quint64 gen,
                                     const QString& code,
                                     const QString& message) {
    if (!onError.isCallable()) return;
    QPointer<LogosQmlBridge> self(this);
    QMetaObject::invokeMethod(
        this,
        [self, onError, engine, gen, code, message]() mutable {
            if (self.isNull() || self->m_streamGeneration != gen || engine.isNull()) return;
            QVariantMap err;
            err.insert(QStringLiteral("kind"), QStringLiteral("runtime"));
            err.insert(QStringLiteral("code"), code);
            err.insert(QStringLiteral("message"), message);
            onError.call(QJSValueList() << engine->toScriptValue(QVariant(err)));
        },
        Qt::QueuedConnection);
}

void LogosQmlBridge::streamUpload(const QString& fileToken,
                                  const QString& moduleName,
                                  const QVariantMap& options,
                                  QJSValue onSuccess,
                                  QJSValue onError,
                                  QJSValue onProgress) {
    QPointer<QJSEngine> engine = qjsEngine(this);
    const quint64 gen = m_streamGeneration;

    if (!m_fileStreamProvider) {
        failStreamAsync(std::move(onError), engine, gen, QStringLiteral("UNAVAILABLE"),
                        QStringLiteral("no file stream provider configured"));
        return;
    }

    const auto meta = m_fileStreamProvider->describeToken(fileToken);
    if (!meta.valid) {
        failStreamAsync(std::move(onError), engine, gen, QStringLiteral("NOT_FOUND"),
                        QStringLiteral("invalid or expired file token"));
        return;
    }

    auto* rep = qobject_cast<logos::qt::DynamicReplica*>(module(moduleName));
    if (!rep) {
        failStreamAsync(std::move(onError), engine, gen, QStringLiteral("NOT_READY"),
                        QStringLiteral("view module not available: ") + moduleName);
        return;
    }

    const QString initMethod = options.value(QStringLiteral("initMethod"), QStringLiteral("upload_init")).toString();
    const QString chunkMethod =
        options.value(QStringLiteral("chunkMethod"), QStringLiteral("upload_chunk")).toString();
    const QString finalizeMethod =
        options.value(QStringLiteral("finalizeMethod"), QStringLiteral("upload_finalize")).toString();
    const int chunkSize = std::clamp(options.value(QStringLiteral("chunkSize"), 65536).toInt(), 1024, 4 * 1024 * 1024);

    QVariantMap initParams = options.value(QStringLiteral("initParams")).toMap();
    if (!initParams.contains(QStringLiteral("filename"))) {
        initParams.insert(QStringLiteral("filename"), meta.filename);
    }

    struct UploadCtx {
        QPointer<LogosQmlBridge> bridge;
        QPointer<logos::qt::DynamicReplica> replica;
        QPointer<QJSEngine> engine;
        quint64 gen = 0;
        QString fileToken;
        QString chunkMethod;
        QString finalizeMethod;
        qint64 totalBytes = 0;
        qint64 offset = 0;
        int chunkSize = 65536;
        QVariant sessionId;
        QJSValue onSuccess;
        QJSValue onError;
        QJSValue onProgress;
    };

    auto ctx = std::make_shared<UploadCtx>();
    ctx->bridge = this;
    ctx->replica = rep;
    ctx->engine = engine;
    ctx->gen = gen;
    ctx->fileToken = fileToken;
    ctx->chunkMethod = chunkMethod;
    ctx->finalizeMethod = finalizeMethod;
    ctx->totalBytes = meta.totalBytes;
    ctx->chunkSize = chunkSize;
    ctx->onSuccess = std::move(onSuccess);
    ctx->onError = std::move(onError);
    ctx->onProgress = std::move(onProgress);

    auto pumpNext = std::make_shared<std::function<void()>>();
    *pumpNext = [ctx, pumpNext]() {
        if (ctx->bridge.isNull() || ctx->replica.isNull() ||
            ctx->bridge->m_streamGeneration != ctx->gen || !ctx->bridge->m_fileStreamProvider) {
            return;
        }

        if (ctx->offset >= ctx->totalBytes) {
            // Finalize
            QVariantMap finParams;
            finParams.insert(QStringLiteral("session"), ctx->sessionId);
            auto* finCall = ctx->replica->invokeByName(ctx->finalizeMethod, finParams);
            finCall->attachCppCallback([ctx, finCall](bool ok, const QVariant& val, const QVariantMap& err) {
                if (finCall) finCall->deleteLater();
                if (ctx->bridge.isNull() || ctx->bridge->m_streamGeneration != ctx->gen || ctx->engine.isNull()) {
                    return;
                }
                if (ok) {
                    if (ctx->onSuccess.isCallable()) {
                        ctx->onSuccess.call(QJSValueList() << ctx->engine->toScriptValue(val));
                    }
                } else if (ctx->onError.isCallable()) {
                    ctx->onError.call(QJSValueList() << ctx->engine->toScriptValue(QVariant(err)));
                }
            });
            return;
        }

        bool readOk = false;
        const QByteArray chunk =
            ctx->bridge->m_fileStreamProvider->readChunk(ctx->fileToken, ctx->offset, ctx->chunkSize, &readOk);
        if (!readOk) {
            ctx->bridge->failStreamAsync(ctx->onError, ctx->engine, ctx->gen, QStringLiteral("UNKNOWN_ERROR"),
                                         QStringLiteral("failed to read file chunk"));
            return;
        }

        const qint64 nextOffset = ctx->offset + chunk.size();
        QVariantMap chunkParams;
        chunkParams.insert(QStringLiteral("session"), ctx->sessionId);
        chunkParams.insert(QStringLiteral("data"), chunk);

        auto* chunkCall = ctx->replica->invokeByName(ctx->chunkMethod, chunkParams);
        chunkCall->attachCppCallback(
            [ctx, pumpNext, nextOffset, chunkCall](bool ok, const QVariant& /*val*/, const QVariantMap& err) {
                if (chunkCall) chunkCall->deleteLater();
                if (ctx->bridge.isNull() || ctx->bridge->m_streamGeneration != ctx->gen || ctx->engine.isNull()) {
                    return;
                }
                if (!ok) {
                    if (ctx->onError.isCallable()) {
                        ctx->onError.call(QJSValueList() << ctx->engine->toScriptValue(QVariant(err)));
                    }
                    return;
                }
                ctx->offset = nextOffset;
                if (ctx->onProgress.isCallable()) {
                    QVariantMap prog;
                    prog.insert(QStringLiteral("bytes"), static_cast<qlonglong>(ctx->offset));
                    prog.insert(QStringLiteral("total"), static_cast<qlonglong>(ctx->totalBytes));
                    ctx->onProgress.call(QJSValueList() << ctx->engine->toScriptValue(QVariant(prog)));
                }
                (*pumpNext)();
            });
    };

    auto* initCall = rep->invokeByName(initMethod, initParams);
    initCall->attachCppCallback([ctx, pumpNext, initCall](bool ok, const QVariant& val, const QVariantMap& err) {
        if (initCall) initCall->deleteLater();
        if (ctx->bridge.isNull() || ctx->bridge->m_streamGeneration != ctx->gen || ctx->engine.isNull()) {
            return;
        }
        if (!ok) {
            if (ctx->onError.isCallable()) {
                ctx->onError.call(QJSValueList() << ctx->engine->toScriptValue(QVariant(err)));
            }
            return;
        }
        const QVariantMap imap = val.toMap();
        ctx->sessionId = imap.contains(QStringLiteral("session"))
                             ? imap.value(QStringLiteral("session"))
                             : imap.value(QStringLiteral("session_id"));
        (*pumpNext)();
    });
}

// ── App-to-app Intents (Frozen Surface — Preserved Verbatim) ─────────────────

void LogosQmlBridge::setIntentRouter(LogosIntentRouter* router) {
    m_intentRouter = router;
}

void LogosQmlBridge::failIntentLocally(const QString& requestId, const QString& errorCode) {
    deliverIntentResult(requestId, logos::intent::makeEnvelope(false, QVariant(), errorCode));
}

void LogosQmlBridge::request(const QString& intent, const QVariantMap& params, QJSValue callback) {
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);

    PendingIntent pending;
    pending.callback = callback;
    pending.engine = qjsEngine(this);
    pending.generation = m_intentGeneration;
    m_pendingIntents.insert(requestId, pending);

    if (!m_intentRouter) {
        failIntentLocally(requestId, logos::intent::errUnavailable());
        return;
    }

    m_intentRouter->routeIntent(this, requestId, intent, params);
}

void LogosQmlBridge::respond(const QString& requestId, bool ok, const QVariant& data, const QString& error) {
    if (!m_intentRouter) return;
    m_intentRouter->routeIntentResponse(this, requestId, ok, flattenForCrossEngine(data), error);
}

int LogosQmlBridge::deliverIntentRequest(const QString& requestId,
                                         const QString& intent,
                                         const QVariantMap& params,
                                         const QString& requesterName) {
    const int receivers = this->receivers(SIGNAL(intentRequested(QString, QString, QVariantMap, QString)));
    emit intentRequested(requestId, intent, params, requesterName);
    return receivers;
}

void LogosQmlBridge::deliverIntentResult(const QString& requestId, const QVariantMap& envelope) {
    auto it = m_pendingIntents.find(requestId);
    if (it == m_pendingIntents.end()) return;

    const PendingIntent pending = it.value();
    m_pendingIntents.erase(it);

    if (!pending.callback.isCallable()) return;
    if (pending.engine.isNull()) {
        qCWarning(lcQmlBridge) << "intent result dropped, engine gone" << requestId;
        return;
    }

    QMetaObject::invokeMethod(
        this,
        [this, envelope, pending]() {
            if (pending.generation != m_intentGeneration) return;
            if (pending.engine.isNull()) return;
            if (!pending.callback.isCallable()) return;

            QJSEngine* engine = pending.engine.data();
            QJSValue cb = pending.callback;
            cb.call(QJSValueList() << engine->toScriptValue(QVariant(envelope)));
        },
        Qt::QueuedConnection);
}

void LogosQmlBridge::abandonPendingIntents() {
    ++m_intentGeneration;
    if (m_pendingIntents.isEmpty()) return;

    const QStringList ids = m_pendingIntents.keys();
    m_pendingIntents.clear();
    if (m_intentRouter) {
        m_intentRouter->intentsAbandoned(this, ids);
    }
}

QStringList LogosQmlBridge::pendingIntentRequestIds() const {
    QStringList ids = m_pendingIntents.keys();
    ids.sort();
    return ids;
}
