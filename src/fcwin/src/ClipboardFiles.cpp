#include "fcwin/ClipboardFiles.h"

#include "fccore/PathUtils.h"

#include <atomic>
#include <cstring>
#include <utility>
#include <vector>

#include <windows.h>
#include <oleidl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

namespace fc::win {
namespace {

// ---------------------------------------------------------------------------
// Minimal IEnumFORMATETC over a fixed FORMATETC list (index-based).
// ---------------------------------------------------------------------------
class FormatEtcEnumerator final : public IEnumFORMATETC
{
public:
    explicit FormatEtcEnumerator(std::vector<FORMATETC> formats)
        : m_formats(std::move(formats))
    {
    }

    ~FormatEtcEnumerator() = default; // COM interfaces have no virtual dtor

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override
    {
        if (output == nullptr)
        {
            return E_INVALIDARG;
        }
        if (iid == IID_IUnknown || iid == IID_IEnumFORMATETC)
        {
            *output = static_cast<IEnumFORMATETC*>(this);
            AddRef();
            return S_OK;
        }
        *output = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(++m_refCount);
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = static_cast<ULONG>(--m_refCount);
        if (remaining == 0)
        {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE Next(ULONG count, FORMATETC* formats, ULONG* fetched) override
    {
        if (fetched != nullptr)
        {
            *fetched = 0;
        }
        if (formats == nullptr)
        {
            return E_INVALIDARG;
        }
        ULONG copied = 0;
        while (copied < count && m_index < m_formats.size())
        {
            formats[copied] = m_formats[m_index++];
            ++copied;
        }
        if (fetched != nullptr)
        {
            *fetched = copied;
        }
        return copied == count ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override
    {
        std::size_t skip = count;
        while (skip > 0 && m_index < m_formats.size())
        {
            ++m_index;
            --skip;
        }
        return skip == 0 ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        m_index = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** output) override
    {
        if (output == nullptr)
        {
            return E_INVALIDARG;
        }
        auto* clone = new FormatEtcEnumerator(m_formats);
        clone->m_index = m_index;
        *output = clone;
        return S_OK;
    }

private:
    std::atomic<long> m_refCount{1};
    std::vector<FORMATETC> m_formats;
    std::size_t m_index = 0;
};

// ---------------------------------------------------------------------------
// IDataObject serving CF_HDROP and the preferred-drop-effect format.
// Header-verified format name: the SDK macro CFSTR_PREFERREDDROPEFFECT is
// "Preferred DropEffect" and that exact string is present in shell32.dll.
// A legacy triple-r "Preferrred DropEffect" alias is also registered and
// served, so targets written against either spelling recognize the data.
// ---------------------------------------------------------------------------
class FileDataObject final : public IDataObject
{
public:
    FileDataObject(QStringList paths, bool moveAction)
        : m_paths(std::move(paths))
        , m_dropEffect(moveAction ? DROPEFFECT_MOVE : DROPEFFECT_COPY)
    {
        // Wide literal of the SDK macro CFSTR_PREFERREDDROPEFFECT (this SDK
        // generation defines no ...W variant of that macro).
        m_preferredFormat = RegisterClipboardFormatW(L"Preferred DropEffect");
        m_preferredAliasFormat = RegisterClipboardFormatW(L"Preferrred DropEffect");
    }

    ~FileDataObject() = default; // COM interfaces have no virtual dtor

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override
    {
        if (output == nullptr)
        {
            return E_INVALIDARG;
        }
        if (iid == IID_IUnknown || iid == IID_IDataObject)
        {
            *output = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *output = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(++m_refCount);
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = static_cast<ULONG>(--m_refCount);
        if (remaining == 0)
        {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override
    {
        if (format == nullptr || medium == nullptr)
        {
            return E_INVALIDARG;
        }
        if (!supports(*format))
        {
            return DV_E_CLIPFORMAT;
        }
        if (format->cfFormat == CF_HDROP)
        {
            return getHDropData(medium);
        }
        return getDropEffectData(medium);
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC* /*format*/, STGMEDIUM* /*medium*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override
    {
        if (format == nullptr)
        {
            return E_INVALIDARG;
        }
        return supports(*format) ? S_OK : DV_E_CLIPFORMAT;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* /*format*/, FORMATETC* /*output*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* /*format*/, STGMEDIUM* /*medium*/, BOOL /*release*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** output) override
    {
        if (output == nullptr)
        {
            return E_INVALIDARG;
        }
        *output = nullptr;
        if (direction != DATADIR_GET)
        {
            return E_INVALIDARG;
        }
        auto* enumerator = new FormatEtcEnumerator(formats());
        *output = enumerator;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC* /*format*/, DWORD /*flags*/,
                                      IAdviseSink* /*sink*/, DWORD* /*connection*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD /*connection*/) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA** /*output*/) override
    {
        return E_NOTIMPL;
    }

private:
    [[nodiscard]] bool isDropEffectFormat(CLIPFORMAT format) const
    {
        return format == m_preferredFormat || format == m_preferredAliasFormat;
    }

    [[nodiscard]] bool supports(const FORMATETC& format) const
    {
        if (format.ptd != nullptr || format.lindex != -1)
        {
            return false;
        }
        if (format.dwAspect != DVASPECT_CONTENT)
        {
            return false;
        }
        if ((format.tymed & TYMED_HGLOBAL) == 0)
        {
            return false;
        }
        return format.cfFormat == CF_HDROP || isDropEffectFormat(format.cfFormat);
    }

    [[nodiscard]] std::vector<FORMATETC> formats() const
    {
        std::vector<FORMATETC> result;
        const auto make = [](CLIPFORMAT clipFormat) {
            FORMATETC format{};
            format.cfFormat = clipFormat;
            format.ptd = nullptr;
            format.dwAspect = DVASPECT_CONTENT;
            format.lindex = -1;
            format.tymed = TYMED_HGLOBAL;
            return format;
        };
        result.push_back(make(CF_HDROP));
        if (m_preferredFormat != 0)
        {
            result.push_back(make(m_preferredFormat));
        }
        if (m_preferredAliasFormat != 0 && m_preferredAliasFormat != m_preferredFormat)
        {
            result.push_back(make(m_preferredAliasFormat));
        }
        return result;
    }

    HRESULT getHDropData(STGMEDIUM* medium)
    {
        std::vector<QString> win32Paths;
        win32Paths.reserve(m_paths.size());
        std::size_t totalChars = 0;
        for (const QString& path : m_paths)
        {
            QString win32Path = toWin32Path(path);
            totalChars += static_cast<std::size_t>(win32Path.size()) + 1;
            win32Paths.push_back(std::move(win32Path));
        }
        const std::size_t bytes = sizeof(DROPFILES) + (totalChars + 1) * sizeof(wchar_t);
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
        if (memory == nullptr)
        {
            return E_OUTOFMEMORY;
        }
        auto* dropFiles = static_cast<DROPFILES*>(GlobalLock(memory));
        if (dropFiles == nullptr)
        {
            GlobalFree(memory);
            return E_OUTOFMEMORY;
        }
        dropFiles->pFiles = static_cast<DWORD>(sizeof(DROPFILES));
        dropFiles->pt.x = 0;
        dropFiles->pt.y = 0;
        dropFiles->fNC = FALSE;
        dropFiles->fWide = TRUE;
        wchar_t* tail = reinterpret_cast<wchar_t*>(reinterpret_cast<BYTE*>(dropFiles) + sizeof(DROPFILES));
        for (const QString& win32Path : win32Paths)
        {
            const std::size_t length = static_cast<std::size_t>(win32Path.size());
            memcpy(tail, win32Path.utf16(), length * sizeof(wchar_t));
            tail += length;
            *tail++ = L'\0';
        }
        *tail = L'\0'; // double-null terminator (already zero-initialized)
        GlobalUnlock(memory);

        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = memory;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }

    [[nodiscard]] HRESULT getDropEffectData(STGMEDIUM* medium) const
    {
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
        if (memory == nullptr)
        {
            return E_OUTOFMEMORY;
        }
        auto* effect = static_cast<DWORD*>(GlobalLock(memory));
        if (effect == nullptr)
        {
            GlobalFree(memory);
            return E_OUTOFMEMORY;
        }
        *effect = static_cast<DWORD>(m_dropEffect);
        GlobalUnlock(memory);

        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = memory;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }

    std::atomic<long> m_refCount{1};
    QStringList m_paths;
    DWORD m_dropEffect;
    CLIPFORMAT m_preferredFormat = 0;
    CLIPFORMAT m_preferredAliasFormat = 0;
};

} // namespace

bool setFileClipboardData(const QStringList& paths, bool moveAction)
{
    if (paths.isEmpty())
    {
        return false;
    }

    // The clipboard data object is owned by this (GUI/STA) thread for as
    // long as it stays on the clipboard, so the OLE apartment must outlive
    // the call: initialize if needed and intentionally never uninitialize.
    const HRESULT initializeResult = OleInitialize(nullptr);
    if (FAILED(initializeResult) && initializeResult != RPC_E_CHANGED_MODE)
    {
        return false;
    }

    auto* dataObject = new FileDataObject(paths, moveAction);
    const HRESULT result = OleSetClipboard(dataObject);
    dataObject->Release(); // balances the constructor's initial reference
    if (FAILED(result))
    {
        return false;
    }
    // Flush so the data survives this process exiting (clipboard rendering
    // materializes the HGLOBAL formats and drops the data-object link).
    const HRESULT flushResult = OleFlushClipboard();
    return SUCCEEDED(flushResult);
}

bool clipboardPreferredEffectIsMove()
{
    if (!OpenClipboard(nullptr))
    {
        return false;
    }
    bool isMove = false;
    const CLIPFORMAT formats[] = {
        static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Preferred DropEffect")),
        static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Preferrred DropEffect")),
    };
    for (const CLIPFORMAT clipFormat : formats)
    {
        if (clipFormat == 0)
        {
            continue;
        }
        HGLOBAL memory = GetClipboardData(clipFormat);
        if (memory == nullptr)
        {
            continue;
        }
        const DWORD* effect = static_cast<const DWORD*>(GlobalLock(memory));
        if (effect != nullptr)
        {
            isMove = (*effect & DROPEFFECT_MOVE) != 0;
            GlobalUnlock(memory);
            break;
        }
    }
    CloseClipboard();
    return isMove;
}

} // namespace fc::win
