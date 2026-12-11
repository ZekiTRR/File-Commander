#include "fcui/SettingsDialog.h"

#include "fccore/Settings.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/ThemeManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace fc {

SettingsDialog::SettingsDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Settings"));

    m_themeCombo = new QComboBox(this);
    m_themeCombo->addItem(tr("System"), QStringLiteral("system"));
    m_themeCombo->addItem(tr("Light"), QStringLiteral("light"));
    m_themeCombo->addItem(tr("Dark"), QStringLiteral("dark"));

    m_fontCombo = new QFontComboBox(this);
    m_fontSizeSpin = new QSpinBox(this);
    m_fontSizeSpin->setRange(6, 24);
    m_fontSizeSpin->setSuffix(tr(" pt"));

    auto* appearancePage = new QWidget(this);
    auto* appearanceForm = new QFormLayout(appearancePage);
    appearanceForm->addRow(tr("Theme:"), m_themeCombo);
    appearanceForm->addRow(tr("Font:"), m_fontCombo);
    appearanceForm->addRow(tr("Font size:"), m_fontSizeSpin);

    m_showHiddenCheck = new QCheckBox(tr("Show hidden and system files"), this);
    m_confirmDeleteCheck = new QCheckBox(tr("Confirm permanent deletion"), this);

    auto* behaviorPage = new QWidget(this);
    auto* behaviorForm = new QFormLayout(behaviorPage);
    behaviorForm->addRow(m_showHiddenCheck);
    behaviorForm->addRow(m_confirmDeleteCheck);

    m_previewCommandEdit = new QLineEdit(this);
    m_previewCommandEdit->setPlaceholderText(tr("e.g. C:\\Program Files\\QuickLook\\QuickLook.exe"));
    auto* browsePreviewButton = new QPushButton(tr("Browse..."), this);
    auto* detectPreviewButton = new QPushButton(tr("Detect"), this);
    auto* previewRow = new QHBoxLayout();
    previewRow->addWidget(m_previewCommandEdit, 1);
    previewRow->addWidget(browsePreviewButton);
    previewRow->addWidget(detectPreviewButton);

    m_maxParallelSpin = new QSpinBox(this);
    m_maxParallelSpin->setRange(1, 16);
    m_maxParallelSpin->setToolTip(tr("Maximum operations running at the same time"));
    m_retryCountSpin = new QSpinBox(this);
    m_retryCountSpin->setRange(0, 10);
    m_retryCountSpin->setToolTip(tr("Retries for transient errors (locked/network files)"));
    m_retryDelaySpin = new QSpinBox(this);
    m_retryDelaySpin->setRange(0, 60000);
    m_retryDelaySpin->setSingleStep(100);
    m_retryDelaySpin->setSuffix(tr(" ms"));
    m_conflictPolicyCombo = new QComboBox(this);
    m_conflictPolicyCombo->addItem(tr("Ask each time"), QStringLiteral("ask"));
    m_conflictPolicyCombo->addItem(tr("Overwrite"), QStringLiteral("overwrite"));
    m_conflictPolicyCombo->addItem(tr("Skip"), QStringLiteral("skip"));
    m_conflictPolicyCombo->addItem(tr("Auto-rename"), QStringLiteral("rename"));
    m_conflictPolicyCombo->addItem(tr("Newer wins"), QStringLiteral("newer"));
    m_conflictPolicyCombo->addItem(tr("Older wins"), QStringLiteral("older"));
    m_verifyAfterCopyCheck = new QCheckBox(tr("Verify copied files with SHA-256"), this);

    auto* operationsPage = new QWidget(this);
    auto* operationsForm = new QFormLayout(operationsPage);
    operationsForm->addRow(tr("Parallel operations:"), m_maxParallelSpin);
    operationsForm->addRow(tr("Retry count:"), m_retryCountSpin);
    operationsForm->addRow(tr("Retry delay:"), m_retryDelaySpin);
    operationsForm->addRow(tr("When target exists:"), m_conflictPolicyCombo);
    operationsForm->addRow(m_verifyAfterCopyCheck);

    auto* previewPage = new QWidget(this);
    auto* previewForm = new QFormLayout(previewPage);
    previewForm->addRow(tr("Previewer command:"), previewRow);
    previewForm->addRow(tr("The selected file is appended as one argument (Space previews)."), new QWidget(this));

    connect(browsePreviewButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Select Previewer"), QString(),
                                                          tr("Executables (*.exe);;All files (*.*)"));
        if (!path.isEmpty())
        {
            m_previewCommandEdit->setText(QDir::toNativeSeparators(path));
        }
    });
    connect(detectPreviewButton, &QPushButton::clicked, this, [this] {
        const QString detected = ExternalPreviewer::detectCommand();
        if (!detected.isEmpty())
        {
            m_previewCommandEdit->setText(detected);
        }
    });

    auto* tabs = new QTabWidget(this);
    tabs->addTab(appearancePage, tr("Appearance"));
    tabs->addTab(behaviorPage, tr("Behavior"));
    tabs->addTab(previewPage, tr("Preview"));
    tabs->addTab(operationsPage, tr("Operations"));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        save();
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(tabs);
    layout->addWidget(buttons);

    load();
    resize(460, 300);
}

