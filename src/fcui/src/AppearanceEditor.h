#pragma once

#include "AppearanceRoles.h"
#include "AppearanceRuntime.h"

#include <QApplication>
#include <QColorDialog>
#include <QCursor>
#include <QComboBox>
#include <QEvent>
#include <QFontDialog>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <functional>
#include <memory>
#include <utility>

namespace fcappearance {

class AppearanceEditor final : public QWidget
{
public:
    AppearanceEditor(QWidget *parent, std::function<QVariant(const QString &)> read,
                     std::function<void(const QString &, const QVariant &)> write)
        : QWidget(parent), m_read(std::move(read)), m_write(std::move(write))
    {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *area = new QHBoxLayout;
        area->addWidget(new QLabel(QCoreApplication::translate("AppearanceEditor", "Region:"), this));
        m_region = new QComboBox(this);
        m_region->setObjectName(QStringLiteral("fcAppearanceRegions"));
        for (const auto &region : regions())
            m_region->addItem(region.label, region.id);
        area->addWidget(m_region, 1);
        auto *pick = new QPushButton(QCoreApplication::translate("AppearanceEditor", "Pick widget"), this);
        pick->setObjectName(QStringLiteral("fcPickWidget"));
        pick->setAutoDefault(false);
        area->addWidget(pick);
        m_remove = new QPushButton(QCoreApplication::translate("AppearanceEditor", "Remove widget settings"), this);
        m_remove->setObjectName(QStringLiteral("fcRemoveWidget"));
        m_remove->setAutoDefault(false);
        area->addWidget(m_remove);
        layout->addLayout(area);
        m_hint = new QLabel(QCoreApplication::translate("AppearanceEditor",
            "Click a widget outside Settings. Press Esc to cancel."), this);
        m_hint->setWordWrap(true);
        m_hint->hide();
        pick->setToolTip(m_hint->text());
        layout->addWidget(m_hint);
        connect(pick, &QPushButton::clicked, this, &AppearanceEditor::startPicking);
        connect(m_remove, &QPushButton::clicked, this, &AppearanceEditor::removeWidgetSettings);

        auto *fonts = new QHBoxLayout;
        m_fontLabel = new QLabel(this);
        m_fontLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        m_fontLabel->setTextFormat(Qt::PlainText);
        fonts->addWidget(m_fontLabel, 1);
        auto *chooseFont = new QPushButton(QCoreApplication::translate("AppearanceEditor", "Choose font…"), this);
        m_resetFont = new QPushButton(QCoreApplication::translate("AppearanceEditor", "Reset font"), this);
        fonts->addWidget(chooseFont);
        fonts->addWidget(m_resetFont);
        layout->addLayout(fonts);

        auto *colors = new QHBoxLayout;
        auto *search = new QLineEdit(this);
        search->setPlaceholderText(QCoreApplication::translate("AppearanceEditor", "Find color or state…"));
        search->setClearButtonEnabled(true);
        colors->addWidget(search, 1);
        m_chooseColor = new QPushButton(QCoreApplication::translate("AppearanceEditor", "Choose color…"), this);
        m_resetColor = new QPushButton(QCoreApplication::translate("AppearanceEditor", "Reset color"), this);
        colors->addWidget(m_chooseColor);
        colors->addWidget(m_resetColor);
        layout->addLayout(colors);

        m_list = new QTreeWidget(this);
        m_list->setRootIsDecorated(false);
        m_list->setUniformRowHeights(true);
        m_list->setAlternatingRowColors(true);
        m_list->setHeaderLabels({QCoreApplication::translate("AppearanceEditor", "Color role"),
                                 QCoreApplication::translate("AppearanceEditor", "Value"),
                                 QCoreApplication::translate("AppearanceEditor", "Source")});
        m_list->header()->setStretchLastSection(false);
        m_list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        m_list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        m_list->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        m_list->setMinimumHeight(140);
        layout->addWidget(m_list, 1);
        connect(chooseFont, &QPushButton::clicked, this, &AppearanceEditor::pickFont);
        connect(m_resetFont, &QPushButton::clicked, this, [this] { apply(fontKey(regionId()), {}); });
        connect(m_chooseColor, &QPushButton::clicked, this, &AppearanceEditor::pickColor);
        connect(m_list, &QTreeWidget::itemActivated, this, &AppearanceEditor::pickColor);
        connect(m_resetColor, &QPushButton::clicked, this, [this] {
            if (const auto *role = selectedRole())
                apply(colorKey(regionId(), role->id), {});
        });
        connect(m_list, &QTreeWidget::currentItemChanged, this, &AppearanceEditor::updateActions);
        const auto filter = [this](const QString &text) {
            QTreeWidgetItem *first = nullptr;
            const QString query = text.trimmed();
            for (int i = 0; i < m_list->topLevelItemCount(); ++i)
            {
                auto *item = m_list->topLevelItem(i);
                const auto &role = m_roles.at(i);
                item->setHidden(!role.label.contains(query, Qt::CaseInsensitive)
                                && !role.id.contains(query, Qt::CaseInsensitive));
                if (!first && !item->isHidden())
                    first = item;
            }
            if (!selectedRole())
                m_list->setCurrentItem(first);
            updateActions();
        };
        connect(search, &QLineEdit::textChanged, this, filter);
        const auto rebuild = [this, search, filter] {
            const QSignalBlocker blocker(m_list);
            const auto *selected = selectedRole();
            const QString current = selected ? selected->id : QString();
            m_list->clear();
            const QString id = regionId();
            m_remove->setEnabled(isWidgetId(id));
            m_roles = roles() + specialRoles(id);
            for (const Role &role : m_roles)
            {
                auto *item = new QTreeWidgetItem(m_list);
                item->setText(0, role.label);
                item->setToolTip(0, role.label);
                if (role.id == current)
                    m_list->setCurrentItem(item);
            }
            filter(search->text());
            refresh();
        };
        connect(m_region, &QComboBox::currentIndexChanged, this, rebuild);
        reloadWidgets();
        rebuild();
    }

