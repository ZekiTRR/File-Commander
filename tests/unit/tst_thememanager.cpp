#include "AppearanceEditor.h"
#include "AppearanceRoles.h"
#include "AppearanceRuntime.h"
#include "fccore/Settings.h"
#include "fcui/ActionIcons.h"
#include "fcui/IconService.h"
#include "fcui/MainWindow.h"
#include "fcui/SettingsDialog.h"
#include "fcui/TcColorScheme.h"
#include "fcui/ThemeManager.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QImage>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPixmap>
#include <QPixmapCache>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVBoxLayout>

class ThemeManagerTest final : public QObject
{
    Q_OBJECT

    QFont m_nativeFont;

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void applicationFontSizeOnly();
    void applicationFontFamilyOnly();
    void builtinSchemesInSettingsDialog();
    void accentReset_data();
    void accentReset();
    void transparentAccentBecomesOpaque();
    void linkContrastsWithDarkBase();
    void liveRegionOverrides();
    void parentRegionChangeRestylesVisibleChild();
    void childCreatedDuringPaletteChange();
    void manualFontRestoresOriginal();
    void panePathEditsHaveIndependentColors();
    void widgetBindingSurvivesFormRecreation();
    void scopedWidgetBindingsSurviveReverseWindowOrder();
    void identicalWindowsShareWidgetBinding();
    void pickWidgetAndCancelWithEscape();
    void iconServiceCacheByteLimit();
    void iconServiceFailedListIsBounded();
    void iconServiceCacheKeyIncludesDpr();
    void iconServiceClearDropsCachesAndStaleLoads();
    void actionIconCachesInvalidate();
    void themeChangeClearsGlobalPixmapCache();
};

void ThemeManagerTest::initTestCase()
{
    // Settings uses the executable directory even if the working directory changes.
    QCOMPARE(QDir(QApplication::applicationDirPath()).dirName(), QStringLiteral("theme-test-profile"));
    QVERIFY(!QFile::exists(fc::Settings::profileBootstrapPath()));
    fc::Settings::instance().initialize();
    m_nativeFont = QApplication::font();
    fc::ThemeManager::initialize();
}

void ThemeManagerTest::init()
{
    auto& settings = fc::Settings::instance();
    settings.remove(QStringLiteral("appearance"));
    settings.setValue(QLatin1String(fc::settingsKey::appearanceTheme), QStringLiteral("dark"));
    fc::ThemeManager::applyFromSettings();
}

void ThemeManagerTest::cleanup()
{
    fc::Settings::instance().remove(QStringLiteral("appearance"));
    fc::ThemeManager::applyFromSettings();
}

void ThemeManagerTest::applicationFontSizeOnly()
{
    auto& settings = fc::Settings::instance();
    const QString key = QLatin1String(fc::settingsKey::appearanceFontSize);
    QCOMPARE(QApplication::font(), m_nativeFont);
    const int points = m_nativeFont.pointSize() == 17 ? 19 : 17;
    settings.setValue(key, points);
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(QApplication::font().pointSize(), points);
    QCOMPARE(QApplication::font().families(), m_nativeFont.families());

    settings.remove(key);
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(QApplication::font(), m_nativeFont);
}

void ThemeManagerTest::applicationFontFamilyOnly()
{
    auto& settings = fc::Settings::instance();
    const QString key = QLatin1String(fc::settingsKey::appearanceFontFamily);
    QCOMPARE(QApplication::font(), m_nativeFont);
    QString family;
    for (const QString& candidate : QFontDatabase::families())
    {
        if (candidate != m_nativeFont.family() && !QFontDatabase::isPrivateFamily(candidate))
        {
            family = candidate;
            break;
        }
    }
    if (family.isEmpty())
    {
        QSKIP("A second installed font family is required");
    }
    settings.setValue(key, family);
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(QApplication::font().family(), family);
    QCOMPARE(QApplication::font().pointSizeF(), m_nativeFont.pointSizeF());
    QCOMPARE(QApplication::font().pixelSize(), m_nativeFont.pixelSize());

    settings.remove(key);
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(QApplication::font(), m_nativeFont);
}