void SettingsDialog::load()
{
    const Settings& settings = Settings::instance();
    const QString theme = settings.value(QLatin1String(settingsKey::appearanceTheme), QStringLiteral("system")).toString();
    m_themeCombo->setCurrentIndex(std::max(0, m_themeCombo->findData(theme)));

    const QFont currentFont = font();
    m_fontCombo->setCurrentFont(
        QFont(settings.value(QLatin1String(settingsKey::appearanceFontFamily), currentFont.family()).toString()));
    m_fontSizeSpin->setValue(settings.value(QLatin1String(settingsKey::appearanceFontSize), currentFont.pointSize()).toInt());

    m_showHiddenCheck->setChecked(settings.value(QLatin1String(settingsKey::behaviorShowHidden), false).toBool());
    m_confirmDeleteCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorConfirmPermanentDelete), true).toBool());
    m_previewCommandEdit->setText(settings.value(QLatin1String(settingsKey::previewCommand)).toString());

    m_maxParallelSpin->setValue(std::clamp(
        settings.value(QStringLiteral("operations/maxParallel"), 2).toInt(), 1, 16));
    m_retryCountSpin->setValue(std::clamp(
        settings.value(QStringLiteral("operations/retryCount"), 2).toInt(), 0, 10));
    m_retryDelaySpin->setValue(std::clamp(
        settings.value(QStringLiteral("operations/retryDelayMs"), 500).toInt(), 0, 60000));
    const QString policy = settings.value(QStringLiteral("operations/defaultConflictPolicy"), QStringLiteral("ask")).toString();
    m_conflictPolicyCombo->setCurrentIndex(std::max(0, m_conflictPolicyCombo->findData(policy)));
    m_verifyAfterCopyCheck->setChecked(
        settings.value(QStringLiteral("operations/verifyAfterCopy"), false).toBool());
}

void SettingsDialog::save()
{
    Settings& settings = Settings::instance();
    settings.setValue(QLatin1String(settingsKey::appearanceTheme), m_themeCombo->currentData().toString());
    settings.setValue(QLatin1String(settingsKey::appearanceFontFamily), m_fontCombo->currentFont().family());
    settings.setValue(QLatin1String(settingsKey::appearanceFontSize), m_fontSizeSpin->value());
    settings.setValue(QLatin1String(settingsKey::behaviorShowHidden), m_showHiddenCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorConfirmPermanentDelete), m_confirmDeleteCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::previewCommand), m_previewCommandEdit->text().trimmed());
    settings.setValue(QStringLiteral("operations/maxParallel"), m_maxParallelSpin->value());
    settings.setValue(QStringLiteral("operations/retryCount"), m_retryCountSpin->value());
    settings.setValue(QStringLiteral("operations/retryDelayMs"), m_retryDelaySpin->value());
    settings.setValue(QStringLiteral("operations/defaultConflictPolicy"), m_conflictPolicyCombo->currentData().toString());
    settings.setValue(QStringLiteral("operations/verifyAfterCopy"), m_verifyAfterCopyCheck->isChecked());
    settings.sync();

    ThemeManager::applyFromSettings();
    emit settingsApplied();
}

} // namespace fc
