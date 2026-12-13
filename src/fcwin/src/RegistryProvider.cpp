#include "fcwin/RegistryProvider.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include <windows.h>
#include <sddl.h>

namespace fc::win {
namespace {

constexpr std::size_t initialNameBufferChars = 1024;
constexpr std::size_t maxNameBufferChars = 65536;
constexpr int maxValueReadAttempts = 16;

struct HiveMapping
{
    HKEY root = nullptr;
    bool valid = false;
    RegistryHiveKind kind = RegistryHiveKind::Unknown;
};

HiveMapping hiveMappingFor(const QString& authority)
{
    QString token = authority.trimmed();
    const qsizetype schemeEnd = token.indexOf(QStringLiteral("://"));
    if (schemeEnd >= 0)
    {
        token = token.mid(schemeEnd + 3);
    }
    while (!token.isEmpty() && (token.front() == u'/' || token.front() == u'\\'))
    {
        token.remove(0, 1);
    }
    // The token is the hive name; anything after a separator is not part
    // of the authority ("registry://HKLM").
    qsizetype tokenEnd = token.size();
    for (qsizetype i = 0; i < token.size(); ++i)
    {
        if (token.at(i) == u'/' || token.at(i) == u'\\')
        {
            tokenEnd = i;
            break;
        }
    }
    token = token.left(tokenEnd).trimmed();

    HiveMapping mapping;
    const auto matches = [&token](QLatin1String name) {
        return token.compare(name, Qt::CaseInsensitive) == 0;
    };
    if (matches(QLatin1String("HKLM")) || matches(QLatin1String("HKEY_LOCAL_MACHINE")))
    {
        mapping.root = HKEY_LOCAL_MACHINE;
        mapping.kind = RegistryHiveKind::LocalMachine;
    }
    else if (matches(QLatin1String("HKCU")) || matches(QLatin1String("HKEY_CURRENT_USER")))
    {
        mapping.root = HKEY_CURRENT_USER;
        mapping.kind = RegistryHiveKind::CurrentUser;
    }
    else if (matches(QLatin1String("HKCR")) || matches(QLatin1String("HKEY_CLASSES_ROOT")))
    {
        mapping.root = HKEY_CLASSES_ROOT;
        mapping.kind = RegistryHiveKind::ClassesRoot;
    }
    else if (matches(QLatin1String("HKU")) || matches(QLatin1String("HKEY_USERS")))
    {
        mapping.root = HKEY_USERS;
        mapping.kind = RegistryHiveKind::Users;
    }
    else if (matches(QLatin1String("HKCC")) || matches(QLatin1String("HKEY_CURRENT_CONFIG")))
    {
        mapping.root = HKEY_CURRENT_CONFIG;
        mapping.kind = RegistryHiveKind::CurrentConfig;
    }
    mapping.valid = mapping.root != nullptr;
    return mapping;
}

QString registryError(DWORD code)
{
    return QStringLiteral("registry error %1").arg(static_cast<qint64>(code));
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

// Splits a provider path into segments on '/' and '\\'. Empty segments
// (leading, trailing or repeated separators) and "." segments are
// dropped; ".." segments and NUL characters are rejected.
std::expected<QStringList, QString> normalizedSegments(const QString& path)
{
    QStringList segments;
    QString current;
    QString error;
    const auto flushSegment = [&]() {
        if (current.isEmpty() || !error.isEmpty())
        {
            current.clear();
            return;
        }
        if (current == QStringLiteral(".."))
        {
            error = QStringLiteral("registry path must not contain '..'");
        }
        else if (current != QStringLiteral("."))
        {
            segments.append(current);
        }
        current.clear();
    };
    for (const QChar ch : path)
    {
        if (ch == QChar('\0'))
        {
            return std::unexpected(QStringLiteral("registry path contains a null character"));
        }
        if (ch == u'/' || ch == u'\\')
        {
            flushSegment();
            if (!error.isEmpty())
            {
                return std::unexpected(error);
            }
        }
        else
        {
            current += ch;
        }
    }
    flushSegment();
    if (!error.isEmpty())
    {
        return std::unexpected(error);
    }
    return segments;
}

std::expected<UniqueHKey, QString> openSubKey(HKEY hive, const QStringList& segments)
{
    const std::wstring subKey = segments.join(QLatin1Char('\\')).toStdWString();
    HKEY rawKey = nullptr;
    const DWORD result = static_cast<DWORD>(RegOpenKeyExW(hive, subKey.c_str(), 0, KEY_READ, &rawKey));
    if (result != ERROR_SUCCESS)
    {
        return std::unexpected(registryError(result));
    }
    return UniqueHKey(rawKey);
}

QString decodeUtf16Le(const QByteArray& data)
{
    const qsizetype charCount = static_cast<qsizetype>(data.size() / sizeof(wchar_t));
    if (charCount == 0)
    {
        return {};
    }
    return QString::fromWCharArray(reinterpret_cast<const wchar_t*>(data.constData()), charCount);
}

QByteArray convertValueData(DWORD type, const QByteArray& data)
{
    switch (type)
    {
    case REG_SZ:
    case REG_EXPAND_SZ:
    {
        QString text = decodeUtf16Le(data);
        const qsizetype terminator = text.indexOf(QChar('\0'));
        if (terminator >= 0)
        {
            text.truncate(terminator);
        }
        return text.toUtf8();
    }
    case REG_MULTI_SZ:
    {
        const QString text = decodeUtf16Le(data);
        QStringList lines;
        // Entries are NUL-terminated and the list ends with an empty
        // entry; anything past that first empty entry is not part of it.
        for (const QString& part : text.split(QChar('\0')))
        {
            if (part.isEmpty())
            {
                break;
            }
            lines.append(part);
        }
        return lines.join(QLatin1Char('\n')).toUtf8();
    }
    case REG_DWORD:
    {
        DWORD value = 0;
        const std::size_t copied = std::min<std::size_t>(static_cast<std::size_t>(data.size()), sizeof(value));
        if (copied > 0)
        {
            std::memcpy(&value, data.constData(), copied);
        }
        return QByteArray::number(static_cast<qint64>(value));
    }
    case REG_DWORD_BIG_ENDIAN:
    {
        std::uint32_t value = 0;
        const std::size_t copied = std::min<std::size_t>(static_cast<std::size_t>(data.size()), sizeof(value));
        for (std::size_t i = 0; i < copied; ++i)
        {
            const auto byte =
                static_cast<std::uint32_t>(static_cast<unsigned char>(data.at(static_cast<qsizetype>(i))));
            value = (value << 8) | byte;
        }
        return QByteArray::number(static_cast<qint64>(value));
    }
    case REG_QWORD:
    {
        std::uint64_t value = 0;
        const std::size_t copied = std::min<std::size_t>(static_cast<std::size_t>(data.size()), sizeof(value));
        if (copied > 0)
        {
            std::memcpy(&value, data.constData(), copied);
        }
        return QString::number(static_cast<qulonglong>(value)).toUtf8();
    }
    default: // REG_BINARY, REG_NONE and everything else: raw bytes.
        return data;
    }
}

bool appendGrownNameBuffer(std::vector<wchar_t>& buffer, DWORD reportedChars)
{
    const std::size_t newSize =
        std::max(static_cast<std::size_t>(reportedChars) + 1, buffer.size() * 2);
    if (newSize > maxNameBufferChars)
    {
        return false;
    }
    buffer.assign(newSize, L'\0');
    return true;
}

std::wstring joinedSubKey(const QStringList& segments)
{
    return segments.join(QLatin1Char('\\')).toStdWString();
}

std::expected<UniqueHKey, QString> openSubKeyWithAccess(HKEY hive, const QStringList& segments, DWORD access)
{
    const std::wstring subKey = joinedSubKey(segments);
    HKEY rawKey = nullptr;
    const DWORD result = static_cast<DWORD>(RegOpenKeyExW(hive, subKey.c_str(), 0, access, &rawKey));
    if (result != ERROR_SUCCESS)
    {
        return std::unexpected(registryError(result));
    }
    return UniqueHKey(rawKey);
}

std::expected<bool, QString> subKeyExists(HKEY hive, const QStringList& segments)
{
    HKEY rawKey = nullptr;
    const DWORD result =
        static_cast<DWORD>(RegOpenKeyExW(hive, joinedSubKey(segments).c_str(), 0, KEY_QUERY_VALUE, &rawKey));
    if (result == ERROR_SUCCESS)
    {
        RegCloseKey(rawKey);
        return true;
    }
    if (result == ERROR_FILE_NOT_FOUND)
    {
        return false;
    }
    return std::unexpected(registryError(result));
}

// Existence + type probe for one value. A real 1-byte buffer is used so a
// zero-size value still reports SUCCESS instead of a size-only probe.
std::expected<std::pair<bool, DWORD>, QString> probeValue(HKEY key, const wchar_t* valueNamePtr)
{
    BYTE probe = 0;
    DWORD valueType = 0;
    DWORD dataBytes = sizeof(probe);
    const DWORD result =
        static_cast<DWORD>(RegQueryValueExW(key, valueNamePtr, nullptr, &valueType, &probe, &dataBytes));
    if (result == ERROR_SUCCESS || result == ERROR_MORE_DATA)
    {
        return std::pair<bool, DWORD>{true, valueType};
    }
    if (result == ERROR_FILE_NOT_FOUND)
    {
        return std::pair<bool, DWORD>{false, 0};
    }
    return std::unexpected(registryError(result));
}

struct RawValue
{
    DWORD type = 0;
    QByteArray data;
};

// Raw (unconverted) value read with the same grow-on-MORE_DATA pattern as
// RegistryProvider::readFile, minus the text conversion.
std::expected<RawValue, QString> readRawValue(HKEY key, const wchar_t* valueNamePtr)
{
    QByteArray buffer;
    DWORD valueType = 0;
    DWORD result = ERROR_SUCCESS;
    bool fetched = false;
    for (int attempt = 0; attempt < maxValueReadAttempts && !fetched; ++attempt)
    {
        DWORD dataBytes = static_cast<DWORD>(buffer.size());
        DWORD queriedType = 0;
        LPBYTE dataPtr = buffer.isEmpty() ? nullptr : reinterpret_cast<LPBYTE>(buffer.data());
        result = static_cast<DWORD>(
            RegQueryValueExW(key, valueNamePtr, nullptr, &queriedType, dataPtr, &dataBytes));
        if (result == ERROR_SUCCESS)
        {
            valueType = queriedType;
            if (dataPtr == nullptr && dataBytes > 0)
            {
                buffer.resize(static_cast<qsizetype>(dataBytes));
                continue; // size-only pass; fetch the data now
            }
            buffer.resize(static_cast<qsizetype>(dataBytes));
            fetched = true;
            break;
        }
        if (result == ERROR_MORE_DATA)
        {
            valueType = queriedType;
            if (dataBytes == 0)
            {
                buffer.clear();
                fetched = true;
                break;
            }
            buffer.resize(static_cast<qsizetype>(dataBytes));
            continue;
        }
        if (result == ERROR_INVALID_PARAMETER && dataPtr == nullptr)
        {
            buffer.resize(1024);
            continue;
        }
        return std::unexpected(registryError(result));
    }
    if (!fetched)
    {
        return std::unexpected(registryError(result == ERROR_SUCCESS ? ERROR_MORE_DATA : result));
    }
    return RawValue{valueType, buffer};
}

std::expected<void, QString> setRawValue(HKEY key, const wchar_t* valueNamePtr, DWORD type, const QByteArray& data)
{
    static const BYTE emptyByte = 0;
    const BYTE* dataPtr = data.isEmpty() ? &emptyByte : reinterpret_cast<const BYTE*>(data.constData());
    const DWORD result = static_cast<DWORD>(
        RegSetValueExW(key, valueNamePtr, 0, type, dataPtr, static_cast<DWORD>(data.size())));
    if (result != ERROR_SUCCESS)
    {
        return std::unexpected(registryError(result));
    }
    return {};
}

std::expected<qulonglong, QString> parseUnsignedValueText(const QByteArray& data, const char* typeName)
{
    const QString text = QString::fromUtf8(data).trimmed();
    bool ok = false;
    qulonglong value = 0;
    if (text.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive))
    {
        value = text.mid(2).toULongLong(&ok, 16);
    }
    else
    {
        value = text.toULongLong(&ok, 10);
    }
    if (!ok)
    {
        return std::unexpected(
            QStringLiteral("registry value data is not a valid %1").arg(QString::fromLatin1(typeName)));
    }
    return value;
}

// Encodes panel-edited bytes back to a value's existing type; the inverse
// of convertValueData. Raw types pass through unchanged.
std::expected<QByteArray, QString> encodeValueData(DWORD type, const QByteArray& data)
{
    switch (type)
    {
    case REG_SZ:
    case REG_EXPAND_SZ:
    {
        QString text = QString::fromUtf8(data);
        while (text.endsWith(QChar('\0')))
        {
            text.chop(1);
        }
        std::wstring wide = text.toStdWString();
        wide.push_back(L'\0');
        return QByteArray(reinterpret_cast<const char*>(wide.data()),
                          static_cast<qsizetype>(wide.size() * sizeof(wchar_t)));
    }
    case REG_MULTI_SZ:
    {
        const QString text = QString::fromUtf8(data);
        QByteArray encoded;
        bool anyEntry = false;
        for (const QString& part : text.split(QLatin1Char('\n')))
        {
            QString entry = part;
            if (entry.endsWith(u'\r'))
            {
                entry.chop(1);
            }
            if (entry.isEmpty())
            {
                continue; // MULTI_SZ entries cannot be empty
            }
            anyEntry = true;
            std::wstring wide = entry.toStdWString();
            wide.push_back(L'\0');
            encoded.append(reinterpret_cast<const char*>(wide.data()),
                           static_cast<qsizetype>(wide.size() * sizeof(wchar_t)));
        }
        if (!anyEntry)
        {
            return QByteArray(4, '\0'); // empty entry + terminator
        }
        encoded.append(QByteArray(2, '\0')); // list terminator
        return encoded;
    }
    case REG_DWORD:
    {
        const auto parsed = parseUnsignedValueText(data, "DWORD");
        if (!parsed)
        {
            return std::unexpected(parsed.error());
        }
        if (*parsed > 0xFFFFFFFFull)
        {
            return std::unexpected(QStringLiteral("registry value data is out of range for DWORD"));
        }
        const DWORD value = static_cast<DWORD>(*parsed);
        return QByteArray(reinterpret_cast<const char*>(&value), static_cast<qsizetype>(sizeof(value)));
    }
    case REG_DWORD_BIG_ENDIAN:
    {
        const auto parsed = parseUnsignedValueText(data, "DWORD");
        if (!parsed)
        {
            return std::unexpected(parsed.error());
        }
        if (*parsed > 0xFFFFFFFFull)
        {
            return std::unexpected(QStringLiteral("registry value data is out of range for DWORD"));
        }
        const std::uint32_t value = static_cast<std::uint32_t>(*parsed);
        const std::array<unsigned char, 4> bytes = {static_cast<unsigned char>((value >> 24) & 0xFF),
                                                    static_cast<unsigned char>((value >> 16) & 0xFF),
                                                    static_cast<unsigned char>((value >> 8) & 0xFF),
                                                    static_cast<unsigned char>(value & 0xFF)};
        return QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
    }
    case REG_QWORD:
    {
        const auto parsed = parseUnsignedValueText(data, "QWORD");
        if (!parsed)
        {
            return std::unexpected(parsed.error());
        }
        const std::uint64_t value = static_cast<std::uint64_t>(*parsed);
        return QByteArray(reinterpret_cast<const char*>(&value), static_cast<qsizetype>(sizeof(value)));
    }
    default: // REG_BINARY, REG_NONE and everything else: raw bytes.
        return data;
    }
}

std::expected<std::vector<QString>, QString> enumSubKeyNames(HKEY key)
{
    std::vector<QString> names;
    std::vector<wchar_t> nameBuffer(initialNameBufferChars);
    for (DWORD index = 0;;)
    {
        DWORD nameChars = static_cast<DWORD>(nameBuffer.size());
        const DWORD result = static_cast<DWORD>(
            RegEnumKeyExW(key, index, nameBuffer.data(), &nameChars, nullptr, nullptr, nullptr, nullptr));
        if (result == ERROR_NO_MORE_ITEMS)
        {
            break;
        }
        if (result == ERROR_MORE_DATA)
        {
            if (!appendGrownNameBuffer(nameBuffer, nameChars))
            {
                return std::unexpected(registryError(result));
            }
            continue; // retry same index with larger buffer
        }
        if (result != ERROR_SUCCESS)
        {
            return std::unexpected(registryError(result));
        }
        names.push_back(QString::fromWCharArray(nameBuffer.data(), static_cast<qsizetype>(nameChars)));
        ++index;
    }
    return names;
}

// Value names in enumeration order; the unnamed value is the empty string.
std::expected<std::vector<QString>, QString> enumValueNames(HKEY key)
{
    std::vector<QString> names;
    std::vector<wchar_t> nameBuffer(initialNameBufferChars);
    for (DWORD index = 0;;)
    {
        bool fetched = false;
        bool exhausted = false;
        while (!fetched)
        {
            DWORD nameChars = static_cast<DWORD>(nameBuffer.size());
            DWORD dataBytes = 0;
            const DWORD result = static_cast<DWORD>(RegEnumValueW(key, index, nameBuffer.data(), &nameChars,
                                                                  nullptr, nullptr, nullptr, &dataBytes));
            if (result == ERROR_NO_MORE_ITEMS)
            {
                exhausted = true;
                fetched = true;
                break;
            }
            if (result == ERROR_SUCCESS)
            {
                names.push_back(QString::fromWCharArray(nameBuffer.data(), static_cast<qsizetype>(nameChars)));
                fetched = true;
                break;
            }
            if (result == ERROR_MORE_DATA)
            {
                if (static_cast<std::size_t>(nameChars) < nameBuffer.size())
                {
                    names.push_back(QString::fromWCharArray(nameBuffer.data(), static_cast<qsizetype>(nameChars)));
                    fetched = true;
                    break;
                }
                if (!appendGrownNameBuffer(nameBuffer, nameChars))
                {
                    return std::unexpected(registryError(result));
                }
                continue;
            }
            return std::unexpected(registryError(result));
        }
        if (exhausted)
        {
            break;
        }
        ++index;
    }
    return names;
}

// Deep-copies values (raw) and subkeys from one open key into another.
std::expected<void, QString> copyKeyContents(HKEY sourceKey, HKEY destinationKey, int depth)
{
    if (depth > 128)
    {
        return std::unexpected(QStringLiteral("registry subtree is too deep to copy"));
    }
    const auto valueNames = enumValueNames(sourceKey);
    if (!valueNames)
    {
        return std::unexpected(valueNames.error());
    }
    for (const QString& valueName : *valueNames)
    {
        const std::wstring wideName = valueName.toStdWString();
        const wchar_t* valueNamePtr = valueName.isEmpty() ? nullptr : wideName.c_str();
        const auto raw = readRawValue(sourceKey, valueNamePtr);
        if (!raw)
        {
            return std::unexpected(raw.error());
        }
        if (raw->type == REG_LINK)
        {
            return std::unexpected(QStringLiteral("cannot copy a symbolic-link (REG_LINK) registry value"));
        }
        if (const auto set = setRawValue(destinationKey, valueNamePtr, raw->type, raw->data); !set)
        {
            return set;
        }
    }
    const auto subKeyNames = enumSubKeyNames(sourceKey);
    if (!subKeyNames)
    {
        return std::unexpected(subKeyNames.error());
    }
    for (const QString& subKeyName : *subKeyNames)
    {
        HKEY rawDestination = nullptr;
        DWORD disposition = 0;
        const DWORD createResult = static_cast<DWORD>(RegCreateKeyExW(destinationKey,
                                                                      subKeyName.toStdWString().c_str(),
                                                                      0,
                                                                      nullptr,
                                                                      REG_OPTION_NON_VOLATILE,
                                                                      KEY_SET_VALUE | KEY_QUERY_VALUE,
                                                                      nullptr,
                                                                      &rawDestination,
                                                                      &disposition));
        if (createResult != ERROR_SUCCESS)
        {
            return std::unexpected(registryError(createResult));
        }
        const UniqueHKey destinationSubKey(rawDestination);
        const auto sourceSubKey = openSubKeyWithAccess(sourceKey, {subKeyName}, KEY_QUERY_VALUE);
        if (!sourceSubKey)
        {
            return std::unexpected(sourceSubKey.error());
        }
        if (const auto copied = copyKeyContents(sourceSubKey->get(), destinationSubKey.get(), depth + 1); !copied)
        {
            return copied;
        }
    }
    return {};
}

// SID string of the current user ("S-1-5-..."), empty when unavailable.
std::optional<QString> currentUserSidString()
{
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE)
    {
        return std::nullopt;
    }
    DWORD bufferSize = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bufferSize);
    std::optional<QString> result;
    if (bufferSize > 0)
    {
        std::vector<char> buffer(bufferSize);
        if (GetTokenInformation(token, TokenUser, buffer.data(), bufferSize, &bufferSize) != FALSE)
        {
            const auto* tokenUser = reinterpret_cast<const TOKEN_USER*>(buffer.data());
            LPWSTR sidString = nullptr;
            if (ConvertSidToStringSidW(tokenUser->User.Sid, &sidString) != FALSE && sidString != nullptr)
            {
                result = QString::fromWCharArray(sidString);
                LocalFree(sidString);
            }
        }
    }
    CloseHandle(token);
    if (result && result->isEmpty())
    {
        return std::nullopt;
    }
    return result;
}

