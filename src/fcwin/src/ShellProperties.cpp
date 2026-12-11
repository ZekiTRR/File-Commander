#include "fcwin/ShellProperties.h"

#include "fccore/TimeUtils.h"

#include <QDateTime>
#include <QDir>
#include <QStringList>

#include <cstdint>
#include <optional>
#include <vector>

#include <wrl/client.h>

#include <windows.h>
#include <propidl.h>
#include <propkey.h>
#include <propsys.h>
#include <shobjidl.h>

namespace fc::win {
namespace {

// Per-call COM init (MTA) so this is safe from any thread, including worker
// threads with no apartment yet. RPC_E_CHANGED_MODE means the thread already
// lives in an STA apartment (e.g. the Qt main thread): the shell objects
// still work in that apartment, but we must not CoUninitialize() it.
class ComApartment final
{
public:
    ComApartment()
        : m_result(CoInitializeEx(nullptr, COINIT_MULTITHREADED))
    {
    }

    ~ComApartment()
    {
        if (SUCCEEDED(m_result))
        {
            CoUninitialize();
        }
    }

    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;

    [[nodiscard]] bool usable() const noexcept
    {
        return SUCCEEDED(m_result) || m_result == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT m_result;
};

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

// Shell property keys, defined locally via the INIT_PKEY_* initializers
// from <propkey.h> (the PKEY_* symbols themselves are only extern unless
// INITGUID is defined in one TU). Note the SDK's canonical names differ
// from the loose names in the spec for four properties:
//   System.Photo.Make   == System.Photo.CameraManufacturer (EXIF tag 271)
//   System.Photo.Model  == System.Photo.CameraModel        (EXIF tag 272)
//   System.Music.Album  == System.Music.AlbumTitle         (PIDSI_MUSIC_ALBUM)
//   System.Music.Year   == System.Media.Year               (PIDSI_MUSIC_YEAR)
constexpr PROPERTYKEY kDateTaken = INIT_PKEY_Photo_DateTaken;
constexpr PROPERTYKEY kDateEncoded = INIT_PKEY_Media_DateEncoded;
constexpr PROPERTYKEY kMake = INIT_PKEY_Photo_CameraManufacturer;
constexpr PROPERTYKEY kModel = INIT_PKEY_Photo_CameraModel;
constexpr PROPERTYKEY kImageWidth = INIT_PKEY_Image_HorizontalSize;
constexpr PROPERTYKEY kImageHeight = INIT_PKEY_Image_VerticalSize;
constexpr PROPERTYKEY kDuration = INIT_PKEY_Media_Duration;
constexpr PROPERTYKEY kFrameWidth = INIT_PKEY_Video_FrameWidth;
constexpr PROPERTYKEY kFrameHeight = INIT_PKEY_Video_FrameHeight;
constexpr PROPERTYKEY kTitle = INIT_PKEY_Title;
constexpr PROPERTYKEY kArtist = INIT_PKEY_Music_Artist;
constexpr PROPERTYKEY kAlbum = INIT_PKEY_Music_AlbumTitle;
constexpr PROPERTYKEY kYear = INIT_PKEY_Media_Year;
constexpr PROPERTYKEY kTrackNumber = INIT_PKEY_Music_TrackNumber;

std::optional<QString> readStringProperty(IPropertyStore* store, const PROPERTYKEY& key)
{
    if (store == nullptr)
    {
        return std::nullopt;
    }
    PropVariantGuard value;
    if (FAILED(store->GetValue(key, &value.value)) || value.value.vt == VT_EMPTY)
    {
        return std::nullopt;
    }

    QString result;
    switch (value.value.vt)
    {
    case VT_LPWSTR:
        if (value.value.pwszVal != nullptr)
        {
            result = QString::fromWCharArray(value.value.pwszVal);
        }
        break;
    case VT_BSTR:
        if (value.value.bstrVal != nullptr)
        {
            result = QString::fromWCharArray(value.value.bstrVal,
                                             static_cast<qsizetype>(SysStringLen(value.value.bstrVal)));
        }
        break;
    case VT_LPSTR:
        if (value.value.pszVal != nullptr)
        {
            result = QString::fromLocal8Bit(value.value.pszVal);
        }
        break;
    case VT_VECTOR | VT_LPWSTR:
    {
        QStringList parts;
        const ULONG count = value.value.calpwstr.cElems;
        for (ULONG i = 0; i < count; ++i)
        {
            const wchar_t* const element = value.value.calpwstr.pElems != nullptr ? value.value.calpwstr.pElems[i] : nullptr;
            if (element != nullptr)
            {
                const QString part = QString::fromWCharArray(element).trimmed();
                if (!part.isEmpty())
                {
                    parts.push_back(part);
                }
            }
        }
        result = parts.join(QStringLiteral("; "));
        break;
    }
    case VT_VECTOR | VT_BSTR:
    {
        QStringList parts;
        const ULONG count = value.value.cabstr.cElems;
        for (ULONG i = 0; i < count; ++i)
        {
            const BSTR element = value.value.cabstr.pElems != nullptr ? value.value.cabstr.pElems[i] : nullptr;
            if (element != nullptr)
            {
                const QString part =
                    QString::fromWCharArray(element, static_cast<qsizetype>(SysStringLen(element))).trimmed();
                if (!part.isEmpty())
                {
                    parts.push_back(part);
                }
            }
        }
        result = parts.join(QStringLiteral("; "));
        break;
    }
    default:
        break;
    }

    result = result.trimmed();
    if (result.isEmpty())
    {
        return std::nullopt;
    }
    return result;
}

std::optional<std::int64_t> readIntegerProperty(IPropertyStore* store, const PROPERTYKEY& key)
{
    if (store == nullptr)
    {
        return std::nullopt;
    }
    PropVariantGuard value;
    if (FAILED(store->GetValue(key, &value.value)) || value.value.vt == VT_EMPTY)
    {
        return std::nullopt;
    }

    switch (value.value.vt)
    {
    case VT_UI4:
        return static_cast<std::int64_t>(value.value.ulVal);
    case VT_UI8:
        return static_cast<std::int64_t>(value.value.uhVal.QuadPart);
    case VT_I4:
        return static_cast<std::int64_t>(value.value.lVal);
    case VT_I8:
        return static_cast<std::int64_t>(value.value.hVal.QuadPart);
    case VT_UI2:
        return static_cast<std::int64_t>(value.value.uiVal);
    case VT_I2:
        return static_cast<std::int64_t>(value.value.iVal);
    case VT_UINT:
        return static_cast<std::int64_t>(value.value.uintVal);
    case VT_INT:
        return static_cast<std::int64_t>(value.value.intVal);
    default:
        return std::nullopt;
    }
}

std::optional<QString> readDateTimeProperty(IPropertyStore* store, const PROPERTYKEY& key)
{
    if (store == nullptr)
    {
        return std::nullopt;
    }
    PropVariantGuard value;
    if (FAILED(store->GetValue(key, &value.value)) || value.value.vt == VT_EMPTY)
    {
        return std::nullopt;
    }

    QDateTime dateTime;
    if (value.value.vt == VT_FILETIME)
    {
        const std::int64_t ticks =
            (static_cast<std::int64_t>(value.value.filetime.dwHighDateTime) << 32) |
            static_cast<std::int64_t>(value.value.filetime.dwLowDateTime);
        dateTime = fileTimeToDateTime(ticks);
    }
    else if (value.value.vt == VT_DATE)
    {
        // OLE Automation date: days since 1899-12-30. 25569 days = Unix epoch.
        const std::int64_t millis = static_cast<std::int64_t>((value.value.date + 25569.0) * 86400000.0);
        dateTime = QDateTime::fromMSecsSinceEpoch(millis);
    }
    else
    {
        return std::nullopt;
    }
    if (!dateTime.isValid())
    {
        return std::nullopt;
    }
    // FILETIME is UTC; report the local wall-clock time per spec.
    return dateTime.toLocalTime().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss"));
}

void insertString(QMap<QString, QString>& properties, const QString& key, const std::optional<QString>& value)
{
    if (value.has_value() && !value->isEmpty())
    {
        properties.insert(key, *value);
    }
}

void insertInteger(QMap<QString, QString>& properties, const QString& key, const std::optional<std::int64_t>& value)
{
    if (value.has_value() && *value > 0)
    {
        properties.insert(key, QString::number(*value));
    }
}

} // namespace

QMap<QString, QString> shellFileProperties(const QString& path)
{
    QMap<QString, QString> properties;
    if (path.isEmpty())
    {
        return properties;
    }

    ComApartment com;
    if (!com.usable())
    {
        return properties;
    }

    // Shell parsing names want native separators; a \\?\ prefix is not a
    // valid parsing name (same note as FileOps.cpp::recyclePaths).
    const QString nativePath = QDir::toNativeSeparators(path);
    Microsoft::WRL::ComPtr<IShellItem2> shellItem;
    if (FAILED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(nativePath.utf16()),
                                          nullptr,
                                          IID_PPV_ARGS(&shellItem))) ||
        shellItem == nullptr)
    {
        return properties;
    }

