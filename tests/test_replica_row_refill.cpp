// A prefetched model replica, as logos.model(name, model, true) hands a view,
// must not leave rows without data when the source's rows move under a fetch.
//
// The source and the replica run in this process over a local socket, as a
// backend and its view do across two. A "view" asks for each row's data once,
// when the row arrives, as a delegate does, and never again on its own.

#include "ReplicaRowRefill.h"

#include <QAbstractItemModelReplica>
#include <QAbstractListModel>
#include <QRemoteObjectHost>
#include <QRemoteObjectNode>
#include <QTest>
#include <QUuid>

namespace {

enum Role { NameRole = Qt::UserRole + 1, IconRole };

class Apps : public QAbstractListModel {
public:
    QStringList names;

    int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : int(names.size());
    }
    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() >= names.size())
            return {};
        if (role == NameRole)
            return names.at(index.row());
        if (role == IconRole)
            return QStringLiteral("icons/%1.png").arg(names.at(index.row()));
        return {};
    }
    QHash<int, QByteArray> roleNames() const override
    {
        return { { NameRole, "name" }, { IconRole, "icon" } };
    }
    void insert(int row, const QStringList& more)
    {
        beginInsertRows({}, row, row + int(more.size()) - 1);
        for (int i = 0; i < more.size(); ++i)
            names.insert(row + i, more.at(i));
        endInsertRows();
    }
    void remove(int row, int count)
    {
        beginRemoveRows({}, row, row + count - 1);
        names.remove(row, count);
        endRemoveRows();
    }
};

// What a Repeater's delegates do: read a row once, when it arrives.
void readRowsAsTheyArrive(QAbstractItemModelReplica* model)
{
    QObject::connect(model, &QAbstractItemModel::rowsInserted, model,
                     [model](const QModelIndex&, int first, int last) {
                         for (int row = first; row <= last; ++row)
                             model->data(model->index(row, 0), NameRole);
                     });
}

// The rows the replica holds no name for. Asks the replica nothing.
QList<int> emptyRows(QAbstractItemModelReplica* model)
{
    QList<int> empty;
    for (int row = 0; row < model->rowCount(); ++row) {
        if (!model->hasData(model->index(row, 0), NameRole))
            empty << row;
    }
    return empty;
}

}  // namespace

class TestReplicaRowRefill : public QObject {
    Q_OBJECT

    Apps m_apps;
    QRemoteObjectHost* m_host = nullptr;
    QRemoteObjectNode* m_node = nullptr;
    QAbstractItemModelReplica* m_model = nullptr;

private slots:
    void init()
    {
        m_apps.names = { "accounts", "chat", "storage", "token", "wallet" };
        const QUrl url(QStringLiteral("local:replica-refill-")
                       + QUuid::createUuid().toString(QUuid::Id128));
        m_host = new QRemoteObjectHost(url);
        QVERIFY(m_host->enableRemoting(&m_apps, QStringLiteral("apps"), { NameRole, IconRole }));
        m_node = new QRemoteObjectNode;
        QVERIFY(m_node->connectToNode(url));
        m_model = m_node->acquireModel(QStringLiteral("apps"), QtRemoteObjects::PrefetchData);
        QVERIFY(m_model);
        logos::refillReplicaRows(m_model);
        readRowsAsTheyArrive(m_model);
        QTRY_VERIFY(m_model->isInitialized());
        QTRY_COMPARE(m_model->rowCount(), 5);
        QTRY_VERIFY(emptyRows(m_model).isEmpty());
    }

    void cleanup()
    {
        delete m_model;
        m_model = nullptr;
        delete m_node;
        m_node = nullptr;
        delete m_host;
        m_host = nullptr;
    }

    // Two rows arrive, and before the view's fetch for them goes out a third
    // lands between them. The fetch asks for row 6 by number, which by then is
    // the third row; the row that asked is now row 7. Every row still fills.
    void a_row_shifted_before_its_fetch_still_fills()
    {
        m_apps.insert(5, { "uniswap", "verified_proxy" });
        m_apps.insert(6, { "tor" });

        QTRY_COMPARE(m_model->rowCount(), 8);
        QTRY_COMPARE(emptyRows(m_model), QList<int>{});
        for (int row = 0; row < m_apps.names.size(); ++row)
            QCOMPARE(m_model->data(m_model->index(row, 0), NameRole).toString(),
                     m_apps.names.at(row));
        QCOMPARE(m_model->data(m_model->index(7, 0), IconRole).toString(),
                 QStringLiteral("icons/verified_proxy.png"));
    }

    // A repository drops out and comes back, as a catalogue re-read can show
    // when the machine has been idle: rows go and return, out of step with
    // the view's fetches. Every row still fills.
    void rows_that_leave_and_return_still_fill()
    {
        for (int round = 0; round < 5; ++round) {
            m_apps.remove(1, 2);
            m_apps.insert(1, { "chat", "storage" });
            m_apps.insert(2, { "dhun" });
            m_apps.remove(2, 1);
        }

        QTRY_COMPARE(m_model->rowCount(), 5);
        QTRY_COMPARE(emptyRows(m_model), QList<int>{});
        for (int row = 0; row < m_apps.names.size(); ++row)
            QCOMPARE(m_model->data(m_model->index(row, 0), NameRole).toString(),
                     m_apps.names.at(row));
    }
};

QTEST_GUILESS_MAIN(TestReplicaRowRefill)
#include "test_replica_row_refill.moc"
