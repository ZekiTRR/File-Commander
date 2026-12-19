// Fake Total Commander WDX content plugin used only by
// tst_fcwin's wdxHostLoadsStubPlugin slot. It is a plain Win32 DLL with no
// Qt dependency, implementing the official contplug.h ABI:
//   * ContentGetSupportedFieldW returns the official ft_* field types:
//       index 0: "Author" -> ft_string (8)
//       index 1: "Size" (units "bytes") -> ft_numeric_64 (2)
//     anything else -> ft_nomorefields (0)
//   * ContentGetValueW uses the official 6-argument content ABI (no file
//     handle parameter; the file name identifies the target) and treats
//     maxlen as a byte count (as TC does):
//       field 0: writes a wide NUL-terminated string and returns ft_stringw (11)
//       field 1: writes an int64 and returns ft_numeric_64 (2)
//       other fields: returns ft_nosuchfield (-1)
//   * ContentSetDefaultParams is exported with the official
//     ContentDefaultParamStruct* signature (not inspected here).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <cstdint>
#include <cstring>

namespace {

constexpr int kFtNoMoreFields = 0;
constexpr int kFtNumeric64 = 2;
constexpr int kFtString = 8;
constexpr int kFtStringW = 11;
constexpr int kFtNoSuchField = -1;
constexpr int kFtFieldEmpty = -3;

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

__declspec(dllexport) int WINAPI ContentGetSupportedFieldW(int fieldIndex, WCHAR* fieldName, WCHAR* units,
                                                            int maxLen)
{
    if (fieldName == nullptr || units == nullptr || maxLen <= 0)
    {
        return kFtNoMoreFields;
    }

    const wchar_t* name = nullptr;
    const wchar_t* fieldUnits = L"";
    int fieldType = kFtNoMoreFields;
    switch (fieldIndex)
    {
    case 0:
        name = L"Author";
        fieldType = kFtString;
        break;
    case 1:
        name = L"Size";
        fieldUnits = L"bytes";
        fieldType = kFtNumeric64;
        break;
    default:
        return kFtNoMoreFields;
    }

    // TC passes maxlen in bytes for the W entry point, but some hosts pass
    // characters; dividing by sizeof(WCHAR) is safe in both cases.
    const int maxChars = maxLen / static_cast<int>(sizeof(WCHAR));
    if (!copyWideText(fieldName, maxChars, name) || !copyWideText(units, maxChars, fieldUnits))
    {
        return kFtNoMoreFields;
    }
    return fieldType;
}

__declspec(dllexport) int WINAPI ContentGetValueW(WCHAR* /*fileName*/, int field, int /*unit*/,
                                                  void* fieldValue, int maxLen, int /*flags*/)
{
    if (fieldValue == nullptr || maxLen <= 0)
    {
        return kFtFieldEmpty;
    }

    switch (field)
    {
    case 0: {
        const int maxChars = maxLen / static_cast<int>(sizeof(WCHAR));
        if (!copyWideText(fieldValue, maxChars, L"Stub Author"))
        {
            return kFtFieldEmpty;
        }
        return kFtStringW;
    }
    case 1: {
        if (maxLen < static_cast<int>(sizeof(kStubSizeValue)))
        {
            return kFtFieldEmpty;
        }
        std::memcpy(fieldValue, &kStubSizeValue, sizeof(kStubSizeValue));
        return kFtNumeric64;
    }
    default:
        return kFtNoSuchField;
    }
}

__declspec(dllexport) void WINAPI ContentSetDefaultParams(void* /*params*/)
{
    // Records nothing; the host's call is exercised by loading.
}

} // extern "C"
