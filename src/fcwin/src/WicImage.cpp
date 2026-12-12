#include "fcwin/WicImage.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstring>

namespace fc::win {
namespace {

using Microsoft::WRL::ComPtr;

struct ComInitializer
{
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool initialized = SUCCEEDED(result);
    ~ComInitializer()
    {
        if (initialized)
        {
            CoUninitialize();
        }
    }
};

} // namespace

QImage decodeImageWithWic(const QByteArray& data)
{
    if (data.isEmpty())
    {
        return {};
    }
    const ComInitializer com;
    if (FAILED(com.result) && com.result != RPC_E_CHANGED_MODE)
    {
        return {};
    }

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))))
    {
        return {};
    }

    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(data.size()));
    if (memory == nullptr)
    {
        return {};
    }
    void* locked = GlobalLock(memory);
    if (locked == nullptr)
    {
        GlobalFree(memory);
        return {};
    }
    std::memcpy(locked, data.constData(), static_cast<std::size_t>(data.size()));
    GlobalUnlock(memory);

    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(memory, TRUE, &stream)))
    {
        return {}; // stream creation failed; the global block was not adopted
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                &decoder)))
    {
        return {};
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)))
    {
        return {};
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)))
    {
        return {};
    }
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom)))
    {
        return {};
    }

    UINT width = 0;
    UINT height = 0;
    if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0)
    {
        return {};
    }
    const std::uint64_t pixelCount = static_cast<std::uint64_t>(width) * height;
    if (pixelCount > 268'435'456ULL) // 256 Mpx sanity bound
    {
        return {};
    }
    const qsizetype rowBytes = static_cast<qsizetype>(width) * 4;
    QByteArray pixels(rowBytes * static_cast<qsizetype>(height), Qt::Uninitialized);
    if (FAILED(converter->CopyPixels(nullptr, static_cast<UINT>(rowBytes),
                                     static_cast<UINT>(pixels.size()),
                                     reinterpret_cast<BYTE*>(pixels.data()))))
    {
        return {};
    }
    const QImage image(reinterpret_cast<const uchar*>(pixels.constData()), static_cast<int>(width),
                       static_cast<int>(height), rowBytes, QImage::Format_RGBA8888);
    return image.copy();
}

} // namespace fc::win