bool isDefaultValueName(const QString& segment)
{
    return segment.compare(QStringLiteral("(default)"), Qt::CaseInsensitive) == 0;
}

} // namespace

RegistryProvider::RegistryProvider(const QString& authority)
{
    const HiveMapping mapping = hiveMappingFor(authority);
    hiveRoot_ = reinterpret_cast<void*>(mapping.root);
    hiveValid_ = mapping.valid && mapping.root != nullptr;
    hiveKind_ = mapping.kind;
}

std::optional<QString> RegistryProvider::writeRefusalFor(const QStringList& segments) const
{
    if (!hiveValid_ || hiveRoot_ == nullptr || hiveKind_ == RegistryHiveKind::Unknown)
    {
        return QStringLiteral("unknown hive");
    }
    switch (hiveKind_)
    {
    case RegistryHiveKind::CurrentUser:
        return std::nullopt; // the user's own hive; OS ACLs still apply
    case RegistryHiveKind::Users:
    {
        const std::optional<QString> sid = currentUserSidString();
        if (sid && !segments.isEmpty() && segments.first().compare(*sid, Qt::CaseInsensitive) == 0)
        {
            return std::nullopt;
        }
        return QStringLiteral(
            "registry write refused: HKU writes are limited to the current user's own branch");
    }
    case RegistryHiveKind::LocalMachine:
        return QStringLiteral("registry write refused: HKLM is a system hive and is read-only in FileCommander");
    case RegistryHiveKind::ClassesRoot:
        return QStringLiteral("registry write refused: HKCR is a system hive and is read-only in FileCommander");
    case RegistryHiveKind::CurrentConfig:
        return QStringLiteral("registry write refused: HKCC is a system hive and is read-only in FileCommander");
    case RegistryHiveKind::Unknown:
        return QStringLiteral("unknown hive");
    }
    return QStringLiteral("unknown hive");
}