void ThemeManagerTest::builtinSchemesInSettingsDialog()
{
    // The portable test profile is isolated by initTestCase(). Start with no saved theme.
    auto& settings = fc::Settings::instance();
    settings.remove(QStringLiteral(""));
    const auto clearProfile = qScopeGuard([&settings] { settings.remove(QStringLiteral("")); });
    fc::ThemeManager::applyFromSettings();
    fc::MainWindow window;
    const QPalette original = QApplication::palette();
    const QString themeKey = QLatin1String(fc::settingsKey::appearanceTheme);
    const QString paletteKey = QStringLiteral("appearance/customPaletteV1");
    const QString filtersKey = QStringLiteral("view/fileColorsV1");
    const QVariant originalTheme = settings.value(themeKey);
    const QVariant originalFilters = settings.value(filtersKey);
    QVERIFY(!settings.value(paletteKey).isValid());

    fc::SettingsDialog dialog(&window);
    dialog.show();
    const QStringList names = fc::TcColorScheme::builtinSchemeNames();
    QVERIFY(names.size() >= 31);
    QComboBox* schemes = nullptr;
    for (auto* combo : dialog.findChildren<QComboBox*>())
    {
        if (combo->findText(names.first()) >= 0)
        {
            schemes = combo;
            break;
        }
    }
    QVERIFY(schemes);
    QVERIFY(schemes->isEnabled());
    for (const QString& name : names)
    {
        QVERIFY2(schemes->findText(name) >= 0, qPrintable(name));
    }

    // Start away from the current item so both selections emit currentIndexChanged.
    const int first = schemes->currentText() == names.first() ? 1 : 0;
    for (const int index : {first, 1 - first})
    {
        const QString& name = names.at(index);
        const auto expected = fc::TcColorScheme::builtinScheme(name);
        const int row = schemes->findText(name);
        QVERIFY(!schemes->itemData(row).toString().isEmpty());
        schemes->setCurrentIndex(row);
        QCOMPARE(settings.value(themeKey).toString(), QStringLiteral("custom"));
        QCOMPARE(QJsonDocument::fromJson(settings.value(paletteKey).toString().toUtf8()).object(), expected);
        QCOMPARE(QApplication::palette().color(QPalette::Base), QColor(expected.value(QStringLiteral("base")).toString()));
    }

    dialog.reject();
    QVERIFY(!dialog.isVisible());
    QCOMPARE(settings.value(themeKey), originalTheme);
    QVERIFY(!settings.value(paletteKey).isValid());
    QCOMPARE(settings.value(filtersKey), originalFilters);
    QCOMPARE(QApplication::palette(), original);
}

void ThemeManagerTest::accentReset_data()
{
    QTest::addColumn<QString>("theme");
    QTest::newRow("dark") << QStringLiteral("dark");
    QTest::newRow("imported-custom") << QStringLiteral("custom");
}

void ThemeManagerTest::accentReset()
{
    QFETCH(QString, theme);
    auto& settings = fc::Settings::instance();
    settings.setValue(QLatin1String(fc::settingsKey::appearanceTheme), theme);
    if (theme == QStringLiteral("custom"))
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath(QStringLiteral("user.ini")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray data("[ColorTheme]\nName=User\n[Colors]\nBackColor=0\nForeColor=16777215\nCursorColor=255\n");
        QCOMPARE(file.write(data), data.size());
        file.close();
        QString error;
        const auto scheme = fc::TcColorScheme::fromTcSchemeFile(file.fileName(), &error);
        QVERIFY2(!scheme.isEmpty(), qPrintable(error));
        settings.setValue(QStringLiteral("appearance/customPaletteV1"),
                          QString::fromUtf8(QJsonDocument(scheme).toJson(QJsonDocument::Compact)));
    }
    fc::ThemeManager::applyFromSettings();
    const QPalette original = QApplication::palette();
    if (theme == QStringLiteral("custom"))
    {
        QCOMPARE(original.color(QPalette::Base), QColor(Qt::black));
        QCOMPARE(original.color(QPalette::Highlight), QColor(Qt::red));
    }

    const QColor accent(255, 230, 90);
    settings.setValue(QStringLiteral("appearance/accentColor"), accent.name());
    fc::ThemeManager::applyFromSettings();
    const QPalette preview = QApplication::palette();
    QCOMPARE(preview.color(QPalette::Accent), accent);
    QCOMPARE(preview.color(QPalette::Highlight), accent);
    QCOMPARE(preview.color(QPalette::Link), accent);
    QCOMPARE(preview.color(QPalette::HighlightedText), QColor(Qt::black));
    QCOMPARE(preview.color(QPalette::Base), original.color(QPalette::Base));

    settings.remove(QStringLiteral("appearance/accentColor"));
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(QApplication::palette(), original);
}

void ThemeManagerTest::transparentAccentBecomesOpaque()
{
    fc::Settings::instance().setValue(QStringLiteral("appearance/accentColor"), QStringLiteral("#00ffffff"));
    fc::ThemeManager::applyFromSettings();
    const QPalette palette = QApplication::palette();
    QCOMPARE(palette.color(QPalette::Accent), QColor(Qt::white));
    QCOMPARE(palette.color(QPalette::Highlight), QColor(Qt::white));
    QCOMPARE(palette.color(QPalette::HighlightedText), QColor(Qt::black));
}

