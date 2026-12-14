#include "AppearanceRuntime.h"

#include "AppearanceRoles.h"
#include "fccore/Settings.h"
#include "fcui/PanelWidget.h"

#include <QAction>
#include <QApplication>
#include <QAbstractItemView>
#include <QCryptographicHash>
#include <QEvent>
#include <QHash>
#include <QLayout>
#include <QMenu>
#include <QPointer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <optional>
#include <utility>

namespace fcappearance {

QStringList widgetIds()
{
    static const QRegularExpression pattern(QStringLiteral(R"(^widget\.[A-Za-z0-9_.]+\.[A-Za-z0-9_:]+\.[0-9a-f]{64}$)"));
    QStringList ids;
    for (const QString& id : fc::Settings::instance().keys(QStringLiteral("appearance/widgetsV1")))
        if (pattern.match(id).hasMatch())
            ids.append(id);
    return ids;
}

QString widgetLabel(const QString& id)
{
    if (!id.startsWith(QStringLiteral("widget.")))
    {
        for (const Region& region : regions())
            if (region.id == id)
                return region.label;
        return id;
    }
    const QString label = fc::Settings::instance().value(QStringLiteral("appearance/widgetNamesV1/") + id).toString();
    return label.isEmpty() ? id.section(QLatin1Char('.'), -2, -2) + QStringLiteral(" #") + id.right(8) : label;
}

QString elementRegion(QWidget* widget, const QString& fallback)
{
    if (!widget)
        return fallback;
    QString id = widget->property("fcAppearanceId").toString();
    if (id.isEmpty())
        return fallback;
    if (!id.contains(QLatin1Char('.')))
    {
        for (QWidget* owner = widget->parentWidget(); owner; owner = owner->parentWidget())
        {
            const QString scope = owner->property("fcAppearanceScope").toString();
            if (!scope.isEmpty())
            {
                id = scope + QLatin1Char('.') + id;
                break;
            }
        }
    }
    return id.contains(QLatin1Char('.')) && !parentRegion(id).isEmpty() ? id : fallback;
}

namespace {

// Keep the palette sparse. Unspecified roles must continue to follow the
// current theme, including when a preview is cancelled.
struct Style {
    Style() { palette.setResolveMask(0); }

