#pragma once

#include "fcwin/TcPluginApi.h"

#include <QList>
#include <QString>
#include <QVariant>

#include <expected>

// Host loader for Total Commander / Double Commander WDX content plugins
// using the official content-plugin ABI (contplug.h):
//
//   ContentGetSupportedFieldW / ContentGetSupportedField  (field enumeration)
//   ContentGetValueW / ContentGetValue                    (value lookup)
//   ContentSetDefaultParams                              (called after load)
//   ContentGetDetectString                               (detect string)
//   ContentGetSupportedFieldFlags
//   ContentGetDefaultSortOrder
//   ContentSetValueW / ContentSetValue
//   ContentEditValue, ContentPluginUnloading
//   ContentStopGetValueW / ContentStopGetValue
//   ContentSendStateInformationW / ContentSendStateInformation
//
// Field types returned by ContentGetValue(W) follow contplug.h:
//   ft_numeric_32 (1)      buffer holds an int32       -> QVariant(int)
//   ft_numeric_64 (2)      buffer holds an int64       -> QVariant(qlonglong)
//   ft_numeric_floating (3) buffer holds a double      -> QVariant(double)
//   ft_date (4)            tdateformat (3 x uint16)    -> QVariant(QDate)
//   ft_time (5)            ttimeformat (3 x uint16)    -> QVariant(QTime)
//   ft_boolean (6)         buffer holds an int32       -> QVariant(bool)
//   ft_multiplechoice (7)  ANSI C string               -> QVariant(QString)
//   ft_string (8)          ANSI C string               -> QVariant(QString)
//   ft_fulltext (9)        ANSI C string               -> QVariant(QString)
//   ft_datetime (10)       FILETIME (UTC)              -> QVariant(QDateTime, UTC)
//   ft_stringw (11)        wide C string               -> QVariant(QString)
//   ft_fulltextw (12)      wide C string               -> QVariant(QString)
// Negative results are errors: ft_nosuchfield (-1), ft_fileerror (-2),
// ft_fieldempty (-3), ft_ondemand (-4), ft_notsupported (-5), ft_setcancel
// (-6). ft_delayed (0) is retried once with flags = 0.
//
// maxlen contract: the host passes 8192 (bytes) to ContentGetValue(W) and
// allocates an 8192-byte buffer; wide strings are read up to 4096 wchar_t.
//
// Thread safety: load()/destruction must not race supportedFields() or
// valueForFile(). The plugin calls themselves are unsynchronized; serialize
// access externally when using one host from multiple threads.

namespace fc::win {

struct WdxField
{
    QString name;
    QString units;
    // Parsed from a trailing ";<type>" segment embedded in the field name
    // string by newer plugins ("name;units;type" or "name;type"); 0 when
    // the plugin did not provide one.
    int typeHint = 0;
    // Official field type returned by ContentGetSupportedField(W) (ft_*).
    int type = ft_nomorefields;
    // Flags from ContentGetSupportedFieldFlags(fieldIndex), 0 if not
    // exported or not available.
    int flags = 0;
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
    // ContentSetDefaultParams has been called once with interface version
    // Hi = 2, Low = 0 and `iniPath` (an empty iniPath means "<dll base
    // name>.ini" next to the DLL). ContentGetDetectString is queried with a
    // 2048-byte buffer. A plugin exporting neither ContentGetValueW nor
    // ContentGetValue is rejected. Blocking: runs arbitrary plugin DllMain
    // / init code.
    [[nodiscard]] bool load(const QString& dllPath, const QString& iniPath, QString* error = nullptr);

    // Calls ContentPluginUnloading (when exported) and unloads the plugin
    // (FreeLibrary), forgetting its exports and cached fields. This is the
    // disable path for PluginManager; the destructor calls it too. Must not
    // race supportedFields()/valueForFile() calls.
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

    // Detect string returned by ContentGetDetectString, or empty when the
    // plugin exports none (empty detect string matches every file).
    [[nodiscard]] QString detectString() const
    {
        return m_detectString;
    }

    // Evaluates the plugin's detect string against `filePath`.
    [[nodiscard]] bool matchesFile(const QString& filePath, int showFlags = 0, bool force = false) const;

