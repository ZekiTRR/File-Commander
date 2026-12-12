#include "fcui/GitGraphLayout.h"

#include <algorithm>

namespace fc {
namespace {

// Lane assignment adapted from gitcraft (MIT/Apache-2.0),
// https://github.com/Vancete/gitcraft (src/graph.rs).
//
// `lanes` holds, per lane, the hash of the next commit expected in that lane
// (empty string = lane is free). Lanes keep their column for their whole
// life, so lines passing through a row are always vertical.
int freeLane(QList<QString>& lanes)
{
    const auto it = std::find(lanes.cbegin(), lanes.cend(), QString{});
    if (it != lanes.cend())
    {
        return static_cast<int>(std::distance(lanes.cbegin(), it));
    }
    lanes.append(QString{});
    return static_cast<int>(lanes.size()) - 1;
}

int laneWaitingFor(const QList<QString>& lanes, const QString& hash)
{
    const auto it = std::find(lanes.cbegin(), lanes.cend(), hash);
    if (it == lanes.cend())
    {
        return -1;
    }
    return static_cast<int>(std::distance(lanes.cbegin(), it));
}

} // namespace

QList<GitGraphRow> computeGitGraph(const QList<GitCommitRecord>& commits)
{
    QList<GitGraphRow> rows;
    rows.reserve(commits.size());

    QList<QString> lanes; // hash each lane waits for; empty = free lane

    for (int i = 0; i < commits.size(); ++i)
    {
        const GitCommitRecord& commit = commits.at(i);

        // Lanes coming from children, waiting for this commit.
        QList<int> incoming;
        if (!commit.hash.isEmpty())
        {
            for (int lane = 0; lane < lanes.size(); ++lane)
            {
                if (lanes.at(lane) == commit.hash)
                {
                    incoming.append(lane);
                }
            }
        }
        const int lane = incoming.isEmpty() ? freeLane(lanes) : incoming.first();

        // Lanes passing straight through this row, top to bottom.
        QList<int> through;
        for (int l = 0; l < lanes.size(); ++l)
        {
            if (!lanes.at(l).isEmpty() && lanes.at(l) != commit.hash)
            {
                through.append(l);
            }
        }

        for (const int waiting : incoming)
        {
            lanes[waiting].clear();
        }

        // Hand lanes to the parents: the first parent continues this lane
        // (if another lane already waits for the same parent, both run down
        // and meet at the parent's dot); every other parent joins the lane
        // already waiting for it or opens the lowest free lane.
        QList<int> parentLanes;
        for (int n = 0; n < commit.parents.size(); ++n)
        {
            const QString& parent = commit.parents.at(n);
            if (parent.isEmpty())
            {
                continue;
            }
            if (n == 0)
            {
                lanes[lane] = parent;
                parentLanes.append(lane);
            }
            else if (const int existing = laneWaitingFor(lanes, parent); existing >= 0)
            {
                parentLanes.append(existing);
            }
            else
            {
                const int opened = freeLane(lanes);
                lanes[opened] = parent;
                parentLanes.append(opened);
            }
        }

        while (!lanes.isEmpty() && lanes.last().isEmpty())
        {
            lanes.removeLast();
        }

        GitGraphRow row;
        row.commitIndex = i;
        row.lane = lane;
        row.parentLanes = parentLanes;
        row.isMerge = commit.parents.size() > 1;
        row.incomingLanes = incoming;
        row.throughLanes = through;
        rows.append(row);
    }

    return rows;
}

int gitGraphWidth(const QList<GitGraphRow>& rows)
{
    int width = 0;
    const auto consider = [&width](int lane) { width = std::max(width, lane + 1); };
    for (const GitGraphRow& row : rows)
    {
        consider(row.lane);
        for (const int lane : row.parentLanes)
        {
            consider(lane);
        }
        for (const int lane : row.incomingLanes)
        {
            consider(lane);
        }
        for (const int lane : row.throughLanes)
        {
            consider(lane);
        }
    }
    return width;
}

} // namespace fc
