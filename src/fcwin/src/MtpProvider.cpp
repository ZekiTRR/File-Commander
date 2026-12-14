#include "fcwin/MtpProvider.h"

#include <QByteArray>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <wrl/client.h>

#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <PortableDevice.h>
#include <PortableDeviceApi.h>
#include <PortableDeviceTypes.h>

namespace fc::win {
namespace {

// One COM apartment per thread, initialized on first use and torn down
// when the thread exits (same pattern as ShellIcons.cpp). Providers are
// created and used from worker threads, but ensuring initialization in
// the constructor and at the start of every operation also covers a
// provider that was created on a different thread than it is used on.
struct ComScope
{
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ComScope()
    {
        if (SUCCEEDED(result))
        {
            CoUninitialize();
        }
    }
};

void ensureComInitialized()
{
    thread_local ComScope scope;
    (void)scope;
}

QString errorForHr(const QString& context, HRESULT hr)
{
    QString message;
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
                                            | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr, static_cast<DWORD>(hr),
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    if (length > 0 && buffer != nullptr)
    {
        message = QString::fromWCharArray(buffer, static_cast<qsizetype>(length)).trimmed();
    }
    if (buffer != nullptr)
    {
        LocalFree(buffer);
    }

    const QString hex = QStringLiteral("%1").arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
    if (message.isEmpty())
    {
        return QStringLiteral("%1 failed (0x%2)").arg(context, hex);
    }
    return QStringLiteral("%1 failed (0x%2): %3").arg(context, hex, message);
}

struct PropVariantGuard
{
    PROPVARIANT value{};
    ~PropVariantGuard()
    {
        PropVariantClear(&value);
    }
    PropVariantGuard() = default;
    PropVariantGuard(const PropVariantGuard&) = delete;
    PropVariantGuard& operator=(const PropVariantGuard&) = delete;
};

struct CoTaskStringFree
{
    LPWSTR value = nullptr;
    ~CoTaskStringFree()
    {
        CoTaskMemFree(value);
    }
    CoTaskStringFree() = default;
    explicit CoTaskStringFree(LPWSTR string) : value(string)
    {
    }
    CoTaskStringFree(const CoTaskStringFree&) = delete;
    CoTaskStringFree& operator=(const CoTaskStringFree&) = delete;
};

using ValuesPtr = Microsoft::WRL::ComPtr<IPortableDeviceValues>;

[[nodiscard]] std::expected<ValuesPtr, QString> makeValues()
{
    ValuesPtr values;
    const HRESULT hr = CoCreateInstance(CLSID_PortableDeviceValues, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&values));
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Creating portable device values"), hr));
    }
    return values;
}

using KeyCollectionPtr = Microsoft::WRL::ComPtr<IPortableDeviceKeyCollection>;

[[nodiscard]] std::expected<KeyCollectionPtr, QString> makeKeyCollection(std::initializer_list<PROPERTYKEY> keys)
{
    KeyCollectionPtr collection;
    HRESULT hr = CoCreateInstance(CLSID_PortableDeviceKeyCollection, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&collection));
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Creating portable device key collection"), hr));
    }
    for (const PROPERTYKEY& key : keys)
    {
        hr = collection->Add(key);
        if (FAILED(hr))
        {
            return std::unexpected(errorForHr(QStringLiteral("Adding portable device property key"), hr));
        }
    }
    return collection;
}

using PropVariantCollectionPtr = Microsoft::WRL::ComPtr<IPortableDevicePropVariantCollection>;

[[nodiscard]] std::expected<PropVariantCollectionPtr, QString> makePropVariantCollection()
{
    PropVariantCollectionPtr collection;
    const HRESULT hr = CoCreateInstance(CLSID_PortableDevicePropVariantCollection, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&collection));
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Creating portable device value collection"), hr));
    }
    return collection;
}

QString guidToString(const GUID& guid)
{
    std::array<wchar_t, 40> buffer{};
    const int length = StringFromGUID2(guid, buffer.data(), static_cast<int>(buffer.size()));
    if (length <= 0)
    {
        return {};
    }
    return QString::fromWCharArray(buffer.data());
}

// Extracts the device token from an authority: the segment between
// "mtp://" and the next '/', percent-decoded. Empty for a bare "mtp://".
// The token is resolved against the enumerated devices lazily (see
// resolveDeviceToken), never in the constructor.
QString parseDeviceToken(const QString& authority)
{
    QString token = authority.trimmed();
    const qsizetype schemeEnd = token.indexOf(QStringLiteral("://"));
    if (schemeEnd >= 0)
    {
        token = token.mid(schemeEnd + 3);
    }
    const qsizetype tokenEnd = token.indexOf(u'/');
    token = (tokenEnd >= 0 ? token.left(tokenEnd) : token).trimmed();
    return QUrl::fromPercentEncoding(token.toUtf8());
}

struct EnumeratedDevice
{
    std::wstring pnpDeviceId;
    QString friendlyName;
};

QString friendlyNameForDevice(IPortableDeviceManager* manager, const std::wstring& pnpDeviceId)
{
    std::vector<wchar_t> buffer(512, L'\0');
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        DWORD cchName = static_cast<DWORD>(buffer.size());
        const HRESULT hr = manager->GetDeviceFriendlyName(pnpDeviceId.c_str(), buffer.data(), &cchName);
        if (SUCCEEDED(hr))
        {
            return QString::fromWCharArray(buffer.data());
        }
        if (hr != HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) || cchName <= buffer.size()
            || cchName > 32768)
        {
            break;
        }
        buffer.assign(cchName, L'\0');
    }
    return {};
}