void ThemeManagerTest::linkContrastsWithDarkBase()
{
    fc::Settings::instance().setValue(QStringLiteral("appearance/accentColor"), QStringLiteral("#232323"));
    fc::ThemeManager::applyFromSettings();
    const QPalette palette = QApplication::palette();
    QCOMPARE(palette.color(QPalette::Accent), QColor(35, 35, 35));
    QCOMPARE(palette.color(QPalette::Base), palette.color(QPalette::Accent));
    for (const auto group : {QPalette::Active, QPalette::Inactive, QPalette::Disabled})
    {
        QVERIFY(palette.color(group, QPalette::Link) != palette.color(group, QPalette::Base));
    }
}

void ThemeManagerTest::liveRegionOverrides()
{
    QPushButton button;
    button.ensurePolished();
    const QFont originalFont = button.font();
    const QPalette originalPalette = button.palette();
    const QString region = QStringLiteral("buttons");
    const QString other = QStringLiteral("panels");
    const QFont otherFont = fcappearance::effectiveFont(other);
    const QPalette otherPalette = fcappearance::effectivePalette(other);
    const QString fontKey = fcappearance::fontKey(region);
    const QString textKey = fcappearance::colorKey(region, QStringLiteral("ButtonText"));
    const QString disabledKey = fcappearance::colorKey(region, QStringLiteral("Disabled.ButtonText"));
    auto& settings = fc::Settings::instance();
    QFont font = originalFont;
    font.setPointSize(17);
    font.setItalic(!originalFont.italic());
    settings.setValue(fontKey, font.toString());
    settings.setValue(textKey, QStringLiteral("#123456"));
    settings.setValue(disabledKey, QStringLiteral("#6789ab"));
    fc::ThemeManager::applyFromSettings();

    QCOMPARE(fcappearance::effectiveFont(region).pointSize(), 17);
    QCOMPARE(fcappearance::effectivePalette(region).color(QPalette::ButtonText), QColor(18, 52, 86));
    QCOMPARE(button.font().pointSize(), 17);
    QCOMPARE(button.font().italic(), font.italic());
    QCOMPARE(button.palette().color(QPalette::Active, QPalette::ButtonText), QColor(18, 52, 86));
    QCOMPARE(button.palette().color(QPalette::Disabled, QPalette::ButtonText), QColor(103, 137, 171));
    QCOMPARE(fcappearance::effectiveFont(other), otherFont);
    QCOMPARE(fcappearance::effectivePalette(other), otherPalette);

    font.setPointSize(21);
    settings.setValue(fontKey, font.toString());
    settings.setValue(textKey, QStringLiteral("#abcdef"));
    settings.remove(disabledKey);
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(button.font().pointSize(), 21);
    QCOMPARE(button.palette().color(QPalette::Disabled, QPalette::ButtonText), QColor(171, 205, 239));

    settings.remove(fontKey);
    settings.remove(textKey);
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(button.font(), originalFont);
    QCOMPARE(button.palette(), originalPalette);
    QCOMPARE(fcappearance::effectiveFont(region), QApplication::font());
    QCOMPARE(fcappearance::effectivePalette(region), QApplication::palette());
}

namespace {

void setRegionStyle(const QString& region, int points, const QColor& text)
{
    QFont font = QApplication::font();
    font.setPointSize(points);
    auto& settings = fc::Settings::instance();
    settings.setValue(fcappearance::fontKey(region), font.toString());
    settings.setValue(fcappearance::colorKey(region, QStringLiteral("ButtonText")), text.name());
}

} // namespace

void ThemeManagerTest::parentRegionChangeRestylesVisibleChild()
{
    QWidget parent;
    QPushButton child(&parent);
    // Explicit local values prevent ordinary QWidget inheritance from hiding a missed refresh.
    QFont localFont = child.font();
    localFont.setPointSize(12);
    child.setFont(localFont);
    QPalette localPalette = child.palette();
    localPalette.setColor(QPalette::ButtonText, QColor(10, 20, 30));
    child.setPalette(localPalette);
    parent.setProperty("fcAppearanceRegion", QStringLiteral("panels"));
    parent.show();
    QVERIFY(child.isVisible());

    setRegionStyle(QStringLiteral("panels"), 17, QColor(40, 50, 60));
    setRegionStyle(QStringLiteral("toolbar"), 21, QColor(70, 80, 90));
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(child.font().pointSize(), 17);
    QCOMPARE(child.palette().color(QPalette::ButtonText), QColor(40, 50, 60));

    parent.setProperty("fcAppearanceRegion", QStringLiteral("toolbar"));
    QTRY_COMPARE(child.font().pointSize(), 21);
    QTRY_COMPARE(child.palette().color(QPalette::ButtonText), QColor(70, 80, 90));

    parent.setProperty("fcAppearanceRegion", QVariant());
    QTRY_COMPARE(child.font().pointSize(), 12);
    QTRY_COMPARE(child.palette().color(QPalette::ButtonText), QColor(10, 20, 30));
}

