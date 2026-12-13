#pragma once

#include "fcui/GitGraphLayout.h"

#include <QAbstractTableModel>
#include <QDialog>
#include <QList>
#include <QStyledItemDelegate>
#include <QString>

#include <functional>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProcess;
class QPushButton;
class QSlider;
class QTableView;

namespace fc {

// Read-only table over the commits of a repository. The model owns the full
// commit list and the graph layout computed for it; the search filter only
// drops rows, so lane assignments stay stable while filtering.
class GitHistoryModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column : int
    {
        GraphColumn = 0,
        HashColumn,
        AuthorColumn,
        DateColumn,
        SubjectColumn,
        RefsColumn,
        ColumnCount
    };

    explicit GitHistoryModel(QObject* parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

    // Replaces all commits and their graph rows, keeping the current filter.
    void setCommits(QList<GitCommitRecord> commits, QList<GitGraphRow> graph);
    // Case-insensitive substring filter over hash, author, subject and refs;
    // an empty needle shows every commit.
    void setFilterText(const QString& text);

    [[nodiscard]] const GitCommitRecord* commitAt(int filteredRow) const;
    [[nodiscard]] const GitGraphRow* graphRowAt(int filteredRow) const;
    [[nodiscard]] int commitCount() const;
    [[nodiscard]] int laneCount() const;
    [[nodiscard]] QString filterText() const;

private:
    void rebuildFilter();

    QList<GitCommitRecord> m_commits;
    QList<GitGraphRow> m_graph;
    QList<int> m_filtered; // indices into m_commits, in display order
    QString m_filterText;
    int m_laneCount = 0;
};

// Paints the graph column: vertical through-lanes behind everything, edges
// from the top edge into the dot, edges leaving the dot towards parent
// lanes at the bottom edge (merge/fork corners as quadratic bezier curves),
// and the commit dot itself (small for merges, outer ring and hollow centre
// at HEAD, lighter ring on commits carrying branch/tag decorations). Lane
// colors come from GitGraphRow's per-lane palette indices, so a color
// follows its branch lane; rows built without color data fall back to the
// column index. The lane pixel width is adjustable (graph zoom slider).
class GitGraphDelegate final : public QStyledItemDelegate
{
    Q_OBJECT

public:
    explicit GitGraphDelegate(QObject* parent = nullptr);

    void setLanePixelWidth(int width);
    [[nodiscard]] int lanePixelWidth() const;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    int m_lanePixelWidth = 18;
};

// Read-only Git history viewer for one repository directory: commit graph,
// live search over hash/author/subject/refs, and a detail pane with the full
// message, parents and changed files of the selected commit. The only
// mutating operations are the Fetch / Pull (--ff-only) / Push buttons,
// which run through the same asynchronous runGit() path as the read-only
// queries. The non-graph columns are
// interactively resizable and their widths persist under
// "gitHistory/columnWidths" (the graph zoom under "gitHistory/graphZoom").
//
// All git calls run asynchronously through QProcess owned by the dialog
// (`git -C <dir> rev-parse --git-dir` to check the repository, one
// `git log --all --topo-order -n 5000` call for the history, and two
// `git show` calls per selected commit); closing the dialog kills any
// process still running and stale results are dropped by generation.
class GitHistoryDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit GitHistoryDialog(const QString& repositoryDirectory, QWidget* parent = nullptr);
    ~GitHistoryDialog() override;

protected:
    void done(int result) override;

private:
    void startLoad();
    void loadCommits(quint64 generation);
    void applyFilter(const QString& text);
    void onCurrentChanged(const QModelIndex& current);
    void loadDetail(const GitCommitRecord& commit);
    void renderDetail();
    void clearDetail(const QString& placeholder);
    void updateStatus(const QString& text);
    void updateGraphColumnWidth();
    // Applies a graph zoom percentage (50..200): delegate lane width, graph
    // column width, zoom label and the persisted zoom value.
    void applyGraphZoom(int percent);
    // Persists the current header widths (all columns, logical order) as a
    // QVariantList under "gitHistory/columnWidths"; no-op while widths are
    // being restored/reset programmatically.
    void saveColumnWidths();
    // Restores persisted widths for the interactive columns if the stored
    // list has ColumnCount entries (logical order, graph entry ignored) or
    // ColumnCount-1 entries (resizable columns only).
    bool restoreColumnWidths();
    void resetColumnWidths();
    void cancelProcesses();

    // Runs git with `arguments`, invoking `callback` on the dialog thread
    // with the exit code and decoded stdout/stderr once the process ends.
    // The process is killed and the callback dropped when the dialog closes.
    void runGit(const QStringList& arguments,
                const std::function<void(int exitCode, const QString& stdOut, const QString& stdError)>& callback);

    // Runs one remote operation (`git -C <dir> fetch|pull --ff-only|push`)
    // through runGit(): disables the Fetch/Pull/Push buttons and reports
    // progress/result in the status label; on success the history is
    // reloaded (startLoad()). Closing the dialog cancels the process via
    // m_processes like every other git call here. No-op while an
    // operation is already running or git is unavailable.
    void runRemoteOperation(const QStringList& arguments, const QString& label);
    void setRemoteButtonsEnabled(bool enabled);

    QString m_repositoryDirectory;
    QString m_gitExecutable;
    quint64 m_loadGeneration = 0;
    quint64 m_detailGeneration = 0;
    QList<QProcess*> m_processes;

    GitHistoryModel* m_model = nullptr;              // NOLINT: Qt-parented object
    GitGraphDelegate* m_delegate = nullptr;          // NOLINT: Qt-parented object
    QLineEdit* m_searchEdit = nullptr;               // NOLINT: Qt-parented widget
    QPushButton* m_refreshButton = nullptr;          // NOLINT: Qt-parented widget
    QPushButton* m_fetchButton = nullptr;            // NOLINT: Qt-parented widget
    QPushButton* m_pullButton = nullptr;             // NOLINT: Qt-parented widget
    QPushButton* m_pushButton = nullptr;             // NOLINT: Qt-parented widget
    QSlider* m_graphZoomSlider = nullptr;            // NOLINT: Qt-parented widget
    QLabel* m_graphZoomLabel = nullptr;              // NOLINT: Qt-parented widget
    QPushButton* m_resetWidthsButton = nullptr;      // NOLINT: Qt-parented widget
    QTableView* m_table = nullptr;                   // NOLINT: Qt-parented widget
    QPlainTextEdit* m_detailEdit = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_statusLabel = nullptr;                 // NOLINT: Qt-parented widget

    // Last selected commit hash, kept across filter resets (which invalidate
    // the current index) so the selection can be restored when it matches.
    QString m_selectedHash;

    // Snapshot of the commit shown in the detail pane plus the two async
    // `git show` results belonging to it.
    GitCommitRecord m_detailCommit;
    QString m_detailMessage;
    QString m_detailFiles;
    bool m_detailMessageLoaded = false;
    bool m_detailFilesLoaded = false;

    bool m_remoteBusy = false; // a Fetch/Pull/Push runGit() call is in flight

    int m_graphZoomPercent = 100;
    // True while widths are set programmatically (restore/reset/zoom), so
    // the resulting sectionResized signals do not persist transient state.
    bool m_suspendColumnWidthSave = false;
};

} // namespace fc