// Enumerates portable devices in IPortableDeviceManager order. The ID
// array is caller-allocated: a first call with a null array reports the
// device count, the second fills caller strings that must be freed with
// CoTaskMemFree (canonical Windows Portable Devices API sample pattern).
[[nodiscard]] std::expected<std::vector<EnumeratedDevice>, QString> enumerateDevices()
{
    ensureComInitialized();

    Microsoft::WRL::ComPtr<IPortableDeviceManager> manager;
    HRESULT hr = CoCreateInstance(CLSID_PortableDeviceManager, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&manager));
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Creating portable device manager"), hr));
    }

    DWORD count = 0;
    hr = manager->GetDevices(nullptr, &count);
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Enumerating portable devices"), hr));
    }

    std::vector<EnumeratedDevice> devices;
    if (count == 0)
    {
        return devices;
    }
    devices.reserve(count);

    std::vector<LPWSTR> ids(count, nullptr);
    struct PnpIdsGuard
    {
        LPWSTR* ids = nullptr;
        DWORD count = 0;
        ~PnpIdsGuard()
        {
            for (DWORD i = 0; i < count; ++i)
            {
                CoTaskMemFree(ids[i]);
            }
        }
    } idsGuard{ids.data(), count};

    DWORD fetchedCount = count;
    hr = manager->GetDevices(ids.data(), &fetchedCount);
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Enumerating portable devices"), hr));
    }
    fetchedCount = std::min(fetchedCount, count);

    for (DWORD i = 0; i < fetchedCount; ++i)
    {
        if (ids[i] == nullptr)
        {
            continue;
        }
        EnumeratedDevice device;
        device.pnpDeviceId = ids[i];
        device.friendlyName = friendlyNameForDevice(manager.Get(), device.pnpDeviceId);
        devices.push_back(std::move(device));
    }
    return devices;
}

// Resolves an authority token (see parseDeviceToken) to an enumeration
// index. Order: empty (bare mtp://) and all-digit tokens keep the legacy
// index spelling for backward compatibility with saved "mtp://<index>"
// paths; otherwise the token is matched against the stable PnP device ID
// (case-insensitively), then the friendly name (exact, then
// case-insensitively). Friendly-name duplicates resolve to the first.
[[nodiscard]] std::expected<std::size_t, QString> resolveDeviceToken(
    const QString& token, const std::vector<EnumeratedDevice>& devices)
{
    const auto outOfRange = [] { return std::unexpected(QStringLiteral("MTP device index out of range")); };
    if (token.isEmpty())
    {
        if (!devices.empty())
        {
            return std::size_t{0};
        }
        return outOfRange();
    }
    const bool allDigits = std::all_of(token.cbegin(), token.cend(), [](const QChar ch) { return ch.isDigit(); });
    if (allDigits)
    {
        bool ok = false;
        const int index = token.toInt(&ok);
        if (ok && index >= 0 && static_cast<std::size_t>(index) < devices.size())
        {
            return static_cast<std::size_t>(index);
        }
        return outOfRange();
    }
    for (std::size_t i = 0; i < devices.size(); ++i)
    {
        if (QString::fromStdWString(devices[i].pnpDeviceId).compare(token, Qt::CaseInsensitive) == 0)
        {
            return i;
        }
    }
    for (std::size_t i = 0; i < devices.size(); ++i)
    {
        if (!devices[i].friendlyName.isEmpty() && devices[i].friendlyName == token)
        {
            return i;
        }
    }
    for (std::size_t i = 0; i < devices.size(); ++i)
    {
        if (!devices[i].friendlyName.isEmpty()
            && devices[i].friendlyName.compare(token, Qt::CaseInsensitive) == 0)
        {
            return i;
        }
    }
    return std::unexpected(QStringLiteral("MTP device not found: %1").arg(token));
}

struct ObjectInfo
{
    std::wstring id; // WPD object ID
    QString name; // WPD_OBJECT_ORIGINAL_FILE_NAME when present, else WPD_OBJECT_NAME
    QString displayName; // WPD_OBJECT_NAME (may be empty)
    bool isDirectory = false;
    std::uint64_t size = 0;
    std::int64_t modifiedTicks = 0; // FILETIME ticks, 0 when unknown
};

bool isFolderContentType(const GUID& contentType)
{
    return InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_FOLDER)
        || InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_FUNCTIONAL_OBJECT)
        || InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_AUDIO_ALBUM)
        || InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_IMAGE_ALBUM)
        || InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_VIDEO_ALBUM)
        || InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_PLAYLIST)
        || InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_MIXED_CONTENT_ALBUM)
        || InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_CONTACT_GROUP)
        || InlineIsEqualGUID(contentType, WPD_CONTENT_TYPE_MEDIA_CAST);
}

bool tryGetStringValue(IPortableDeviceValues* values, const PROPERTYKEY& key, QString& out)
{
    PropVariantGuard guard;
    if (FAILED(values->GetValue(key, &guard.value)))
    {
        return false;
    }
    switch (guard.value.vt)
    {
    case VT_LPWSTR:
        if (guard.value.pwszVal != nullptr)
        {
            out = QString::fromWCharArray(guard.value.pwszVal);
            return true;
        }
        return false;
    case VT_BSTR:
        if (guard.value.bstrVal != nullptr)
        {
            out = QString::fromWCharArray(guard.value.bstrVal,
                                          static_cast<qsizetype>(SysStringLen(guard.value.bstrVal)));
            return true;
        }
        return false;
    default:
        return false;
    }
}

bool tryGetGuidValue(IPortableDeviceValues* values, const PROPERTYKEY& key, GUID& out)
{
    PropVariantGuard guard;
    if (FAILED(values->GetValue(key, &guard.value)) || guard.value.vt != VT_CLSID
        || guard.value.puuid == nullptr)
    {
        return false;
    }
    out = *guard.value.puuid;
    return true;
}

bool tryGetUnsignedValue(IPortableDeviceValues* values, const PROPERTYKEY& key, std::uint64_t& out)
{
    PropVariantGuard guard;
    if (FAILED(values->GetValue(key, &guard.value)))
    {
        return false;
    }
    switch (guard.value.vt)
    {
    case VT_UI8:
        out = guard.value.uhVal.QuadPart;
        return true;
    case VT_I8:
        if (guard.value.hVal.QuadPart >= 0)
        {
            out = static_cast<std::uint64_t>(guard.value.hVal.QuadPart);
            return true;
        }
        return false;
    case VT_UI4:
        out = guard.value.ulVal;
        return true;
    case VT_I4:
        if (guard.value.lVal >= 0)
        {
            out = static_cast<std::uint64_t>(guard.value.lVal);
            return true;
        }
        return false;
    case VT_UI2:
        out = guard.value.uiVal;
        return true;
    case VT_I2:
        if (guard.value.iVal >= 0)
        {
            out = static_cast<std::uint64_t>(guard.value.iVal);
            return true;
        }
        return false;
    case VT_UI1:
        out = guard.value.bVal;
        return true;
    default:
        return false;
    }
}

