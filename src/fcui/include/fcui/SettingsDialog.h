#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QFontComboBox;
class QLineEdit;
class QSpinBox;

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

    QComboBox* m_themeCombo = nullptr;
    QFontComboBox* m_fontCombo = nullptr;
    QSpinBox* m_fontSizeSpin = nullptr;
    QCheckBox* m_showHiddenCheck = nullptr;
    QCheckBox* m_confirmDeleteCheck = nullptr;
    QLineEdit* m_previewCommandEdit = nullptr;
    QSpinBox* m_maxParallelSpin = nullptr;
    QSpinBox* m_retryCountSpin = nullptr;
    QSpinBox* m_retryDelaySpin = nullptr;
    QComboBox* m_conflictPolicyCombo = nullptr;
    QCheckBox* m_verifyAfterCopyCheck = nullptr;
};

} // namespace fc
