#include "fcwin/WdxHost.h"

#include "fcwin/DetectString.h"
#include "fcwin/PluginSdk.h"

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStringList>
#include <QTime>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include <windows.h>

namespace fc::win {
namespace {

// Safety cap for field enumeration; real plugins stay far below this.
constexpr int kMaxSupportedFieldProbes = 10000;
constexpr int kSupportedFieldBufferChars = 1024;
constexpr int kDetectStringBufferSize = 2048;
// Passed to ContentGetValue(W) as maxlen, in bytes. Wide results are read
// up to kValueBufferChars wchar_t.
constexpr int kValueBufferMaxLen = 8192;
constexpr int kValueBufferChars = kValueBufferMaxLen / static_cast<int>(sizeof(wchar_t));
// FILETIME epoch (1601-01-01) to Unix epoch (1970-01-01), in 100 ns ticks.
constexpr quint64 kFileTimeEpochOffsetTicks = 116444736000000000ULL;
constexpr qint64 kFileTimeEpochOffsetTicksSigned = 116444736000000000LL;
constexpr quint64 kFileTimeTicksPerMillisecond = 10000ULL;

QString win32ErrorText(DWORD code)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buffer.data(),
                                        static_cast<DWORD>(buffer.size()), nullptr);
    if (length > 0)
    {
        // Trimmed() also strips the trailing \r\n FormatMessage appends.
        return QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed();
    }
    return QStringLiteral("Win32 error %1").arg(code);
}

// Bounded wide text: never scans past maxChars (a buggy plugin may fill the
// whole buffer without NUL-terminating).
QString wideTextFromBuffer(const wchar_t* buffer, qsizetype maxChars)
{
    qsizetype length = 0;
    while (length < maxChars && buffer[length] != L'\0')
    {
        ++length;
    }
    return QString::fromWCharArray(buffer, length);
}

QString narrowTextFromBuffer(const char* buffer, qsizetype maxBytes)
{
    qsizetype length = 0;
    while (length < maxBytes && buffer[length] != '\0')
    {
        ++length;
    }
    return QString::fromLocal8Bit(buffer, length);
}

std::optional<QDateTime> dateTimeFromBuffer(const void* buffer)
{
    TcFileTime fileTime{};
    std::memcpy(&fileTime, buffer, sizeof(fileTime));
    const quint64 ticks = (static_cast<quint64>(fileTime.dwHighDateTime) << 32) | fileTime.dwLowDateTime;
    if (ticks < kFileTimeEpochOffsetTicks)
    {
        return std::nullopt;
    }
    const quint64 millisUnsigned = (ticks - kFileTimeEpochOffsetTicks) / kFileTimeTicksPerMillisecond;
    if (millisUnsigned > static_cast<quint64>(std::numeric_limits<qint64>::max()))
    {
        return std::nullopt;
    }
    const QDateTime dateTime = QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(millisUnsigned), Qt::UTC);
    if (!dateTime.isValid())
    {
        return std::nullopt;
    }
    return dateTime;
}

bool parseTypeHint(const QString& text, int& hint)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
    {
        return false;
    }
    bool ok = false;
    const int value = trimmed.toInt(&ok);
    if (!ok)
    {
        return false;
    }
    hint = value;
    return true;
}

// Splits a raw field name into name/units/typeHint. Newer plugins embed
// "name;units;type" (or "name;type" with a numeric second segment) in the
// FieldName buffer; legacy plugins return just "name" and put the units in
// the separate buffer (which, when non-empty, always wins).
WdxField parseSupportedField(const QString& rawName, const QString& unitsBuffer)
{
    WdxField field;
    field.units = unitsBuffer.trimmed();

    const QStringList parts = rawName.split(u';', Qt::KeepEmptyParts);
    if (parts.size() >= 3)
    {
        field.name = parts.at(0).trimmed();
        if (field.units.isEmpty())
        {
            field.units = parts.at(1).trimmed();
        }
        int hint = 0;
        if (parseTypeHint(parts.at(2), hint))
        {
            field.typeHint = hint;
        }
        return field;
    }
    if (parts.size() == 2)
    {
        int hint = 0;
        if (parseTypeHint(parts.at(1), hint))
        {
            field.name = parts.at(0).trimmed();
            field.typeHint = hint;
            return field;
        }
        // Non-numeric second segment: treat it as embedded units.
        field.name = parts.at(0).trimmed();
        if (field.units.isEmpty())
        {
            field.units = parts.at(1).trimmed();
        }
        return field;
    }
    field.name = rawName.trimmed();
    return field;
}