void ThemeManagerTest::childCreatedDuringPaletteChange()
{
    class Host final : public QWidget
    {
    public:
        QPushButton* child = nullptr;

    protected:
        void changeEvent(QEvent* event) override
        {
            QWidget::changeEvent(event);
            // Trigger only on the regional override, inside the runtime's widget traversal.
            if (event->type() == QEvent::PaletteChange && !child
                && palette().color(QPalette::ButtonText) == QColor(11, 22, 33))
            {
                child = new QPushButton(this);
                child->setProperty("fcAppearanceRegion", QStringLiteral("toolbar"));
                child->show();
            }
        }
    } host;

    host.setProperty("fcAppearanceRegion", QStringLiteral("panels"));
    host.show();
    setRegionStyle(QStringLiteral("panels"), 15, QColor(11, 22, 33));
    setRegionStyle(QStringLiteral("toolbar"), 23, QColor(44, 55, 66));
    fc::ThemeManager::applyFromSettings();
    QVERIFY(host.child);
    QTRY_COMPARE(host.child->font().pointSize(), 23);
    QTRY_COMPARE(host.child->palette().color(QPalette::ButtonText), QColor(44, 55, 66));
}

void ThemeManagerTest::manualFontRestoresOriginal()
{
    QPushButton button;
    QFont local = button.font();
    local.setPointSize(13);
    button.setFont(local);
    button.ensurePolished();
    setRegionStyle(QStringLiteral("buttons"), 19, QColor(55, 66, 77));
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(button.font().pointSize(), 19);

    button.setProperty("fcManualFont", true);
    QTRY_COMPARE(button.font().pointSize(), 13);
    QCOMPARE(button.palette().color(QPalette::ButtonText), QColor(55, 66, 77));

    local.setPointSize(16);
    button.setFont(local);
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(button.font().pointSize(), 16);
    button.setProperty("fcManualFont", false);
    QTRY_COMPARE(button.font().pointSize(), 19);
    button.setProperty("fcManualFont", true);
    QTRY_COMPARE(button.font().pointSize(), 16);
}

void ThemeManagerTest::panePathEditsHaveIndependentColors()
{
    QWidget leftPane;
    QWidget rightPane;
    leftPane.setProperty("fcAppearanceScope", QStringLiteral("pane.0"));
    rightPane.setProperty("fcAppearanceScope", QStringLiteral("pane.1"));
    QLineEdit left(&leftPane);
    QLineEdit right(&rightPane);
    left.setProperty("fcAppearanceId", QStringLiteral("pathEdit"));
    right.setProperty("fcAppearanceId", QStringLiteral("pathEdit"));
    left.ensurePolished();
    right.ensurePolished();

    auto& settings = fc::Settings::instance();
    const QString role = QStringLiteral("Base");
    const QString leftKey = fcappearance::colorKey(QStringLiteral("pane.0.pathEdit"), role);
    const QString rightKey = fcappearance::colorKey(QStringLiteral("pane.1.pathEdit"), role);
    const QColor common(35, 60, 85);
    const QColor leftColor(90, 45, 10);
    const QColor rightColor(15, 80, 40);
    settings.setValue(fcappearance::colorKey(QStringLiteral("path"), role), common.name());
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(left.palette().color(QPalette::Base), common);
    QCOMPARE(right.palette().color(QPalette::Base), common);

    settings.setValue(leftKey, leftColor.name());
    settings.setValue(rightKey, rightColor.name());
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(left.palette().color(QPalette::Base), leftColor);
    QCOMPARE(right.palette().color(QPalette::Base), rightColor);

    settings.remove(leftKey);
    fc::ThemeManager::applyFromSettings();
    QCOMPARE(left.palette().color(QPalette::Base), common);
    QCOMPARE(right.palette().color(QPalette::Base), rightColor);
}

namespace {

struct ButtonForm : QWidget
{
    QPushButton first{this};
    QPushButton second{this};

    explicit ButtonForm(const QString& scope = {})
    {
        if (!scope.isEmpty())
        {
            setProperty("fcAppearanceScope", scope);
        }
        auto* column = new QVBoxLayout(this);
        column->addWidget(&first);
        column->addWidget(&second);
    }
};

} // namespace

