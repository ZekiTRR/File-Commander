#pragma once

#include <QAbstractNativeEventFilter>
#include <QObject>

namespace fc::win {

// Observes volume arrival/removal at application level: installs itself as
// a native event filter (QCoreApplication::installNativeEventFilter) in the
// constructor and removes itself again in the destructor, so a single
// long-lived instance owned by the main window is enough. Emits
// volumesChanged() on WM_DEVICECHANGE with DBT_DEVICEARRIVAL /
// DBT_DEVICEREMOVECOMPLETE for a DBT_DEVTYP_VOLUME broadcast; the message
// is not consumed. Must be created on the GUI thread after the
// application object exists.
class VolumeWatcher final : public QObject, public QAbstractNativeEventFilter
{
    Q_OBJECT

public:
    explicit VolumeWatcher(QObject* parent = nullptr);
    ~VolumeWatcher() override;

    VolumeWatcher(const VolumeWatcher&) = delete;
    VolumeWatcher& operator=(const VolumeWatcher&) = delete;

    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;

signals:
    void volumesChanged();

private:
    bool installed_ = false; // guards install/remove pairing
};

} // namespace fc::win
