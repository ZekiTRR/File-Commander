// Fake Total Commander WDX content plugin used only by
// tst_fcwin's wdxHostLoadsStubPlugin slot. It is a plain Win32 DLL with no
// Qt dependency, deliberately implementing the contract documented in
// fcwin/WdxHost.h:
//   * FT_STRING(3):  buffer receives inline wide text (for the W entry
//     point), NUL-terminated; maxlen is treated as a wchar_t count.
//   * FT_NUMERIC(2): buffer receives an int64.
//   * Two fields: 0 = "Author" (string "Stub Author"),
//                 1 = "Size"   (numeric 4242, units "bytes").
// FT_* constants mirror WdxHost.h (see the uncertainty note there).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace {

constexpr int kFtNoSuchField = 0;
constexpr int kFtNoSuchValue = 1;
constexpr int kFtNumeric = 2;
constexpr int kFtString = 3;

constexpr std::int64_t kStubSizeValue = 4242;

bool copyWideText(void* destination, int maxLenChars, const wchar_t* text)
{
    if (destination == nullptr || maxLenChars <= 0 || text == nullptr)
    {
        return false;
    }
    wchar_t* out = static_cast<wchar_t*>(destination);
    int index = 0;
    while (text[index] != L'\0' && index < maxLenChars - 1)
    {
        out[index] = text[index];
        ++index;
    }
    out[index] = L'\0';
    return true;
}

} // namespace

extern "C" {

__declspec(dllexport) BOOL WINAPI ContentGetSupportedFieldW(int fieldIndex, WCHAR* fieldName, WCHAR* units,
                                                            int maxLen)
{
    if (fieldName == nullptr || units == nullptr || maxLen <= 0)
    {
        return FALSE;
    }

    const wchar_t* name = nullptr;
    const wchar_t* fieldUnits = L"";
    switch (fieldIndex)
    {
    case 0:
        name = L"Author";
        break;
    case 1:
        name = L"Size";
        fieldUnits = L"bytes";
        break;
    default:
        return FALSE;
    }

    if (!copyWideText(fieldName, maxLen, name) || !copyWideText(units, maxLen, fieldUnits))
    {
        return FALSE;
    }
    return TRUE;
}

__declspec(dllexport) int WINAPI ContentGetValueW(HANDLE /*hFile*/, const WCHAR* /*fileName*/, int field, int /*unit*/,
                                                  void* fieldValue, int maxLen, int /*flags*/)
{
    if (fieldValue == nullptr || maxLen <= 0)
    {
        return kFtNoSuchValue;
    }

    switch (field)
    {
    case 0: {
        if (!copyWideText(fieldValue, maxLen, L"Stub Author"))
        {
            return kFtNoSuchValue;
        }
        return kFtString;
    }
    case 1: {
        const int neededChars = static_cast<int>(sizeof(kStubSizeValue) / sizeof(wchar_t));
        if (maxLen < neededChars)
        {
            return kFtNoSuchValue;
        }
        std::memcpy(fieldValue, &kStubSizeValue, sizeof(kStubSizeValue));
        return kFtNumeric;
    }
    default:
        return kFtNoSuchField;
    }
}

__declspec(dllexport) void WINAPI ContentSetDefaultParams(void* /*params*/)
{
    // Records nothing; the host's best-effort call is exercised by loading.
}

} // extern "C"
