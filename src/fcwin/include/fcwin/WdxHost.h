#pragma once

#include <QList>
#include <QString>
#include <QVariant>

#include <expected>

// Host loader for Total Commander (TC) WDX content plugins, step 1: load a
// 64-bit plugin DLL, enumerate its supported fields, and fetch one field
// value for one file. This is intentionally a thin, synchronous wrapper
// around the plugin's C exports; no caching, threading, or unit handling
// beyond passing the requested unit index through.
//
// TC WDX entry points used here:
//   ContentGetSupportedFieldW / ContentGetSupportedField (field enumeration)
//   ContentGetValueW / ContentGetValue                   (value lookup)
//   ContentSetDefaultParams                              (optional, best effort)
//
// FT_* result codes returned by ContentGetValue(W). These are the values
// from TC's plugin documentation as given for this implementation:
//   FT_NOSUCHFIELD   field index does not exist          -> error
//   FT_NO_SUCH_VALUE field exists, no value for this file -> error
//   FT_NUMERIC       buffer holds a qint64
//   FT_STRING        buffer holds inline NUL-terminated text (see below)
//   FT_FILESIZ       buffer holds a qint64 (file size)
//   FT_DATE          buffer holds a FILETIME (see below)
//   FT_TIME          buffer holds a FILETIME
//   FT_DATETIME      buffer holds a FILETIME
//   FT_UNICODE       buffer holds inline wide (WCHAR) text
//
// IMPORTANT - uncertainty: these FT_* codes are not verified against a live TC
// installation or an authoritative SDK header. FT_FILESIZ (4) and
// FT_UNICODE (8) in particular are the least certain (some TC versions do
// not document them the same way). The numeric/string/date codes 0-3 and
// 5-7 are the widely documented ones. Treat the constants below as the
// contract this host implements and re-check them against real plugins
// before relying on FT_FILESIZ / FT_UNICODE in production paths.
//
// Encoding contract chosen for FT_STRING(3): the FieldValue buffer holds
// the text inline, NUL-terminated, in the native encoding of the entry
// point that was called (WCHAR for the W variants, ANSI/local8Bit for the
// A variants). For ContentGetValueW several real plugins return FT_STRING
// with a wide string in the buffer; that is the behaviour implemented
// here. FT_UNICODE(8) always means wide text regardless of entry point.
//
// maxlen contract: the host allocates a wide-capacity buffer and passes
// maxlen = 4096. That value is safe under both readings found in the wild
// (maxlen in characters for the W entry point, maxlen in bytes): a plugin
// treating it as bytes writes at most 4096 bytes, one treating it as
// wchar_t count writes at most 4096 wchars, which is exactly the buffer
// capacity. The ANSI entry point is passed the same 4096 (bytes == chars).
//
// FILETIME results (FT_DATE / FT_TIME / FT_DATETIME) are returned as
// QDateTime in UTC. Callers that want local time should call
// QDateTime::toLocalTime() themselves; FT_DATE callers can use
// QDateTime::date().
//
// Thread safety: load()/destruction must not race supportedFields() or
// valueForFile(). The plugin calls themselves are unsynchronized; whether
// a given plugin tolerates concurrent calls is unknown, so serialize
// access externally when using one host from multiple threads.

namespace fc::win {

// FT_* codes returned by ContentGetValue / ContentGetValueW (see header
// comment for the uncertainty note, especially FT_FILESIZ / FT_UNICODE).
inline constexpr int kWdxFtNoSuchField = 0;
inline constexpr int kWdxFtNoSuchValue = 1;
inline constexpr int kWdxFtNumeric = 2;
inline constexpr int kWdxFtString = 3;
inline constexpr int kWdxFtFileSize = 4;
inline constexpr int kWdxFtDate = 5;
inline constexpr int kWdxFtTime = 6;
inline constexpr int kWdxFtDateTime = 7;
inline constexpr int kWdxFtUnicode = 8;

// pluginInterfaceVersion reported to ContentSetDefaultParams.
// 0x00020000 (interface 2.0) is what many WDX hosts pass: the W entry
// points (ContentGetValueW / ContentGetSupportedFieldW) appeared with the
// 2.x interface. Encoded as (major << 16) | minor.
inline constexpr quint32 kWdxPluginInterfaceVersion = 0x00020000u;

// Mirrors TC's ContentDefaultParamStruct passed to ContentSetDefaultParams.
struct WdxContentDefaultParamStruct
{
    int size = 0;
    quint32 pluginInterfaceVersion = 0;
    char defaultIniName[1024]{};
};

struct WdxField
{
    QString name;
    QString units;
    // Parsed from a trailing ";<type>" segment embedded in the field name
    // string by newer plugins ("name;units;type" or "name;type"); 0 when
    // the plugin did not provide one.
    int typeHint = 0;
};

class WdxPluginHost final
{
public:
    WdxPluginHost() = default;
    ~WdxPluginHost();

