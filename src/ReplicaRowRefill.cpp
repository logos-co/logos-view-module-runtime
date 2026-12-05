#include "ReplicaRowRefill.h"

#include <QAbstractItemModelReplica>
#include <QTimer>

namespace logos {

void refillReplicaRows(QAbstractItemModelReplica* model)
{
    if (!model)
        return;

    // One pass for a burst of changes, after the replica has taken them all
    // in. Parented to the model, so it goes when the model does.
    auto* pass = new QTimer(model);
    pass->setSingleShot(true);
    pass->setInterval(0);

    QObject::connect(pass, &QTimer::timeout, model, [model] {
        if (!model->isInitialized())
            return;
        const auto roles = model->availableRoles();
        const int rows = model->rowCount();
        const int columns = model->columnCount();
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                const QModelIndex index = model->index(row, column);
                for (const int role : roles) {
                    // data() on a role the replica does not hold asks the
                    // source for it; the answer comes back as dataChanged.
                    if (!model->hasData(index, role))
                        model->data(index, role);
                }
            }
        }
    });

    const auto again = [pass] { pass->start(); };
    QObject::connect(model, &QAbstractItemModel::rowsInserted, pass, again);
    QObject::connect(model, &QAbstractItemModel::rowsRemoved, pass, again);
    QObject::connect(model, &QAbstractItemModel::rowsMoved, pass, again);
    QObject::connect(model, &QAbstractItemModel::modelReset, pass, again);
    QObject::connect(model, &QAbstractItemModel::layoutChanged, pass, again);
    QObject::connect(model, &QAbstractItemModelReplica::initialized, pass, again);
}

}  // namespace logos