    Microsoft::WRL::ComPtr<IPropertyStore> store;
    if (FAILED(shellItem->GetPropertyStore(GPS_DEFAULT, IID_PPV_ARGS(&store))) || store == nullptr)
    {
        return properties;
    }
    IPropertyStore* const rawStore = store.Get();

    // --- Date taken (EXIF), falling back to the media encoding date. ---
    std::optional<QString> dateTaken = readDateTimeProperty(rawStore, kDateTaken);
    if (!dateTaken.has_value())
    {
        dateTaken = readDateTimeProperty(rawStore, kDateEncoded);
    }
    if (dateTaken.has_value() && !dateTaken->isEmpty())
    {
        properties.insert(QStringLiteral("exif.datetime"), *dateTaken);
        properties.insert(QStringLiteral("shell.datetaken"), *dateTaken);
    }

    // --- EXIF make/model and dimensions. ---
    insertString(properties, QStringLiteral("exif.make"), readStringProperty(rawStore, kMake));
    insertString(properties, QStringLiteral("exif.model"), readStringProperty(rawStore, kModel));

    const std::optional<std::int64_t> imageWidth = readIntegerProperty(rawStore, kImageWidth);
    const std::optional<std::int64_t> imageHeight = readIntegerProperty(rawStore, kImageHeight);
    insertInteger(properties, QStringLiteral("exif.width"), imageWidth);
    insertInteger(properties, QStringLiteral("exif.height"), imageHeight);
    if (imageWidth.has_value() && *imageWidth > 0)
    {
        properties.insert(QStringLiteral("shell.width"), QString::number(*imageWidth));
    }
    if (imageHeight.has_value() && *imageHeight > 0)
    {
        properties.insert(QStringLiteral("shell.height"), QString::number(*imageHeight));
    }

