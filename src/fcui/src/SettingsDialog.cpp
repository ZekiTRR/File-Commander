#include "fcui/SettingsDialog.h"

#include "fccore/Settings.h"
#include "fcui/ThemeManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontComboBox>
#include <QFormLayout>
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

    auto* tabs = new QTabWidget(this);
    tabs->addTab(appearancePage, tr("Appearance"));
    tabs->addTab(behaviorPage, tr("Behavior"));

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
}

void SettingsDialog::save()
{
    Settings& settings = Settings::instance();
    settings.setValue(QLatin1String(settingsKey::appearanceTheme), m_themeCombo->currentData().toString());
    settings.setValue(QLatin1String(settingsKey::appearanceFontFamily), m_fontCombo->currentFont().family());
    settings.setValue(QLatin1String(settingsKey::appearanceFontSize), m_fontSizeSpin->value());
    settings.setValue(QLatin1String(settingsKey::behaviorShowHidden), m_showHiddenCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorConfirmPermanentDelete), m_confirmDeleteCheck->isChecked());
    settings.sync();

    ThemeManager::applyFromSettings();
    emit settingsApplied();
}

} // namespace fc