    ~AppearanceEditor() override { stopPicking(); }

protected:
    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        reloadWidgets();
        refresh();
    }

    void hideEvent(QHideEvent *event) override
    {
        stopPicking();
        QWidget::hideEvent(event);
    }

    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (!m_picking)
            return false;
        const auto type = event->type();
        if (type == QEvent::ApplicationStateChange && QApplication::applicationState() != Qt::ApplicationActive)
        {
            stopPicking();
            return false;
        }
        if ((type == QEvent::ShortcutOverride || type == QEvent::KeyPress)
            && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape)
        {
            event->accept();
            if (type == QEvent::KeyPress)
                stopPicking();
            return true;
        }
        auto *widget = qobject_cast<QWidget *>(object);
        if (!widget)
            return false;
        if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick)
        {
            if (widget->window() == window() || window()->isAncestorOf(widget))
            {
                stopPicking();
                return true;
            }
            if (static_cast<QMouseEvent *>(event)->button() != Qt::LeftButton)
                stopPicking();
            else
                m_target = widget;
            return true;
        }
        if (m_target && type == QEvent::MouseMove)
            return true;
        if (type == QEvent::MouseButtonRelease && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton)
        {
            const QPointer<QWidget> target = m_target;
            stopPicking();
            if (target)
                selectWidget(target);
            return true;
        }
        return false;
    }

    void changeEvent(QEvent *event) override
    {
        QWidget::changeEvent(event);
        if (!m_pending && (event->type() == QEvent::PaletteChange || event->type() == QEvent::FontChange
                          || event->type() == QEvent::StyleChange || event->type() == QEvent::ThemeChange))
        {
            m_pending = true;
            QTimer::singleShot(0, this, [this] {
                m_pending = false;
                if (isVisible())
                    refresh();
            });
        }
    }

