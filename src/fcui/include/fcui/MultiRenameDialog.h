#pragma once

#include "fcui/MultiRenameEngine.h"

#include <QAbstractTableModel>
#include <QDateTime>
#include <QDialog>
#include <QFutureWatcher>
#include <QHash>
#include <QList>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <expected>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTableView;
class QTimer;
class QToolButton;

namespace fc::win {
class WdxPluginHost;
}

namespace fc {

// One row of the live preview. `conflict` is empty when the rename can be
// applied; otherwise it holds a translated reason (duplicate target, file
// already on disk, invalid name, ...).
struct MultiRenamePreviewRow
{
    QString oldName;
    QString oldExt;
    QString newName;
    QString targetPath;
    QString conflict;
    bool changed = false;
    quint64 size = 0;
    bool isDirectory = false;
    QDateTime date;
    QString location;
};

// Small read-only model backing the preview table. The New Name column is
// editable (Double Commander style): committing an edit is forwarded to the
// dialog, which stores it as a manual override and recomputes conflicts.
class MultiRenameModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column : int
    {
        OldNameColumn = 0,
        ExtColumn,
        NewNameColumn,
        SizeColumn,
        DateColumn,
        LocationColumn,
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
    bool setData(const QModelIndex& index, const QVariant& value, int role) override;

signals:
    void newNameEdited(int row, const QString& text);

private:
    QList<MultiRenamePreviewRow> m_rows;
    bool m_hasConflicts = false;
    bool m_hasChanges = false;
};

// Multi-rename dialog modeled on Double Commander's TfrmMultiRename:
// separate name/extension masks with case styles, token insertion menus,
// find & replace options, counter settings, named presets with persistence,
// live (and directly editable) preview, rename logging, and the engine's
// [=...] file functions backed by an internal EXIF/shell property cache and
// external WDX content plugins (PluginManager::wdxHost()).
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
    struct UndoEntry
    {
        QString from; // path after the rename
        QString to; // path before the rename
    };

    struct RenameOp
    {
        QString from;
        QString to;
    };

    void buildUi();
    void schedulePreview();
    void refreshPreview();
    void updateButtons();

    // Presets (mirrors DC's TMultiRenamePreset persistence).
    [[nodiscard]] MultiRenamePreset currentPreset() const;
    void applyPresetToControls(const MultiRenamePreset& preset);
    void loadPresets();
    void savePresets() const;
    void refreshPresetCombo(const QString& selectName);
    bool confirmDiscardIfModified(); // Save / Discard / Cancel guard for preset switches
    void savePresetNamed(const QString& name);
    void onPresetSelected(int index);
    bool loadPresetAt(int index);
    void showResultList();
    void onControlsChanged();

    void loadNamesFromLines(const QStringList& lines, const QString& sourceDescription);

    // [=...] file functions: resolves against the prefetched property cache.
    [[nodiscard]] QString resolveFileFunction(const QString& path, const QString& expr) const;
    void ensureFileProperties(const MultiRenamePreset& preset);

    // External WDX plugins (plugin:<name>.<field> tokens). Hosts and field
    // indices are resolved once per preview pass and cached in
    // m_wdxLookupCache, which refreshPreview() clears so a plugin reload can
    // never leave a dangling host pointer behind.
    struct WdxPluginLookup
    {
        win::WdxPluginHost* host = nullptr;
        QHash<QString, int> fieldIndex; // lowercased field name -> field index
    };
    mutable QHash<QString, WdxPluginLookup> m_wdxLookupCache;
    [[nodiscard]] QString resolveWdxField(const QString& path, const QString& plugin, const QString& field) const;

    void writeRenameLog(const QList<RenameOp>& ops, bool undo);

    void applyRenames();
    void undoRenames();
    void startQueue(QList<RenameOp> ops, bool undo);
    void processChunk();
    void finishQueue();
    void setBusy(bool busy);

    QList<MultiRenameItem> m_entries;
    QList<MultiRenamePreset> m_presets;
    QString m_loadedPresetName;
    bool m_presetDirty = false;
    bool m_loadingPreset = false;
    QHash<int, QString> m_manualNames;
    MultiRenameContext m_context;
    QHash<QString, QMap<QString, QString>> m_filePropsCache;
    QPointer<QFutureWatcher<QHash<QString, QMap<QString, QString>>>> m_propsWatcher;
    bool m_propsFetchRunning = false;

    QList<UndoEntry> m_undoList;
    QList<RenameOp> m_queue;
    QSet<QString> m_undonePaths;
    QStringList m_failures;
    QStringList m_logLines;
    int m_queueIndex = 0;
    int m_succeeded = 0;
    bool m_queueIsUndo = false;
    bool m_busy = false;
    bool m_stopRequested = false;

    MultiRenameModel* m_model = nullptr;
    QComboBox* m_presetCombo = nullptr;
    QToolButton* m_presetMenuButton = nullptr;
    QComboBox* m_nameMaskEdit = nullptr;
    QComboBox* m_nameStyleCombo = nullptr;
    QComboBox* m_extMaskEdit = nullptr;
    QComboBox* m_findEdit = nullptr;
    QComboBox* m_replaceEdit = nullptr;
    QCheckBox* m_repExtCheck = nullptr;
    QCheckBox* m_regexCheck = nullptr;
    QCheckBox* m_subsCheck = nullptr;
    QCheckBox* m_caseSensCheck = nullptr;
    QCheckBox* m_onlyFirstCheck = nullptr;
    QSpinBox* m_counterStart = nullptr;
    QSpinBox* m_counterInterval = nullptr;
    QSpinBox* m_counterWidth = nullptr;
    QCheckBox* m_logCheck = nullptr;
    QLineEdit* m_logFileEdit = nullptr;
    QCheckBox* m_logAppendCheck = nullptr;
    QTableView* m_table = nullptr;
    QLabel* m_statusLabel = nullptr;
    QProgressBar* m_progress = nullptr;
    QDialogButtonBox* m_buttons = nullptr;
    QPushButton* m_undoButton = nullptr;
    QPushButton* m_resultButton = nullptr;
    bool m_hasRun = false; // a rename/undo run finished at least once
    QTimer* m_previewTimer = nullptr;
    QTimer* m_chunkTimer = nullptr;
    QList<QWidget*> m_controlWidgets;
};

} // namespace fc