void ThemeManagerTest::widgetBindingSurvivesFormRecreation()
{
    auto& settings = fc::Settings::instance();
    const QColor shared(45, 150, 190);
    const QColor individual(230, 110, 50);
    QString id;
    QString bindingKey;
    {
        ButtonForm form;
        form.show();
        id = fcappearance::widgetId(&form.first);
        QVERIFY(id.startsWith(QStringLiteral("widget.")));
        const QString siblingId = fcappearance::widgetId(&form.second);
        QVERIFY(siblingId.startsWith(QStringLiteral("widget.")));
        QVERIFY(id != siblingId);
        const QString base = fcappearance::widgetBaseRegion(&form.first);
        QVERIFY(!base.isEmpty());
        QCOMPARE(fcappearance::widgetBaseRegion(&form.second), base);
        bindingKey = QStringLiteral("appearance/widgetsV1/") + id;
        settings.setValue(bindingKey, base);
        setRegionStyle(base, 14, shared);
        fc::ThemeManager::applyFromSettings();
        QVERIFY(fcappearance::widgetIds().contains(id));
        QVERIFY(!fcappearance::widgetLabel(id).isEmpty());
        QCOMPARE(form.first.font().pointSize(), 14);
        QCOMPARE(form.first.palette().color(QPalette::ButtonText), shared);

        setRegionStyle(id, 22, individual);
        for (int step = 0; step < 3; ++step)
        {
            if (step == 1)
                form.first.raise();
            if (step == 2)
                form.first.lower();
            QWidget* focused = step == 1 ? &form.second : &form.first;
            focused->setFocus();
            QCOMPARE(form.focusWidget(), focused);
            fc::ThemeManager::applyFromSettings();
            QCOMPARE(fcappearance::widgetId(&form.first), id);
            QCOMPARE(fcappearance::widgetId(&form.second), siblingId);
            QCOMPARE(form.first.font().pointSize(), 22);
            QCOMPARE(form.first.palette().color(QPalette::ButtonText), individual);
            QCOMPARE(form.second.font().pointSize(), 14);
            QCOMPARE(form.second.palette().color(QPalette::ButtonText), shared);
        }
    }

    ButtonForm recreated;
    recreated.first.setText(QStringLiteral("Ouvrir"));
    recreated.second.setText(QStringLiteral("Fermer"));
    recreated.show();
    QCOMPARE(fcappearance::widgetId(&recreated.first), id);
    QTRY_COMPARE(recreated.first.font().pointSize(), 22);
    QTRY_COMPARE(recreated.first.palette().color(QPalette::ButtonText), individual);
    QCOMPARE(recreated.second.font().pointSize(), 14);
    QCOMPARE(recreated.second.palette().color(QPalette::ButtonText), shared);

    // Leave both override keys in place to verify that removing just the binding is enough.
    settings.remove(bindingKey);
    fc::ThemeManager::applyFromSettings();
    QVERIFY(!fcappearance::widgetIds().contains(id));
    QCOMPARE(recreated.first.font().pointSize(), 14);
    QCOMPARE(recreated.first.palette().color(QPalette::ButtonText), shared);
    QCOMPARE(recreated.second.font().pointSize(), 14);
    QCOMPARE(recreated.second.palette().color(QPalette::ButtonText), shared);
}

void ThemeManagerTest::scopedWidgetBindingsSurviveReverseWindowOrder()
{
    auto& settings = fc::Settings::instance();
    const QString leftScope = QStringLiteral("pane.0");
    const QString rightScope = QStringLiteral("pane.1");
    const QColor leftColor(45, 160, 180);
    const QColor rightColor(220, 125, 75);
    QString leftId;
    QString rightId;
    {
        ButtonForm left(leftScope);
        left.show();
        leftId = fcappearance::widgetId(&left.first);
        ButtonForm right(rightScope);
        right.show();
        rightId = fcappearance::widgetId(&right.first);
        QVERIFY(leftId != rightId);
        settings.setValue(QStringLiteral("appearance/widgetsV1/") + leftId,
                          fcappearance::widgetBaseRegion(&left.first));
        settings.setValue(QStringLiteral("appearance/widgetsV1/") + rightId,
                          fcappearance::widgetBaseRegion(&right.first));
        setRegionStyle(leftId, 16, leftColor);
        setRegionStyle(rightId, 21, rightColor);
        fc::ThemeManager::applyFromSettings();
        QCOMPARE(left.first.palette().color(QPalette::ButtonText), leftColor);
        QCOMPARE(right.first.palette().color(QPalette::ButtonText), rightColor);
    }

    ButtonForm right(rightScope);
    right.show();
    QCOMPARE(fcappearance::widgetId(&right.first), rightId);
    ButtonForm left(leftScope);
    left.show();
    QCOMPARE(fcappearance::widgetId(&left.first), leftId);
    QTRY_COMPARE(right.first.palette().color(QPalette::ButtonText), rightColor);
    QTRY_COMPARE(left.first.palette().color(QPalette::ButtonText), leftColor);
    QCOMPARE(right.first.font().pointSize(), 21);
    QCOMPARE(left.first.font().pointSize(), 16);
}