std::expected<std::vector<VfsEntryInfo>, QString> RegistryProvider::listDirectory(const QString& path)
{
    if (!hiveValid_ || hiveRoot_ == nullptr)
    {
        return std::unexpected(QStringLiteral("unknown hive"));
    }
    const std::expected<QStringList, QString> segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    const std::expected<UniqueHKey, QString> key =
        openSubKey(static_cast<HKEY>(hiveRoot_), *segments);
    if (!key)
    {
        return std::unexpected(key.error());
    }

    std::vector<VfsEntryInfo> entries;

    // Subkeys, as directory entries.
    {
        std::vector<wchar_t> nameBuffer(initialNameBufferChars);
        bool exhausted = false;
        for (DWORD index = 0; !exhausted;)
        {
            DWORD nameChars = static_cast<DWORD>(nameBuffer.size());
            const DWORD result = static_cast<DWORD>(
                RegEnumKeyExW(key->get(), index, nameBuffer.data(), &nameChars, nullptr, nullptr, nullptr, nullptr));
            if (result == ERROR_NO_MORE_ITEMS)
            {
                exhausted = true;
                break;
            }
            if (result == ERROR_MORE_DATA)
            {
                if (!appendGrownNameBuffer(nameBuffer, nameChars))
                {
                    return std::unexpected(registryError(result));
                }
                continue; // Retry the same index with the larger buffer.
            }
            if (result != ERROR_SUCCESS)
            {
                return std::unexpected(registryError(result));
            }
            VfsEntryInfo entry;
            entry.name = QString::fromWCharArray(nameBuffer.data(), static_cast<qsizetype>(nameChars));
            entry.isDirectory = true;
            entry.size = 0;
            entry.modifiedTicks = 0;
            entry.kind = VfsEntryKind::Directory;
            entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
            entries.push_back(std::move(entry));
            ++index;
        }
    }

    // Values, as file entries sized by their raw data. Only the name, type
    // and data size are fetched (lpData stays null), never the data itself.
    {
        std::vector<wchar_t> nameBuffer(initialNameBufferChars);
        bool exhausted = false;
        for (DWORD index = 0; !exhausted;)
        {
            DWORD nameChars = 0;
            DWORD dataBytes = 0;
            bool fetched = false;
            // Retry loop for a value name that outgrows the buffer. With a
            // null data buffer, ERROR_MORE_DATA whose reported name length
            // still fits the buffer means the size was returned while the
            // name was copied whole, so the entry can be taken as-is.
            while (!fetched)
            {
                nameChars = static_cast<DWORD>(nameBuffer.size());
                dataBytes = 0;
                const DWORD result = static_cast<DWORD>(RegEnumValueW(key->get(), index, nameBuffer.data(),
                                                                      &nameChars, nullptr, nullptr, nullptr,
                                                                      &dataBytes));
                if (result == ERROR_NO_MORE_ITEMS)
                {
                    exhausted = true;
                    fetched = true;
                    break;
                }
                if (result == ERROR_SUCCESS)
                {
                    fetched = true;
                    break;
                }
                if (result == ERROR_MORE_DATA)
                {
                    if (static_cast<std::size_t>(nameChars) < nameBuffer.size())
                    {
                        fetched = true;
                        break;
                    }
                    if (!appendGrownNameBuffer(nameBuffer, nameChars))
                    {
                        return std::unexpected(registryError(result));
                    }
                    continue;
                }
                return std::unexpected(registryError(result));
            }
            if (exhausted)
            {
                break;
            }
            VfsEntryInfo entry;
            entry.name = nameChars == 0
                             ? QStringLiteral("(default)")
                             : QString::fromWCharArray(nameBuffer.data(), static_cast<qsizetype>(nameChars));
            entry.isDirectory = false;
            entry.size = dataBytes;
            entry.modifiedTicks = 0;
            entry.kind = VfsEntryKind::RegularFile;
            entry.attributes = 0;
            entries.push_back(std::move(entry));
            ++index;
        }
    }

    return entries;
}

