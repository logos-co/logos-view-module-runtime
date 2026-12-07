// logos/qt/cbor_list_model.hpp — Host-side QAbstractListModel projection of `lcn_ui_model.cddl`.
//
// Features (§1A.4):
//   - Role discovery from `.lcnbd` (`snake_case` + `camelCase` + `modelData`).
//   - `count` Q_PROPERTY and `get(row)` Q_INVOKABLE.
//   - Race-free subscribe-before-snapshot initialization with `prefetch` waiter support.
//   - Sequence-gap self-healing (`prev_revision != expected` -> fresh `<model>_snapshot`).
//   - 16 ms (60 Hz) frame coalescing merging contiguous inserts/updates into minimal view signals.
#ifndef LOGOS_QT_CBOR_LIST_MODEL_HPP
#define LOGOS_QT_CBOR_LIST_MODEL_HPP

#include <logos/qt/app_route_session.hpp>
#include <logos/qt/contract_desc.hpp>
#include <logos/qt/executor.hpp>

#include <QAbstractListModel>
#include <QByteArray>
#include <QHash>
#include <QTimer>
#include <QVariant>
#include <QVariantMap>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace logos::qt {

class CborListModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(bool ready READ isReady NOTIFY readyChanged)
    Q_PROPERTY(quint64 revision READ revision NOTIFY revisionChanged)
    Q_PROPERTY(int totalCount READ totalCount NOTIFY totalCountChanged)

public:
    static constexpr int kModelDataRole = Qt::UserRole + 1;
    static constexpr int kCoalesceIntervalMs = 16;

    explicit CborListModel(std::shared_ptr<IAppRouteSession> session,
                           std::shared_ptr<ContractDescription> desc,
                           ModelDesc modelDesc,
                           QObject* parent = nullptr);
    ~CborListModel() override;

    // QAbstractListModel overrides
    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE QVariantMap get(int row) const;

    bool isReady() const noexcept { return ready_; }
    quint64 revision() const noexcept { return static_cast<quint64>(revision_); }
    int totalCount() const noexcept { return total_count_; }
    int gapRecoveryCount() const noexcept { return gap_recovery_count_; }

    // Starts the subscribe-before-snapshot lifecycle. Idempotent.
    void start(bool prefetch = false);

    // Invokes `cb(ok, error)` once the initial snapshot has been applied (used for prefetch=true).
    void whenReady(std::function<void(bool ok, const QString& error)> cb);

    // Forces an immediate flush of any queued 16 ms coalesced deltas (useful for deterministic tests).
    void flushPending();

signals:
    void countChanged();
    void readyChanged();
    void revisionChanged();
    void totalCountChanged();
    void gapRecoveryTriggered(quint64 expectedRevision, quint64 receivedPrevRevision);

private:
    struct DecodedOp {
        enum class Kind { Reset, Insert, Update, Remove } kind = Kind::Reset;
        int index = 0;
        int count = 0;
        QVector<QVariantMap> rows;
        QVector<int> changed_roles;
    };

    struct DecodedDelta {
        std::uint64_t prev_revision = 0;
        std::uint64_t new_revision = 0;
        std::vector<DecodedOp> ops;
    };

    void buildRoles();
    void requestSnapshot();
    void handleSnapshotPayload(std::span<const std::uint8_t> cbor_bytes);
    void handleDeltaPayload(std::span<const std::uint8_t> cbor_bytes);
    bool decodeDelta(std::span<const std::uint8_t> cbor_bytes, DecodedDelta& out) const;
    void enqueueDelta(DecodedDelta delta);
    void flushQueuedDeltas();
    void applyOp(const DecodedOp& op);
    void notifyReadyWaiters(bool ok, const QString& error);

    std::shared_ptr<IAppRouteSession> session_;
    std::shared_ptr<ContractDescription> desc_;
    ModelDesc model_desc_;
    std::unique_ptr<QtMainExecutor> executor_;
    std::shared_ptr<std::atomic<bool>> alive_;

    QHash<int, QByteArray> role_names_;
    QHash<int, QString> role_to_key_;
    QHash<QString, QVector<int>> key_to_roles_;

    QVector<QVariantMap> rows_;
    std::uint64_t revision_ = 0;
    int total_count_ = 0;
    bool started_ = false;
    bool ready_ = false;
    bool snapshot_pending_ = false;
    int gap_recovery_count_ = 0;

    std::uint64_t sub_id_ = 0;
    std::uint64_t snapshot_seq_ = 0;
    std::vector<DecodedDelta> pending_init_deltas_;
    std::vector<DecodedDelta> queued_deltas_;
    std::vector<std::function<void(bool, const QString&)>> ready_waiters_;

    QTimer coalesce_timer_;
};

using LogosCborListModel = CborListModel;

}  // namespace logos::qt

#endif  // LOGOS_QT_CBOR_LIST_MODEL_HPP
