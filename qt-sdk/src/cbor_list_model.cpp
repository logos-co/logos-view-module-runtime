#include <logos/qt/cbor_list_model.hpp>

#include <logos/qt/cbor_variant.hpp>
#include <logos/sdk/cbor.hpp>

#include <QDebug>
#include <QPointer>

#include <algorithm>

namespace logos::qt {

namespace {

namespace cbor = ::logos::sdk::cbor;

QVector<QVariantMap> extractRowsList(const QVariant& rowsVar) {
    QVector<QVariantMap> out;
    if (rowsVar.typeId() != QMetaType::QVariantList) return out;
    const QVariantList list = rowsVar.toList();
    out.reserve(list.size());
    for (const QVariant& item : list) {
        if (item.typeId() == QMetaType::QVariantMap) {
            out.append(item.toMap());
        } else {
            out.append(QVariantMap{{QStringLiteral("value"), item}});
        }
    }
    return out;
}

std::uint64_t readUint64Field(const cbor::Value& map, std::string_view key, std::uint64_t fallback = 0) {
    const cbor::Value* v = map.find(key);
    if (v && v->is(cbor::Kind::Uint)) return v->arg();
    return fallback;
}

}  // namespace

CborListModel::CborListModel(std::shared_ptr<IAppRouteSession> session,
                             std::shared_ptr<ContractDescription> desc,
                             ModelDesc modelDesc,
                             QObject* parent)
    : QAbstractListModel(parent)
    , session_(std::move(session))
    , desc_(std::move(desc))
    , model_desc_(std::move(modelDesc))
    , executor_(std::make_unique<QtMainExecutor>(this))
    , alive_(std::make_shared<std::atomic<bool>>(true)) {
    buildRoles();

    coalesce_timer_.setSingleShot(true);
    coalesce_timer_.setInterval(kCoalesceIntervalMs);
    QObject::connect(&coalesce_timer_, &QTimer::timeout, this, &CborListModel::flushQueuedDeltas);
}

CborListModel::~CborListModel() {
    alive_->store(false, std::memory_order_release);
    coalesce_timer_.stop();
    if (session_ && sub_id_ != 0) {
        session_->unsubscribe(sub_id_);
        sub_id_ = 0;
    }
    if (executor_) executor_->close();
}

void CborListModel::buildRoles() {
    role_names_.insert(kModelDataRole, QByteArrayLiteral("modelData"));
    int next_role = kModelDataRole + 1;

    for (const auto& f : model_desc_.row_fields) {
        const QString snake_q = QString::fromStdString(f.snake_name);
        const QByteArray snake_b = snake_q.toUtf8();
        const int r_snake = next_role++;
        role_names_.insert(r_snake, snake_b);
        role_to_key_.insert(r_snake, snake_q);
        key_to_roles_[snake_q].append(r_snake);

        if (f.camel_name != f.snake_name) {
            const QString camel_q = QString::fromStdString(f.camel_name);
            const QByteArray camel_b = camel_q.toUtf8();
            const int r_camel = next_role++;
            role_names_.insert(r_camel, camel_b);
            role_to_key_.insert(r_camel, snake_q);
            key_to_roles_[snake_q].append(r_camel);
            key_to_roles_[camel_q].append(r_camel);
            key_to_roles_[camel_q].append(r_snake);
        }
    }
}

int CborListModel::rowCount(const QModelIndex& parent) const {
    if (parent.isValid()) return 0;
    return static_cast<int>(rows_.size());
}

QVariant CborListModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size()) {
        return QVariant();
    }
    const QVariantMap& row = rows_.at(index.row());
    if (role == kModelDataRole || role == Qt::DisplayRole) {
        return QVariant(row);
    }
    auto it = role_to_key_.constFind(role);
    if (it != role_to_key_.cend()) {
        return row.value(it.value());
    }
    return QVariant();
}

QHash<int, QByteArray> CborListModel::roleNames() const {
    return role_names_;
}

QVariantMap CborListModel::get(int row) const {
    if (row < 0 || row >= rows_.size()) return QVariantMap();
    return rows_.at(row);
}