std::expected<QByteArray, QString> RegistryProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    if (!hiveValid_ || hiveRoot_ == nullptr)
    {
        return std::unexpected(QStringLiteral("unknown hive"));
    }
    const std::expected<QStringList, QString> segmentsResult = normalizedSegments(path);
    if (!segmentsResult)
    {
        return std::unexpected(segmentsResult.error());
    }
    QStringList segments = *segmentsResult;
    if (segments.isEmpty())
    {
        return std::unexpected(QStringLiteral("registry path does not name a value"));
    }
    const QString valueSegment = segments.last();
    segments.removeLast();

    const std::expected<UniqueHKey, QString> key =
        openSubKey(static_cast<HKEY>(hiveRoot_), segments);
    if (!key)
    {
        return std::unexpected(key.error());
    }

    const bool isDefaultValue =
        valueSegment.compare(QStringLiteral("(default)"), Qt::CaseInsensitive) == 0;
    const std::wstring valueName = isDefaultValue ? std::wstring{} : valueSegment.toStdWString();
    const wchar_t* valueNamePtr = isDefaultValue ? nullptr : valueName.c_str();

    // Size-then-data query. The first pass may pass a null buffer to learn
    // the size (success or ERROR_MORE_DATA both report it there); later
    // passes grow the buffer to whatever ERROR_MORE_DATA asks for, which
    // also covers a value that grows between the passes.
    QByteArray buffer;
    DWORD valueType = 0;
    DWORD result = ERROR_SUCCESS;
    bool fetched = false;
    for (int attempt = 0; attempt < maxValueReadAttempts && !fetched; ++attempt)
    {
        DWORD dataBytes = static_cast<DWORD>(buffer.size());
        DWORD queriedType = 0;
        LPBYTE dataPtr = buffer.isEmpty() ? nullptr : reinterpret_cast<LPBYTE>(buffer.data());
        result = static_cast<DWORD>(
            RegQueryValueExW(key->get(), valueNamePtr, nullptr, &queriedType, dataPtr, &dataBytes));
        if (result == ERROR_SUCCESS)
        {
            valueType = queriedType;
            if (dataPtr == nullptr && dataBytes > 0)
            {
                buffer.resize(static_cast<qsizetype>(dataBytes));
                continue; // That pass only learned the size; fetch the data now.
            }
            buffer.resize(static_cast<qsizetype>(dataBytes));
            fetched = true;
            break;
        }
        if (result == ERROR_MORE_DATA)
        {
            valueType = queriedType;
            if (dataBytes == 0)
            {
                buffer.clear();
                fetched = true;
                break;
            }
            buffer.resize(static_cast<qsizetype>(dataBytes));
            continue;
        }
        if (result == ERROR_INVALID_PARAMETER && dataPtr == nullptr)
        {
            // A null data buffer was rejected outright; probe with a
            // modest real buffer instead and grow from there.
            buffer.resize(1024);
            continue;
        }
        return std::unexpected(registryError(result));
    }
    if (!fetched)
    {
        return std::unexpected(registryError(result == ERROR_SUCCESS ? ERROR_MORE_DATA : result));
    }

    QByteArray converted = convertValueData(valueType, buffer);
    // Unified VfsProvider contract: a positive maxBytes is a hard cap and
    // exceeding it is an error, never a silent truncation.
    if (maxBytes > 0 && static_cast<std::uint64_t>(converted.size()) > maxBytes)
    {
        return std::unexpected(QStringLiteral("Registry value '%1' exceeds the %2 byte read limit")
                                   .arg(path)
                                   .arg(maxBytes));
    }
    return converted;
}

