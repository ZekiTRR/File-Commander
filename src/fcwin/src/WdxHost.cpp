#include "fcwin/WdxHost.h"

#include "fcwin/PluginSdk.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>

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

constexpr int kMaxSupportedFieldProbes = 64;
constexpr int kSupportedFieldBufferChars = 256;
// Passed to the plugin as maxlen: safe both as a wchar_t count (wide entry
// points) and as a byte count (see header comment). For the ANSI entry
// point characters == bytes, so the same value applies.
constexpr int kValueBufferMaxLen = 4096;
// Buffer capacity in bytes: exactly kValueBufferMaxLen wchars, so a plugin
// that treats maxlen as a character count cannot overflow it.
constexpr qsizetype kValueBufferBytes = static_cast<qsizetype>(kValueBufferMaxLen) * sizeof(wchar_t);
// FILETIME epoch (1601-01-01) to Unix epoch (1970-01-01), in 100 ns ticks.
constexpr quint64 kFileTimeEpochOffsetTicks = 116444736000000000ULL;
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

qint64 int64FromBuffer(const void* buffer)
{
    qint64 value = 0;
    std::memcpy(&value, buffer, sizeof(value));
    return value;
}

std::optional<QDateTime> dateTimeFromBuffer(const void* buffer)
{
    quint32 low = 0;
    quint32 high = 0;
    std::memcpy(&low, buffer, sizeof(low));
    std::memcpy(&high, static_cast<const std::byte*>(buffer) + sizeof(low), sizeof(high));
    const quint64 ticks = (static_cast<quint64>(high) << 32) | static_cast<quint64>(low);
    if (ticks < kFileTimeEpochOffsetTicks)
    {
        return std::nullopt;
    }
    const quint64 millisUnsigned = (ticks - kFileTimeEpochOffsetTicks) / kFileTimeTicksPerMillisecond;
    if (millisUnsigned > static_cast<quint64>(std::numeric_limits<qint64>::max()))
    {
        return std::nullopt;
    }
    const qint64 millis = static_cast<qint64>(millisUnsigned);
    const QDateTime dateTime = QDateTime::fromMSecsSinceEpoch(millis, Qt::UTC);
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

} // namespace

WdxPluginHost::~WdxPluginHost()
{
    unload();
}

void WdxPluginHost::unload()
{
    if (m_module != nullptr)
    {
        FreeLibrary(static_cast<HMODULE>(m_module));
        m_module = nullptr;
    }
    m_supportedFieldW = nullptr;
    m_supportedFieldA = nullptr;
    m_getValueW = nullptr;
    m_getValueA = nullptr;
    m_setDefaultParams = nullptr;
    m_dllPath.clear();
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

    GetValueWFn getValueW = resolveExport<GetValueWFn>(module, "ContentGetValueW");
    GetValueAFn getValueA = nullptr;
    if (getValueW == nullptr)
    {
        getValueA = resolveExport<GetValueAFn>(module, "ContentGetValue");
    }
    if (getValueW == nullptr && getValueA == nullptr)
    {
        setLoadError(error,
                     QStringLiteral("WDX plugin '%1' does not export ContentGetValueW or ContentGetValue").arg(dllPath));
        FreeLibrary(module);
        return false;
    }

    SupportedFieldWFn supportedFieldW = resolveExport<SupportedFieldWFn>(module, "ContentGetSupportedFieldW");
    SupportedFieldAFn supportedFieldA = nullptr;
    if (supportedFieldW == nullptr)
    {
        supportedFieldA = resolveExport<SupportedFieldAFn>(module, "ContentGetSupportedField");
    }

    m_module = static_cast<void*>(module);
    m_getValueW = getValueW;
    m_getValueA = getValueA;
    m_supportedFieldW = supportedFieldW;
    m_supportedFieldA = supportedFieldA;
    m_setDefaultParams = resolveExport<SetDefaultParamsFn>(module, "ContentSetDefaultParams");
    m_dllPath = dllPath;

    if (m_setDefaultParams != nullptr)
    {
        WdxContentDefaultParamStruct params{};
        params.size = static_cast<int>(sizeof(params));
        params.pluginInterfaceVersion = kWdxPluginInterfaceVersion;
        QString effectiveIniPath = iniPath;
        if (effectiveIniPath.isEmpty())
        {
            const QFileInfo info(dllPath);
            effectiveIniPath = info.absolutePath().isEmpty()
                                   ? info.baseName() + QStringLiteral(".ini")
                                   : QDir(info.absolutePath()).filePath(info.baseName() + QStringLiteral(".ini"));
        }
        const QByteArray iniLocal = QDir::toNativeSeparators(effectiveIniPath).toLocal8Bit();
        const qsizetype copyLength = qMin<qsizetype>(iniLocal.size(), static_cast<qsizetype>(sizeof(params.defaultIniName) - 1));
        std::memcpy(params.defaultIniName, iniLocal.constData(), static_cast<size_t>(copyLength));
        params.defaultIniName[copyLength] = '\0';
        m_setDefaultParams(&params);
    }

    return true;
}

