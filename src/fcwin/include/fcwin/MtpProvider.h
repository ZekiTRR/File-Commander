#pragma once

#include "fcwin/VfsProvider.h"

#include <QString>
#include <QStringList>

#include <memory>

namespace fc::win {

// Windows Portable Devices (MTP/PTP) provider. The authority binds one
// device by its index in IPortableDeviceManager enumeration order, e.g.
// "mtp://0" is the first portable device. Creation never touches the
// device (an out-of-range index only makes later operations fail), the
// connection is opened lazily on the first operation.
//
// Provider paths: "" or "/" is the device root and lists storages as
// directories named by their friendly name; "/<storageName>/<object
// path...>" addresses objects below a storage. The storage segment also
// accepts the storage object ID string, and nested segments match object
// names case-insensitively.
[[nodiscard]] std::unique_ptr<VfsProvider> createMtpProvider(const QString& authority);

// Friendly names of all currently enumerated portable devices, in the
// same enumeration order used by the "mtp://<index>" authority. Empty
// when enumeration fails or no device is attached.
[[nodiscard]] QStringList mtpDeviceNames();

} // namespace fc::win