std::expected<void, QString> RegistryProvider::writeFile(const QString& path, const QByteArray& data)
{
    if (!hiveValid_ || hiveRoot_ == nullptr)
    {
        return std::unexpected(QStringLiteral("unknown hive"));
    }
    const auto segmentsResult = normalizedSegments(path);
    if (!segmentsResult)
    {
        return std::unexpected(segmentsResult.error());
    }
    QStringList segments = *segmentsResult;
    if (segments.isEmpty())
    {
        return std::unexpected(QStringLiteral("registry path does not name a value"));
    }
    if (const auto refusal = writeRefusalFor(segments); refusal)
    {
        return std::unexpected(*refusal);
    }

    const QString valueSegment = segments.last();
    segments.removeLast();
    const HKEY hive = static_cast<HKEY>(hiveRoot_);
    const auto key = openSubKeyWithAccess(hive, segments, KEY_SET_VALUE | KEY_QUERY_VALUE);
    if (!key)
    {
        return std::unexpected(key.error());
    }

    const bool isDefault = isDefaultValueName(valueSegment);
    const std::wstring valueName = isDefault ? std::wstring{} : valueSegment.toStdWString();
    const wchar_t* valueNamePtr = isDefault ? nullptr : valueName.c_str();

    // An existing value keeps its type (data is encoded back); a new value
    // is created as REG_BINARY with the raw payload. The parent key is
    // never created implicitly - makeDirectory first.
    const auto probed = probeValue(key->get(), valueNamePtr);
    if (!probed)
    {
        return std::unexpected(probed.error());
    }
    DWORD targetType = REG_BINARY;
    QByteArray payload = data;
    if (probed->first)
    {
        targetType = probed->second;
        const auto encoded = encodeValueData(targetType, data);
        if (!encoded)
        {
            return std::unexpected(encoded.error());
        }
        payload = *encoded;
    }
    return setRawValue(key->get(), valueNamePtr, targetType, payload);
}