    QPalette palette;
    std::optional<QFont> font;
    QHash<QString, QColor> special;
};

QString styleParent(const QString& id)
{
    const QString base = parentRegion(id);
    if (!base.isEmpty())
        return base;
    if (id == QStringLiteral("global"))
        return {};
    if (id == QStringLiteral("interface") || id == QStringLiteral("panels"))
        return QStringLiteral("global");
    if (id == QStringLiteral("header") || id == QStringLiteral("tabs") || id == QStringLiteral("path")
        || id == QStringLiteral("drives") || id == QStringLiteral("tree") || id == QStringLiteral("status"))
        return QStringLiteral("panels");
    if (id == QStringLiteral("settings"))
        return QStringLiteral("dialogs");
    if (id == QStringLiteral("functionKeys"))
        return QStringLiteral("toolbar");
    // QMenus are separate popup windows. A submenu has its own defaults.
    return QStringLiteral("interface");
}

using Styles = QHash<QString, Style>;

QSet<QString> appearanceKeys(const auto& settings, const QList<Region>& registry)
{
    QSet<QString> keys;
    if constexpr (requires { settings.allKeys(); })
    {
        for (const QString& key : settings.allKeys())
            if (key.startsWith(QStringLiteral("appearance/")))
                keys.insert(key);
    }
    else
    {
        const QString fonts = fontKey(QString());
        for (const QString& id : settings.keys(fonts.chopped(1)))
            keys.insert(fonts + id);
        for (const auto& region : registry)
        {
            const QString prefix = colorKey(region.id, QString());
            for (const QString& role : settings.keys(prefix.chopped(1)))
                keys.insert(prefix + role);
        }
    }
    return keys;
}

Styles readStyles(QSet<QString>& widgetPrefixes)
{
    const auto& settings = fc::Settings::instance();
    auto registry = regions();
    QHash<QString, QString> parents;
    for (const QString& id : widgetIds())
    {
        const QString parent = settings.value(QStringLiteral("appearance/widgetsV1/") + id).toString();
        if (parent.isEmpty() || parent.startsWith(QStringLiteral("widget."))
            || id.section(QLatin1Char('.'), 1, -3) != parent)
            continue;
        parents.insert(id, parent);
        registry.append(Region{id, {}});
    }
    widgetPrefixes.clear();
    const auto keys = appearanceKeys(settings, registry);
    const auto common = roles();
    Styles result;
    // The registry lists parents before children. Apply All before the
    // more specific Disabled/Inactive entries at each inheritance level.
    for (const Region& region : registry)
    {
        const QString& id = region.id;
        const auto parent = parents.constFind(id);
        const bool personal = parent != parents.cend();
        if (personal && !result.contains(parent.value()))
            continue;
        Style style = result.value(personal ? parent.value() : styleParent(id));
        bool configured = false;
        const QString key = fontKey(id);
        QFont font;
        if (keys.contains(key) && font.fromString(settings.value(key).toString()))
        {
            style.font = font;
            configured = true;
        }

        if (!keys.isEmpty())
        {
            const auto entries = common + specialRoles(id);
            for (const Role& entry : entries)
            {
                const QString colorSetting = colorKey(id, entry.id);
                if (!keys.contains(colorSetting))
                    continue;
                const QColor color(settings.value(colorSetting).toString());
                if (!color.isValid())
                    continue;
                configured = true;
                if (entry.role == QPalette::NoRole)
                    style.special.insert(entry.id, color);
                else
                    style.palette.setColor(entry.group, entry.role, color);
            }
        }
        if (personal && configured)
            widgetPrefixes.insert(id.section(QLatin1Char('.'), 0, -2));
        result.insert(id, style);
    }
    return result;
}

QString regionFor(QWidget* widget)
{
    // A viewport or embedded editor belongs to the nearest marked control.
    // Stop at window boundaries so popup menus keep their own settings.
    for (QWidget* owner = widget; owner; owner = owner->parentWidget())
    {
        const QString element = elementRegion(owner, {});
        if (!element.isEmpty())
            return element;
        if (owner->isWindow())
            break;
    }
    QString control;
    for (QWidget* w = widget; w; w = w->parentWidget())
    {
        const QString explicitRegion = w->property("fcAppearanceRegion").toString();
        if (!explicitRegion.isEmpty())
            return explicitRegion;
        if (auto* menu = qobject_cast<QMenu*>(w))
        {
            if (qobject_cast<QMenu*>(menu->parentWidget()))
                return QStringLiteral("submenu");
            // addMenu(existingMenu) does not transfer ownership.
            for (QObject* owner : menu->menuAction()->associatedObjects())
                if (qobject_cast<QMenu*>(owner))
                    return QStringLiteral("submenu");
            return QStringLiteral("menu");
        }
        if (w->windowType() == Qt::ToolTip)
            return QStringLiteral("tooltip");
        if (w->inherits("QMenuBar"))
            return QStringLiteral("menuBar");
        if (w->inherits("QScrollBar"))
            return QStringLiteral("scrollbars");
        if (w->inherits("QProgressBar"))
            return QStringLiteral("progress");
        if (w->inherits("QSplitterHandle") || (w == widget && w->inherits("QSplitter")))
            return QStringLiteral("splitter");
        if (w->inherits("fc::CommandLineBar"))
            return QStringLiteral("command");
        if (w->property("driveRoot").isValid())
            return QStringLiteral("drives");
        if (w->inherits("QToolBar") || w->objectName() == QStringLiteral("middleBarHost"))
            return w->objectName().startsWith(QStringLiteral("userToolbar_fkeys"))
                ? QStringLiteral("functionKeys") : QStringLiteral("toolbar");
        if (w->inherits("QStatusBar"))
            return QStringLiteral("status");
        if (w->inherits("fc::DirectoryTree"))
            return QStringLiteral("tree");
        if (w->objectName() == QStringLiteral("fcHeaderBar"))
            return QStringLiteral("path");
        if (w->inherits("fc::PanelWidget") || w->inherits("fc::PanelTabs"))
            return control == QStringLiteral("tabs") || control == QStringLiteral("header")
                ? control : QStringLiteral("panels");
        if (w->inherits("fc::ViewerWindow"))
            return control == QStringLiteral("editor") ? control : QStringLiteral("viewer");
        if (w->inherits("fc::SettingsDialog") || w->inherits("QDialog"))
        {
            if (!control.isEmpty())
                return control;
            return w->inherits("fc::SettingsDialog") ? QStringLiteral("settings") : QStringLiteral("dialogs");
        }
        if (w->inherits("QHeaderView"))
            control = QStringLiteral("header");
        else if (w->inherits("QTabBar"))
            control = QStringLiteral("tabs");
        else if (w->inherits("QPlainTextEdit") || w->inherits("QTextEdit"))
            control = QStringLiteral("editor");
        else if (w->inherits("QComboBox") || w->inherits("QLineEdit") || w->inherits("QAbstractSpinBox"))
            control = QStringLiteral("inputs");
        else if (control.isEmpty() && w->inherits("QAbstractButton"))
            control = QStringLiteral("buttons");
        else if (control.isEmpty() && w->inherits("QAbstractItemView"))
            control = QStringLiteral("lists");
        if (w->isWindow())
            break;
    }
    return control.isEmpty() ? QStringLiteral("interface") : control;
}

QWidget* normalizedWidget(QWidget* widget)
{
    if (widget)
    {
        auto* view = qobject_cast<QAbstractItemView*>(widget->parentWidget());
        if (view && view->viewport() == widget)
            return view;
    }
    return widget;
}

// Nested layouts can share the same parent widget and the same local index.
QByteArray layoutPosition(QLayout* layout, QWidget* widget)
{
    if (!layout)
        return {};
    const int index = layout->indexOf(widget);
    if (index >= 0)
        return QByteArray::number(index);
    for (int i = 0; i < layout->count(); ++i)
    {
        QLayoutItem* item = layout->itemAt(i);
        if (item && item->layout())
        {
            const auto child = layoutPosition(item->layout(), widget);
            if (!child.isEmpty())
                return QByteArray::number(i) + '.' + child;
        }
    }
    return {};
}

// Assign once on attachment. QObject's child list changes with stacking order.
void registerPosition(QWidget* widget)
{
    QWidget* parent = widget->parentWidget();
    if (!parent || widget->isWindow() || widget->property("_fcAppearanceOrder").isValid())
        return;
    const auto order = parent->property("_fcAppearanceNextOrder").toULongLong();
    parent->setProperty("_fcAppearanceNextOrder", order + 1);
    widget->setProperty("_fcAppearanceOrder", order);
}

QByteArray structuralPosition(QWidget* widget)
{
    QWidget* parent = widget->parentWidget();
    if (!parent || widget->isWindow())
        return "0";
    const auto layoutIndex = layoutPosition(parent->layout(), widget);
    if (!layoutIndex.isEmpty())
        return layoutIndex;
    if (!widget->property("_fcAppearanceOrder").isValid())
    {
        // Widgets created before the runtime was installed are registered
        // together, independent of which sibling is picked first.
        const auto siblings = parent->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
        for (QWidget* sibling : siblings)
            registerPosition(sibling);
    }
    return QByteArray("r") + widget->property("_fcAppearanceOrder").toByteArray();
}

QString personalId(QWidget* widget, const QString& base, const QSet<QString>* prefixes = nullptr)
{
    const QString prefix = QStringLiteral("widget.") + base + QLatin1Char('.')
        + QString::fromLatin1(widget->metaObject()->className());
    if (prefixes && !prefixes->contains(prefix))
        return {};

    QByteArray structure;
    for (QWidget* node = widget; node; node = node->parentWidget())
    {
        structure += QByteArray(node->metaObject()->className()) + '[' + structuralPosition(node) + ']';
        structure += node->property("fcAppearanceScope").toByteArray();
        const auto role = node->property("fcAppearanceId").toByteArray();
        if (!role.isEmpty())
            structure += QByteArray("#") + role;
        structure += '/';
        if (node->isWindow())
            break;
    }
    const QByteArray digest = QCryptographicHash::hash(structure, QCryptographicHash::Sha256).toHex();
    return prefix + QLatin1Char('.') + QString::fromLatin1(digest);
}

struct Original {
    std::optional<QPalette> palette;
    std::optional<QFont> font;
    std::optional<QFont> appliedFont;
};

class Runtime final : public QObject
{
public:
    Runtime() : QObject(qApp)
    {
        qApp->installEventFilter(this);
        connect(&fc::Settings::instance(), &fc::Settings::changed, this, [this](const QString& key) {
            if (key.startsWith(QStringLiteral("view/fontZoom")) && !zoomPending)
            {
                zoomPending = true;
                QTimer::singleShot(0, this, [this] {
                    zoomPending = false;
                    refresh(false);
                });
            }
        });
    }