// FARPROC -> typed function pointer. MSVC warns C4191 for the direct cast;
// GetProcAddress is documented to return function pointers, so it is safe.
template <typename Fn>
Fn resolveExport(HMODULE module, const char* name)
{
#pragma warning(push)
#pragma warning(disable : 4191)
    return reinterpret_cast<Fn>(GetProcAddress(module, name));
#pragma warning(pop)
}

void setLoadError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

void fillDefaultIniName(char (&destination)[kTcMaxPath], const QString& dllPath, const QString& iniPath)
{
    QString effectiveIniPath = iniPath;
    if (effectiveIniPath.isEmpty())
    {
        const QFileInfo info(dllPath);
        const QString baseName = info.completeBaseName();
        const QString directory = info.absolutePath();
        effectiveIniPath = directory.isEmpty() ? baseName + QStringLiteral(".ini")
                                               : QDir(directory).filePath(baseName + QStringLiteral(".ini"));
    }
    const QByteArray local = QDir::toNativeSeparators(effectiveIniPath).toLocal8Bit();
    const qsizetype capacity = static_cast<qsizetype>(sizeof(destination));
    const qsizetype copyLength = qMin<qsizetype>(local.size(), capacity - 1);
    std::memcpy(destination, local.constData(), static_cast<size_t>(copyLength));
    destination[copyLength] = '\0';
}

std::expected<QVariant, QString> decodeFieldValue(int result, const std::array<std::byte, kValueBufferMaxLen>& buffer,
                                                  int fieldIndex, const QString& filePath)
{
    const auto* const raw = reinterpret_cast<const char*>(buffer.data());
    switch (result)
    {
    case ft_nosuchfield:
        return std::unexpected(QStringLiteral("WDX plugin has no field %1").arg(fieldIndex));
    case ft_fileerror:
        return std::unexpected(
            QStringLiteral("WDX plugin reported a file error for field %1 in '%2'").arg(fieldIndex).arg(filePath));
    case ft_fieldempty:
        return std::unexpected(
            QStringLiteral("field %1 is empty for '%2'").arg(fieldIndex).arg(filePath));
    case ft_ondemand:
        return std::unexpected(
            QStringLiteral("field %1 is only available on demand for '%2'").arg(fieldIndex).arg(filePath));
    case ft_notsupported:
        return std::unexpected(
            QStringLiteral("field %1 is not supported for '%2'").arg(fieldIndex).arg(filePath));
    case ft_setcancel:
        return std::unexpected(
            QStringLiteral("WDX plugin cancelled field %1 for '%2'").arg(fieldIndex).arg(filePath));
    case ft_numeric_32: {
        std::int32_t value = 0;
        std::memcpy(&value, raw, sizeof(value));
        return QVariant(static_cast<int>(value));
    }
    case ft_numeric_64: {
        std::int64_t value = 0;
        std::memcpy(&value, raw, sizeof(value));
        return QVariant(static_cast<qlonglong>(value));
    }
    case ft_numeric_floating: {
        double value = 0.0;
        std::memcpy(&value, raw, sizeof(value));
        return QVariant(value);
    }
    case ft_date: {
        TcDateFormat format{};
        std::memcpy(&format, raw, sizeof(format));
        const QDate date(static_cast<int>(format.wYear), static_cast<int>(format.wMonth),
                         static_cast<int>(format.wDay));
        if (!date.isValid())
        {
            return std::unexpected(
                QStringLiteral("WDX plugin returned an invalid date for field %1").arg(fieldIndex));
        }
        return QVariant(date);
    }
    case ft_time: {
        TcTimeFormat format{};
        std::memcpy(&format, raw, sizeof(format));
        const QTime time(static_cast<int>(format.wHour), static_cast<int>(format.wMinute),
                         static_cast<int>(format.wSecond));
        if (!time.isValid())
        {
            return std::unexpected(
                QStringLiteral("WDX plugin returned an invalid time for field %1").arg(fieldIndex));
        }
        return QVariant(time);
    }
    case ft_boolean: {
        std::int32_t value = 0;
        std::memcpy(&value, raw, sizeof(value));
        return QVariant(value != 0);
    }
    case ft_multiplechoice:
    case ft_string:
    case ft_fulltext:
        return QVariant(narrowTextFromBuffer(raw, kValueBufferMaxLen));
    case ft_datetime: {
        const std::optional<QDateTime> dateTime = dateTimeFromBuffer(buffer.data());
        if (!dateTime.has_value())
        {
            return std::unexpected(
                QStringLiteral("WDX plugin returned an out-of-range FILETIME for field %1").arg(fieldIndex));
        }
        return QVariant(*dateTime);
    }
    case ft_stringw:
    case ft_fulltextw:
        return QVariant(wideTextFromBuffer(reinterpret_cast<const wchar_t*>(buffer.data()), kValueBufferChars));
    default:
        return std::unexpected(
            QStringLiteral("WDX plugin returned unsupported field type %1 for field %2")
                .arg(result)
                .arg(fieldIndex));
    }
}

} // namespace