void CborListModel::start(bool /*prefetch*/) {
    if (started_) return;
    if (!session_ || !session_->isOpen()) {
        notifyReadyWaiters(false, QStringLiteral("backend session is not open"));
        return;
    }
    started_ = true;

    // 1. Subscribe to `<model>_delta_event` FIRST (race-free init per §1A.4).
    auto alive = alive_;
    QPointer<CborListModel> self(this);
    sub_id_ = session_->subscribe(
        model_desc_.delta_event_id, [this, self, alive](std::span<const std::uint8_t> bytes) {
            if (!alive->load(std::memory_order_acquire)) return;
            std::vector<std::uint8_t> copy(bytes.begin(), bytes.end());
            executor_->post(::logos::sdk::Closure([self, alive, data = std::move(copy)]() {
                if (!alive->load(std::memory_order_acquire) || self.isNull()) return;
                self->handleDeltaPayload(data);
            }));
        });

    // 2. Request initial snapshot.
    requestSnapshot();
}

void CborListModel::whenReady(std::function<void(bool ok, const QString& error)> cb) {
    if (!cb) return;
    if (ready_) {
        QMetaObject::invokeMethod(
            this, [cb = std::move(cb)]() { cb(true, QString()); }, Qt::QueuedConnection);
        return;
    }
    ready_waiters_.push_back(std::move(cb));
    if (!started_) start(true);
}

void CborListModel::notifyReadyWaiters(bool ok, const QString& error) {
    auto waiters = std::move(ready_waiters_);
    ready_waiters_.clear();
    for (auto& cb : waiters) {
        if (cb) cb(ok, error);
    }
}

void CborListModel::requestSnapshot() {
    if (!session_ || !session_->isOpen()) return;
    snapshot_pending_ = true;
    const std::uint64_t seq = ++snapshot_seq_;
    const auto empty_req = cbor::encode(cbor::Value::map({}));

    auto alive = alive_;
    QPointer<CborListModel> self(this);
    session_->submitCall(
        model_desc_.snapshot_method, empty_req,
        [this, self, alive, seq](CallResult res) {
            if (!alive->load(std::memory_order_acquire)) return;
            executor_->post(::logos::sdk::Closure([self, alive, seq, res = std::move(res)]() {
                if (!alive->load(std::memory_order_acquire) || self.isNull()) return;
                if (seq != self->snapshot_seq_) return;  // Superseded by newer snapshot request
                self->snapshot_pending_ = false;
                if (res.code != 0) {
                    qWarning() << "CborListModel: snapshot failed:" << QString::fromStdString(res.message);
                    self->notifyReadyWaiters(false, QString::fromStdString(res.message));
                    return;
                }
                self->handleSnapshotPayload(res.payload_cbor);
            }));
        });
}

void CborListModel::handleSnapshotPayload(std::span<const std::uint8_t> cbor_bytes) {
    auto raw = cbor::decode(cbor_bytes);
    if (!raw || !raw->is(cbor::Kind::Map)) {
        notifyReadyWaiters(false, QStringLiteral("invalid snapshot CBOR payload"));
        return;
    }

    const std::uint64_t snap_rev = readUint64Field(*raw, "revision", 0);
    std::uint64_t snap_total = readUint64Field(*raw, "total", 0);
    if (!raw->find("total") && raw->find("total_count")) {
        snap_total = readUint64Field(*raw, "total_count", 0);
    }

    auto var = CborVariantCodec::fromCbor(*raw, model_desc_.snapshot_response_schema);
    if (!var || var->typeId() != QMetaType::QVariantMap) {
        notifyReadyWaiters(false, QStringLiteral("failed to convert snapshot payload"));
        return;
    }
    const QVariantMap smap = var->toMap();
    QVector<QVariantMap> new_rows = extractRowsList(smap.value(QStringLiteral("rows")));
    if (snap_total == 0 && !new_rows.isEmpty()) {
        snap_total = static_cast<std::uint64_t>(new_rows.size());
    }

    const int old_count = static_cast<int>(rows_.size());
    const std::uint64_t old_rev = revision_;
    const int old_total = total_count_;

    beginResetModel();
    rows_ = std::move(new_rows);
    revision_ = snap_rev;
    total_count_ = static_cast<int>(snap_total);
    endResetModel();

    if (static_cast<int>(rows_.size()) != old_count) emit countChanged();
    if (revision_ != old_rev) emit revisionChanged();
    if (total_count_ != old_total) emit totalCountChanged();

    // Replay any deltas buffered while the snapshot was in flight (new_revision > snap_rev).
    auto buffered = std::move(pending_init_deltas_);
    pending_init_deltas_.clear();
    for (auto& d : buffered) {
        if (d.new_revision <= revision_) continue;
        enqueueDelta(std::move(d));
    }
    if (!queued_deltas_.empty() && !snapshot_pending_) {
        flushQueuedDeltas();
    }

    if (!ready_) {
        ready_ = true;
        emit readyChanged();
    }
    notifyReadyWaiters(true, QString());
}

