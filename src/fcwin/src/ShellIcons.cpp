#include "fcwin/ShellIcons.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <utility>

#include <wrl/client.h>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace fc::win {
namespace {

// One COM apartment per worker thread, initialized on first use and torn
// down when the thread exits.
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

int clampSize(int pixelSize) noexcept
{
    return std::clamp(pixelSize, 8, 512);
}

QImage imageFromHIcon(HICON icon, int size)
{
    if (icon == nullptr || size <= 0)
    {
        return {};
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size; // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    HDC dc = CreateCompatibleDC(nullptr);
    if (dc == nullptr)
    {
        return {};
    }
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib == nullptr || bits == nullptr)
    {
        if (dib != nullptr)
        {
            DeleteObject(dib);
        }
        DeleteDC(dc);
        return {};
    }
    const HGDIOBJ old = SelectObject(dc, dib);
    DrawIconEx(dc, 0, 0, icon, size, size, 0, nullptr, DI_NORMAL);
    SelectObject(dc, old);

    QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
    memcpy(image.bits(), bits, static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4);

    DeleteObject(dib);
    DeleteDC(dc);
    return image;
}

QImage imageFromHBitmap(HBITMAP bitmap)
{
    if (bitmap == nullptr)
    {
        return {};
    }
    BITMAP bitmapInfo{};
    if (GetObjectW(bitmap, sizeof(bitmapInfo), &bitmapInfo) == 0)
    {
        return {};
    }
    const int width = bitmapInfo.bmWidth;
    const int height = bitmapInfo.bmHeight;
    if (width <= 0 || height <= 0)
    {
        return {};
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height; // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
    HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, bitmap, 0, static_cast<UINT>(height), image.bits(), &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines == 0)
    {
        return {};
    }

    // Some shell bitmaps carry no alpha channel; treat them as opaque.
    const auto* pixels = reinterpret_cast<const QRgb*>(image.constBits());
    const qsizetype total = static_cast<qsizetype>(width) * height;
    for (qsizetype i = 0; i < total; ++i)
    {
        if (qAlpha(pixels[i]) != 0)
        {
            return image;
        }
    }
    return image.convertToFormat(QImage::Format_RGB32);
}

QImage iconFromFactory(const QString& path, int size, bool thumbnailOnly)
{
    Microsoft::WRL::ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(path.utf16()), nullptr,
                                           IID_PPV_ARGS(&factory))))
    {
        return {};
    }
    HBITMAP bitmap = nullptr;
    SIZE requested{size, size};
    const SIIGBF flags = thumbnailOnly ? (SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK)
                                       : (SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK);
    if (FAILED(factory->GetImage(requested, flags, &bitmap)))
    {
        return {};
    }
    QImage image = imageFromHBitmap(bitmap);
    DeleteObject(bitmap);
    return image;
}

// Extracts an icon resource (exe/dll/ico) at the exact requested size via
// PrivateExtractIconsW, which picks the best embedded image (256px PNGs in
// modern resources) instead of stretching the 32px SHGFI icon.
QImage iconFromResourceFile(const QString& path, int resourceIndex, int size)
{
    HICON icon = nullptr;
    const UINT extracted = PrivateExtractIconsW(reinterpret_cast<LPCWSTR>(path.utf16()), resourceIndex, size,
                                                size, &icon, nullptr, 1, LR_DEFAULTCOLOR);
    if (extracted == 0 || icon == nullptr)
    {
        return {};
    }
    QImage image = imageFromHIcon(icon, size);
    DestroyIcon(icon);
    return image;
}

struct HKeyCloser
{
    void operator()(HKEY handle) const noexcept
    {
        if (handle != nullptr)
        {
            RegCloseKey(handle);
        }
    }
};
using UniqueHKey = std::unique_ptr<std::remove_pointer_t<HKEY>, HKeyCloser>;