private:
    QString regionId() const { return m_region->currentData().toString(); }

    static bool isWidgetId(const QString &id) { return id.startsWith(QStringLiteral("widget.")); }
    static QString registryKey(const QString &id) { return QStringLiteral("appearance/widgetsV1/") + id; }
    static QString nameKey(const QString &id) { return QStringLiteral("appearance/widgetNamesV1/") + id; }

    void reloadWidgets()
    {
        const QString current = regionId();
        const QStringList ids = widgetIds();
        for (int i = m_region->count() - 1; i >= 0; --i)
        {
            const QString id = m_region->itemData(i).toString();
            if (isWidgetId(id) && !ids.contains(id))
                m_region->removeItem(i);
        }
        for (const QString &id : ids)
        {
            if (!isWidgetId(id))
                continue;
            const int index = m_region->findData(id);
            if (index < 0)
                m_region->addItem(widgetLabel(id), id);
            else
                m_region->setItemText(index, widgetLabel(id));
        }
        if (current != regionId())
            m_region->setCurrentIndex(qMax(0, m_region->findData(current)));
    }

    void startPicking()
    {
        if (m_picking || !isVisible())
            return;
        m_picking = true;
        m_hint->show();
        QApplication::setOverrideCursor(Qt::CrossCursor);
        qApp->installEventFilter(this);
    }

    void stopPicking()
    {
        if (!std::exchange(m_picking, false))
            return;
        m_target.clear();
        if (qApp)
        {
            qApp->removeEventFilter(this);
            QApplication::restoreOverrideCursor();
        }
        m_hint->hide();
    }

    void selectWidget(QWidget *widget)
    {
        const QString id = widgetId(widget);
        int index = m_region->findData(id);
        if (index < 0 && isWidgetId(id))
        {
            const QString base = widgetBaseRegion(widget);
            if (base.isEmpty())
                return;
            const QString type = QString::fromLatin1(widget->metaObject()->className());
            const QPointer<AppearanceEditor> guard(this);
            if (!m_read(registryKey(id)).isValid())
            {
                QString name;
                int number = 0;
                do
                {
                    name = QCoreApplication::translate("AppearanceEditor", "%1 #%2").arg(type).arg(++number);
                } while (m_region->findText(name) >= 0);
                apply(registryKey(id), base);
                if (!guard || !m_read(registryKey(id)).isValid())
                    return;
                apply(nameKey(id), name);
                if (!guard)
                    return;
            }
            reloadWidgets();
            index = m_region->findData(id);
        }
        if (index >= 0)
        {
            m_region->setCurrentIndex(index);
            window()->raise();
            window()->activateWindow();
        }
    }

    void removeWidgetSettings()
    {
        const QString id = regionId();
        if (!isWidgetId(id))
            return;
        const QString base = m_read(registryKey(id)).toString();
        QStringList keys;
        for (const Role &role : roles() + specialRoles(base))
            keys.append(colorKey(id, role.id));
        keys << fontKey(id) << nameKey(id) << registryKey(id);
        const QPointer<AppearanceEditor> guard(this);
        const auto write = m_write;
        for (const QString &key : keys)
        {
            if (m_read(key).isValid())
                write(key, QVariant{});
            if (!guard)
                return;
        }
        m_region->setCurrentIndex(qMax(0, m_region->findData(base)));
        reloadWidgets();
    }

    const Role *selectedRole() const
    {
        auto *item = m_list->currentItem();
        if (!item || item->isHidden())
            return nullptr;
        return &m_roles.at(m_list->indexOfTopLevelItem(item));
    }

    static QString source(bool custom)
    {
        return custom ? QCoreApplication::translate("AppearanceEditor", "Custom")
                      : QCoreApplication::translate("AppearanceEditor", "Inherited");
    }

    static QColor sample(const QPalette &palette, const Role &role, const QVariant &stored)
    {
        if (role.role == QPalette::NoRole)
            return QColor(stored.toString());
        // All is a write-only group. The other states have their own rows.
        return palette.color(role.group == QPalette::All ? QPalette::Active : role.group, role.role);
    }

    void updateActions()
    {
        const auto *role = selectedRole();
        m_chooseColor->setEnabled(role != nullptr);
        m_resetColor->setEnabled(role && m_read(colorKey(regionId(), role->id)).isValid());
    }

    void refresh()
    {
        const QString region = regionId();
        const QFont font = effectiveFont(region);
        const bool custom = m_read(fontKey(region)).isValid();
        const QString size = font.pixelSize() > 0
            ? QCoreApplication::translate("AppearanceEditor", "%1 px").arg(font.pixelSize())
            : QCoreApplication::translate("AppearanceEditor", "%1 pt").arg(font.pointSizeF());
        m_fontLabel->setText(QCoreApplication::translate("AppearanceEditor", "%1 — %2, %3")
                                 .arg(source(custom), font.family(), size));
        m_fontLabel->setToolTip(m_fontLabel->text());
        m_resetFont->setEnabled(custom);
        const QPalette palette = effectivePalette(region);
        for (int i = 0; i < m_list->topLevelItemCount(); ++i)
        {
            const Role &role = m_roles.at(i);
            auto *item = m_list->topLevelItem(i);
            const QVariant stored = m_read(colorKey(region, role.id));
            const QColor color = sample(palette, role, stored);
            item->setData(1, Qt::DecorationRole, color.isValid() ? QVariant(color) : QVariant{});
            item->setText(1, color.isValid() ? color.name(QColor::HexArgb)
                                             : QCoreApplication::translate("AppearanceEditor", "Automatic"));
            item->setText(2, source(stored.isValid()));
        }
        updateActions();
    }

    struct PreviewState
    {
        QVariant original;
        QVariant lastWritten;
        bool settled = false;
    };

    void apply(QString key, QVariant value, PreviewState *previewState = nullptr)
    {
        const QVariant current = m_read(key);
        if (current == value)
            return;
        if (previewState)
        {
            // Preserve an intervening edit even if the user resumes previewing.
            if (!previewState->lastWritten.isValid() || current != previewState->lastWritten)
                previewState->original = current;
            // write() may synchronously close the picker.
            previewState->lastWritten = value;
        }
        writeAndRefresh(std::move(key), std::move(value));
    }

    void writeAndRefresh(QString key, QVariant value)
    {
        const QPointer<AppearanceEditor> guard(this);
        const auto write = m_write;
        write(key, value);
        if (guard)
            guard->refresh();
    }

    template<class Dialog, class Signal, class Selected, class Encode>
    void preview(Dialog *dialog, const QString &key, Signal changed, Selected selected, Encode encode)
    {
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        const auto state = std::make_shared<PreviewState>();
        const QPointer<QWidget> owner(window());
        // QWidget can delete its children after the editor's callback members are gone.
        const auto abandon = [state] { state->settled = true; };
        connect(this, &QObject::destroyed, dialog, abandon);
        connect(owner.data(), &QObject::destroyed, dialog, abandon);
        if (auto *settings = qobject_cast<QDialog *>(owner.data()))
        {
            // The parent owns the whole settings snapshot, including this preview.
            connect(settings, &QDialog::finished, dialog, abandon);
        }
        connect(dialog, changed, this, [this, owner, state, key, encode](const auto &value) {
            if (owner && !state->settled)
                apply(key, encode(value), state.get());
        });
        connect(dialog, selected, this, [this, owner, state, key, encode](const auto &value) {
            // An OK write can synchronously destroy the picker before finished().
            if (owner && !std::exchange(state->settled, true))
                apply(key, encode(value));
        });
        const auto finish = [this, owner, state, key](int result) {
            if (!owner || std::exchange(state->settled, true) || result == QDialog::Accepted)
                return;
            if (state->lastWritten.isValid() && state->original != state->lastWritten
                && m_read(key) == state->lastWritten)
                writeAndRefresh(key, state->original);
        };
        connect(dialog, &QDialog::finished, this, finish);
        connect(dialog, &QObject::destroyed, this, [finish] { finish(QDialog::Rejected); });
        dialog->QDialog::open();
    }

    void pickColor()
    {
        const Role *role = selectedRole();
        if (!role)
            return;
        const QString region = regionId();
        const QString key = colorKey(region, role->id);
        auto *dialog = new QColorDialog(this);
        dialog->setOptions(QColorDialog::DontUseNativeDialog | QColorDialog::ShowAlphaChannel);
        dialog->setWindowTitle(role->label);
        const QColor initial = sample(effectivePalette(region), *role, m_read(key));
        if (initial.isValid())
            dialog->setCurrentColor(initial);
        const auto encode = [](const QColor &color) { return color.name(QColor::HexArgb); };
        preview(dialog, key, &QColorDialog::currentColorChanged, &QColorDialog::colorSelected, encode);
    }

    void pickFont()
    {
        const QString region = regionId();
        const QString key = fontKey(region);
        auto *dialog = new QFontDialog(this);
        dialog->setOption(QFontDialog::DontUseNativeDialog);
        dialog->setCurrentFont(effectiveFont(region));
        const auto encode = [](const QFont &font) { return font.toString(); };
        preview(dialog, key, &QFontDialog::currentFontChanged, &QFontDialog::fontSelected, encode);
    }

    QList<Role> m_roles;
    std::function<QVariant(const QString &)> m_read;
    std::function<void(const QString &, const QVariant &)> m_write;
    QComboBox *m_region;
    QPushButton *m_remove;
    QLabel *m_hint;
    QPointer<QWidget> m_target;
    bool m_picking = false;
    QLabel *m_fontLabel;
    QPushButton *m_resetFont;
    QPushButton *m_chooseColor;
    QPushButton *m_resetColor;
    QTreeWidget *m_list;
    bool m_pending = false;
};

inline QWidget *createEditor(QWidget *parent, std::function<QVariant(const QString &)> read,
                             std::function<void(const QString &, const QVariant &)> write)
{
    return new AppearanceEditor(parent, std::move(read), std::move(write));
}

} // namespace fcappearance