bool tryGetFileTimeTicks(IPortableDeviceValues* values, const PROPERTYKEY& key, std::int64_t& out)
{
    PropVariantGuard guard;
    if (FAILED(values->GetValue(key, &guard.value)) || guard.value.vt != VT_FILETIME)
    {
        return false;
    }
    const std::uint64_t ticks = (static_cast<std::uint64_t>(guard.value.filetime.dwHighDateTime) << 32)
        | static_cast<std::uint64_t>(guard.value.filetime.dwLowDateTime);
    out = static_cast<std::int64_t>(ticks);
    return true;
}

[[nodiscard]] std::expected<ObjectInfo, QString> getObjectInfo(IPortableDeviceProperties* properties,
                                                                const std::wstring& objectId,
                                                                bool forceDirectory)
{
    auto keys = makeKeyCollection({WPD_OBJECT_NAME, WPD_OBJECT_ORIGINAL_FILE_NAME, WPD_OBJECT_CONTENT_TYPE,
                                   WPD_OBJECT_SIZE, WPD_OBJECT_DATE_MODIFIED, WPD_OBJECT_DATE_CREATED});
    if (!keys)
    {
        return std::unexpected(keys.error());
    }

    Microsoft::WRL::ComPtr<IPortableDeviceValues> values;
    const HRESULT hr = properties->GetValues(objectId.c_str(), keys->Get(), &values);
    if (FAILED(hr) || values == nullptr)
    {
        return std::unexpected(errorForHr(QStringLiteral("Reading MTP object properties"), hr));
    }

    ObjectInfo info;
    info.id = objectId;

    QString originalName;
    QString displayName;
    const bool hasOriginal = tryGetStringValue(values.Get(), WPD_OBJECT_ORIGINAL_FILE_NAME, originalName);
    const bool hasDisplay = tryGetStringValue(values.Get(), WPD_OBJECT_NAME, displayName);
    info.displayName = hasDisplay ? displayName : QString{};
    if (hasOriginal && !originalName.isEmpty())
    {
        info.name = originalName;
    }
    else if (hasDisplay && !displayName.isEmpty())
    {
        info.name = displayName;
    }
    else
    {
        info.name = QString::fromStdWString(objectId);
    }

    GUID contentType{};
    const bool hasContentType = tryGetGuidValue(values.Get(), WPD_OBJECT_CONTENT_TYPE, contentType);
    info.isDirectory = forceDirectory || (hasContentType && isFolderContentType(contentType));

    std::uint64_t size = 0;
    if (tryGetUnsignedValue(values.Get(), WPD_OBJECT_SIZE, size))
    {
        info.size = size;
    }

    std::int64_t ticks = 0;
    if (!tryGetFileTimeTicks(values.Get(), WPD_OBJECT_DATE_MODIFIED, ticks))
    {
        tryGetFileTimeTicks(values.Get(), WPD_OBJECT_DATE_CREATED, ticks);
    }
    info.modifiedTicks = ticks;

    return info;
}

// Enumerates the direct children of one object. Objects whose property
// read fails are skipped (best effort: one broken object must not hide
// the whole folder), enumeration failures are reported.
[[nodiscard]] std::expected<std::vector<ObjectInfo>, QString> enumerateChildren(
    IPortableDeviceContent* content, IPortableDeviceProperties* properties, const std::wstring& parentId,
    bool rootLevel)
{
    if (content == nullptr || properties == nullptr)
    {
        return std::unexpected(QStringLiteral("MTP device is not connected"));
    }

    Microsoft::WRL::ComPtr<IEnumPortableDeviceObjectIDs> enumerator;
    HRESULT hr = content->EnumObjects(0, parentId.c_str(), nullptr, &enumerator);
    if (FAILED(hr) || enumerator == nullptr)
    {
        return std::unexpected(errorForHr(QStringLiteral("Enumerating MTP objects"), hr));
    }

    std::vector<std::wstring> ids;
    constexpr ULONG batchSize = 32;
    while (true)
    {
        std::array<LPWSTR, batchSize> batch{};
        ULONG fetched = 0;
        hr = enumerator->Next(batchSize, batch.data(), &fetched);
        fetched = std::min(fetched, batchSize);
        for (ULONG i = 0; i < fetched; ++i)
        {
            if (batch[i] != nullptr)
            {
                ids.emplace_back(batch[i]);
            }
            CoTaskMemFree(batch[i]);
        }
        if (FAILED(hr))
        {
            return std::unexpected(errorForHr(QStringLiteral("Enumerating MTP objects"), hr));
        }
        if (fetched < batchSize)
        {
            break; // Includes the terminating S_FALSE short read.
        }
    }

    std::vector<ObjectInfo> children;
    children.reserve(ids.size());
    for (const std::wstring& id : ids)
    {
        // Top-level children of the device root are storages, which are
        // directories by definition even when the device reports an
        // unhelpful content type for them.
        if (auto info = getObjectInfo(properties, id, rootLevel); info)
        {
            children.push_back(std::move(*info));
        }
    }
    return children;
}

// Splits a provider path into segments on '/' and '\\'. Empty segments
// (leading, trailing or repeated separators) and "." segments are
// dropped; ".." segments and NUL characters are rejected.
[[nodiscard]] std::expected<QStringList, QString> normalizedSegments(const QString& path)
{
    QStringList segments;
    QString current;
    QString error;
    const auto flushSegment = [&]() {
        if (current.isEmpty() || !error.isEmpty())
        {
            current.clear();
            return;
        }
        // Win32 strips trailing dots/spaces, so ".. " would become "..".
        QString comparable = current;
        while (!comparable.isEmpty() && (comparable.endsWith(u'.') || comparable.endsWith(u' ')))
        {
            comparable.chop(1);
        }
        if (comparable == QStringLiteral(".."))
        {
            error = QStringLiteral("MTP path must not contain '..'");
        }
        else if (comparable != QStringLiteral("."))
        {
            segments.append(current);
        }
        current.clear();
    };
    for (const QChar ch : path)
    {
        if (ch == QChar('\0'))
        {
            return std::unexpected(QStringLiteral("MTP path contains a null character"));
        }
        if (ch == u'/' || ch == u'\\')
        {
            flushSegment();
            if (!error.isEmpty())
            {
                return std::unexpected(error);
            }
        }
        else
        {
            current.append(ch);
        }
    }
    flushSegment();
    if (!error.isEmpty())
    {
        return std::unexpected(error);
    }
    return segments;
}