QList<WdxField> WdxPluginHost::supportedFields() const
{
    QList<WdxField> fields;
    if (m_module == nullptr)
    {
        return fields;
    }

    if (m_supportedFieldW != nullptr)
    {
        for (int index = 0; index < kMaxSupportedFieldProbes; ++index)
        {
            std::array<wchar_t, kSupportedFieldBufferChars> nameBuffer{};
            std::array<wchar_t, kSupportedFieldBufferChars> unitsBuffer{};
            if (m_supportedFieldW(index, nameBuffer.data(), unitsBuffer.data(), kSupportedFieldBufferChars) == 0)
            {
                break;
            }
            const QString rawName = wideTextFromBuffer(nameBuffer.data(), static_cast<qsizetype>(nameBuffer.size()));
            const QString units =
                wideTextFromBuffer(unitsBuffer.data(), static_cast<qsizetype>(unitsBuffer.size()));
            WdxField field = parseSupportedField(rawName, units);
            if (field.name.isEmpty())
            {
                break;
            }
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
            if (m_supportedFieldA(index, nameBuffer.data(), unitsBuffer.data(), kSupportedFieldBufferChars) == 0)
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
            fields.append(std::move(field));
        }
    }

    return fields;
}

std::expected<QVariant, QString> WdxPluginHost::valueForFile(const QString& filePath, int fieldIndex, int unit) const
{
    if (m_module == nullptr || (m_getValueW == nullptr && m_getValueA == nullptr))
    {
        return std::unexpected(QStringLiteral("WDX plugin is not loaded"));
    }
    if (fieldIndex < 0)
    {
        return std::unexpected(QStringLiteral("WDX field index must be non-negative, got %1").arg(fieldIndex));
    }

    std::array<std::byte, kValueBufferBytes> buffer{};

    int result = kWdxFtNoSuchValue;
    bool wideApi = false;
    if (m_getValueW != nullptr)
    {
        wideApi = true;
        const std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
        // TC semantics: the file handle is unused by ContentGetValue(W);
        // the file name carries the target. Flags 0 in this first step.
        result = m_getValueW(nullptr, widePath.c_str(), fieldIndex, unit, buffer.data(), kValueBufferMaxLen, 0);
    }
    else
    {
        const QByteArray localPath = QDir::toNativeSeparators(filePath).toLocal8Bit();
        result = m_getValueA(nullptr, localPath.constData(), fieldIndex, unit, buffer.data(), kValueBufferMaxLen, 0);
    }

    switch (result)
    {
    case kWdxFtNoSuchField:
        return std::unexpected(QStringLiteral("WDX plugin has no field %1").arg(fieldIndex));
    case kWdxFtNoSuchValue:
        return std::unexpected(QStringLiteral("no value for field %1 in '%2'").arg(fieldIndex).arg(filePath));
    case kWdxFtNumeric:
    case kWdxFtFileSize:
        return QVariant(int64FromBuffer(buffer.data()));
    case kWdxFtString:
        if (wideApi)
        {
            return QVariant(wideTextFromBuffer(reinterpret_cast<const wchar_t*>(buffer.data()),
                                               static_cast<qsizetype>(kValueBufferBytes / sizeof(wchar_t))));
        }
        return QVariant(narrowTextFromBuffer(reinterpret_cast<const char*>(buffer.data()), kValueBufferMaxLen));
    case kWdxFtUnicode:
        return QVariant(wideTextFromBuffer(reinterpret_cast<const wchar_t*>(buffer.data()),
                                           static_cast<qsizetype>(kValueBufferBytes / sizeof(wchar_t))));
    case kWdxFtDate:
    case kWdxFtTime:
    case kWdxFtDateTime: {
        const std::optional<QDateTime> dateTime = dateTimeFromBuffer(buffer.data());
        if (!dateTime.has_value())
        {
            return std::unexpected(QStringLiteral("WDX plugin returned an out-of-range FILETIME for field %1")
                                       .arg(fieldIndex));
        }
        return QVariant(*dateTime);
    }
    default:
        return std::unexpected(
            QStringLiteral("WDX plugin returned unsupported field type %1 for field %2").arg(result).arg(fieldIndex));
    }
}

} // namespace fc::win