void ThemeManagerTest::identicalWindowsShareWidgetBinding()
{
    ButtonForm first;
    ButtonForm second;
    first.show();
    second.show();
    const QString id = fcappearance::widgetId(&first.first);
    QVERIFY(id.startsWith(QStringLiteral("widget.")));
    QCOMPARE(fcappearance::widgetId(&second.first), id);
    const QString base = fcappearance::widgetBaseRegion(&first.first);
    fc::Settings::instance().setValue(QStringLiteral("appearance/widgetsV1/") + id, base);
    const QColor shared(65, 140, 210);
    const QColor personal(225, 90, 55);
    setRegionStyle(base, 13, shared);
    setRegionStyle(id, 19, personal);
    fc::ThemeManager::applyFromSettings();
    for (const auto* form : {&first, &second})
    {
        QCOMPARE(form->first.palette().color(QPalette::ButtonText), personal);
        QCOMPARE(form->first.font().pointSize(), 19);
        QCOMPARE(form->second.palette().color(QPalette::ButtonText), shared);
        QCOMPARE(form->second.font().pointSize(), 13);
    }
}

void ThemeManagerTest::pickWidgetAndCancelWithEscape()
{
    auto& settings = fc::Settings::instance();
    QWidget targetWindow;
    QPushButton target(&targetWindow);
    auto* targetLayout = new QHBoxLayout(&targetWindow);
    targetLayout->addWidget(&target);
    QSignalSpy clicks(&target, &QPushButton::clicked);
    QVERIFY(clicks.isValid());

    QWidget editorWindow;
    auto* editor = fcappearance::createEditor(
        &editorWindow, [&settings](const QString& key) { return settings.value(key); },
        [&settings](const QString& key, const QVariant& value) {
            if (value.isValid())
                settings.setValue(key, value);
            else
                settings.remove(key);
            fc::ThemeManager::applyFromSettings();
        });
    auto* editorLayout = new QHBoxLayout(&editorWindow);
    editorLayout->addWidget(editor);
    auto* pick = editor->findChild<QPushButton*>(QStringLiteral("fcPickWidget"));
    auto* regions = editor->findChild<QComboBox*>(QStringLiteral("fcAppearanceRegions"));
    QVERIFY(pick);
    QVERIFY(regions);
    targetWindow.show();
    editorWindow.show();
    QApplication::processEvents();
    QVERIFY(target.isVisible());
    QVERIFY(pick->isVisible());

    const QString id = fcappearance::widgetId(&target);
    QVERIFY(id.startsWith(QStringLiteral("widget.")));
    const QVariant original = regions->currentData();
    QVERIFY(regions->findData(id) < 0);
    QTest::mouseClick(pick, Qt::LeftButton);
    QVERIFY(QApplication::overrideCursor());
    QCOMPARE(QApplication::overrideCursor()->shape(), Qt::CrossCursor);
    QTest::keyClick(editor, Qt::Key_Escape);
    QTest::mouseClick(&target, Qt::LeftButton);
    QCOMPARE(clicks.count(), 1);
    QCOMPARE(regions->currentData(), original);
    QVERIFY(!fcappearance::widgetIds().contains(id));

    clicks.clear();
    QTest::mouseClick(pick, Qt::LeftButton);
    QTest::mouseClick(&target, Qt::LeftButton);
    QCOMPARE(clicks.count(), 0);
    QCOMPARE(regions->currentData().toString(), id);
    QCOMPARE(settings.value(QStringLiteral("appearance/widgetsV1/") + id).toString(),
             fcappearance::widgetBaseRegion(&target));

    QTest::mouseClick(&target, Qt::LeftButton);
    QCOMPARE(clicks.count(), 1);
    editorWindow.close();
    targetWindow.close();
}