bool nameMatches(const ObjectInfo& info, const QString& segment, bool caseInsensitive)
{
    const Qt::CaseSensitivity sensitivity = caseInsensitive ? Qt::CaseInsensitive : Qt::CaseSensitive;
    return info.name.compare(segment, sensitivity) == 0
        || (!info.displayName.isEmpty() && info.displayName.compare(segment, sensitivity) == 0);
}

[[nodiscard]] std::optional<ObjectInfo> findChild(const std::vector<ObjectInfo>& children,
                                                  const QString& segment)
{
    for (const ObjectInfo& child : children)
    {
        if (nameMatches(child, segment, false))
        {
            return child;
        }
    }
    for (const ObjectInfo& child : children)
    {
        if (nameMatches(child, segment, true))
        {
            return child;
        }
    }
    for (const ObjectInfo& child : children)
    {
        if (QString::fromStdWString(child.id) == segment)
        {
            return child;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<ObjectInfo> findStorage(const std::vector<ObjectInfo>& storages,
                                                    const QString& segment)
{
    // Storage segments match by friendly name (case-insensitively, like
    // nested objects) or by the storage object ID string (exactly).
    if (std::optional<ObjectInfo> found = findChild(storages, segment); found)
    {
        return found;
    }
    return std::nullopt;
}

ObjectInfo deviceRootInfo()
{
    ObjectInfo info;
    info.id = WPD_DEVICE_OBJECT_ID;
    info.isDirectory = true;
    return info;
}

QString joinedPath(const QStringList& segments)
{
    return QStringLiteral("/%1").arg(segments.join(u'/'));
}

class MtpProvider final : public VfsProvider
{
public:
    explicit MtpProvider(QString authority) : m_authority(std::move(authority))
    {
        ensureComInitialized();
        m_deviceToken = parseDeviceToken(m_authority);
        m_deviceIndex = -1; // resolved lazily against each enumeration
        // A fresh client GUID per provider instance. The SDK client-info
        // block has no dedicated client-ID key, so the GUID is folded
        // into WPD_CLIENT_NAME, which keeps each Open distinguishable.
        (void)CoCreateGuid(&m_clientGuid);
    }

    ~MtpProvider() override
    {
        resetConnection();
    }

    MtpProvider(const MtpProvider&) = delete;
    MtpProvider& operator=(const MtpProvider&) = delete;

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString> listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                               std::uint64_t maxBytes) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;

private:
    [[nodiscard]] std::expected<void, QString> ensureConnected();
    void resetConnection();

    [[nodiscard]] std::expected<std::vector<ObjectInfo>, QString> refreshStorages();
    [[nodiscard]] std::expected<ObjectInfo, QString> resolveStorage(const QString& segment);
    [[nodiscard]] std::expected<ObjectInfo, QString> resolvePath(const QStringList& segments);
    [[nodiscard]] std::expected<ObjectInfo, QString> resolveParentOf(const QStringList& parentSegments);
    [[nodiscard]] std::expected<std::optional<ObjectInfo>, QString> findInParent(const std::wstring& parentId,
                                                                                  const QString& leaf);
    [[nodiscard]] std::expected<void, QString> deleteById(const std::wstring& objectId, bool recursive);

    QString m_authority;
    QString m_deviceToken; // decoded authority token (PnP ID / friendly name / legacy index digits)
    int m_deviceIndex = -1; // last resolved enumeration index, for diagnostics
    GUID m_clientGuid{};
    bool m_connected = false;
    std::thread::id m_connectedThread;
    std::wstring m_pnpDeviceId;
    std::vector<ObjectInfo> m_storages;
    bool m_storagesCached = false;

    // Declaration order matters: members destruct in reverse order, so
    // the transfer-owning interfaces die before the device itself.
    Microsoft::WRL::ComPtr<IPortableDevice> m_device;
    Microsoft::WRL::ComPtr<IPortableDeviceContent> m_content;
    Microsoft::WRL::ComPtr<IPortableDeviceProperties> m_properties;
    Microsoft::WRL::ComPtr<IPortableDeviceResources> m_resources;
};

void MtpProvider::resetConnection()
{
    m_resources.Reset();
    m_properties.Reset();
    m_content.Reset();
    if (m_device != nullptr)
    {
        (void)m_device->Close();
        m_device.Reset();
    }
    m_connected = false;
    m_connectedThread = {};
    m_pnpDeviceId.clear();
    m_storages.clear();
    m_storagesCached = false;
}

std::expected<void, QString> MtpProvider::ensureConnected()
{
    ensureComInitialized();

    if (m_connected && m_device != nullptr && m_content != nullptr && m_properties != nullptr
        && m_resources != nullptr && m_connectedThread == std::this_thread::get_id())
    {
        return {};
    }
    // Not connected yet, half-connected, or connected from another
    // thread: drop any cached COM pointers and reconnect here.
    resetConnection();

    auto devices = enumerateDevices();
    if (!devices)
    {
        return std::unexpected(devices.error());
    }
    // Re-resolve the (possibly stable PnP-ID) token against this fresh
    // enumeration instead of trusting a remembered index.
    const auto resolvedIndex = resolveDeviceToken(m_deviceToken, *devices);
    if (!resolvedIndex)
    {
        return std::unexpected(resolvedIndex.error());
    }
    const std::wstring pnpDeviceId = (*devices)[*resolvedIndex].pnpDeviceId;

    HRESULT hr = CoCreateInstance(CLSID_PortableDevice, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_device));
    if (FAILED(hr) || m_device == nullptr)
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Creating portable device"), hr));
    }

    auto clientInfo = makeValues();
    if (!clientInfo)
    {
        resetConnection();
        return std::unexpected(clientInfo.error());
    }

    std::wstring clientName = L"FileCommander";
    const QString guidText = guidToString(m_clientGuid);
    if (!guidText.isEmpty())
    {
        clientName += L"/" + guidText.toStdWString();
    }
    hr = (*clientInfo)->SetStringValue(WPD_CLIENT_NAME, clientName.c_str());
    if (FAILED(hr))
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP client information"), hr));
    }
    hr = (*clientInfo)->SetUnsignedIntegerValue(WPD_CLIENT_MAJOR_VERSION, 1);
    if (FAILED(hr))
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP client information"), hr));
    }
    hr = (*clientInfo)->SetUnsignedIntegerValue(WPD_CLIENT_MINOR_VERSION, 0);
    if (FAILED(hr))
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP client information"), hr));
    }
    hr = (*clientInfo)->SetUnsignedIntegerValue(WPD_CLIENT_REVISION, 0);
    if (FAILED(hr))
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP client information"), hr));
    }
    hr = (*clientInfo)->SetUnsignedIntegerValue(WPD_CLIENT_DESIRED_ACCESS, GENERIC_READ | GENERIC_WRITE);
    if (FAILED(hr))
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP client information"), hr));
    }
    hr = (*clientInfo)->SetUnsignedIntegerValue(WPD_CLIENT_SHARE_MODE, FILE_SHARE_READ | FILE_SHARE_WRITE);
    if (FAILED(hr))
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP client information"), hr));
    }

    hr = m_device->Open(pnpDeviceId.c_str(), clientInfo->Get());
    if (FAILED(hr))
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Opening MTP device"), hr));
    }

    hr = m_device->Content(&m_content);
    if (FAILED(hr) || m_content == nullptr)
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Opening MTP device content"), hr));
    }
    hr = m_content->Properties(&m_properties);
    if (FAILED(hr) || m_properties == nullptr)
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Opening MTP device properties"), hr));
    }
    hr = m_content->Transfer(&m_resources);
    if (FAILED(hr) || m_resources == nullptr)
    {
        resetConnection();
        return std::unexpected(errorForHr(QStringLiteral("Opening MTP device transfer"), hr));
    }

    m_pnpDeviceId = pnpDeviceId;
    m_deviceIndex = static_cast<int>(*resolvedIndex);
    m_connectedThread = std::this_thread::get_id();
    m_connected = true;
    return {};
}