std::expected<void, QString> RegistryProvider::makeDirectory(const QString& path)
{
    if (!hiveValid_ || hiveRoot_ == nullptr)
    {
        return std::unexpected(QStringLiteral("unknown hive"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot create the registry hive root"));
    }
    if (const auto refusal = writeRefusalFor(*segments); refusal)
    {
        return std::unexpected(*refusal);
    }
    HKEY rawKey = nullptr;
    DWORD disposition = 0;
    const DWORD result = static_cast<DWORD>(RegCreateKeyExW(static_cast<HKEY>(hiveRoot_),
                                                            joinedSubKey(*segments).c_str(),
                                                            0,
                                                            nullptr,
                                                            REG_OPTION_NON_VOLATILE,
                                                            KEY_SET_VALUE | KEY_QUERY_VALUE,
                                                            nullptr,
                                                            &rawKey,
                                                            &disposition));
    if (result != ERROR_SUCCESS)
    {
        return std::unexpected(registryError(result));
    }
    RegCloseKey(rawKey);
    return {}; // REG_CREATED_NEW_KEY and existing-key are both success
}

std::expected<void, QString> RegistryProvider::removePath(const QString& path, bool recursive)
{
    if (!hiveValid_ || hiveRoot_ == nullptr)
    {
        return std::unexpected(QStringLiteral("unknown hive"));
    }
    const auto segmentsResult = normalizedSegments(path);
    if (!segmentsResult)
    {
        return std::unexpected(segmentsResult.error());
    }
    const QStringList segments = *segmentsResult;
    if (segments.isEmpty())
    {
        return std::unexpected(QStringLiteral("Refusing to remove the registry hive root"));
    }
    if (const auto refusal = writeRefusalFor(segments); refusal)
    {
        return std::unexpected(*refusal);
    }
    const HKEY hive = static_cast<HKEY>(hiveRoot_);

    QStringList parentSegments = segments;
    const QString leaf = parentSegments.last();
    parentSegments.removeLast();
    const auto parentKey = openSubKeyWithAccess(hive, parentSegments, KEY_SET_VALUE | KEY_QUERY_VALUE);
    if (!parentKey)
    {
        return std::unexpected(parentKey.error());
    }
    const bool isDefault = isDefaultValueName(leaf);
    const std::wstring valueName = isDefault ? std::wstring{} : leaf.toStdWString();
    const wchar_t* valueNamePtr = isDefault ? nullptr : valueName.c_str();

    const auto probed = probeValue(parentKey->get(), valueNamePtr);
    if (!probed)
    {
        return std::unexpected(probed.error());
    }
    const auto keyExists = subKeyExists(hive, segments);
    if (!keyExists)
    {
        return std::unexpected(keyExists.error());
    }
    if (probed->first && *keyExists)
    {
        return std::unexpected(
            QStringLiteral("registry path names both a value and a subkey: %1").arg(path));
    }
    if (probed->first)
    {
        const DWORD result = static_cast<DWORD>(RegDeleteValueW(parentKey->get(), valueNamePtr));
        if (result != ERROR_SUCCESS)
        {
            return std::unexpected(registryError(result));
        }
        return {};
    }
    if (!*keyExists)
    {
        return std::unexpected(registryError(ERROR_FILE_NOT_FOUND));
    }

    if (recursive)
    {
        const DWORD result = static_cast<DWORD>(RegDeleteTreeW(hive, joinedSubKey(segments).c_str()));
        if (result != ERROR_SUCCESS)
        {
            return std::unexpected(registryError(result));
        }
        return {};
    }
    const auto key = openSubKeyWithAccess(hive, segments, KEY_QUERY_VALUE);
    if (!key)
    {
        return std::unexpected(key.error());
    }
    const auto subKeyNames = enumSubKeyNames(key->get());
    if (!subKeyNames)
    {
        return std::unexpected(subKeyNames.error());
    }
    if (!subKeyNames->empty())
    {
        return std::unexpected(QStringLiteral("registry key is not empty: %1 (recursive removal required)").arg(path));
    }
    const DWORD result = static_cast<DWORD>(RegDeleteKeyW(hive, joinedSubKey(segments).c_str()));
    if (result != ERROR_SUCCESS)
    {
        return std::unexpected(registryError(result));
    }
    return {};
}

std::expected<void, QString> RegistryProvider::renamePath(const QString& from, const QString& to)
{
    if (!hiveValid_ || hiveRoot_ == nullptr)
    {
        return std::unexpected(QStringLiteral("unknown hive"));
    }
    const auto fromSegmentsResult = normalizedSegments(from);
    if (!fromSegmentsResult)
    {
        return std::unexpected(fromSegmentsResult.error());
    }
    const auto toSegmentsResult = normalizedSegments(to);
    if (!toSegmentsResult)
    {
        return std::unexpected(toSegmentsResult.error());
    }
    const QStringList fromSegments = *fromSegmentsResult;
    const QStringList toSegments = *toSegmentsResult;
    if (fromSegments.isEmpty() || toSegments.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot rename the registry hive root"));
    }
    if (fromSegments.join(QLatin1Char('\\')).compare(toSegments.join(QLatin1Char('\\')), Qt::CaseInsensitive) == 0)
    {
        return {}; // renaming a path onto itself changes nothing
    }
    if (const auto refusal = writeRefusalFor(fromSegments); refusal)
    {
        return std::unexpected(*refusal);
    }
    if (const auto refusal = writeRefusalFor(toSegments); refusal)
    {
        return std::unexpected(*refusal);
    }
    const HKEY hive = static_cast<HKEY>(hiveRoot_);

    QStringList fromParentSegments = fromSegments;
    const QString fromLeaf = fromParentSegments.last();
    fromParentSegments.removeLast();
    QStringList toParentSegments = toSegments;
    const QString toLeaf = toParentSegments.last();
    toParentSegments.removeLast();

    const auto fromParentKey =
        openSubKeyWithAccess(hive, fromParentSegments, KEY_SET_VALUE | KEY_QUERY_VALUE);
    if (!fromParentKey)
    {
        return std::unexpected(fromParentKey.error());
    }
    const bool fromIsDefault = isDefaultValueName(fromLeaf);
    const std::wstring fromValueName = fromIsDefault ? std::wstring{} : fromLeaf.toStdWString();
    const wchar_t* fromValueNamePtr = fromIsDefault ? nullptr : fromValueName.c_str();

    const auto probed = probeValue(fromParentKey->get(), fromValueNamePtr);
    if (!probed)
    {
        return std::unexpected(probed.error());
    }
    const auto sourceKeyExists = subKeyExists(hive, fromSegments);
    if (!sourceKeyExists)
    {
        return std::unexpected(sourceKeyExists.error());
    }
    if (probed->first && *sourceKeyExists)
    {
        return std::unexpected(QStringLiteral("registry path names both a value and a subkey: %1").arg(from));
    }
    if (!probed->first && !*sourceKeyExists)
    {
        return std::unexpected(registryError(ERROR_FILE_NOT_FOUND));
    }
    const bool sourceIsValue = probed->first;

    const bool toIsDefault = isDefaultValueName(toLeaf);
    const std::wstring toValueName = toIsDefault ? std::wstring{} : toLeaf.toStdWString();
    const wchar_t* toValueNamePtr = toIsDefault ? nullptr : toValueName.c_str();

    auto toParentKey = openSubKeyWithAccess(hive, toParentSegments, KEY_SET_VALUE | KEY_QUERY_VALUE);
    if (sourceIsValue)
    {
        // Values never create their parent key implicitly.
        if (!toParentKey)
        {
            return std::unexpected(toParentKey.error());
        }
        const auto destProbed = probeValue(toParentKey->get(), toValueNamePtr);
        if (!destProbed)
        {
            return std::unexpected(destProbed.error());
        }
        const auto destKeyExists = subKeyExists(hive, toSegments);
        if (!destKeyExists)
        {
            return std::unexpected(destKeyExists.error());
        }
        if (destProbed->first || *destKeyExists)
        {
            return std::unexpected(QStringLiteral("destination already exists: %1").arg(to));
        }
        const auto raw = readRawValue(fromParentKey->get(), fromValueNamePtr);
        if (!raw)
        {
            return std::unexpected(raw.error());
        }
        if (raw->type == REG_LINK)
        {
            return std::unexpected(QStringLiteral("cannot copy a symbolic-link (REG_LINK) registry value"));
        }
        if (const auto set = setRawValue(toParentKey->get(), toValueNamePtr, raw->type, raw->data); !set)
        {
            return set;
        }
        const DWORD deleteResult = static_cast<DWORD>(RegDeleteValueW(fromParentKey->get(), fromValueNamePtr));
        if (deleteResult != ERROR_SUCCESS)
        {
            return std::unexpected(
                QStringLiteral("value copied to %1 but the source value could not be deleted (%2)")
                    .arg(to, registryError(deleteResult)));
        }
        return {};
    }

    // Subtree copy: refuse moving a key into itself, refuse overwriting,
    // create the destination parent chain like makeDirectory does.
    if (toSegments.size() > fromSegments.size())
    {
        bool intoSelf = true;
        for (qsizetype i = 0; i < fromSegments.size(); ++i)
        {
            if (fromSegments.at(i).compare(toSegments.at(i), Qt::CaseInsensitive) != 0)
            {
                intoSelf = false;
                break;
            }
        }
        if (intoSelf)
        {
            return std::unexpected(QStringLiteral("Cannot move a registry key into itself: %1").arg(to));
        }
    }
    if (toParentKey)
    {
        const auto destProbed = probeValue(toParentKey->get(), toValueNamePtr);
        if (!destProbed)
        {
            return std::unexpected(destProbed.error());
        }
        const auto destKeyExists = subKeyExists(hive, toSegments);
        if (!destKeyExists)
        {
            return std::unexpected(destKeyExists.error());
        }
        if (destProbed->first || *destKeyExists)
        {
            return std::unexpected(QStringLiteral("destination already exists: %1").arg(to));
        }
    }
    if (!toParentKey)
    {
        auto created = [&]() -> std::expected<void, QString> {
            HKEY rawKey = nullptr;
            DWORD disposition = 0;
            const DWORD result = static_cast<DWORD>(RegCreateKeyExW(hive,
                                                                    joinedSubKey(toParentSegments).c_str(),
                                                                    0,
                                                                    nullptr,
                                                                    REG_OPTION_NON_VOLATILE,
                                                                    KEY_SET_VALUE | KEY_QUERY_VALUE,
                                                                    nullptr,
                                                                    &rawKey,
                                                                    &disposition));
            if (result != ERROR_SUCCESS)
            {
                return std::unexpected(registryError(result));
            }
            RegCloseKey(rawKey);
            return {};
        }();
        if (!created)
        {
            return std::unexpected(toParentKey.error());
        }
        toParentKey = openSubKeyWithAccess(hive, toParentSegments, KEY_SET_VALUE | KEY_QUERY_VALUE);
        if (!toParentKey)
        {
            return std::unexpected(toParentKey.error());
        }
    }

    const auto sourceKey = openSubKeyWithAccess(fromParentKey->get(), {fromLeaf}, KEY_QUERY_VALUE);
    if (!sourceKey)
    {
        return std::unexpected(sourceKey.error());
    }
    HKEY rawDestination = nullptr;
    DWORD disposition = 0;
    const std::wstring toLeafWide = toLeaf.toStdWString();
    const DWORD createResult = static_cast<DWORD>(RegCreateKeyExW(toParentKey->get(),
                                                                  toLeafWide.c_str(),
                                                                  0,
                                                                  nullptr,
                                                                  REG_OPTION_NON_VOLATILE,
                                                                  KEY_SET_VALUE | KEY_QUERY_VALUE,
                                                                  nullptr,
                                                                  &rawDestination,
                                                                  &disposition));
    if (createResult != ERROR_SUCCESS)
    {
        return std::unexpected(registryError(createResult));
    }
    std::optional<QString> copyError;
    {
        const UniqueHKey destinationKey(rawDestination);
        if (const auto copied = copyKeyContents(sourceKey->get(), destinationKey.get(), 0); !copied)
        {
            copyError = copied.error();
        }
    } // destination handle closed before any cleanup delete below
    if (copyError)
    {
        // Best-effort cleanup so a failed subtree copy leaves no
        // half-copied destination behind; the source is untouched.
        RegDeleteTreeW(toParentKey->get(), toLeafWide.c_str());
        return std::unexpected(QStringLiteral("copying registry subtree to %1 failed: %2").arg(to, *copyError));
    }
    const DWORD deleteResult = static_cast<DWORD>(RegDeleteTreeW(hive, joinedSubKey(fromSegments).c_str()));
    if (deleteResult != ERROR_SUCCESS)
    {
        return std::unexpected(QStringLiteral("destination copy at %1 created but the source subtree could not be deleted (%2)")
                                   .arg(to, registryError(deleteResult)));
    }
    return {};
}

std::unique_ptr<VfsProvider> createRegistryProvider(const QString& authority)
{
    return std::make_unique<RegistryProvider>(authority);
}

} // namespace fc::win
