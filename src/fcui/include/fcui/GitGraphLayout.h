#pragma once

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

namespace fc {

// One commit as read from `git log`. `parents` holds the full parent hashes
// in order (first parent first); it is empty for a root commit. `decorations`
// is the raw %D ref decoration, e.g. "HEAD -> main, tag: v1.0, origin/main".
struct GitCommitRecord
{
    QString hash;
    QStringList parents;
    QString author;
    QDateTime date;
    QString subject;
    QString decorations;

    bool operator==(const GitCommitRecord&) const = default;
};

// Lane assignment for one commit (see computeGitGraph). `lane` is the column
// of the commit's dot, `parentLanes` the lanes leaving the dot towards the
// bottom edge (one per parent, duplicates kept), `incomingLanes` the lanes
// entering the dot from the top edge (children waiting for this commit) and
// `throughLanes` the lanes passing straight through the row.
struct GitGraphRow
{
    int commitIndex = -1;
    int lane = 0;
    QList<int> parentLanes;
    bool isMerge = false;
    QList<int> incomingLanes;
    QList<int> throughLanes;

    bool operator==(const GitGraphRow&) const = default;
};

// Assigns lanes to commits given newest-first in topological order, one row
// per commit. Pure and deterministic: no I/O, no process calls.
//
// Lane assignment adapted from gitcraft (MIT/Apache-2.0),
// https://github.com/Vancete/gitcraft (src/graph.rs): each lane "waits" for
// one commit hash; a commit takes the leftmost lane waiting for it (or the
// lowest free lane for a branch tip), the first parent inherits its lane,
// other parents join a lane already waiting for them or open the lowest free
// lane, and lanes that wait for the same parent meet at that parent's dot.
[[nodiscard]] QList<GitGraphRow> computeGitGraph(const QList<GitCommitRecord>& commits);

// Widest lane usage over all rows (lane, parent, incoming and through lanes),
// or 0 for an empty graph. Used to size the graph column.
[[nodiscard]] int gitGraphWidth(const QList<GitGraphRow>& rows);

} // namespace fc