std::optional<QString> registryDefaultValue(HKEY root, const QString& subKey)
{
    HKEY rawKey = nullptr;
    if (RegOpenKeyExW(root, reinterpret_cast<LPCWSTR>(subKey.utf16()), 0, KEY_QUERY_VALUE, &rawKey) != ERROR_SUCCESS
        || rawKey == nullptr)
    {
        return std::nullopt;
    }
    const UniqueHKey key(rawKey);
    std::array<wchar_t, 1024> buffer{};
    DWORD bytes = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    if (RegQueryValueExW(key.get(), nullptr, nullptr, nullptr,
                         reinterpret_cast<LPBYTE>(buffer.data()), &bytes)
        != ERROR_SUCCESS)
    {
        return std::nullopt;
    }
    return QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(bytes / sizeof(wchar_t)));
}

struct DefaultIconRef
{
    QString path;
    int index = 0;
};

// Resolves HKCR\.<ext> -> ProgID -> DefaultIcon ("path,index"), the same
// association the shell uses, so we can extract the best-size resource icon.
std::optional<DefaultIconRef> resolveDefaultIcon(const QString& extension)
{
    QString ext = extension;
    if (!ext.startsWith(u'.'))
    {
        ext.prepend(u'.');
    }
    const std::optional<QString> progId = registryDefaultValue(HKEY_CLASSES_ROOT, ext);
    if (!progId || progId->isEmpty())
    {
        return std::nullopt;
    }
    const std::optional<QString> raw = registryDefaultValue(HKEY_CLASSES_ROOT, *progId + QStringLiteral("\\DefaultIcon"));
    if (!raw || raw->isEmpty())
    {
        return std::nullopt;
    }

    QString value = *raw;
    QString pathPart;
    int index = 0;
    if (value.startsWith(u'"'))
    {
        const qsizetype closeQuote = value.indexOf(u'"', 1);
        if (closeQuote < 0)
        {
            return std::nullopt;
        }
        pathPart = value.mid(1, closeQuote - 1);
        const QString tail = value.mid(closeQuote + 1).trimmed();
        if (tail.startsWith(u','))
        {
            index = tail.mid(1).trimmed().toInt();
        }
    }
    else
    {
        const qsizetype comma = value.lastIndexOf(u',');
        bool indexOk = false;
        int parsedIndex = 0;
        if (comma >= 0)
        {
            parsedIndex = value.mid(comma + 1).trimmed().toInt(&indexOk);
        }
        if (comma >= 0 && indexOk)
        {
            pathPart = value.left(comma);
            index = parsedIndex;
        }
        else
        {
            pathPart = value;
        }
    }

    std::array<wchar_t, 1024> expanded{};
    const DWORD expandedLength =
        ExpandEnvironmentStringsW(reinterpret_cast<LPCWSTR>(pathPart.utf16()), expanded.data(),
                                  static_cast<DWORD>(expanded.size()));
    if (expandedLength == 0 || expandedLength >= expanded.size())
    {
        return std::nullopt;
    }
    return DefaultIconRef{QString::fromWCharArray(expanded.data()), index};
}

// Resolves a .lnk shortcut to its target path (empty when not a valid link).
QString resolveShortcutTarget(const QString& linkPath)
{
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
    {
        return {};
    }
    Microsoft::WRL::ComPtr<IPersistFile> persistFile;
    if (FAILED(link.As(&persistFile))
        || FAILED(persistFile->Load(reinterpret_cast<LPCWSTR>(linkPath.utf16()), STGM_READ)))
    {
        return {};
    }
    std::array<wchar_t, MAX_PATH> target{};
    WIN32_FIND_DATAW findData{};
    if (FAILED(link->GetPath(target.data(), static_cast<int>(target.size()), &findData, SLGP_UNCPRIORITY))
        || target[0] == L'\0')
    {
        return {};
    }
    QString result = QString::fromWCharArray(target.data());
    const QFileInfo info(result);
    if (!info.isAbsolute())
    {
        const QString linkDir = linkPath.left(linkPath.lastIndexOf(u'\\'));
        result = QDir::cleanPath(linkDir + u'/' + result);
    }
    return result;
}

QImage shellIconForPathInternal(const QString& path, int size, int depth);