std::expected<std::vector<ObjectInfo>, QString> MtpProvider::refreshStorages()
{
    auto children = enumerateChildren(m_content.Get(), m_properties.Get(), WPD_DEVICE_OBJECT_ID, true);
    if (!children)
    {
        return std::unexpected(children.error());
    }
    m_storages = *children;
    m_storagesCached = true;
    return children;
}

std::expected<ObjectInfo, QString> MtpProvider::resolveStorage(const QString& segment)
{
    if (m_storagesCached)
    {
        if (std::optional<ObjectInfo> found = findStorage(m_storages, segment))
        {
            return *found;
        }
    }
    // First resolve, or a cache miss: (re)enumerate the device root.
    if (auto storages = refreshStorages(); !storages)
    {
        return std::unexpected(storages.error());
    }
    if (std::optional<ObjectInfo> found = findStorage(m_storages, segment))
    {
        return *found;
    }
    return std::unexpected(QStringLiteral("MTP storage not found: %1").arg(segment));
}

std::expected<ObjectInfo, QString> MtpProvider::resolvePath(const QStringList& segments)
{
    if (segments.isEmpty())
    {
        return deviceRootInfo();
    }

    auto current = resolveStorage(segments.front());
    if (!current)
    {
        return std::unexpected(current.error());
    }

    for (qsizetype i = 1; i < segments.size(); ++i)
    {
        auto children = enumerateChildren(m_content.Get(), m_properties.Get(), current->id, false);
        if (!children)
        {
            return std::unexpected(children.error());
        }
        std::optional<ObjectInfo> next = findChild(*children, segments.at(i));
        if (!next)
        {
            return std::unexpected(QStringLiteral("MTP path not found: %1").arg(joinedPath(segments)));
        }
        current = *next;
    }
    return current;
}

std::expected<ObjectInfo, QString> MtpProvider::resolveParentOf(const QStringList& parentSegments)
{
    if (parentSegments.isEmpty())
    {
        return deviceRootInfo();
    }
    auto parent = resolvePath(parentSegments);
    if (!parent)
    {
        return std::unexpected(parent.error());
    }
    if (!parent->isDirectory)
    {
        return std::unexpected(QStringLiteral("MTP parent is not a directory: %1").arg(joinedPath(parentSegments)));
    }
    return parent;
}

std::expected<std::optional<ObjectInfo>, QString> MtpProvider::findInParent(const std::wstring& parentId,
                                                                             const QString& leaf)
{
    auto children = enumerateChildren(m_content.Get(), m_properties.Get(), parentId, false);
    if (!children)
    {
        return std::unexpected(children.error());
    }
    return findChild(*children, leaf);
}

std::expected<void, QString> MtpProvider::deleteById(const std::wstring& objectId, bool recursive)
{
    auto ids = makePropVariantCollection();
    if (!ids)
    {
        return std::unexpected(ids.error());
    }

    PROPVARIANT value{};
    value.vt = VT_LPWSTR;
    value.pwszVal = const_cast<LPWSTR>(objectId.c_str());
    HRESULT hr = (*ids)->Add(&value);
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Deleting MTP object"), hr));
    }

    PropVariantCollectionPtr results;
    hr = m_content->Delete(recursive ? PORTABLE_DEVICE_DELETE_WITH_RECURSION : PORTABLE_DEVICE_DELETE_NO_RECURSION,
                           ids->Get(), &results);
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Deleting MTP object"), hr));
    }

    if (results != nullptr)
    {
        DWORD count = 0;
        if (SUCCEEDED(results->GetCount(&count)))
        {
            for (DWORD i = 0; i < count; ++i)
            {
                PropVariantGuard result;
                if (SUCCEEDED(results->GetAt(i, &result.value)) && result.value.vt == VT_ERROR
                    && FAILED(result.value.scode))
                {
                    return std::unexpected(errorForHr(QStringLiteral("Deleting MTP object"), result.value.scode));
                }
            }
        }
    }
    return {};
}