namespace fc {

// White-box access to IconService cache invariants (limits, keys, stale
// loads). Declared as a friend in IconService.h.
struct IconServiceTestAccess
{
    static void insertMaster(IconService& service, const QString& key, const QImage& image)
    {
        service.m_masters.insert(key, new QImage(image), 1);
    }
    static QPixmap sized(IconService& service, const QString& key, int pixelSize, qreal dpr)
    {
        return service.pixmapForSize(key, pixelSize, dpr);
    }
    static void markFailed(IconService& service, const QString& key)
    {
        service.rememberFailure(key);
    }
    static qsizetype sizedCount(const IconService& service) { return service.m_cache.size(); }
    static qsizetype sizedBytes(const IconService& service) { return service.m_cache.totalCost(); }
    static qsizetype sizedLimit(const IconService& service) { return service.m_cache.maxCost(); }
    static bool hasMaster(const IconService& service, const QString& key)
    {
        return service.m_masters.object(key) != nullptr;
    }
    static qsizetype failedCount(const IconService& service) { return service.m_failed.size(); }
    static bool failedContains(const IconService& service, const QString& key)
    {
        return service.m_failed.contains(key);
    }
};

} // namespace fc

void ThemeManagerTest::iconServiceCacheByteLimit()
{
    fc::IconService service;
    QImage master(64, 64, QImage::Format_ARGB32_Premultiplied);
    master.fill(Qt::transparent);

    const qsizetype limit = fc::IconServiceTestAccess::sizedLimit(service);
    QCOMPARE(limit, qsizetype(24 * 1024 * 1024));

    // Each 1024x1024 pixmap costs 1024*1024*4 = 4 MiB. The ratio must not be
    // multiplied in again (that would give 16 MiB and only one entry).
    for (int i = 0; i < 8; ++i)
    {
        const QString key = QStringLiteral("test:limit:%1").arg(i);
        fc::IconServiceTestAccess::insertMaster(service, key, master);
        const QPixmap pixmap = fc::IconServiceTestAccess::sized(service, key, 1024, 2.0);
        QVERIFY(!pixmap.isNull());
        QCOMPARE(pixmap.width(), 1024); // physical pixels
        QCOMPARE(pixmap.devicePixelRatio(), 2.0);
        QVERIFY(fc::IconServiceTestAccess::sizedBytes(service) <= limit);
    }
    // 24 MiB / 4 MiB = 6 entries; older ones are evicted by byte cost.
    QCOMPARE(fc::IconServiceTestAccess::sizedCount(service), qsizetype(6));
    QCOMPARE(fc::IconServiceTestAccess::sizedBytes(service), limit);
}

void ThemeManagerTest::iconServiceFailedListIsBounded()
{
    fc::IconService service;
    constexpr int maxEntries = 4096;
    for (int i = 0; i < maxEntries + 32; ++i)
    {
        fc::IconServiceTestAccess::markFailed(service, QStringLiteral("test:fail:%1").arg(i));
    }
    QCOMPARE(fc::IconServiceTestAccess::failedCount(service), qsizetype(maxEntries));
    QVERIFY(!fc::IconServiceTestAccess::failedContains(service, QStringLiteral("test:fail:0")));
    QVERIFY(fc::IconServiceTestAccess::failedContains(service, QStringLiteral("test:fail:4095")));
    QVERIFY(fc::IconServiceTestAccess::failedContains(service, QStringLiteral("test:fail:%1").arg(maxEntries + 31)));
}

void ThemeManagerTest::iconServiceCacheKeyIncludesDpr()
{
    fc::IconService service;
    QImage master(64, 64, QImage::Format_ARGB32_Premultiplied);
    master.fill(Qt::transparent);
    const QString key = QStringLiteral("test:dpr");
    fc::IconServiceTestAccess::insertMaster(service, key, master);

    const QPixmap oneX = fc::IconServiceTestAccess::sized(service, key, 48, 1.0);
    const QPixmap twoX = fc::IconServiceTestAccess::sized(service, key, 48, 2.0);
    QVERIFY(!oneX.isNull());
    QVERIFY(!twoX.isNull());
    QCOMPARE(oneX.devicePixelRatio(), 1.0);
    QCOMPARE(twoX.devicePixelRatio(), 2.0);
    QCOMPARE(fc::IconServiceTestAccess::sizedCount(service), qsizetype(2));

    // The original key still returns the original pixmap.
    const QPixmap oneXAgain = fc::IconServiceTestAccess::sized(service, key, 48, 1.0);
    QCOMPARE(oneXAgain.devicePixelRatio(), 1.0);
    QCOMPARE(fc::IconServiceTestAccess::sizedCount(service), qsizetype(2));

    // 24 logical px at 2x (48 physical) is distinct from 48 px at 1x too.
    const QPixmap logical24TwoX = fc::IconServiceTestAccess::sized(service, key, 24, 2.0);
    QVERIFY(!logical24TwoX.isNull());
    QCOMPARE(logical24TwoX.devicePixelRatio(), 2.0);
    QCOMPARE(fc::IconServiceTestAccess::sizedCount(service), qsizetype(3));
}