WdxPluginHost::~WdxPluginHost()
{
    unload();
}

void WdxPluginHost::clearFieldCache()
{
    m_fields.clear();
    m_fieldsValid = false;
}

void WdxPluginHost::unload()
{
    if (m_module != nullptr)
    {
        if (m_pluginUnloading != nullptr)
        {
            m_pluginUnloading();
        }
        FreeLibrary(static_cast<HMODULE>(m_module));
        m_module = nullptr;
    }
    m_supportedFieldW = nullptr;
    m_supportedFieldA = nullptr;
    m_getValueW = nullptr;
    m_getValueA = nullptr;
    m_setDefaultParams = nullptr;
    m_getDetectString = nullptr;
    m_getSupportedFieldFlags = nullptr;
    m_getDefaultSortOrder = nullptr;
    m_setValueW = nullptr;
    m_setValueA = nullptr;
    m_editValue = nullptr;
    m_pluginUnloading = nullptr;
    m_stopGetValueW = nullptr;
    m_stopGetValueA = nullptr;
    m_sendStateInformationW = nullptr;
    m_sendStateInformationA = nullptr;
    m_dllPath.clear();
    m_detectString.clear();
    clearFieldCache();
}

bool WdxPluginHost::load(const QString& dllPath, QString* error)
{
    return load(dllPath, QString{}, error);
}