bool CborListModel::decodeDelta(std::span<const std::uint8_t> cbor_bytes, DecodedDelta& out) const {
    auto raw = cbor::decode(cbor_bytes);
    if (!raw || !raw->is(cbor::Kind::Map)) return false;

    const auto* prev_v = raw->find("prev_revision");
    const auto* next_v = raw->find("new_revision");
    const auto* ops_v = raw->find("ops");
    if (!prev_v || !prev_v->is(cbor::Kind::Uint) || !next_v || !next_v->is(cbor::Kind::Uint) ||
        !ops_v || !ops_v->is(cbor::Kind::Array)) {
        return false;
    }

    out.prev_revision = prev_v->arg();
    out.new_revision = next_v->arg();
    out.ops.clear();
    out.ops.reserve(ops_v->items().size());

    auto var = CborVariantCodec::fromCbor(*raw, model_desc_.delta_event_schema);
    if (!var || var->typeId() != QMetaType::QVariantMap) return false;
    const QVariantList ops_list = var->toMap().value(QStringLiteral("ops")).toList();

    for (const QVariant& ov : ops_list) {
        if (ov.typeId() != QMetaType::QVariantMap) continue;
        const QVariantMap om = ov.toMap();
        const QString op_kind = om.value(QStringLiteral("op")).toString();

        DecodedOp op;
        if (op_kind == QLatin1String("reset")) {
            op.kind = DecodedOp::Kind::Reset;
            op.rows = extractRowsList(om.value(QStringLiteral("rows")));
            op.count = om.contains(QStringLiteral("total"))
                           ? om.value(QStringLiteral("total")).toInt()
                           : om.value(QStringLiteral("total_count"), static_cast<int>(op.rows.size())).toInt();
        } else if (op_kind == QLatin1String("insert")) {
            op.kind = DecodedOp::Kind::Insert;
            op.index = om.value(QStringLiteral("index")).toInt();
            op.rows = extractRowsList(om.value(QStringLiteral("rows")));
        } else if (op_kind == QLatin1String("update")) {
            op.kind = DecodedOp::Kind::Update;
            op.index = om.value(QStringLiteral("index")).toInt();
            op.rows = extractRowsList(om.value(QStringLiteral("rows")));
            const QVariantList cf = om.value(QStringLiteral("changed_fields")).toList();
            if (!cf.isEmpty()) {
                op.changed_roles.append(kModelDataRole);
                for (const QVariant& fv : cf) {
                    const auto roles = key_to_roles_.value(fv.toString());
                    for (int r : roles) {
                        if (!op.changed_roles.contains(r)) op.changed_roles.append(r);
                    }
                }
            }
        } else if (op_kind == QLatin1String("remove")) {
            op.kind = DecodedOp::Kind::Remove;
            op.index = om.value(QStringLiteral("index")).toInt();
            op.count = om.value(QStringLiteral("count")).toInt();
        } else {
            continue;
        }
        out.ops.push_back(std::move(op));
    }
    return true;
}

void CborListModel::handleDeltaPayload(std::span<const std::uint8_t> cbor_bytes) {
    DecodedDelta delta;
    if (!decodeDelta(cbor_bytes, delta)) {
        qWarning() << "CborListModel: malformed delta event payload";
        return;
    }
    if (snapshot_pending_) {
        pending_init_deltas_.push_back(std::move(delta));
        return;
    }
    enqueueDelta(std::move(delta));
}

void CborListModel::enqueueDelta(DecodedDelta delta) {
    const std::uint64_t expected_prev =
        queued_deltas_.empty() ? revision_ : queued_deltas_.back().new_revision;

    if (delta.new_revision <= expected_prev) {
        return;  // Stale or already applied
    }

    // Sequence-gap detection & self-healing ([G339] / §1A.4):
    if (delta.prev_revision != expected_prev) {
        queued_deltas_.clear();
        coalesce_timer_.stop();
        ++gap_recovery_count_;
        emit gapRecoveryTriggered(static_cast<quint64>(expected_prev),
                                  static_cast<quint64>(delta.prev_revision));
        requestSnapshot();
        return;
    }

    queued_deltas_.push_back(std::move(delta));
    if (!coalesce_timer_.isActive()) {
        coalesce_timer_.start();
    }
}