    Styles styles;

    void refresh(bool reload)
    {
        if (busy)
            return;
        busy = true;
        const auto guard = qScopeGuard([this] { finishBatch(); });
        bool repaint = false;
        if (reload)
        {
            auto next = readStyles(widgetPrefixes);
            for (const QString& id : {QStringLiteral("panels"), QStringLiteral("tabs")})
                repaint |= styles.value(id).special != next.value(id).special;
            styles.swap(next);
        }
        zoom = std::clamp(fc::Settings::instance().value(QStringLiteral("view/fontZoom"), 100).toInt(), 50, 250);
        // Synchronous palette callbacks may rebuild and destroy other controls.
        QList<QPointer<QWidget>> widgets;
        for (QWidget* w : QApplication::allWidgets())
            widgets.append(QPointer<QWidget>(w));
        for (const auto& w : widgets)
            if (w)
                apply(w);
        if (repaint)
        {
            for (const auto& w : widgets)
            {
                if (!w)
                    continue;
                if (w->inherits("fc::PanelTabs") || w->inherits("fc::PanelWidget") || w->inherits("QTabBar"))
                {
                    QEvent changed(w->inherits("fc::PanelTabs") ? QEvent::ApplicationPaletteChange
                                                                 : QEvent::PaletteChange);
                    QApplication::sendEvent(w, &changed);
                }
                if (auto* view = qobject_cast<QAbstractItemView*>(w.data()))
                    view->viewport()->update();
                if (w && w->inherits("QTabBar"))
                    w->update();
            }
        }
    }

private:
    struct Pending {
        QPointer<QWidget> widget;
        bool descendants = false;
    };

