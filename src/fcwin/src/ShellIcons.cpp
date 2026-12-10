#include "fcwin/ShellIcons.h"

#include <algorithm>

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
    return std::clamp(pixelSize, 8, 256);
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
    info.bmiHeader.biHeight = -height;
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

} // namespace

QImage shellIconForExtension(QStringView extension, bool directory, int pixelSize)
{
    ensureComInitialized();
    const int size = clampSize(pixelSize);

    QString fakeName = QStringLiteral("placeholder");
    if (!directory && !extension.isEmpty())
    {
        fakeName += u'.' + extension.toString();
    }
    const DWORD attributes = directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    const DWORD flags = SHGFI_ICON | SHGFI_USEFILEATTRIBUTES | (size > 20 ? SHGFI_LARGEICON : SHGFI_SMALLICON);

    SHFILEINFOW info{};
    if (SHGetFileInfoW(reinterpret_cast<LPCWSTR>(fakeName.utf16()),
                       attributes,
                       &info,
                       sizeof(info),
                       flags) == 0 ||
        info.hIcon == nullptr)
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

    Microsoft::WRL::ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(path.utf16()),
                                          nullptr,
                                          IID_PPV_ARGS(&factory))))
    {
        return {};
    }

    HBITMAP bitmap = nullptr;
    SIZE requested{size, size};
    if (FAILED(factory->GetImage(requested, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &bitmap)))
    {
        return {};
    }
    QImage image = imageFromHBitmap(bitmap);
    DeleteObject(bitmap);
    return image;
}

QImage shellThumbnailForPath(const QString& path, int pixelSize)
{
    ensureComInitialized();
    const int size = clampSize(pixelSize);

    Microsoft::WRL::ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(path.utf16()),
                                          nullptr,
                                          IID_PPV_ARGS(&factory))))
    {
        return {};
    }

    HBITMAP bitmap = nullptr;
    SIZE requested{size, size};
    if (FAILED(factory->GetImage(
            requested, SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &bitmap)))
    {
        return {};
    }
    QImage image = imageFromHBitmap(bitmap);
    DeleteObject(bitmap);
    return image;
}

} // namespace fc::win