QImage shellIconForPathInternal(const QString& rawPath, int size, int depth)
{
    // The shell factories and PrivateExtractIconsW are picky about path
    // separators; normalize to native form once (panel paths use '/').
    const QString path = QDir::toNativeSeparators(rawPath);

    if (QImage image = iconFromFactory(path, size, false); !image.isNull())
    {
        return image;
    }

    const QString lowerPath = path.toLower();
    if (depth < 2 && lowerPath.endsWith(QStringLiteral(".lnk")))
    {
        const QString target = resolveShortcutTarget(path);
        if (!target.isEmpty() && target.compare(path, Qt::CaseInsensitive) != 0)
        {
            if (QImage image = shellIconForPathInternal(target, size, depth + 1); !image.isNull())
            {
                return image;
            }
        }
    }

    if (QImage image = iconFromResourceFile(path, 0, size); !image.isNull())
    {
        return image;
    }

    // SHGetFileInfo on the real path: generic associated icon (covers .dll
    // files whose factory call fails, and broken shortcuts).
    SHFILEINFOW info{};
    const DWORD pathAttributes = QFileInfo(path).isDir() ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    if (SHGetFileInfoW(reinterpret_cast<LPCWSTR>(path.utf16()), pathAttributes, &info, sizeof(info),
                       SHGFI_ICON | SHGFI_LARGEICON)
        != 0
        && info.hIcon != nullptr)
    {
        QImage image = imageFromHIcon(info.hIcon, size);
        DestroyIcon(info.hIcon);
        if (!image.isNull())
        {
            return image;
        }
    }
    return {};
}

} // namespace

QImage shellIconForExtension(QStringView extension, bool directory, int pixelSize)
{
    ensureComInitialized();
    const int size = clampSize(pixelSize);

    if (directory)
    {
        // The shell folder icon at master size via the image factory on a
        // real folder (a drive root would yield the drive icon instead);
        // falls back to the classic SHGFI path below.
        if (QImage image = iconFromFactory(QStringLiteral("C:\\Windows"), size, false); !image.isNull())
        {
            return image;
        }
    }
    else if (!extension.isEmpty())
    {
        if (const std::optional<DefaultIconRef> ref = resolveDefaultIcon(extension.toString()))
        {
            if (QImage image = iconFromResourceFile(ref->path, ref->index, size); !image.isNull())
            {
                return image;
            }
        }
    }

    QString fakeName = QStringLiteral("placeholder");
    if (!directory && !extension.isEmpty())
    {
        fakeName += u'.' + extension.toString();
    }
    const DWORD attributes = directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    const DWORD flags = SHGFI_ICON | SHGFI_USEFILEATTRIBUTES | (size > 20 ? SHGFI_LARGEICON : SHGFI_SMALLICON);

    SHFILEINFOW info{};
    if (SHGetFileInfoW(reinterpret_cast<LPCWSTR>(fakeName.utf16()), attributes, &info, sizeof(info), flags) == 0
        || info.hIcon == nullptr)
    {
        return {};
    }
    QImage image = imageFromHIcon(info.hIcon, size);
    DestroyIcon(info.hIcon);
    return image;
}

QImage shellIconForPath(const QString& path, int pixelSize)
{
    ensureComInitialized();
    const int size = clampSize(pixelSize);
    QImage image = shellIconForPathInternal(path, size, 0);
    if (!image.isNull())
    {
        return image;
    }
    const QString extension = QFileInfo(path).suffix();
    return shellIconForExtension(extension, false, size);
}

QImage shellThumbnailForPath(const QString& path, int pixelSize)
{
    ensureComInitialized();
    const int size = clampSize(pixelSize);
    return iconFromFactory(path, size, true);
}

QImage recycleBinIcon(int pixelSize)
{
    ensureComInitialized();
    const int size = clampSize(pixelSize);
    SHSTOCKICONINFO info{};
    info.cbSize = sizeof(info);
    if (SUCCEEDED(SHGetStockIconInfo(SIID_RECYCLER, SHGSI_ICON | SHGSI_LARGEICON, &info))
        && info.hIcon != nullptr)
    {
        const QImage image = imageFromHIcon(info.hIcon, size);
        DestroyIcon(info.hIcon);
        if (!image.isNull())
        {
            return image;
        }
    }
    return {};
}

} // namespace fc::win
