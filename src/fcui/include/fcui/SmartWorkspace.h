#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace fc {

// One pane of a workspace snapshot: ordered tab folder paths, the active
// tab index into them, and the active panel's view mode (PanelWidget
// values 0..10).
struct WorkspacePaneState
{
    QStringList tabPaths;
    int activeTab = 0;
    int viewMode = 0;

    bool operator==(const WorkspacePaneState&) const = default;
};

// Automatic session snapshot (autosave), complementing the named manual
// workspaces stored as JSON in Settings ("workspaces/<name>", see
// MainWindow::saveWorkspace) which keep panes/orientation only. This one
// also keeps window geometry, splitter state and font zoom, and lives in
// a single file next to the executable (see SmartWorkspace).
struct WorkspaceSnapshot
{
    QByteArray geometry;      // QMainWindow::saveGeometry()
    QByteArray splitterState; // outer splitter saveState()
    int paneCount = 2;
    int activePane = 0;
    int fontZoom = 100;
    QList<WorkspacePaneState> panes; // size == paneCount (1..4, padded/truncated)
    QDateTime savedAtUtc;

    bool operator==(const WorkspaceSnapshot&) const = default;
};

// Reads/writes the single autosave snapshot as versioned JSON
// ({"version":1,...}, geometry/splitterState as base64 strings).
// Serialization is symmetric and normalization is idempotent: toJson and
// fromJson both clamp paneCount to 1..4 and resize panes to match (empty
// panes stay empty at their index), clamp activePane/activeTab to valid
// ranges, fontZoom to 50..250 and viewMode to 0..10.
class SmartWorkspace final
{
public:
    // <applicationDirPath>/workspaces/autosave.json
    [[nodiscard]] static QString autosavePath();
    [[nodiscard]] static QJsonObject toJson(const WorkspaceSnapshot& snapshot);
    // Missing/invalid fields fall back to defaults (paneCount 2, fontZoom
    // 100, empty panes); returns nullopt only for a numeric "version"
    // other than 1.
    [[nodiscard]] static std::optional<WorkspaceSnapshot> fromJson(const QJsonObject& object);
    // Atomically writes (QSaveFile) the snapshot to autosavePath(),
    // creating the workspaces directory. Stores the snapshot as given
    // (toJson normalization applies); does not stamp savedAtUtc.
    static bool saveAutosave(const WorkspaceSnapshot& snapshot);
    [[nodiscard]] static std::optional<WorkspaceSnapshot> loadAutosave();
    [[nodiscard]] static bool hasAutosave();
};

} // namespace fc
