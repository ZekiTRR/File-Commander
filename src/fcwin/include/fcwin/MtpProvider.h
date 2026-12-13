#pragma once

#include "fcwin/VfsProvider.h"

#include <QString>
#include <QStringList>

#include <memory>

namespace fc::win {

// Windows Portable Devices (MTP/PTP) provider.
//
// The authority binds one device. The preferred, stable spelling is
// "mtp://<percent-encoded PnP device ID>" as returned by
// mtpDeviceAuthorities() (e.g. the USB\VID_.... ID assigned by Windows):
// it keeps addressing the same physical device across reboots and
// enumeration-order changes. For compatibility the legacy spellings are
// still accepted: "mtp://<index>" (decimal enumeration index, as older
// saved connections and the QuickAccess panel produce) and the device
// friendly name (exact, then case-insensitive). A bare "mtp://" means
// index 0. Creation never touches the device (an unknown token only makes
// later operations fail), the connection is opened lazily on the first
// operation.
//
// Provider paths: "" or "/" is the device root and lists storages as
// directories named by their friendly name; "/<storageName>/<object
// path...>" addresses objects below a storage. The storage segment also
// accepts the storage object ID string, and nested segments match object
// names case-insensitively.
//
// renamePath moves objects between folders on the same device when the
// device accepts a WPD_OBJECT_PARENT_ID change; a failing move is
// reported (after a best-effort rollback of the preceding rename step).
[[nodiscard]] std::unique_ptr<VfsProvider> createMtpProvider(const QString& authority);

// Friendly names of all currently enumerated portable devices, in
// IPortableDeviceManager enumeration order. Empty when enumeration fails
// or no device is attached. (The enumeration index is the legacy
// "mtp://<index>" spelling; prefer mtpDeviceAuthorities().)
[[nodiscard]] QStringList mtpDeviceNames();

// Stable authorities for all currently enumerated portable devices, in
// the same enumeration order as mtpDeviceNames(): each entry is
// "mtp://<percent-encoded PnP device ID>", falling back to the legacy
// "mtp://<index>" spelling for a device without a PnP ID. Empty when
// enumeration fails or no device is attached.
[[nodiscard]] QStringList mtpDeviceAuthorities();

} // namespace fc::win