void ThemeManagerTest::iconServiceClearDropsCachesAndStaleLoads()
{
    fc::IconService service;
    QImage master(32, 32, QImage::Format_ARGB32_Premultiplied);
    master.fill(Qt::transparent);
    const QString key = QStringLiteral("test:clear");
    fc::IconServiceTestAccess::insertMaster(service, key, master);
    QVERIFY(!fc::IconServiceTestAccess::sized(service, key, 32, 1.0).isNull());
    fc::IconServiceTestAccess::markFailed(service, QStringLiteral("test:failed"));
    QCOMPARE(fc::IconServiceTestAccess::sizedCount(service), qsizetype(1));
    QCOMPARE(fc::IconServiceTestAccess::failedCount(service), qsizetype(1));

    QSignalSpy ready(&service, &fc::IconService::iconReady);
    QVERIFY(ready.isValid());
    service.clear();
    QCOMPARE(ready.count(), 1);
    QCOMPARE(fc::IconServiceTestAccess::sizedCount(service), qsizetype(0));
    QCOMPARE(fc::IconServiceTestAccess::sizedBytes(service), qsizetype(0));
    QVERIFY(!fc::IconServiceTestAccess::hasMaster(service, key));
    QCOMPARE(fc::IconServiceTestAccess::failedCount(service), qsizetype(0));

    // A load that was in flight before clear() must not repopulate the cache.
    service.onIconLoaded(key, master, 1.0);
    QVERIFY(!fc::IconServiceTestAccess::hasMaster(service, key));
    QVERIFY(fc::IconServiceTestAccess::sized(service, key, 32, 1.0).isNull());
}

void ThemeManagerTest::actionIconCachesInvalidate()
{
    const QIcon first = fc::actionIcons::resolvedActionIcon(QStringLiteral("copy"));
    QVERIFY(!first.isNull());
    const QIcon second = fc::actionIcons::resolvedActionIcon(QStringLiteral("copy"));
    QVERIFY(!second.isNull());
    QVERIFY(fc::actionIcons::resolvedActionIcon(QStringLiteral("no-such-action-id")).isNull());

    fc::actionIcons::invalidateActionIconCaches();
    const QIcon afterInvalidate = fc::actionIcons::resolvedActionIcon(QStringLiteral("copy"));
    QVERIFY(!afterInvalidate.isNull());

    // Editing overrides drops the cached resolved icon and the parsed JSON.
    auto& settings = fc::Settings::instance();
    const QString key = QStringLiteral("actions/iconOverridesV1");
    const QVariant original = settings.value(key);
    const auto restore = qScopeGuard([&settings, &key, original] {
        if (original.isValid())
        {
            settings.setValue(key, original);
        }
        else
        {
            settings.remove(key);
        }
        fc::actionIcons::invalidateActionIconCaches();
    });

    fc::actionIcons::IconOverrides overrides;
    overrides.insert(QStringLiteral("copy"),
                     fc::actionIcons::IconOverride{QStringLiteral("does-not-exist.icl"), 2});
    fc::actionIcons::saveIconOverrides(overrides);
    const fc::actionIcons::IconOverrides loaded = fc::actionIcons::loadIconOverrides();
    QCOMPARE(loaded.size(), 1);
    QVERIFY(loaded.contains(QStringLiteral("copy")));
    QCOMPARE(loaded.value(QStringLiteral("copy")).path, QStringLiteral("does-not-exist.icl"));
    QCOMPARE(loaded.value(QStringLiteral("copy")).index, 2);
    // Missing override file falls back to the pack/builtin icon.
    QVERIFY(!fc::actionIcons::resolvedActionIcon(QStringLiteral("copy")).isNull());
    fc::actionIcons::invalidateActionIconCaches();
    QVERIFY(!fc::actionIcons::resolvedActionIcon(QStringLiteral("copy")).isNull());
}

void ThemeManagerTest::themeChangeClearsGlobalPixmapCache()
{
    QCOMPARE(QPixmapCache::cacheLimit(), 16 * 1024);
    QPixmap pixmap(16, 16);
    pixmap.fill(Qt::red);
    const QString key = QStringLiteral("tst-theme-pixmap-cache-key");
    QVERIFY(QPixmapCache::insert(key, pixmap));
    QPixmap cached;
    QVERIFY(QPixmapCache::find(key, &cached));

    fc::ThemeManager::applyFromSettings();
    QVERIFY(!QPixmapCache::find(key, &cached));

    // Action glyphs also follow the palette change and remain usable.
    QVERIFY(!fc::actionIcons::resolvedActionIcon(QStringLiteral("copy")).isNull());
}

QTEST_MAIN(ThemeManagerTest)
#include "tst_thememanager.moc"
