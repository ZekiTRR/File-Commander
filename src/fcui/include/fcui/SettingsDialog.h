#pragma once

#include <QDialog>
#include <QKeySequence>
#include <QString>

#include <vector>

class QCheckBox;
class QComboBox;
class QFontComboBox;
class QKeySequenceEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace fc {

class SettingsDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit SettingsDialog(QWidget* parent = nullptr);

signals:
    void settingsApplied();

private:
    void load();
    void save();
    void exportConfig();
    void importConfig();
    void updateAccentColorUi();

    struct ShortcutRow
    {
        QString id;
        QString label;
        QKeySequence defaultSequence;
        QKeySequenceEdit* edit = nullptr;
    };

    QComboBox* m_themeCombo = nullptr;
    QFontComboBox* m_fontCombo = nullptr;
    QSpinBox* m_fontSizeSpin = nullptr;
    QPushButton* m_accentColorButton = nullptr;
    QPushButton* m_accentColorResetButton = nullptr;
    QLabel* m_accentColorPreview = nullptr;
    QString m_accentColor;

    QCheckBox* m_showHiddenCheck = nullptr;
    QCheckBox* m_confirmDeleteCheck = nullptr;
    QCheckBox* m_indexFilesCheck = nullptr;
    QCheckBox* m_countFolderSizesCheck = nullptr;
    QComboBox* m_viewModeCombo = nullptr;

    QCheckBox* m_searchUseIndexCheck = nullptr;

    QLineEdit* m_previewCommandEdit = nullptr;
    QSpinBox* m_maxParallelSpin = nullptr;
    QSpinBox* m_retryCountSpin = nullptr;
    QSpinBox* m_retryDelaySpin = nullptr;
    QComboBox* m_conflictPolicyCombo = nullptr;
    QCheckBox* m_verifyAfterCopyCheck = nullptr;

    QTableWidget* m_shortcutTable = nullptr;
    std::vector<ShortcutRow> m_shortcutRows;

    // Set after a successful config import: the imported INI replaces the
    // profile file on disk, but the in-memory QSettings still holds the old
    // values, so save() must not sync them back over the imported file.
    bool m_configImported = false;
};

}  // namespace fc