void CborListModel::flushPending() {
    if (coalesce_timer_.isActive()) {
        coalesce_timer_.stop();
    }
    flushQueuedDeltas();
}

void CborListModel::flushQueuedDeltas() {
    if (queued_deltas_.empty() || snapshot_pending_) return;

    auto batch = std::move(queued_deltas_);
    queued_deltas_.clear();

    const int old_count = static_cast<int>(rows_.size());
    const std::uint64_t old_rev = revision_;
    const int old_total = total_count_;

    // Flatten ops while collapsing everything before the last Reset.
    std::vector<DecodedOp> flat;
    for (auto& d : batch) {
        for (auto& op : d.ops) {
            if (op.kind == DecodedOp::Kind::Reset) {
                flat.clear();
            }
            flat.push_back(std::move(op));
        }
        revision_ = d.new_revision;
    }

    // Coalesce contiguous inserts and contiguous updates for 60 Hz smoothness.
    std::vector<DecodedOp> coalesced;
    coalesced.reserve(flat.size());
    for (auto& op : flat) {
        if (!coalesced.empty()) {
            auto& prev = coalesced.back();
            if (prev.kind == DecodedOp::Kind::Insert && op.kind == DecodedOp::Kind::Insert &&
                op.index == prev.index + static_cast<int>(prev.rows.size())) {
                for (auto& r : op.rows) prev.rows.append(std::move(r));
                continue;
            }
            if (prev.kind == DecodedOp::Kind::Update && op.kind == DecodedOp::Kind::Update &&
                op.index == prev.index + static_cast<int>(prev.rows.size())) {
                for (auto& r : op.rows) prev.rows.append(std::move(r));
                if (prev.changed_roles.isEmpty() || op.changed_roles.isEmpty()) {
                    prev.changed_roles.clear();
                } else {
                    for (int r : op.changed_roles) {
                        if (!prev.changed_roles.contains(r)) prev.changed_roles.append(r);
                    }
                }
                continue;
            }
        }
        coalesced.push_back(std::move(op));
    }

    for (const auto& op : coalesced) {
        applyOp(op);
    }

    total_count_ = static_cast<int>(rows_.size());
    if (static_cast<int>(rows_.size()) != old_count) emit countChanged();
    if (revision_ != old_rev) emit revisionChanged();
    if (total_count_ != old_total) emit totalCountChanged();
}

void CborListModel::applyOp(const DecodedOp& op) {
    switch (op.kind) {
        case DecodedOp::Kind::Reset: {
            beginResetModel();
            rows_ = op.rows;
            total_count_ = op.count;
            endResetModel();
            break;
        }
        case DecodedOp::Kind::Insert: {
            if (op.rows.isEmpty()) return;
            const int idx = std::clamp(op.index, 0, static_cast<int>(rows_.size()));
            const int last = idx + static_cast<int>(op.rows.size()) - 1;
            beginInsertRows(QModelIndex(), idx, last);
            rows_.reserve(rows_.size() + op.rows.size());
            for (int i = 0; i < op.rows.size(); ++i) {
                rows_.insert(idx + i, op.rows.at(i));
            }
            endInsertRows();
            break;
        }
        case DecodedOp::Kind::Update: {
            if (op.rows.isEmpty() || op.index < 0 || op.index >= rows_.size()) return;
            const int count = std::min(static_cast<int>(op.rows.size()),
                                       static_cast<int>(rows_.size()) - op.index);
            if (count <= 0) return;
            for (int i = 0; i < count; ++i) {
                rows_[op.index + i] = op.rows.at(i);
            }
            emit dataChanged(index(op.index, 0), index(op.index + count - 1, 0), op.changed_roles);
            break;
        }
        case DecodedOp::Kind::Remove: {
            if (op.count <= 0 || op.index < 0 || op.index >= rows_.size()) return;
            const int count = std::min(op.count, static_cast<int>(rows_.size()) - op.index);
            if (count <= 0) return;
            beginRemoveRows(QModelIndex(), op.index, op.index + count - 1);
            rows_.remove(op.index, count);
            endRemoveRows();
            break;
        }
    }
}

}  // namespace logos::qt