    // --- Media: duration (100-ns units -> whole seconds) and frame size. ---
    std::optional<std::int64_t> durationSeconds;
    if (const std::optional<std::int64_t> duration = readIntegerProperty(rawStore, kDuration);
        duration.has_value() && *duration > 0)
    {
        durationSeconds = *duration / 10000000;
    }
    insertInteger(properties, QStringLiteral("media.duration"), durationSeconds);
    insertInteger(properties, QStringLiteral("audio.duration"), durationSeconds);

    std::optional<std::int64_t> mediaWidth = readIntegerProperty(rawStore, kFrameWidth);
    if (!mediaWidth.has_value() || *mediaWidth <= 0)
    {
        mediaWidth = imageWidth;
    }
    std::optional<std::int64_t> mediaHeight = readIntegerProperty(rawStore, kFrameHeight);
    if (!mediaHeight.has_value() || *mediaHeight <= 0)
    {
        mediaHeight = imageHeight;
    }
    insertInteger(properties, QStringLiteral("media.width"), mediaWidth);
    insertInteger(properties, QStringLiteral("media.height"), mediaHeight);

    // --- Audio tags. ---
    insertString(properties, QStringLiteral("audio.title"), readStringProperty(rawStore, kTitle));
    insertString(properties, QStringLiteral("audio.artist"), readStringProperty(rawStore, kArtist));
    insertString(properties, QStringLiteral("audio.album"), readStringProperty(rawStore, kAlbum));
    insertInteger(properties, QStringLiteral("audio.year"), readIntegerProperty(rawStore, kYear));
    insertInteger(properties, QStringLiteral("audio.track"), readIntegerProperty(rawStore, kTrackNumber));

    return properties;
}

} // namespace fc::win
