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

// Number of distinct colors laneColor values rotate through. Painters map a
// lane color index onto their own fixed palette of this size; values stored
// in a row are always in [0, gitGraphLaneColorCount) when produced by
// computeGitGraph.
inline constexpr int gitGraphLaneColorCount = 10;

// Lane assignment for one commit (see computeGitGraph). `lane` is the column
// of the commit's dot, `parentLanes` the lanes leaving the dot towards the
// bottom edge (one per parent, duplicates kept), `incomingLanes` the lanes
// entering the dot from the top edge (children waiting for this commit) and
// `throughLanes` the lanes passing straight through the row.
//
// The color fields appended below follow lane *identity*, not the column
// index: `laneColor` is the palette index of this commit's lane and the
// three parallel lists hold, in the same order as their lane lists, the
// palette index of each incoming/parent/through lane. A lane keeps its
// color for its whole life (the first parent inherits the commit lane's
// color, a parent joining an already-waiting lane takes that lane's color);
// a brand-new branch tip lane, or a second parent opening the lowest free
// lane, takes the next unused color from the palette rotation. When a lane
// ends (its waiting commit is taken by another lane, or a root commit has
// no parent to inherit it) its color is released for reuse.
struct GitGraphRow
{
    int commitIndex = -1;
    int lane = 0;
    QList<int> parentLanes;
    bool isMerge = false;
    QList<int> incomingLanes;
    QList<int> throughLanes;
    int laneColor = 0;
    QList<int> incomingLaneColors;
    QList<int> parentLaneColors;
    QList<int> throughLaneColors;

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