std::expected<std::vector<VfsEntryInfo>, QString> MtpProvider::listDirectory(const QString& path)
{
    ensureComInitialized();
    auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }

    if (auto connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }

    if (segments->isEmpty())
    {
        auto storages = refreshStorages();
        if (!storages)
        {
            return std::unexpected(storages.error());
        }
        std::vector<VfsEntryInfo> entries;
        entries.reserve(storages->size());
        for (const ObjectInfo& storage : *storages)
        {
            VfsEntryInfo entry;
            entry.name = storage.name;
            entry.isDirectory = true;
            entry.size = storage.size;
            entry.modifiedTicks = storage.modifiedTicks;
            entry.kind = VfsEntryKind::Directory;
            entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
            entries.push_back(std::move(entry));
        }
        return entries;
    }

    auto resolved = resolvePath(*segments);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }
    if (!resolved->isDirectory)
    {
        return std::unexpected(QStringLiteral("MTP path is not a directory: %1").arg(joinedPath(*segments)));
    }

    auto children = enumerateChildren(m_content.Get(), m_properties.Get(), resolved->id, false);
    if (!children)
    {
        return std::unexpected(children.error());
    }

    std::vector<VfsEntryInfo> entries;
    entries.reserve(children->size());
    for (const ObjectInfo& child : *children)
    {
        VfsEntryInfo entry;
        entry.name = child.name;
        entry.isDirectory = child.isDirectory;
        entry.size = child.size;
        entry.modifiedTicks = child.modifiedTicks;
        entry.kind = child.isDirectory ? VfsEntryKind::Directory : VfsEntryKind::RegularFile;
        entry.attributes = child.isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::expected<QByteArray, QString> MtpProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    ensureComInitialized();
    auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot read the MTP device root as a file"));
    }

    if (auto connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }

    auto resolved = resolvePath(*segments);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }
    if (resolved->isDirectory)
    {
        return std::unexpected(QStringLiteral("Cannot read a directory: %1").arg(joinedPath(*segments)));
    }

    constexpr std::uint64_t unlimitedCap = 512ULL * 1024ULL * 1024ULL;
    const std::uint64_t limit = maxBytes > 0 ? maxBytes : unlimitedCap;
    if (resolved->size > limit)
    {
        return std::unexpected(QStringLiteral("MTP file exceeds the maximum read size: %1")
                                   .arg(joinedPath(*segments)));
    }

    DWORD optimalBufferSize = 0;
    Microsoft::WRL::ComPtr<IStream> stream;
    HRESULT hr = m_resources->GetStream(resolved->id.c_str(), WPD_RESOURCE_DEFAULT, STGM_READ,
                                        &optimalBufferSize, &stream);
    if (FAILED(hr) || stream == nullptr)
    {
        return std::unexpected(errorForHr(QStringLiteral("Opening MTP file for reading"), hr));
    }

    std::uint64_t bufferSize = optimalBufferSize;
    if (bufferSize == 0)
    {
        bufferSize = 64ULL * 1024ULL;
    }
    bufferSize = std::clamp<std::uint64_t>(bufferSize, 4ULL * 1024ULL, 256ULL * 1024ULL);
    std::vector<char> buffer(static_cast<std::size_t>(bufferSize));

    QByteArray data;
    if (resolved->size > 0)
    {
        data.reserve(static_cast<qsizetype>(std::min<std::uint64_t>(resolved->size, 16ULL * 1024ULL * 1024ULL)));
    }

    while (true)
    {
        ULONG readBytes = 0;
        hr = stream->Read(buffer.data(), static_cast<ULONG>(buffer.size()), &readBytes);
        if (readBytes > 0)
        {
            if (static_cast<std::uint64_t>(data.size()) + readBytes > limit)
            {
                return std::unexpected(QStringLiteral("MTP file exceeds the maximum read size: %1")
                                           .arg(joinedPath(*segments)));
            }
            data.append(buffer.data(), static_cast<qsizetype>(readBytes));
        }
        if (FAILED(hr))
        {
            return std::unexpected(errorForHr(QStringLiteral("Reading MTP file"), hr));
        }
        if (readBytes == 0 || hr == S_FALSE)
        {
            break;
        }
    }
    return data;
}

std::expected<void, QString> MtpProvider::writeFile(const QString& path, const QByteArray& data)
{
    ensureComInitialized();
    auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->size() < 2)
    {
        return std::unexpected(QStringLiteral("MTP write path must include a storage: %1")
                                   .arg(joinedPath(*segments)));
    }

    if (auto connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }

    const QString leaf = segments->back();
    auto parent = resolveParentOf(segments->mid(0, segments->size() - 1));
    if (!parent)
    {
        return std::unexpected(parent.error());
    }

    // Most MTP devices refuse to create a second object with an existing
    // name, so an existing file is replaced (an existing folder is not).
    auto existing = findInParent(parent->id, leaf);
    if (!existing)
    {
        return std::unexpected(existing.error());
    }
    if (*existing)
    {
        if ((*existing)->isDirectory)
        {
            return std::unexpected(QStringLiteral("MTP path is a directory: %1").arg(joinedPath(*segments)));
        }
        if (auto deleted = deleteById((*existing)->id, false); !deleted)
        {
            return std::unexpected(deleted.error());
        }
    }

    auto properties = makeValues();
    if (!properties)
    {
        return std::unexpected(properties.error());
    }

    const std::wstring leafWide = leaf.toStdWString();
    HRESULT hr = (*properties)->SetStringValue(WPD_OBJECT_PARENT_ID, parent->id.c_str());
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP file properties"), hr));
    }
    hr = (*properties)->SetStringValue(WPD_OBJECT_NAME, leafWide.c_str());
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP file properties"), hr));
    }
    hr = (*properties)->SetStringValue(WPD_OBJECT_ORIGINAL_FILE_NAME, leafWide.c_str());
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP file properties"), hr));
    }
    hr = (*properties)->SetGuidValue(WPD_OBJECT_CONTENT_TYPE, WPD_CONTENT_TYPE_GENERIC_FILE);
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP file properties"), hr));
    }
    hr = (*properties)->SetUnsignedLargeIntegerValue(WPD_OBJECT_SIZE, static_cast<ULONGLONG>(data.size()));
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP file properties"), hr));
    }

    DWORD optimalBufferSize = 0;
    LPWSTR cookie = nullptr;
    Microsoft::WRL::ComPtr<IStream> stream;
    hr = m_content->CreateObjectWithPropertiesAndData(properties->Get(), &stream, &optimalBufferSize, &cookie);
    const CoTaskStringFree cookieGuard(cookie);
    if (FAILED(hr) || stream == nullptr)
    {
        return std::unexpected(errorForHr(QStringLiteral("Creating MTP file"), hr));
    }

    std::uint64_t chunkSize = optimalBufferSize;
    if (chunkSize == 0)
    {
        chunkSize = 64ULL * 1024ULL;
    }
    chunkSize = std::clamp<std::uint64_t>(chunkSize, 4ULL * 1024ULL, 256ULL * 1024ULL);

    qsizetype offset = 0;
    while (offset < data.size())
    {
        const qsizetype remaining = data.size() - offset;
        const qsizetype chunk = std::min<qsizetype>(static_cast<qsizetype>(chunkSize), remaining);
        ULONG written = 0;
        hr = stream->Write(data.constData() + offset, static_cast<ULONG>(chunk), &written);
        if (FAILED(hr))
        {
            stream.Reset();
            return std::unexpected(errorForHr(QStringLiteral("Writing MTP file"), hr));
        }
        if (written == 0)
        {
            stream.Reset();
            return std::unexpected(QStringLiteral("MTP device accepted no data while writing: %1")
                                       .arg(joinedPath(*segments)));
        }
        offset += static_cast<qsizetype>(written);
    }

    stream.Reset(); // Closing the data stream commits the object.
    return {};
}