    void finishBatch()
    {
        busy = false;
        if (pending.isEmpty() || scheduled)
            return;
        scheduled = true;
        QTimer::singleShot(0, this, [this] {
            scheduled = false;
            // A nested event loop may still be inside a palette callback.
            // Its outer batch will schedule the pending work on exit.
            if (busy)
                return;
            busy = true;
            const auto guard = qScopeGuard([this] { finishBatch(); });
            QHash<QWidget*, Pending> batch;
            batch.swap(pending);
            for (const auto& item : std::as_const(batch))
                if (item.widget)
                    applyRegion(item.widget, item.descendants);
        });
    }

    void applyRegion(QPointer<QWidget> widget, bool descendants)
    {
        apply(widget);
        if (!widget || !descendants)
            return;
        QList<QPointer<QWidget>> children;
        for (auto* child : widget->findChildren<QWidget*>())
            children.append(QPointer<QWidget>(child));
        for (const auto& child : children)
            if (child && (child->testAttribute(Qt::WA_WState_Polished) || originals.contains(child)))
                apply(child);
    }

    bool eventFilter(QObject* object, QEvent* event) override
    {
        if (!object->isWidgetType())
            return false;
        bool descendants = false;
        switch (event->type())
        {
        case QEvent::DynamicPropertyChange:
        {
            const auto name = static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName();
            descendants = name == "fcAppearanceRegion" || name == "fcAppearanceId" || name == "fcAppearanceScope";
            if (!descendants && name != "fcManualFont" && name != "driveRoot")
                return false;
            break;
        }
        case QEvent::ParentAboutToChange:
            object->setProperty("_fcAppearanceOrder", QVariant());
            return false;
        case QEvent::ParentChange:
            registerPosition(static_cast<QWidget*>(object));
            if (!static_cast<QWidget*>(object)->testAttribute(Qt::WA_WState_Polished)
                && object->children().isEmpty() && !originals.contains(static_cast<QWidget*>(object)))
                return false;
            descendants = true;
            break;
        case QEvent::Polish:
            registerPosition(static_cast<QWidget*>(object));
            break;
        case QEvent::Show:
            break;
        default:
            return false;
        }
        QPointer<QWidget> widget = static_cast<QWidget*>(object);
        if (event->type() != QEvent::Polish && event->type() != QEvent::Show
            && !widget->testAttribute(Qt::WA_WState_Polished) && !originals.contains(widget) && !descendants)
            return false;
        if (busy)
        {
            auto& item = pending[widget.data()];
            item.widget = widget;
            item.descendants |= descendants;
            return false;
        }
        busy = true;
        const auto guard = qScopeGuard([this] { finishBatch(); });
        applyRegion(widget, descendants);
        return !widget;
    }

