#include "fcwin/VolumeWatcher.h"

#include <QCoreApplication>

#include <windows.h>
#include <dbt.h>

namespace fc::win {

VolumeWatcher::VolumeWatcher(QObject* parent)
    : QObject(parent)
{
    if (!installed_)
    {
        if (QCoreApplication* app = QCoreApplication::instance(); app != nullptr)
        {
            app->installNativeEventFilter(this);
            installed_ = true;
        }
    }
}

VolumeWatcher::~VolumeWatcher()
{
    if (installed_)
    {
        if (QCoreApplication* app = QCoreApplication::instance(); app != nullptr)
        {
            app->removeNativeEventFilter(this);
        }
        installed_ = false;
    }
}

bool VolumeWatcher::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result)
{
    Q_UNUSED(result);
    // Real dispatches arrive as windows_generic_MSG; an empty type is
    // tolerated so directly-dispatched MSG structs are still filtered.
    if (!eventType.isEmpty() && eventType != "windows_generic_MSG")
    {
        return false;
    }
    if (message == nullptr)
    {
        return false;
    }

    const MSG* msg = static_cast<const MSG*>(message);
    if (msg->message != WM_DEVICECHANGE)
    {
        return false;
    }
    if (msg->wParam != DBT_DEVICEARRIVAL && msg->wParam != DBT_DEVICEREMOVECOMPLETE)
    {
        return false;
    }
    if (msg->lParam == 0)
    {
        return false;
    }

    // Minimal volume check: DEV_BROADCAST_HDR must be complete enough to
    // read dbch_devicetype, and the broadcast must be a volume. Size past
    // the header (DEV_BROADCAST_VOLUME's drive mask etc.) is not required.
    const auto* header = reinterpret_cast<const DEV_BROADCAST_HDR*>(msg->lParam);
    if (header->dbch_size < sizeof(DEV_BROADCAST_HDR))
    {
        return false;
    }
    if (header->dbch_devicetype != DBT_DEVTYP_VOLUME)
    {
        return false;
    }

    emit volumesChanged();
    return false; // observe only; never consume the message
}

} // namespace fc::win