std::expected<void, QString> MtpProvider::makeDirectory(const QString& path)
{
    ensureComInitialized();
    auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot create the MTP device root"));
    }
    if (segments->size() < 2)
    {
        return std::unexpected(QStringLiteral("MTP folder path must include a storage: %1")
                                   .arg(joinedPath(*segments)));
    }

    if (auto connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }

    const QString leaf = segments->back();
    auto parent = resolveParentOf(segments->mid(0, segments->size() - 1));
    if (!parent)
    {
        return std::unexpected(parent.error());
    }

    auto existing = findInParent(parent->id, leaf);
    if (!existing)
    {
        return std::unexpected(existing.error());
    }
    if (*existing)
    {
        return std::unexpected(QStringLiteral("MTP path already exists: %1").arg(joinedPath(*segments)));
    }

    auto properties = makeValues();
    if (!properties)
    {
        return std::unexpected(properties.error());
    }

    const std::wstring leafWide = leaf.toStdWString();
    HRESULT hr = (*properties)->SetStringValue(WPD_OBJECT_PARENT_ID, parent->id.c_str());
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP folder properties"), hr));
    }
    hr = (*properties)->SetStringValue(WPD_OBJECT_NAME, leafWide.c_str());
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP folder properties"), hr));
    }
    hr = (*properties)->SetStringValue(WPD_OBJECT_ORIGINAL_FILE_NAME, leafWide.c_str());
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP folder properties"), hr));
    }
    hr = (*properties)->SetGuidValue(WPD_OBJECT_CONTENT_TYPE, WPD_CONTENT_TYPE_FOLDER);
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Preparing MTP folder properties"), hr));
    }

    LPWSTR newObjectId = nullptr;
    hr = m_content->CreateObjectWithPropertiesOnly(properties->Get(), &newObjectId);
    const CoTaskStringFree newObjectIdGuard(newObjectId);
    if (FAILED(hr))
    {
        return std::unexpected(errorForHr(QStringLiteral("Creating MTP folder"), hr));
    }
    return {};
}

std::expected<void, QString> MtpProvider::removePath(const QString& path, bool recursive)
{
    ensureComInitialized();
    auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot remove the MTP device root"));
    }

    if (auto connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }

    auto resolved = resolvePath(*segments);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }

    if (auto deleted = deleteById(resolved->id, recursive); !deleted)
    {
        return std::unexpected(deleted.error());
    }
    if (segments->size() == 1)
    {
        m_storagesCached = false;
        m_storages.clear();
    }
    return {};
}

