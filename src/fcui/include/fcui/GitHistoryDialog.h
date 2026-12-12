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

// Paints the graph column: vertical through-lanes, edges from the top edge
// into the dot, edges leaving the dot towards parent lanes at the bottom
// edge (curved corners approximated with quadratic curves), and the commit
// dot itself (small for merges, hollow centre at HEAD).
class GitGraphDelegate final : public QStyledItemDelegate
{
    Q_OBJECT

public:
    explicit GitGraphDelegate(QObject* parent = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
};

// Read-only Git history viewer for one repository directory: commit graph,
// live search over hash/author/subject/refs, and a detail pane with the full
// message, parents and changed files of the selected commit. No operation
// in this dialog modifies the repository.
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
    void cancelProcesses();

    // Runs git with `arguments`, invoking `callback` on the dialog thread
    // with the exit code and decoded stdout/stderr once the process ends.
    // The process is killed and the callback dropped when the dialog closes.
    void runGit(const QStringList& arguments,
                const std::function<void(int exitCode, const QString& stdOut, const QString& stdError)>& callback);

    QString m_repositoryDirectory;
    QString m_gitExecutable;
    quint64 m_loadGeneration = 0;
    quint64 m_detailGeneration = 0;
    QList<QProcess*> m_processes;

    GitHistoryModel* m_model = nullptr;              // NOLINT: Qt-parented object
    GitGraphDelegate* m_delegate = nullptr;          // NOLINT: Qt-parented object
    QLineEdit* m_searchEdit = nullptr;               // NOLINT: Qt-parented widget
    QPushButton* m_refreshButton = nullptr;          // NOLINT: Qt-parented widget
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
};

} // namespace fc
