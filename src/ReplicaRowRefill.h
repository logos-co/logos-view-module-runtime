#pragma once

class QAbstractItemModelReplica;

namespace logos {

// Keeps a prefetched model replica from leaving rows without data.
//
// A QAbstractItemModelReplica fetches a row's data when a view first asks for
// it, and asks the source by row number. When the source inserts or removes
// rows before that request goes out, the number now names another row: the
// reply fills that one, and the row that asked is never filled. A delegate
// asks once, gets nothing back, and is never told otherwise, so it stays
// empty - an app tile with no name or icon, say - until the view is rebuilt.
// QtRemoteObjects 6.4 to 6.9 behave this way.
//
// After the replica's rows are inserted, removed, moved, reset or laid out
// anew, once the event loop is free, every role of every row the replica holds
// no data for is asked for again. The answers arrive as dataChanged, so
// delegates already showing an empty row fill in. Rows that have data are not
// asked again, so a quiet model costs nothing.
//
// For a replica acquired with PrefetchData only: such a model is wanted whole.
// One fetched lazily is left alone, as asking for every row would defeat that.
// Only top-level rows are refilled; the models views use here are lists.
void refillReplicaRows(QAbstractItemModelReplica* model);

}  // namespace logos
