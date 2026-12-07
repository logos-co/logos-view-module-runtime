#include <logos/qt/dynamic_replica.hpp>

#include <logos/qt/cbor_variant.hpp>
#include <logos/sdk/cbor.hpp>
#include <logos/sdk/schema.hpp>

#include <QDebug>
#include <QJsonObject>
#include <QMetaObject>
#include <QQmlEngine>
#include <private/qmetaobjectbuilder_p.h>

#include <algorithm>
#include <cstring>

namespace logos::qt {

namespace {

namespace cbor = ::logos::sdk::cbor;
namespace schema = ::logos::sdk::schema;

QVariantMap makeErrorObject(const QString& kind,
                            const QString& code,
                            const QString& message,
                            const QVariant& detail = QVariant(),
                            int codeNum = -1) {
    QVariantMap m;
    m.insert(QStringLiteral("kind"), kind);
    m.insert(QStringLiteral("code"), code);
    m.insert(QStringLiteral("message"), message);
    if (detail.isValid()) m.insert(QStringLiteral("detail"), detail);
    if (codeNum >= 0) m.insert(QStringLiteral("code_num"), codeNum);
    return m;
}

// Inspects a Layer-0 OK CBOR response for Layer-2 domain failure (`IFC §1.4`).
// Returns true if the response represents a domain failure (filling `outError`).
bool extractDomainFailure(const QVariant& decoded, QVariantMap& outError) {
    if (decoded.typeId() != QMetaType::QVariantMap) return false;
    const QVariantMap map = decoded.toMap();

    auto itFail = map.constFind(QStringLiteral("failure"));
    if (itFail != map.cend() && itFail->isValid()) {
        QString code = QStringLiteral("domain_failure");
        QString msg;
        if (itFail->typeId() == QMetaType::QVariantMap) {
            const QVariantMap fm = itFail->toMap();
            if (fm.contains(QStringLiteral("code"))) code = fm.value(QStringLiteral("code")).toString();
            if (fm.contains(QStringLiteral("message"))) msg = fm.value(QStringLiteral("message")).toString();
            else if (fm.contains(QStringLiteral("detail"))) msg = fm.value(QStringLiteral("detail")).toString();
        } else if (itFail->typeId() == QMetaType::QString) {
            code = itFail->toString();
        }
        outError = makeErrorObject(QStringLiteral("domain"), code, msg, *itFail);
        return true;
    }

    auto itStatus = map.constFind(QStringLiteral("status"));
    if (itStatus != map.cend() && itStatus->toString() == QLatin1String("failed")) {
        const QString code = map.value(QStringLiteral("code"), QStringLiteral("failed")).toString();
        const QString msg = map.value(QStringLiteral("message")).toString();
        outError = makeErrorObject(QStringLiteral("domain"), code, msg, map);
        return true;
    }
    return false;
}

// Unwraps Choice `{ ok: inner }` success envelope while keeping normal response structs intact.
QVariant unwrapSuccessEnvelope(const QVariant& decoded, schema::At resp_schema) {
    if (decoded.typeId() != QMetaType::QVariantMap) return decoded;
    const QVariantMap map = decoded.toMap();
    if (map.size() == 1 && map.contains(QStringLiteral("ok"))) {
        const auto resolved = ContractDescription::deref(resp_schema);
        if (resolved.doc && resolved.node != schema::kNone &&
            resolved.doc->nodes[resolved.node].kind == schema::NodeKind::Choice) {
            return map.value(QStringLiteral("ok"));
        }
    }
    return decoded;
}

std::vector<schema::Field> requestFieldsOf(const MethodDesc& method) {
    std::vector<schema::Field> out;
    const auto req_at = ContractDescription::deref(method.request_schema);
    if (!req_at.doc || req_at.node == schema::kNone) return out;
    const auto& n = req_at.doc->nodes[req_at.node];
    if (n.kind != schema::NodeKind::Map) return out;
    out.reserve(n.count);
    for (std::uint32_t i = 0; i < n.count; ++i) {
        out.push_back(req_at.doc->fields[n.first + i]);
    }
    return out;
}

bool isNamedArgMap(const QVariant& arg, const std::vector<schema::Field>& fields) {
    const QVariant v = CborVariantCodec::unwrapJsValue(arg);
    if (v.typeId() != QMetaType::QVariantMap && v.typeId() != QMetaType::QJsonObject) return false;
    const QVariantMap map = (v.typeId() == QMetaType::QVariantMap) ? v.toMap() : v.toJsonObject().toVariantMap();
    if (map.isEmpty()) return true;
    for (const auto& f : fields) {
        const QString snake = QString::fromUtf8(f.name.data(), static_cast<qsizetype>(f.name.size()));
        const QString camel = QString::fromStdString(to_camel_case(f.name));
        if (map.contains(snake) || map.contains(camel)) return true;
    }
    return false;
}

QByteArray makeSlotSignature(const std::string& name, int argc) {
    QByteArray sig = QByteArray::fromStdString(name) + "(";
    for (int i = 0; i < argc; ++i) {
        if (i > 0) sig += ",";
        sig += "QVariant";
    }
    sig += ")";
    return sig;
}

}  // namespace

DynamicReplica::DynamicReplica(std::shared_ptr<IAppRouteSession> session,
                               std::shared_ptr<ContractDescription> desc,
                               QObject* parent)
    : QObject(parent)
    , session_(std::move(session))
    , desc_(std::move(desc))
    , executor_(std::make_unique<QtMainExecutor>(this))
    , generation_(std::make_shared<std::atomic<std::uint64_t>>(1))
    , alive_(std::make_shared<std::atomic<bool>>(true)) {
    buildMetaObject();
}

DynamicReplica::~DynamicReplica() {
    alive_->store(false, std::memory_order_release);
    invalidateGeneration();
    if (session_) {
        if (view_state_sub_id_ != 0) {
            session_->unsubscribe(view_state_sub_id_);
            view_state_sub_id_ = 0;
        }
        for (const auto& [ev_idx, sub_id] : event_sub_ids_) {
            if (sub_id != 0) session_->unsubscribe(sub_id);
        }
        event_sub_ids_.clear();
    }
    if (executor_) executor_->close();
}

void DynamicReplica::buildMetaObject() {
    QMetaObjectBuilder builder;
    const std::string cls = desc_ && !desc_->module_name.empty()
                                ? to_pascal_case(desc_->module_name) + "Replica"
                                : "LogosCborReplica";
    builder.setClassName(QByteArray::fromStdString(cls));
    builder.setSuperClass(&QObject::staticMetaObject);

    // 1. Add ALL signals first so local signal indices are strictly 0 .. signal_count_ - 1.
    ready_sig_index_ = builder.addSignal("readyChanged()").index();

    if (desc_ && desc_->view_state.present) {
        const auto nfields = desc_->view_state.fields.size();
        prop_values_.resize(static_cast<qsizetype>(nfields));
        state_idx_to_notify_sig_.resize(nfields, -1);

        for (std::size_t i = 0; i < nfields; ++i) {
            const auto& f = desc_->view_state.fields[i];
            const QByteArray sig_name = QByteArray::fromStdString(f.camel_name) + "Changed()";
            const int sig_idx = builder.addSignal(sig_name).index();
            state_idx_to_notify_sig_[i] = sig_idx;
            field_to_state_idx_[f.snake_name] = static_cast<int>(i);
            field_to_state_idx_[f.camel_name] = static_cast<int>(i);
        }
    }

    // Add broadcast event signals (excluding view_state_changed_event and *_delta_event)
    if (desc_) {
        for (std::size_t i = 0; i < desc_->events.size(); ++i) {
            const auto& ev = desc_->events[i];
            if (ev.id == desc_->view_state.changed_event_id) continue;
            if (ev.local_name.ends_with("_delta_event")) continue;

            const QByteArray camel_sig = QByteArray::fromStdString(ev.signal_camel) + "(QVariantMap)";
            auto sb_camel = builder.addSignal(camel_sig);
            sb_camel.setParameterNames({"payload"});
            const int idx_camel = sb_camel.index();
            event_signals_.push_back(EventSignal{static_cast<int>(i), idx_camel});
            local_sig_to_event_[idx_camel] = static_cast<int>(i);

            if (ev.signal_snake != ev.signal_camel) {
                const QByteArray snake_sig = QByteArray::fromStdString(ev.signal_snake) + "(QVariantMap)";
                auto sb_snake = builder.addSignal(snake_sig);
                sb_snake.setParameterNames({"payload"});
                const int idx_snake = sb_snake.index();
                event_signals_.push_back(EventSignal{static_cast<int>(i), idx_snake});
                local_sig_to_event_[idx_snake] = static_cast<int>(i);
            }
        }
    }

    signal_count_ = builder.methodCount();

    // 2. Add ALL slots second (local indices signal_count_ .. signal_count_ + slots_.size() - 1).
    {
        auto mb = builder.addSlot("call(QString,QVariant)");
        mb.setReturnType("QObject*");
        mb.setParameterNames({"method", "params"});
        slots_.push_back(MethodSlot{-1, 2, true});
    }

    if (desc_) {
        auto add_method_overloads = [&](int method_idx, const std::string& slot_name,
                                        const std::vector<schema::Field>& fields) {
            const int n = static_cast<int>(fields.size());
            int required_count = 0;
            for (int i = 0; i < n; ++i) {
                if (!fields[static_cast<std::size_t>(i)].optional) required_count = i + 1;
            }
            std::vector<int> arities;
            if (required_count == 0) arities.push_back(0);
            // Always allow 1-arg QVariant (named map call, or 1-arg positional)
            arities.push_back(1);
            for (int k = std::max(2, required_count); k <= n; ++k) {
                arities.push_back(k);
            }
            for (int arity : arities) {
                auto mb = builder.addSlot(makeSlotSignature(slot_name, arity));
                mb.setReturnType("QObject*");
                QList<QByteArray> pnames;
                for (int p = 0; p < arity; ++p) {
                    if (arity == 1 && n > 1 && required_count > 1) {
                        pnames.append("params");
                    } else if (p < n) {
                        pnames.append(QByteArray(fields[static_cast<std::size_t>(p)].name.data(),
                                                 static_cast<qsizetype>(fields[static_cast<std::size_t>(p)].name.size())));
                    } else {
                        pnames.append("arg");
                    }
                }
                mb.setParameterNames(pnames);
                const bool map_only = (arity == 1 && n > 1 && required_count > 1);
                slots_.push_back(MethodSlot{method_idx, arity, map_only});
            }
        };

        for (std::size_t i = 0; i < desc_->methods.size(); ++i) {
            const auto& m = desc_->methods[i];
            const auto fields = requestFieldsOf(m);
            add_method_overloads(static_cast<int>(i), m.camel_name, fields);
            if (m.local_name != m.camel_name) {
                add_method_overloads(static_cast<int>(i), m.local_name, fields);
            }
        }
    }

    // 3. Build frozen enum maps and register Q_PROPERTYs.
    if (desc_) {
        for (const auto& en : desc_->enums) {
            QVariantMap em;
            for (const std::string& val : en.values) {
                const QString qv = QString::fromStdString(val);
                em.insert(QString::fromStdString(to_pascal_case(val)), qv);
                em.insert(qv, qv);
            }
            enums_map_.insert(QString::fromStdString(en.name), em);
        }
    }

    // Built-in properties: `ready`, `enums`, and per-enum maps (`backend.NodeState.Running`)
    {
        auto pb = builder.addProperty("ready", "bool", QMetaType::fromType<bool>(), ready_sig_index_);
        pb.setReadable(true);
        pb.setWritable(false);
        properties_.push_back(PropertySlot{"ready", -1, ready_sig_index_, PropertySlot::Kind::Ready, {}});
    }
    {
        auto pb = builder.addProperty("enums", "QVariantMap", QMetaType::fromType<QVariantMap>());
        pb.setReadable(true);
        pb.setWritable(false);
        pb.setConstant(true);
        properties_.push_back(PropertySlot{"enums", -1, -1, PropertySlot::Kind::Enums, {}});
    }
    for (auto it = enums_map_.cbegin(); it != enums_map_.cend(); ++it) {
        const QByteArray ename = it.key().toUtf8();
        auto pb = builder.addProperty(ename, "QVariantMap", QMetaType::fromType<QVariantMap>());
        pb.setReadable(true);
        pb.setWritable(false);
        pb.setConstant(true);
        properties_.push_back(PropertySlot{ename, -1, -1, PropertySlot::Kind::SingleEnum, it.key()});
    }

    if (desc_ && desc_->view_state.present) {
        for (std::size_t i = 0; i < desc_->view_state.fields.size(); ++i) {
            const auto& f = desc_->view_state.fields[i];
            const int sig_idx = state_idx_to_notify_sig_[i];

            const QByteArray camel = QByteArray::fromStdString(f.camel_name);
            auto pb_camel = builder.addProperty(camel, "QVariant", QMetaType::fromType<QVariant>(), sig_idx);
            pb_camel.setReadable(true);
            pb_camel.setWritable(false);
            properties_.push_back(
                PropertySlot{camel, static_cast<int>(i), sig_idx, PropertySlot::Kind::ViewStateField, {}});

            if (f.snake_name != f.camel_name) {
                const QByteArray snake = QByteArray::fromStdString(f.snake_name);
                auto pb_snake = builder.addProperty(snake, "QVariant", QMetaType::fromType<QVariant>(), sig_idx);
                pb_snake.setReadable(true);
                pb_snake.setWritable(false);
                properties_.push_back(
                    PropertySlot{snake, static_cast<int>(i), sig_idx, PropertySlot::Kind::ViewStateField, {}});
            }
        }
    }

    meta_object_.reset(builder.toMetaObject());
}

const QMetaObject* DynamicReplica::metaObject() const {
    return meta_object_ ? meta_object_.get() : QObject::metaObject();
}

void* DynamicReplica::qt_metacast(const char* clname) {
    if (!clname) return nullptr;
    if (std::strcmp(clname, "logos::qt::DynamicReplica") == 0 ||
        std::strcmp(clname, "logos::qt::LogosCborReplica") == 0) {
        return static_cast<void*>(this);
    }
    return QObject::qt_metacast(clname);
}

QVariant DynamicReplica::readProperty(int local_prop_index) const {
    if (local_prop_index < 0 || static_cast<std::size_t>(local_prop_index) >= properties_.size()) {
        return QVariant();
    }
    const auto& p = properties_[static_cast<std::size_t>(local_prop_index)];
    switch (p.kind) {
        case PropertySlot::Kind::Ready: return QVariant(ready_);
        case PropertySlot::Kind::Enums: return QVariant(enums_map_);
        case PropertySlot::Kind::SingleEnum: return enums_map_.value(p.enum_name);
        case PropertySlot::Kind::ViewStateField:
            if (p.state_index >= 0 && p.state_index < prop_values_.size()) {
                return prop_values_[p.state_index];
            }
            return QVariant();
    }
    return QVariant();
}

int DynamicReplica::qt_metacall(QMetaObject::Call c, int id, void** a) {
    id = QObject::qt_metacall(c, id, a);
    if (id < 0) return id;

    if (c == QMetaObject::ReadProperty) {
        if (static_cast<std::size_t>(id) < properties_.size()) {
            const auto& p = properties_[static_cast<std::size_t>(id)];
            switch (p.kind) {
                case PropertySlot::Kind::Ready:
                    *reinterpret_cast<bool*>(a[0]) = ready_;
                    break;
                case PropertySlot::Kind::Enums:
                    *reinterpret_cast<QVariantMap*>(a[0]) = enums_map_;
                    break;
                case PropertySlot::Kind::SingleEnum:
                    *reinterpret_cast<QVariantMap*>(a[0]) = enums_map_.value(p.enum_name).toMap();
                    break;
                case PropertySlot::Kind::ViewStateField:
                    *reinterpret_cast<QVariant*>(a[0]) = readProperty(id);
                    break;
            }
        }
        id -= static_cast<int>(properties_.size());
    } else if (c == QMetaObject::InvokeMetaMethod) {
        if (id < signal_count_) {
            emitDynamicSignal(id, a);
        } else {
            const int slot_idx = id - signal_count_;
            if (slot_idx >= 0 && static_cast<std::size_t>(slot_idx) < slots_.size()) {
                const auto& slot = slots_[static_cast<std::size_t>(slot_idx)];
                LogosPendingCall* pending = nullptr;
                if (slot.method_index < 0) {
                    const QString mname = *reinterpret_cast<const QString*>(a[1]);
                    const QVariant params = *reinterpret_cast<const QVariant*>(a[2]);
                    pending = invokeByName(mname, params);
                } else if (desc_ && static_cast<std::size_t>(slot.method_index) < desc_->methods.size()) {
                    QVariantList args;
                    args.reserve(slot.arg_count);
                    for (int k = 0; k < slot.arg_count; ++k) {
                        args.append(*reinterpret_cast<const QVariant*>(a[1 + k]));
                    }
                    pending = invokeMethod(desc_->methods[static_cast<std::size_t>(slot.method_index)], args);
                }
                if (a[0] != nullptr) {
                    *reinterpret_cast<QObject**>(a[0]) = pending;
                }
            }
        }
        id -= (signal_count_ + static_cast<int>(slots_.size()));
    }
    return id;
}

void DynamicReplica::emitDynamicSignal(int local_sig_index, void** argv) {
    if (meta_object_) {
        QMetaObject::activate(this, meta_object_.get(), local_sig_index, argv);
    }
}

void DynamicReplica::connectNotify(const QMetaMethod& signal) {
    if (!meta_object_ || !session_) return;
    const int local_idx = signal.methodIndex() - meta_object_->methodOffset();
    auto it = local_sig_to_event_.find(local_idx);
    if (it != local_sig_to_event_.end()) {
        ensureEventSubscribed(it->second);
    }
}

void DynamicReplica::ensureEventSubscribed(int event_index) {
    if (!desc_ || !session_ || event_index < 0 ||
        static_cast<std::size_t>(event_index) >= desc_->events.size()) {
        return;
    }
    if (event_sub_ids_.find(event_index) != event_sub_ids_.end()) return;

    const auto& ev = desc_->events[static_cast<std::size_t>(event_index)];
    const schema::At payload_schema = ev.payload_schema;
    auto alive = alive_;
    QPointer<DynamicReplica> self(this);

    const std::uint64_t sub_id = session_->subscribe(
        ev.id, [this, self, alive, event_index, payload_schema](std::span<const std::uint8_t> bytes) {
            if (!alive->load(std::memory_order_acquire)) return;
            std::vector<std::uint8_t> copy(bytes.begin(), bytes.end());
            executor_->post(::logos::sdk::Closure([self, alive, event_index, payload_schema,
                                                   data = std::move(copy)]() {
                if (!alive->load(std::memory_order_acquire) || self.isNull()) return;
                auto dec = CborVariantCodec::decodeToVariant(data, payload_schema);
                if (!dec) {
                    qWarning() << "DynamicReplica: failed to decode event payload:"
                               << QString::fromStdString(dec.error());
                    return;
                }
                QVariantMap payload = (dec->typeId() == QMetaType::QVariantMap)
                                          ? dec->toMap()
                                          : QVariantMap{{QStringLiteral("value"), *dec}};
                void* argv[] = {nullptr, &payload};
                for (const auto& es : self->event_signals_) {
                    if (es.event_index == event_index) {
                        self->emitDynamicSignal(es.local_sig_index, argv);
                    }
                }
            }));
        });
    if (sub_id != 0) {
        event_sub_ids_[event_index] = sub_id;
    }
}

void DynamicReplica::applyViewStatePatch(const QVariantMap& patch) {
    if (!desc_ || !desc_->view_state.present) return;
    for (auto it = patch.cbegin(); it != patch.cend(); ++it) {
        const std::string key = it.key().toUtf8().toStdString();
        auto idx_it = field_to_state_idx_.find(key);
        if (idx_it == field_to_state_idx_.end()) continue;
        const int idx = idx_it->second;
        if (idx < 0 || idx >= prop_values_.size()) continue;
        if (prop_values_[idx] != it.value()) {
            prop_values_[idx] = it.value();
            const int sig = state_idx_to_notify_sig_[static_cast<std::size_t>(idx)];
            if (sig >= 0) {
                emitDynamicSignal(sig, nullptr);
            }
        }
    }
}

void DynamicReplica::prepare(int timeoutMs, std::function<void(bool ok, const QString& error)> done) {
    if (ready_) {
        if (done) {
            QMetaObject::invokeMethod(
                this, [done = std::move(done)]() { done(true, QString()); }, Qt::QueuedConnection);
        }
        return;
    }
    if (!session_ || !session_->isOpen()) {
        if (done) {
            QMetaObject::invokeMethod(
                this,
                [done = std::move(done)]() { done(false, QStringLiteral("backend session is not open")); },
                Qt::QueuedConnection);
        }
        return;
    }

    // If contract has no get_view_state, replica is immediately ready (asynchronously).
    if (!desc_ || !desc_->view_state.present) {
        ready_ = true;
        emitDynamicSignal(ready_sig_index_, nullptr);
        if (done) {
            QMetaObject::invokeMethod(
                this, [done = std::move(done)]() { done(true, QString()); }, Qt::QueuedConnection);
        }
        return;
    }

    preparing_ = true;
    buffered_state_patches_.clear();

    // 1. Subscribe to view_state_changed_event FIRST (eliminates startup event-miss race!).
    if (!view_state_subscribed_ && !desc_->view_state.changed_event_id.empty()) {
        const EventDesc* ev_desc = desc_->find_event(desc_->view_state.changed_event_id);
        const schema::At ev_schema = ev_desc ? ev_desc->payload_schema : schema::At{};
        auto alive = alive_;
        QPointer<DynamicReplica> self(this);
        view_state_sub_id_ = session_->subscribe(
            desc_->view_state.changed_event_id,
            [this, self, alive, ev_schema](std::span<const std::uint8_t> bytes) {
                if (!alive->load(std::memory_order_acquire)) return;
                std::vector<std::uint8_t> copy(bytes.begin(), bytes.end());
                executor_->post(::logos::sdk::Closure([self, alive, ev_schema, data = std::move(copy)]() {
                    if (!alive->load(std::memory_order_acquire) || self.isNull()) return;
                    auto dec = CborVariantCodec::decodeToVariant(data, ev_schema);
                    if (!dec || dec->typeId() != QMetaType::QVariantMap) return;
                    if (self->preparing_) {
                        self->buffered_state_patches_.push_back(dec->toMap());
                    } else {
                        self->applyViewStatePatch(dec->toMap());
                    }
                }));
            });
        view_state_subscribed_ = (view_state_sub_id_ != 0);
    }

    // 2. Call get_view_state({}) to hydrate initial properties.
    const MethodDesc* getter = desc_->find_method(desc_->view_state.getter_method_bare);
    if (!getter) {
        preparing_ = false;
        if (done) {
            QMetaObject::invokeMethod(
                this,
                [done = std::move(done)]() { done(false, QStringLiteral("get_view_state method missing")); },
                Qt::QueuedConnection);
        }
        return;
    }

    auto finished = std::make_shared<bool>(false);
    QPointer<DynamicReplica> self(this);

    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    if (timeoutMs > 0) {
        QObject::connect(timer, &QTimer::timeout, this, [self, finished, done, timer]() {
            timer->deleteLater();
            if (*finished) return;
            *finished = true;
            if (self) self->preparing_ = false;
            if (done) done(false, QStringLiteral("prepareViewModule timed out waiting for get_view_state"));
        });
        timer->start(timeoutMs);
    }

    LogosPendingCall* call = invokeMethod(*getter, QVariantList{});
    call->attachCppCallback([self, finished, done, timer, call](bool ok, const QVariant& val, const QVariantMap& err) {
        if (timer) {
            timer->stop();
            timer->deleteLater();
        }
        if (call) call->deleteLater();
        if (*finished) return;
        *finished = true;
        if (self.isNull()) return;

        self->preparing_ = false;
        if (!ok) {
            if (done) {
                done(false, err.value(QStringLiteral("message"), QStringLiteral("get_view_state failed")).toString());
            }
            return;
        }
        if (val.typeId() == QMetaType::QVariantMap) {
            self->applyViewStatePatch(val.toMap());
        }
        auto buffered = std::move(self->buffered_state_patches_);
        self->buffered_state_patches_.clear();
        for (const auto& patch : buffered) {
            self->applyViewStatePatch(patch);
        }
        self->ready_ = true;
        self->emitDynamicSignal(self->ready_sig_index_, nullptr);
        if (done) done(true, QString());
    });
}

LogosPendingCall* DynamicReplica::invokeByName(const QString& methodName, const QVariant& args) {
    const std::string name = methodName.toUtf8().toStdString();
    const MethodDesc* m = desc_ ? desc_->find_method(name) : nullptr;
    if (!m) {
        return LogosPendingCall::makeRejected(
            makeErrorObject(QStringLiteral("schema"), QStringLiteral("NOT_FOUND"),
                            QStringLiteral("unknown method: ") + methodName),
            generation_, this);
    }
    if (CborVariantCodec::isAbsent(args)) {
        return invokeMethod(*m, QVariantList{});
    }
    return invokeMethod(*m, QVariantList{args});
}

LogosPendingCall* DynamicReplica::invokeMethod(const MethodDesc& method, const QVariantList& args) {
    if (!session_ || !session_->isOpen()) {
        return LogosPendingCall::makeRejected(
            makeErrorObject(QStringLiteral("runtime"), QStringLiteral("NOT_READY"),
                            QStringLiteral("backend session is not open"), QVariant(), 8),
            generation_, this);
    }

    // Bind positional or named-map JS arguments into a request QVariantMap.
    const auto fields = requestFieldsOf(method);
    QVariantMap req_map;
    if (args.isEmpty()) {
        // Empty map; required field checks run below in CborVariantCodec + schema::validate.
    } else if (args.size() == 1 && isNamedArgMap(args[0], fields)) {
        const QVariant unwrapped = CborVariantCodec::unwrapJsValue(args[0]);
        req_map = (unwrapped.typeId() == QMetaType::QVariantMap)
                      ? unwrapped.toMap()
                      : unwrapped.toJsonObject().toVariantMap();
    } else {
        if (static_cast<std::size_t>(args.size()) > fields.size()) {
            return LogosPendingCall::makeRejected(
                makeErrorObject(QStringLiteral("schema"), QStringLiteral("INVALID_PARAMS"),
                                QStringLiteral("too many positional arguments for ") +
                                    QString::fromStdString(method.local_name)),
                generation_, this);
        }
        for (qsizetype i = 0; i < args.size(); ++i) {
            if (CborVariantCodec::isAbsent(args[i])) continue;
            const auto& f = fields[static_cast<std::size_t>(i)];
            req_map.insert(QString::fromUtf8(f.name.data(), static_cast<qsizetype>(f.name.size())), args[i]);
        }
    }

    // Pre-flight schema validation (<5 us) before touching the session transport!
    auto encoded = CborVariantCodec::encodeFromVariant(QVariant(req_map), method.request_schema,
                                                       method.sensitive_request);
    if (!encoded) {
        return LogosPendingCall::makeRejected(
            makeErrorObject(QStringLiteral("schema"), QStringLiteral("INVALID_PARAMS"),
                            QString::fromStdString(encoded.error())),
            generation_, this);
    }

    auto state = std::make_shared<LogosPendingCall::State>();
    state->live_generation = generation_;
    state->generation = generation_->load(std::memory_order_acquire);

    auto* pending = new LogosPendingCall(state, this);
    QPointer<LogosPendingCall> pending_ptr(pending);
    QPointer<DynamicReplica> self(this);
    auto alive = alive_;
    const schema::At resp_schema = method.response_schema;
    const std::uint64_t call_gen = state->generation;

    auto on_complete = [this, self, pending_ptr, alive, resp_schema, call_gen](CallResult res) {
        if (!alive->load(std::memory_order_acquire)) return;
        executor_->post(::logos::sdk::Closure(
            [self, pending_ptr, alive, resp_schema, call_gen, res = std::move(res)]() mutable {
                if (!alive->load(std::memory_order_acquire) || self.isNull() || pending_ptr.isNull()) return;
                if (self->generation() != call_gen) return;

                // Layer 1: Logos ABI / Transport error
                if (res.code != 0) {
                    const std::string_view cname = abi_error_name(res.code);
                    pending_ptr->reject(makeErrorObject(
                        QStringLiteral("runtime"),
                        QString::fromUtf8(cname.data(), static_cast<qsizetype>(cname.size())),
                        QString::fromStdString(res.message), QVariant(), static_cast<int>(res.code)));
                    return;
                }

                // Decode deterministic CBOR response
                auto dec = CborVariantCodec::decodeToVariant(res.payload_cbor, resp_schema);
                if (!dec) {
                    pending_ptr->reject(makeErrorObject(
                        QStringLiteral("runtime"), QStringLiteral("SCHEMA_MISMATCH"),
                        QString::fromStdString(dec.error()), QVariant(), 12));
                    return;
                }

                // Layer 2: Domain failure arm unwrapping (IFC §1.4)
                QVariantMap domain_err;
                if (extractDomainFailure(*dec, domain_err)) {
                    pending_ptr->reject(domain_err);
                    return;
                }

                pending_ptr->resolve(unwrapSuccessEnvelope(*dec, resp_schema));
            }));
    };

    auto on_scoped = [this, self, pending_ptr, alive, call_gen](std::string_view ev_name,
                                                                std::span<const std::uint8_t> payload) {
        if (!alive->load(std::memory_order_acquire)) return;
        std::string ev_str(ev_name);
        std::vector<std::uint8_t> copy(payload.begin(), payload.end());
        executor_->post(::logos::sdk::Closure(
            [self, pending_ptr, alive, call_gen, ev_str = std::move(ev_str), data = std::move(copy)]() {
                if (!alive->load(std::memory_order_acquire) || self.isNull() || pending_ptr.isNull()) return;
                if (self->generation() != call_gen) return;
                auto dec = CborVariantCodec::decodeToVariant(data);
                if (!dec) return;
                pending_ptr->deliverProgress(QString::fromStdString(ev_str), *dec);
            }));
    };

    const std::uint64_t call_id = session_->submitCall(
        method.bare, *encoded, std::move(on_complete), std::move(on_scoped), 0, method.sensitive_request);
    if (method.sensitive_request) {
        ::logos::sdk::wipe(*encoded);
    }

    state->call_id = call_id;
    active_call_ids_.push_back(call_id);
    std::weak_ptr<IAppRouteSession> weak_session = session_;
    state->cancel_fn = [weak_session, call_id]() {
        if (auto s = weak_session.lock()) {
            s->cancelCall(call_id);
        }
    };

    return pending;
}

void DynamicReplica::invalidateGeneration() {
    generation_->fetch_add(1, std::memory_order_acq_rel);
    if (session_) {
        for (std::uint64_t cid : active_call_ids_) {
            session_->cancelCall(cid);
        }
    }
    active_call_ids_.clear();
}

}  // namespace logos::qt
