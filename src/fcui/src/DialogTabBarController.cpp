#include "fcui/DialogTabBarController.h"

#include "fcwin/FileDialogNavigator.h"

#include <QDebug>

namespace fc {
namespace {

constexpr int kOverlayLogicalHeight = 42;
constexpr int kFallbackDpi = 96;

} // namespace

DialogTabBarController::DialogTabBarController(QObject* parent)
    : QObject(parent)
{
    connect(&m_monitor, &win::FileDialogMonitor::changed,
            this, &DialogTabBarController::onMonitorChanged);
}

DialogTabBarController::~DialogTabBarController()
{
    m_monitor.stop();
    if (m_overlay != nullptr)
    {
        m_overlay->hide();
        delete m_overlay;
        m_overlay = nullptr;
    }
}

void DialogTabBarController::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
    {
        if (enabled)
        {
            updateOverlay();
        }
        return;
    }

    m_enabled = enabled;
    if (enabled)
    {
        if (m_overlay == nullptr)
        {
            // Top-level tool window without a parent: the overlay is placed
            // over the dialog in native Z-order, not inside our widget tree.
            m_overlay = new DialogTabBarOverlay();
            connect(m_overlay, &DialogTabBarOverlay::tabActivated,
                    this, &DialogTabBarController::onTabActivated);
            m_overlay->setTabs(m_tabs);
            m_overlay->applyNativeWindowStyles();
        }
        QString error;
        if (!m_monitor.start(&error))
        {
            qWarning() << "DialogTabBarController: failed to start file dialog monitor:" << error;
        }
        updateOverlay();
    }
    else
    {
        m_monitor.stop();
        hideOverlay();
    }
}

bool DialogTabBarController::isEnabled() const
{
    return m_enabled;
}

void DialogTabBarController::setTabs(const QList<DialogTabEntry>& tabs)
{
    m_tabs = tabs;
    if (m_overlay != nullptr)
    {
        m_overlay->setTabs(m_tabs);
    }
    if (m_enabled)
    {
        updateOverlay();
    }
}

void DialogTabBarController::onMonitorChanged()
{
    updateOverlay();
}

void DialogTabBarController::onTabActivated(const QString& path)
{
    const win::FileDialogInfo info = m_monitor.activeDialog();
    if (!info.valid())
    {
        return;
    }
    if (!win::FileDialogNavigator::navigateToFolder(info.handle, path))
    {
        qWarning() << "DialogTabBarController: failed to navigate the file dialog to" << path;
    }
}

void DialogTabBarController::updateOverlay()
{
    if (!m_enabled || m_overlay == nullptr)
    {
        return;
    }

    const win::FileDialogInfo info = m_monitor.activeDialog();
    if (!info.valid() || m_tabs.isEmpty())
    {
        hideOverlay();
        return;
    }

    m_overlay->setTabs(m_tabs);
    if (!m_overlay->isVisible())
    {
        m_overlay->applyNativeWindowStyles();
        m_overlay->show();
    }
    m_overlay->applyNativeWindowStyles();

    const quint32 dpi = win::FileDialogMonitor::dpiForWindow(info.handle);
    const int effectiveDpi = dpi == 0 ? kFallbackDpi : static_cast<int>(dpi);
    const int heightPhysical =
        qMax(1, (kOverlayLogicalHeight * effectiveDpi + 48) / kFallbackDpi);
    win::FileDialogMonitor::placeOverlayOverDialog(
        static_cast<quintptr>(m_overlay->winId()), info, heightPhysical);
}

void DialogTabBarController::hideOverlay()
{
    if (m_overlay != nullptr && m_overlay->isVisible())
    {
        m_overlay->hide();
    }
}

} // namespace fc
