#pragma once

#include <QAbstractTableModel>
#include <QDialog>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include <expected>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QRegularExpression;
class QSpinBox;
class QTableView;
class QTimer;

namespace fc {

// One row of the live preview. `conflict` is empty when the rename can be
// applied; otherwise it holds a translated reason (duplicate target, file
// already on disk, invalid name, ...).
struct MultiRenamePreviewRow
{
    QString oldName;
    QString newName;
    QString targetPath;
    QString conflict;
    bool changed = false;
};

// Small read-only model backing the preview table (no proxy models involved).
class MultiRenameModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column : int
    {
        OldNameColumn = 0,
        NewNameColumn,
        ColumnCount
    };

    explicit MultiRenameModel(QObject* parent = nullptr);

    void setRows(QList<MultiRenamePreviewRow> rows);
    [[nodiscard]] const MultiRenamePreviewRow& rowAt(int row) const;
    [[nodiscard]] bool hasConflicts() const noexcept;
    [[nodiscard]] bool hasChanges() const noexcept;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

private:
    QList<MultiRenamePreviewRow> m_rows;
    bool m_hasConflicts = false;
    bool m_hasChanges = false;
};

class MultiRenameDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit MultiRenameDialog(const QStringList& paths, QWidget* parent = nullptr);

signals:
    // Emitted after renames were applied (and again after an undo) so that
    // directory views can refresh while this dialog stays open.
    void renamed();

protected:
    void reject() override;

private:
    struct Entry
    {
        QString path;
        QString name;
    };

    struct UndoEntry
    {
        QString from; // path after the rename
        QString to;   // path before the rename
    };

    struct RenameOp
    {
        QString from;
        QString to;
    };

    void buildUi();
    void schedulePreview();
    void refreshPreview();
    [[nodiscard]] std::expected<QString, QString> computeNewName(const Entry& entry, int index, bool useRegex,
                                                                 const QRegularExpression& regex) const;
    [[nodiscard]] QString validateName(const QString& name) const;
    void updateButtons();

    void applyRenames();
    void undoRenames();
    void startQueue(QList<RenameOp> ops, bool undo);
    void processChunk();
    void finishQueue();
    void setBusy(bool busy);

    QList<Entry> m_entries;
    QList<UndoEntry> m_undoList;
    QList<RenameOp> m_queue;
    QSet<QString> m_undonePaths;
    QStringList m_failures;
    int m_queueIndex = 0;
    int m_succeeded = 0;
    bool m_queueIsUndo = false;
    bool m_busy = false;
    bool m_stopRequested = false;

    MultiRenameModel* m_model = nullptr;
    QLineEdit* m_templateEdit = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    QLineEdit* m_replaceEdit = nullptr;
    QCheckBox* m_regexCheck = nullptr;
    QComboBox* m_caseCombo = nullptr;
    QSpinBox* m_counterStart = nullptr;
    QSpinBox* m_counterStep = nullptr;
    QSpinBox* m_counterPadding = nullptr;
    QTableView* m_table = nullptr;
    QLabel* m_statusLabel = nullptr;
    QProgressBar* m_progress = nullptr;
    QDialogButtonBox* m_buttons = nullptr;
    QPushButton* m_undoButton = nullptr;
    QTimer* m_previewTimer = nullptr;
    QTimer* m_chunkTimer = nullptr;
};

} // namespace fc