bool WdxPluginHost::load(const QString& dllPath, const QString& iniPath, QString* error)
{
    unload();

    if (dllPath.isEmpty())
    {
        setLoadError(error, QStringLiteral("WDX plugin path is empty"));
        return false;
    }
    if (!QFileInfo::exists(dllPath))
    {
        setLoadError(error, QStringLiteral("WDX plugin '%1' does not exist").arg(dllPath));
        return false;
    }

    // Reject wrong-bitness / non-DLL files with a plain reason before
    // LoadLibraryExW runs any plugin code.
    QString bitnessError;
    if (!checkPluginBitness(dllPath, &bitnessError))
    {
        setLoadError(error, QStringLiteral("WDX plugin rejected before load: %1").arg(bitnessError));
        return false;
    }

    const std::wstring widePath = QDir::toNativeSeparators(dllPath).toStdWString();
    SetLastError(0);
    // LOAD_WITH_ALTERED_SEARCH_PATH: the plugin's own folder is searched
    // for its dependencies, without adding the folder to the process-wide
    // DLL search path.
    HMODULE module = LoadLibraryExW(widePath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (module == nullptr)
    {
        const DWORD code = GetLastError();
        setLoadError(error,
                     QStringLiteral("failed to load WDX plugin '%1': %2 (Win32 error %3)")
                         .arg(dllPath, win32ErrorText(code), QString::number(code)));
        return false;
    }

    TcContentGetValueWFn getValueW = resolveExport<TcContentGetValueWFn>(module, "ContentGetValueW");
    TcContentGetValueFn getValueA = nullptr;
    if (getValueW == nullptr)
    {
        getValueA = resolveExport<TcContentGetValueFn>(module, "ContentGetValue");
    }
    if (getValueW == nullptr && getValueA == nullptr)
    {
        setLoadError(error,
                     QStringLiteral("WDX plugin '%1' does not export ContentGetValueW or ContentGetValue").arg(dllPath));
        FreeLibrary(module);
        return false;
    }

    TcContentGetSupportedFieldWFn supportedFieldW =
        resolveExport<TcContentGetSupportedFieldWFn>(module, "ContentGetSupportedFieldW");
    TcContentGetSupportedFieldFn supportedFieldA = nullptr;
    if (supportedFieldW == nullptr)
    {
        supportedFieldA = resolveExport<TcContentGetSupportedFieldFn>(module, "ContentGetSupportedField");
    }

    TcContentSetValueWFn setValueW = resolveExport<TcContentSetValueWFn>(module, "ContentSetValueW");
    TcContentSetValueFn setValueA = nullptr;
    if (setValueW == nullptr)
    {
        setValueA = resolveExport<TcContentSetValueFn>(module, "ContentSetValue");
    }
    TcContentStopGetValueWFn stopGetValueW = resolveExport<TcContentStopGetValueWFn>(module, "ContentStopGetValueW");
    TcContentStopGetValueFn stopGetValueA = nullptr;
    if (stopGetValueW == nullptr)
    {
        stopGetValueA = resolveExport<TcContentStopGetValueFn>(module, "ContentStopGetValue");
    }
    TcContentSendStateInformationWFn sendStateInformationW =
        resolveExport<TcContentSendStateInformationWFn>(module, "ContentSendStateInformationW");
    TcContentSendStateInformationFn sendStateInformationA = nullptr;
    if (sendStateInformationW == nullptr)
    {
        sendStateInformationA =
            resolveExport<TcContentSendStateInformationFn>(module, "ContentSendStateInformation");
    }

    m_module = static_cast<void*>(module);
    m_getValueW = getValueW;
    m_getValueA = getValueA;
    m_supportedFieldW = supportedFieldW;
    m_supportedFieldA = supportedFieldA;
    m_setDefaultParams = resolveExport<TcContentSetDefaultParamsFn>(module, "ContentSetDefaultParams");
    m_getDetectString = resolveExport<TcContentGetDetectStringFn>(module, "ContentGetDetectString");
    m_getSupportedFieldFlags =
        resolveExport<TcContentGetSupportedFieldFlagsFn>(module, "ContentGetSupportedFieldFlags");
    m_getDefaultSortOrder = resolveExport<TcContentGetDefaultSortOrderFn>(module, "ContentGetDefaultSortOrder");
    m_setValueW = setValueW;
    m_setValueA = setValueA;
    m_editValue = resolveExport<TcContentEditValueFn>(module, "ContentEditValue");
    m_pluginUnloading = resolveExport<TcContentPluginUnloadingFn>(module, "ContentPluginUnloading");
    m_stopGetValueW = stopGetValueW;
    m_stopGetValueA = stopGetValueA;
    m_sendStateInformationW = sendStateInformationW;
    m_sendStateInformationA = sendStateInformationA;
    m_dllPath = dllPath;
    clearFieldCache();

    // ContentDefaultParamStruct layout (272 bytes) with interface version
    // 2.0, reported to the plugin right after load.
    if (m_setDefaultParams != nullptr)
    {
        TcContentDefaultParamStruct params{};
        params.size = static_cast<int>(sizeof(params));
        params.PluginInterfaceVersionLow = kTcPluginInterfaceVersionLow;
        params.PluginInterfaceVersionHi = kTcPluginInterfaceVersionHi;
        fillDefaultIniName(params.DefaultIniName, dllPath, iniPath);
        m_setDefaultParams(&params);
    }

    if (m_getDetectString != nullptr)
    {
        std::array<char, kDetectStringBufferSize> buffer{};
        m_getDetectString(buffer.data(), static_cast<int>(buffer.size()));
        m_detectString = narrowTextFromBuffer(buffer.data(), static_cast<qsizetype>(buffer.size()));
    }

    return true;
}

bool WdxPluginHost::matchesFile(const QString& filePath, int showFlags, bool force) const
{
    return detectStringMatches(m_detectString, filePath, showFlags, force);
}

QList<WdxField> WdxPluginHost::enumerateFields() const
{
    QList<WdxField> fields;
    if (m_module == nullptr)
    {
        return fields;
    }

    const auto flagsFor = [this](int index) -> int {
        return m_getSupportedFieldFlags != nullptr ? m_getSupportedFieldFlags(index) : 0;
    };

    if (m_supportedFieldW != nullptr)
    {
        for (int index = 0; index < kMaxSupportedFieldProbes; ++index)
        {
            std::array<wchar_t, kSupportedFieldBufferChars> nameBuffer{};
            std::array<wchar_t, kSupportedFieldBufferChars> unitsBuffer{};
            const int fieldType = m_supportedFieldW(index, nameBuffer.data(), unitsBuffer.data(),
                                                    kSupportedFieldBufferChars);
            if (fieldType == ft_nomorefields)
            {
                break;
            }
            const QString rawName = wideTextFromBuffer(nameBuffer.data(), static_cast<qsizetype>(nameBuffer.size()));
            const QString units = wideTextFromBuffer(unitsBuffer.data(), static_cast<qsizetype>(unitsBuffer.size()));
            WdxField field = parseSupportedField(rawName, units);
            if (field.name.isEmpty())
            {
                break;
            }
            field.type = fieldType;
            field.flags = flagsFor(index);
            fields.append(std::move(field));
        }
        return fields;
    }

    if (m_supportedFieldA != nullptr)
    {
        for (int index = 0; index < kMaxSupportedFieldProbes; ++index)
        {
            std::array<char, kSupportedFieldBufferChars> nameBuffer{};
            std::array<char, kSupportedFieldBufferChars> unitsBuffer{};
            const int fieldType =
                m_supportedFieldA(index, nameBuffer.data(), unitsBuffer.data(), kSupportedFieldBufferChars);
            if (fieldType == ft_nomorefields)
            {
                break;
            }
            const QString rawName = narrowTextFromBuffer(nameBuffer.data(), static_cast<qsizetype>(nameBuffer.size()));
            const QString units = narrowTextFromBuffer(unitsBuffer.data(), static_cast<qsizetype>(unitsBuffer.size()));
            WdxField field = parseSupportedField(rawName, units);
            if (field.name.isEmpty())
            {
                break;
            }
            field.type = fieldType;
            field.flags = flagsFor(index);
            fields.append(std::move(field));
        }
    }

    return fields;
}

QList<WdxField> WdxPluginHost::supportedFields() const
{
    if (m_module == nullptr)
    {
        return {};
    }
    if (!m_fieldsValid)
    {
        m_fields = enumerateFields();
        m_fieldsValid = true;
    }
    return m_fields;
}

QList<WdxField> WdxPluginHost::refreshFields()
{
    clearFieldCache();
    return supportedFields();
}

std::expected<QVariant, QString> WdxPluginHost::valueForFile(const QString& filePath, int fieldIndex, int unit) const
{
    return valueForFile(filePath, fieldIndex, unit, 0);
}

std::expected<QVariant, QString> WdxPluginHost::valueForFile(const QString& filePath, int fieldIndex, int unit,
                                                             int flags) const
{
    if (m_module == nullptr || (m_getValueW == nullptr && m_getValueA == nullptr))
    {
        return std::unexpected(QStringLiteral("WDX plugin is not loaded"));
    }
    if (fieldIndex < 0)
    {
        return std::unexpected(QStringLiteral("WDX field index must be non-negative, got %1").arg(fieldIndex));
    }

    std::array<std::byte, kValueBufferMaxLen> buffer{};
    std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
    QByteArray localPath = QDir::toNativeSeparators(filePath).toLocal8Bit();

    const auto callPlugin = [&](int callFlags) -> int {
        buffer.fill(std::byte{0});
        // Official content ABI: ContentGetValue(W) takes the file name as
        // the first argument (there is no file handle parameter).
        if (m_getValueW != nullptr)
        {
            return m_getValueW(widePath.data(), fieldIndex, unit, buffer.data(), kValueBufferMaxLen, callFlags);
        }
        return m_getValueA(localPath.data(), fieldIndex, unit, buffer.data(), kValueBufferMaxLen, callFlags);
    };

    int result = callPlugin(flags);
    if (result == ft_delayed)
    {
        // Retry once without CONTENT_DELAYIFSLOW (flags = 0).
        result = callPlugin(0);
        if (result == ft_delayed)
        {
            return std::unexpected(QStringLiteral("WDX plugin delayed field %1 for '%2' and returned no value")
                                       .arg(fieldIndex)
                                       .arg(filePath));
        }
    }

    return decodeFieldValue(result, buffer, fieldIndex, filePath);
}

int WdxPluginHost::supportedFieldFlags(int fieldIndex) const
{
    if (m_module == nullptr || m_getSupportedFieldFlags == nullptr)
    {
        return 0;
    }
    return m_getSupportedFieldFlags(fieldIndex);
}

int WdxPluginHost::defaultSortOrder(int fieldIndex) const
{
    if (m_module == nullptr || m_getDefaultSortOrder == nullptr)
    {
        return 0;
    }
    return m_getDefaultSortOrder(fieldIndex);
}

int WdxPluginHost::setValue(const QString& filePath, int fieldIndex, int unit, int fieldType,
                            const QVariant& value, int flags) const
{
    if (m_module == nullptr || (m_setValueW == nullptr && m_setValueA == nullptr))
    {
        return ft_notsupported;
    }
    if (fieldIndex < 0)
    {
        return ft_nosuchfield;
    }

    std::array<std::byte, kValueBufferMaxLen> buffer{};
    const auto storeBytes = [&buffer](const QByteArray& bytes) {
        const qsizetype maxBytes = static_cast<qsizetype>(buffer.size()) - 1;
        const qsizetype count = qMin<qsizetype>(bytes.size(), maxBytes);
        if (count > 0)
        {
            std::memcpy(buffer.data(), bytes.constData(), static_cast<size_t>(count));
        }
    };
    const auto storeWide = [&buffer](const QString& text) {
        const std::wstring wide = text.toStdWString();
        const qsizetype maxChars = static_cast<qsizetype>(buffer.size() / sizeof(wchar_t)) - 1;
        const qsizetype count = qMin<qsizetype>(static_cast<qsizetype>(wide.size()), maxChars);
        if (count > 0)
        {
            std::memcpy(buffer.data(), wide.data(), static_cast<size_t>(count) * sizeof(wchar_t));
        }
    };

    switch (fieldType)
    {
    case ft_numeric_32: {
        const std::int32_t numeric = static_cast<std::int32_t>(value.toInt());
        std::memcpy(buffer.data(), &numeric, sizeof(numeric));
        break;
    }
    case ft_numeric_64: {
        const std::int64_t numeric = static_cast<std::int64_t>(value.toLongLong());
        std::memcpy(buffer.data(), &numeric, sizeof(numeric));
        break;
    }
    case ft_numeric_floating: {
        const double numeric = value.toDouble();
        std::memcpy(buffer.data(), &numeric, sizeof(numeric));
        break;
    }
    case ft_date: {
        const QDate date = value.toDate();
        if (!date.isValid())
        {
            return ft_notsupported;
        }
        const TcDateFormat format{static_cast<std::uint16_t>(date.year()), static_cast<std::uint16_t>(date.month()),
                                  static_cast<std::uint16_t>(date.day())};
        std::memcpy(buffer.data(), &format, sizeof(format));
        break;
    }
    case ft_time: {
        const QTime time = value.toTime();
        if (!time.isValid())
        {
            return ft_notsupported;
        }
        const TcTimeFormat format{static_cast<std::uint16_t>(time.hour()),
                                  static_cast<std::uint16_t>(time.minute()),
                                  static_cast<std::uint16_t>(time.second())};
        std::memcpy(buffer.data(), &format, sizeof(format));
        break;
    }
    case ft_boolean: {
        const std::int32_t numeric = value.toBool() ? 1 : 0;
        std::memcpy(buffer.data(), &numeric, sizeof(numeric));
        break;
    }
    case ft_multiplechoice:
    case ft_string:
    case ft_fulltext:
        storeBytes(value.toString().toLocal8Bit());
        break;
    case ft_datetime: {
        const QDateTime dateTime = value.toDateTime();
        if (!dateTime.isValid())
        {
            return ft_notsupported;
        }
        const qint64 millis = dateTime.toUTC().toMSecsSinceEpoch();
        const qint64 ticksSigned = millis * 10000LL + kFileTimeEpochOffsetTicksSigned;
        if (ticksSigned < 0)
        {
            return ft_notsupported;
        }
        const quint64 ticks = static_cast<quint64>(ticksSigned);
        const TcFileTime fileTime{static_cast<std::uint32_t>(ticks & 0xFFFFFFFFULL),
                                  static_cast<std::uint32_t>(ticks >> 32)};
        std::memcpy(buffer.data(), &fileTime, sizeof(fileTime));
        break;
    }
    case ft_stringw:
    case ft_fulltextw:
        storeWide(value.toString());
        break;
    default:
        return ft_notsupported;
    }

    if (m_setValueW != nullptr)
    {
        std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
        return m_setValueW(widePath.data(), fieldIndex, unit, fieldType, buffer.data(), flags);
    }
    QByteArray localPath = QDir::toNativeSeparators(filePath).toLocal8Bit();
    return m_setValueA(localPath.data(), fieldIndex, unit, fieldType, buffer.data(), flags);
}

void WdxPluginHost::stopGetValue(const QString& filePath) const
{
    if (m_module == nullptr)
    {
        return;
    }
    if (m_stopGetValueW != nullptr)
    {
        std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
        m_stopGetValueW(widePath.data());
        return;
    }
    if (m_stopGetValueA != nullptr)
    {
        QByteArray localPath = QDir::toNativeSeparators(filePath).toLocal8Bit();
        m_stopGetValueA(localPath.data());
    }
}

void WdxPluginHost::sendStateInformation(int state, const QString& path) const
{
    if (m_module == nullptr)
    {
        return;
    }
    if (m_sendStateInformationW != nullptr)
    {
        std::wstring widePath = QDir::toNativeSeparators(path).toStdWString();
        m_sendStateInformationW(state, widePath.data());
        return;
    }
    if (m_sendStateInformationA != nullptr)
    {
        QByteArray localPath = QDir::toNativeSeparators(path).toLocal8Bit();
        m_sendStateInformationA(state, localPath.data());
    }
}

} // namespace fc::win