    // Enumerates fields by probing indices starting at 0 until
    // ContentGetSupportedField(W) returns ft_nomorefields (0). Results are
    // cached; the separate Units buffer, when non-empty, wins over an
    // embedded units segment. Blocking: calls plugin code on this thread.
    [[nodiscard]] QList<WdxField> supportedFields() const;

    // Invalidates the field cache and re-enumerates immediately.
    [[nodiscard]] QList<WdxField> refreshFields();

    // Fetches field `fieldIndex` (unit `unit`, passed through verbatim) for
    // `filePath` with flags = 0. ContentGetValue(W) takes the native file
    // name as its first argument (the official ABI has no file handle
    // parameter; the file name is authoritative). Returns a QVariant with
    // the type matching the ft_* result code, or an error string.
    [[nodiscard]] std::expected<QVariant, QString> valueForFile(const QString& filePath, int fieldIndex,
                                                                int unit = 0) const;

    // Same as above, with explicit ContentGetValue(W) flags (e.g.
    // CONTENT_DELAYIFSLOW or CONTENT_PASSTHROUGH). If the plugin returns
    // ft_delayed (0), the call is retried once with flags = 0; a second
    // ft_delayed is reported as an error.
    [[nodiscard]] std::expected<QVariant, QString> valueForFile(const QString& filePath, int fieldIndex, int unit,
                                                                int flags) const;

    // ContentGetSupportedFieldFlags(fieldIndex). Pass fieldIndex = -1 to
    // query plugin-wide flags (TC convention). Returns 0 when unavailable.
    [[nodiscard]] int supportedFieldFlags(int fieldIndex = -1) const;

    // ContentGetDefaultSortOrder(fieldIndex); 0 when unavailable.
    [[nodiscard]] int defaultSortOrder(int fieldIndex) const;

    // ContentSetValue(W)(filePath, fieldIndex, unit, fieldType, value,
    // flags). Encodes `value` according to `fieldType` (ft_*). Returns the
    // plugin's result code; ft_notsupported (-5) when not loaded/exported
    // or when the field type/value cannot be encoded.
    [[nodiscard]] int setValue(const QString& filePath, int fieldIndex, int unit, int fieldType,
                               const QVariant& value, int flags = 0) const;

    // ContentStopGetValue(W)(filePath); no-op when unavailable.
    void stopGetValue(const QString& filePath) const;

    // ContentSendStateInformation(W)(state, path); no-op when unavailable.
    void sendStateInformation(int state, const QString& path) const;

private:
    void clearFieldCache();

    [[nodiscard]] QList<WdxField> enumerateFields() const;

    void* m_module = nullptr; // HMODULE, kept void* to avoid <windows.h> here
    TcContentGetSupportedFieldWFn m_supportedFieldW = nullptr;
    TcContentGetSupportedFieldFn m_supportedFieldA = nullptr;
    TcContentGetValueWFn m_getValueW = nullptr;
    TcContentGetValueFn m_getValueA = nullptr;
    TcContentSetDefaultParamsFn m_setDefaultParams = nullptr;
    TcContentGetDetectStringFn m_getDetectString = nullptr;
    TcContentGetSupportedFieldFlagsFn m_getSupportedFieldFlags = nullptr;
    TcContentGetDefaultSortOrderFn m_getDefaultSortOrder = nullptr;
    TcContentSetValueWFn m_setValueW = nullptr;
    TcContentSetValueFn m_setValueA = nullptr;
    TcContentEditValueFn m_editValue = nullptr;
    TcContentPluginUnloadingFn m_pluginUnloading = nullptr;
    TcContentStopGetValueWFn m_stopGetValueW = nullptr;
    TcContentStopGetValueFn m_stopGetValueA = nullptr;
    TcContentSendStateInformationWFn m_sendStateInformationW = nullptr;
    TcContentSendStateInformationFn m_sendStateInformationA = nullptr;
    QString m_dllPath;
    QString m_detectString;
    mutable QList<WdxField> m_fields;
    mutable bool m_fieldsValid = false;
};

} // namespace fc::win
