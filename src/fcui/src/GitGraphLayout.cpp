#include "fcui/GitGraphLayout.h"

#include <algorithm>

namespace fc {
namespace {

// Lane assignment adapted from gitcraft (MIT/Apache-2.0),
// https://github.com/Vancete/gitcraft (src/graph.rs).
//
// `lanes` holds, per lane, the hash of the next commit expected in that lane
// (empty string = lane is free). Lanes keep their column for their whole
// life, so lines passing through a row are always vertical. `laneColors`
// runs parallel to `lanes` (-1 while a lane is free) and tracks the palette
// index each live lane carries, so a color follows the lane's identity for
// its whole life rather than being derived from the column index.
int freeLane(QList<QString>& lanes, QList<int>& laneColors)
{
    if (laneColors.size() < lanes.size())
    {
        laneColors.resize(lanes.size(), -1);
    }
    const auto it = std::find(lanes.cbegin(), lanes.cend(), QString{});
    if (it != lanes.cend())
    {
        return static_cast<int>(std::distance(lanes.cbegin(), it));
    }
    lanes.append(QString{});
    laneColors.append(-1);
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

    QList<QString> lanes;      // hash each lane waits for; empty = free lane
    QList<int> laneColors;     // palette index per lane; -1 while free
    int nextLaneColor = 0;     // rotation cursor for newly opened lanes

    // Returns the color of a live lane, assigning the next unused palette
    // color (scanning from the rotation cursor) if the lane has none yet.
    const auto ensureLaneColor = [&laneColors, &nextLaneColor](int laneIndex) {
        if (laneIndex < 0)
        {
            return 0;
        }
        if (laneIndex >= laneColors.size())
        {
            laneColors.resize(laneIndex + 1, -1);
        }
        int& color = laneColors[laneIndex];
        if (color < 0 || color >= gitGraphLaneColorCount)
        {
            for (int offset = 0; offset < gitGraphLaneColorCount; ++offset)
            {
                const int candidate = (nextLaneColor + offset) % gitGraphLaneColorCount;
                if (!laneColors.contains(candidate))
                {
                    color = candidate;
                    nextLaneColor = (candidate + 1) % gitGraphLaneColorCount;
                    return color;
                }
            }
            color = nextLaneColor;
            nextLaneColor = (nextLaneColor + 1) % gitGraphLaneColorCount;
        }
        return color;
    };

    // Gives a lane opened for a new branch (tip or extra parent) a fresh
    // color, discarding whatever a previous, now-dead lane in the same slot
    // carried. The first parent inheriting a commit's own lane does not go
    // through here: it keeps the lane's existing color below.
    const auto assignNewLaneColor = [&laneColors, &ensureLaneColor](int laneIndex) {
        if (laneIndex >= laneColors.size())
        {
            laneColors.resize(laneIndex + 1, -1);
        }
        laneColors[laneIndex] = -1;
        return ensureLaneColor(laneIndex);
    };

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
        const int lane = incoming.isEmpty() ? freeLane(lanes, laneColors) : incoming.first();
        // A branch tip starts a new lane identity; a commit reached through
        // an existing lane keeps that lane's color.
        const int rowLaneColor = incoming.isEmpty() ? assignNewLaneColor(lane) : ensureLaneColor(lane);

        QList<int> incomingLaneColors;
        incomingLaneColors.reserve(incoming.size());
        for (const int waiting : incoming)
        {
            incomingLaneColors.append(ensureLaneColor(waiting));
        }

        // Lanes passing straight through this row, top to bottom.
        QList<int> through;
        QList<int> throughLaneColors;
        for (int l = 0; l < lanes.size(); ++l)
        {
            if (!lanes.at(l).isEmpty() && lanes.at(l) != commit.hash)
            {
                through.append(l);
                throughLaneColors.append(ensureLaneColor(l));
            }
        }

        for (const int waiting : incoming)
        {
            lanes[waiting].clear();
            // Extra lanes converging on this dot end here and release their
            // color. The commit's own lane keeps its entry for now: the
            // first parent inherits it below (released afterwards if not).
            if (waiting != lane && waiting < laneColors.size())
            {
                laneColors[waiting] = -1;
            }
        }

        // Hand lanes to the parents: the first parent continues this lane
        // (if another lane already waits for the same parent, both run down
        // and meet at the parent's dot); every other parent joins the lane
        // already waiting for it or opens the lowest free lane.
        QList<int> parentLanes;
        QList<int> parentLaneColors;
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
                parentLaneColors.append(ensureLaneColor(lane));
            }
            else if (const int existing = laneWaitingFor(lanes, parent); existing >= 0)
            {
                parentLanes.append(existing);
                parentLaneColors.append(ensureLaneColor(existing));
            }
            else
            {
                const int opened = freeLane(lanes, laneColors);
                const int openedColor = assignNewLaneColor(opened);
                lanes[opened] = parent;
                parentLanes.append(opened);
                parentLaneColors.append(openedColor);
            }
        }

        if (lane < lanes.size() && lanes.at(lane).isEmpty() && lane < laneColors.size())
        {
            laneColors[lane] = -1; // no parent inherited this lane (root commit)
        }

        while (!lanes.isEmpty() && lanes.last().isEmpty())
        {
            lanes.removeLast();
            if (!laneColors.isEmpty())
            {
                laneColors.removeLast();
            }
        }
        if (laneColors.size() < lanes.size())
        {
            laneColors.resize(lanes.size(), -1);
        }

        GitGraphRow row;
        row.commitIndex = i;
        row.lane = lane;
        row.parentLanes = parentLanes;
        row.isMerge = commit.parents.size() > 1;
        row.incomingLanes = incoming;
        row.throughLanes = through;
        row.laneColor = rowLaneColor;
        row.incomingLaneColors = incomingLaneColors;
        row.parentLaneColors = parentLaneColors;
        row.throughLaneColors = throughLaneColors;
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
