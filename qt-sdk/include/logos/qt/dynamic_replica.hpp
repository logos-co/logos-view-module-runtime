// logos/qt/dynamic_replica.hpp — Runtime QMetaObject synthesizer from `<app>_backend.lcnbd`.
//
// Exposes reactive Q_PROPERTYs (`get_view_state` + `view_state_changed_event`), async method slots
// returning `LogosPendingCall*` (positional & map args, pre-flight `schema::validate`, dual-layer
// ABI + domain error unwrapping, `publish_scoped` progress), `Connections` signals (`*_event`),
// frozen enum maps, and generation-stamped cancellation safety.
#ifndef LOGOS_QT_DYNAMIC_REPLICA_HPP
#define LOGOS_QT_DYNAMIC_REPLICA_HPP

#include <logos/qt/app_route_session.hpp>
#include <logos/qt/contract_desc.hpp>
#include <logos/qt/executor.hpp>
#include <logos/qt/pending_call.hpp>

#include <QMetaMethod>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace logos::qt {

class DynamicReplica : public QObject {
public:
    explicit DynamicReplica(std::shared_ptr<IAppRouteSession> session,
                            std::shared_ptr<ContractDescription> desc,
                            QObject* parent = nullptr);
    ~DynamicReplica() override;

    // Custom dynamic QMetaObject overrides (no Q_OBJECT macro — metaObject is synthesized at runtime)
    const QMetaObject* metaObject() const override;
    void* qt_metacast(const char* clname) override;
    int qt_metacall(QMetaObject::Call c, int id, void** a) override;

    bool isReady() const noexcept { return ready_; }
    const std::shared_ptr<ContractDescription>& description() const noexcept { return desc_; }
    const std::shared_ptr<IAppRouteSession>& session() const noexcept { return session_; }

    // Race-free startup: subscribes to `view_state_changed_event` FIRST, then invokes
    // `get_view_state({})`, populates cached properties, replays buffered state deltas, and calls
    // `done(ok, error)` asynchronously once ready.
    void prepare(int timeoutMs, std::function<void(bool ok, const QString& error)> done);

    // Invokes a backend method asynchronously (positional or named map arguments).
    LogosPendingCall* invokeMethod(const MethodDesc& method, const QVariantList& args);
    LogosPendingCall* invokeByName(const QString& methodName, const QVariant& args);

    // Bumps generation counter and cancels all in-flight RPCs (tab close / QML hot-reload safety).
    void invalidateGeneration();
    std::uint64_t generation() const noexcept {
        return generation_->load(std::memory_order_acquire);
    }

    QVariantMap enumsMap() const { return enums_map_; }

protected:
    void connectNotify(const QMetaMethod& signal) override;

private:
    struct PropertySlot {
        QByteArray name;
        int state_index = -1;       // Index into prop_values_ (-1 for special built-in properties)
        int notify_local_sig = -1;  // Local signal index
        enum class Kind { ViewStateField, Ready, Enums, SingleEnum } kind = Kind::ViewStateField;
        QString enum_name;
    };

    struct MethodSlot {
        int method_index = -1;      // Index into desc_->methods (-1 for generic call(QString, QVariant))
        int arg_count = 0;
        bool named_map_only = false;
    };

    struct EventSignal {
        int event_index = -1;       // Index into desc_->events
        int local_sig_index = -1;
    };

    void buildMetaObject();
    void applyViewStatePatch(const QVariantMap& patch);
    void ensureEventSubscribed(int event_index);
    void emitDynamicSignal(int local_sig_index, void** argv);
    QVariant readProperty(int local_prop_index) const;

    std::shared_ptr<IAppRouteSession> session_;
    std::shared_ptr<ContractDescription> desc_;
    std::unique_ptr<QtMainExecutor> executor_;
    std::shared_ptr<std::atomic<std::uint64_t>> generation_;

    std::unique_ptr<QMetaObject, decltype(&std::free)> meta_object_{nullptr, &std::free};
    int signal_count_ = 0;
    int ready_sig_index_ = -1;

    std::vector<PropertySlot> properties_;
    std::vector<MethodSlot> slots_;
    std::vector<EventSignal> event_signals_;
    std::unordered_map<int, int> local_sig_to_event_;  // local signal index -> desc_->events index

    QVector<QVariant> prop_values_;
    std::unordered_map<std::string, int> field_to_state_idx_;
    std::vector<int> state_idx_to_notify_sig_;
    QVariantMap enums_map_;

    bool ready_ = false;
    bool preparing_ = false;
    bool view_state_subscribed_ = false;
    std::uint64_t view_state_sub_id_ = 0;
    std::vector<QVariantMap> buffered_state_patches_;

    std::unordered_map<int, std::uint64_t> event_sub_ids_;
    std::vector<std::uint64_t> active_call_ids_;
    std::shared_ptr<std::atomic<bool>> alive_;
};

using LogosCborReplica = DynamicReplica;

}  // namespace logos::qt

#endif  // LOGOS_QT_DYNAMIC_REPLICA_HPP