    WdxPluginHost(const WdxPluginHost&) = delete;
    WdxPluginHost& operator=(const WdxPluginHost&) = delete;
    WdxPluginHost(WdxPluginHost&&) = delete;
    WdxPluginHost& operator=(WdxPluginHost&&) = delete;

    // Loads the plugin at `dllPath` (replacing any previously loaded
    // plugin), with the plugin INI placed next to the DLL (the TC
    // convention). See the three-argument overload.
    [[nodiscard]] bool load(const QString& dllPath, QString* error = nullptr);

    // Loads the plugin at `dllPath` (replacing any previously loaded
    // plugin). Dependencies of the plugin are resolved from the plugin's
    // own folder (LOAD_WITH_ALTERED_SEARCH_PATH). The PE bitness is
    // verified (see fcwin/PluginSdk.h checkPluginBitness) before
    // LoadLibraryExW runs any plugin code, so a 32-bit plugin in this
    // 64-bit process is rejected with a plain reason instead of a raw
    // ERROR_BAD_EXE_FORMAT. On success returns true and, when exported,
    // ContentSetDefaultParams has been called once with
    // kWdxPluginInterfaceVersion and `iniPath` (an empty iniPath means
    // "<dll base name>.ini" next to the DLL; pass an exe-local path to
    // keep the plugin portable when its folder is read-only). A plugin
    // exporting neither ContentGetValueW nor ContentGetValue is
    // rejected. Blocking: runs arbitrary plugin DllMain / init code.
    [[nodiscard]] bool load(const QString& dllPath, const QString& iniPath, QString* error = nullptr);

    // Unloads the plugin (FreeLibrary) and forgets its exports. This is
    // the disable path for PluginManager; the destructor calls it too.
    // Must not race supportedFields()/valueForFile() calls.
    void unload();

    [[nodiscard]] bool isLoaded() const noexcept
    {
        return m_module != nullptr;
    }

    [[nodiscard]] QString dllPath() const
    {
        return m_dllPath;
    }

    // True when the wide (W) entry points were resolved and are used.
    [[nodiscard]] bool usesWideApi() const noexcept
    {
        return m_getValueW != nullptr;
    }

    // Enumerates fields by probing indices 0..63 until the supported-field
    // export reports no more fields (or an empty name). Returns an empty
    // list when nothing is loaded or the plugin exports no supported-field
    // function. Field names of the form "name;units;type" (or "name;type"
    // when the second segment is numeric) are split into WdxField parts;
    // the separate Units buffer, when non-empty, wins over an embedded
    // units segment. Blocking: calls plugin code on this thread.
    [[nodiscard]] QList<WdxField> supportedFields() const;

    // Fetches field `fieldIndex` (unit `unit`, passed through verbatim) for
    // `filePath`. The plugin receives a null file handle (TC semantics:
    // the file name is authoritative). Returns a QVariant holding qint64,
    // QString, or QDateTime (UTC) depending on the FT_* code, or an error
    // string for FT_NOSUCHFIELD / FT_NO_SUCH_VALUE / unknown codes / when
    // no plugin is loaded. Blocking: calls plugin code on this thread.
    [[nodiscard]] std::expected<QVariant, QString> valueForFile(const QString& filePath, int fieldIndex,
                                                               int unit = 0) const;

private:
    using SupportedFieldWFn = int(__stdcall*)(int fieldIndex, wchar_t* fieldName, wchar_t* units, int maxLen);
    using SupportedFieldAFn = int(__stdcall*)(int fieldIndex, char* fieldName, char* units, int maxLen);
    using GetValueWFn = int(__stdcall*)(void* fileHandle, const wchar_t* fileName, int field, int unit,
                                        void* fieldValue, int maxLen, int flags);
    using GetValueAFn = int(__stdcall*)(void* fileHandle, const char* fileName, int field, int unit,
                                        void* fieldValue, int maxLen, int flags);
    using SetDefaultParamsFn = void(__stdcall*)(WdxContentDefaultParamStruct* params);

    void* m_module = nullptr; // HMODULE, kept void* to avoid <windows.h> here
    SupportedFieldWFn m_supportedFieldW = nullptr;
    SupportedFieldAFn m_supportedFieldA = nullptr;
    GetValueWFn m_getValueW = nullptr;
    GetValueAFn m_getValueA = nullptr;
    SetDefaultParamsFn m_setDefaultParams = nullptr;
    QString m_dllPath;
};

} // namespace fc::win