    QFont scaledFont(QWidget* w, QFont font) const
    {
        int percent = zoom;
        for (QWidget* ancestor = w; ancestor; ancestor = ancestor->parentWidget())
        {
            if (auto* panel = qobject_cast<fc::PanelWidget*>(ancestor))
            {
                percent = panel->fontZoomPercent();
                break;
            }
            if (ancestor->isWindow())
                break;
        }
        if (percent != 100 && font.pointSizeF() > 0)
            font.setPointSizeF(std::max(6.0, font.pointSizeF() * percent / 100.0));
        else if (percent != 100 && font.pixelSize() > 0)
            font.setPixelSize(std::max(1, qRound(font.pixelSize() * percent / 100.0)));
        return font;
    }

    void apply(QPointer<QWidget> w)
    {
        QWidget* targetWidget = normalizedWidget(w);
        QString region = regionFor(targetWidget);
        if (!widgetPrefixes.isEmpty() && elementRegion(targetWidget, {}).isEmpty())
        {
            const QString id = personalId(targetWidget, region, &widgetPrefixes);
            if (!id.isEmpty() && styles.contains(id))
                region = id;
        }
        const Style style = styles.value(region);
        const bool palette = style.palette.resolveMask() != 0;
        const bool manual = w->inherits("fc::MainWindow") || w->property("fcManualFont").toBool();
        const bool font = !manual && style.font.has_value();
        if (!originals.contains(w))
        {
            if (!palette && !font)
                return;
            connect(w.data(), &QObject::destroyed, this, [this, key = w.data()] { originals.remove(key); });
            originals.insert(w, Original{});
        }
        Original saved = originals.value(w);
        if (palette && !saved.palette)
        {
            saved.palette = w->palette();
            if (!w->testAttribute(Qt::WA_SetPalette))
                saved.palette->setResolveMask(0);
        }
        if (font && !saved.font)
        {
            saved.font = w->font();
            if (!w->testAttribute(Qt::WA_SetFont))
                saved.font->setResolveMask(0);
        }
        if (saved.palette)
        {
            const QPalette target = palette ? style.palette.resolve(*saved.palette) : *saved.palette;
            if (!palette || target.resolveMask() != w->palette().resolveMask()
                || target.resolve(w->palette()) != w->palette())
                w->setPalette(target);
            if (!palette)
                saved.palette.reset();
        }
        if (!w)
            return;
        if (saved.font && !manual)
        {
            const QFont target = font ? scaledFont(w, *style.font) : *saved.font;
            if (!font || target != w->font() || target.resolveMask() != w->font().resolveMask())
                w->setFont(target);
            if (font && w)
                saved.appliedFont = w->font();
        }
        else if (saved.font && saved.appliedFont && w->font() == *saved.appliedFont
                 && w->font().resolveMask() == saved.appliedFont->resolveMask())
        {
            // Hand off only if the widget still carries our override.
            w->setFont(*saved.font);
        }
        if (!font)
        {
            saved.font.reset();
            saved.appliedFont.reset();
        }
        if (w)
            originals.insert(w, saved);
    }

    QSet<QString> widgetPrefixes;
    QHash<QWidget*, Original> originals;
    QHash<QWidget*, Pending> pending;
    bool scheduled = false;
    int zoom = 100;
    bool busy = false;
    bool zoomPending = false;
};

Runtime& runtime()
{
    static QPointer<Runtime> instance;
    if (!instance)
        instance = new Runtime;
    return *instance;
}

} // namespace

QString widgetBaseRegion(QWidget* widget)
{
    return widget ? regionFor(normalizedWidget(widget)) : QString();
}

QString widgetId(QWidget* widget)
{
    widget = normalizedWidget(widget);
    if (!widget)
        return {};
    const QString existing = elementRegion(widget, {});
    return existing.isEmpty() ? personalId(widget, regionFor(widget)) : existing;
}

void applyOverrides()
{
    runtime().refresh(true);
}

QPalette effectivePalette(const QString& region)
{
    return runtime().styles.value(region).palette.resolve(QApplication::palette());
}

QFont effectiveFont(const QString& region)
{
    return runtime().styles.value(region).font.value_or(QApplication::font());
}

QColor customColor(const QString& region, const QString& role, const QColor& fallback)
{
    return runtime().styles.value(region).special.value(role, fallback);
}

} // namespace fcappearance