std::expected<void, QString> MtpProvider::renamePath(const QString& from, const QString& to)
{
    ensureComInitialized();
    auto fromSegments = normalizedSegments(from);
    if (!fromSegments)
    {
        return std::unexpected(fromSegments.error());
    }
    auto toSegments = normalizedSegments(to);
    if (!toSegments)
    {
        return std::unexpected(toSegments.error());
    }
    if (fromSegments->isEmpty() || toSegments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot rename the MTP device root"));
    }

    if (auto connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }

    auto resolved = resolvePath(*fromSegments);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }

    auto fromParent = resolveParentOf(fromSegments->mid(0, fromSegments->size() - 1));
    if (!fromParent)
    {
        return std::unexpected(fromParent.error());
    }
    auto toParent = resolveParentOf(toSegments->mid(0, toSegments->size() - 1));
    if (!toParent)
    {
        return std::unexpected(toParent.error());
    }
    const bool sameParent = fromParent->id == toParent->id;
    const QString leaf = toSegments->back();
    const QString fromLeaf = fromSegments->back();
    const bool leafChanged = fromLeaf.compare(leaf, Qt::CaseInsensitive) != 0;

    auto existing = findInParent(toParent->id, leaf);
    if (!existing)
    {
        return std::unexpected(existing.error());
    }
    if (*existing && (*existing)->id != resolved->id)
    {
        return std::unexpected(QStringLiteral("MTP path already exists: %1").arg(joinedPath(*toSegments)));
    }

    if (!sameParent)
    {
        // Moving between folders. Storages only exist at the device root
        // and objects cannot be moved onto the device root (its children
        // are storages), so both directions are refused up front.
        if (fromSegments->size() == 1)
        {
            return std::unexpected(QStringLiteral("Cannot move an MTP storage into a folder"));
        }
        if (toSegments->size() == 1)
        {
            return std::unexpected(QStringLiteral("Cannot move an MTP object to the device root"));
        }
        if (resolved->isDirectory && toSegments->size() > fromSegments->size())
        {
            bool intoSelf = true;
            for (qsizetype i = 0; i < fromSegments->size(); ++i)
            {
                if (fromSegments->at(i).compare(toSegments->at(i), Qt::CaseInsensitive) != 0)
                {
                    intoSelf = false;
                    break;
                }
            }
            if (intoSelf)
            {
                return std::unexpected(QStringLiteral("Cannot move an MTP folder into itself"));
            }
        }
    }

    // Rename step (name only), extracted so the cross-folder path can
    // roll it back when the subsequent move is rejected by the device.
    const auto applyName = [this](const std::wstring& objectId,
                                  const QString& newLeaf) -> std::expected<void, QString> {
        const std::wstring leafWide = newLeaf.toStdWString();
        auto properties = makeValues();
        if (!properties)
        {
            return std::unexpected(properties.error());
        }
        HRESULT hr = (*properties)->SetStringValue(WPD_OBJECT_NAME, leafWide.c_str());
        if (FAILED(hr))
        {
            return std::unexpected(errorForHr(QStringLiteral("Renaming MTP object"), hr));
        }
        hr = (*properties)->SetStringValue(WPD_OBJECT_ORIGINAL_FILE_NAME, leafWide.c_str());
        if (FAILED(hr))
        {
            // Some devices accept WPD_OBJECT_NAME but reject the original
            // file name; retry with the name alone before giving up.
            auto nameOnly = makeValues();
            if (!nameOnly)
            {
                return std::unexpected(nameOnly.error());
            }
            hr = (*nameOnly)->SetStringValue(WPD_OBJECT_NAME, leafWide.c_str());
            if (FAILED(hr))
            {
                return std::unexpected(errorForHr(QStringLiteral("Renaming MTP object"), hr));
            }
            properties = nameOnly;
        }
        hr = m_properties->SetValues(objectId.c_str(), properties->Get(), nullptr);
        if (FAILED(hr))
        {
            return std::unexpected(errorForHr(QStringLiteral("Renaming MTP object"), hr));
        }
        return {};
    };

    // Move step: a single-property WPD_OBJECT_PARENT_ID change. The
    // per-property result collection is inspected because SetValues can
    // report failure there even when the call itself returns S_OK.
    const auto applyParent = [this](const std::wstring& objectId,
                                    const std::wstring& parentId) -> std::expected<void, QString> {
        auto properties = makeValues();
        if (!properties)
        {
            return std::unexpected(properties.error());
        }
        HRESULT hr = (*properties)->SetStringValue(WPD_OBJECT_PARENT_ID, parentId.c_str());
        if (FAILED(hr))
        {
            return std::unexpected(errorForHr(QStringLiteral("Moving MTP object"), hr));
        }
        ValuesPtr results;
        hr = m_properties->SetValues(objectId.c_str(), properties->Get(), results.GetAddressOf());
        if (FAILED(hr))
        {
            return std::unexpected(errorForHr(QStringLiteral("Moving MTP object"), hr));
        }
        if (results != nullptr)
        {
            DWORD count = 0;
            if (SUCCEEDED(results->GetCount(&count)))
            {
                for (DWORD i = 0; i < count; ++i)
                {
                    PropVariantGuard result;
                    PROPERTYKEY resultKey{};
                    if (SUCCEEDED(results->GetAt(i, &resultKey, &result.value)) && result.value.vt == VT_ERROR
                        && FAILED(result.value.scode))
                    {
                        return std::unexpected(errorForHr(QStringLiteral("Moving MTP object"), result.value.scode));
                    }
                }
            }
        }
        return {};
    };

    if (leafChanged)
    {
        if (auto renamed = applyName(resolved->id, leaf); !renamed)
        {
            return renamed;
        }
    }

    if (!sameParent)
    {
        if (auto moved = applyParent(resolved->id, toParent->id); !moved)
        {
            QString message = moved.error();
            if (leafChanged)
            {
                // The rename already happened in the original folder;
                // try to put the name back so a rejected move leaves the
                // object unchanged, and say so either way.
                const auto restored = applyName(resolved->id, fromLeaf);
                message += restored ? QStringLiteral("; original name restored")
                                    : QStringLiteral("; WARNING: object keeps the new name in its original folder");
            }
            return std::unexpected(message);
        }
    }

    if (fromSegments->size() == 1 && leafChanged)
    {
        m_storagesCached = false;
        m_storages.clear();
    }
    return {};
}

} // namespace

std::unique_ptr<VfsProvider> createMtpProvider(const QString& authority)
{
    ensureComInitialized();
    return std::make_unique<MtpProvider>(authority);
}

QStringList mtpDeviceNames()
{
    ensureComInitialized();
    auto devices = enumerateDevices();
    if (!devices)
    {
        return {};
    }
    QStringList names;
    names.reserve(static_cast<qsizetype>(devices->size()));
    for (std::size_t i = 0; i < devices->size(); ++i)
    {
        const QString& friendlyName = (*devices)[i].friendlyName;
        names.append(friendlyName.isEmpty() ? QStringLiteral("MTP device %1").arg(static_cast<qint64>(i))
                                             : friendlyName);
    }
    return names;
}

QStringList mtpDeviceAuthorities()
{
    ensureComInitialized();
    auto devices = enumerateDevices();
    if (!devices)
    {
        return {};
    }
    QStringList authorities;
    authorities.reserve(static_cast<qsizetype>(devices->size()));
    for (std::size_t i = 0; i < devices->size(); ++i)
    {
        const std::wstring& pnpDeviceId = (*devices)[i].pnpDeviceId;
        if (pnpDeviceId.empty())
        {
            authorities.append(QStringLiteral("mtp://%1").arg(static_cast<qint64>(i)));
        }
        else
        {
            // Percent-encoding keeps the '\' separators of the PnP ID out
            // of the URL path structure; parseDeviceToken decodes it back.
            authorities.append(QStringLiteral("mtp://")
                               + QString::fromUtf8(QUrl::toPercentEncoding(QString::fromStdWString(pnpDeviceId))));
        }
    }
    return authorities;
}

} // namespace fc::win
