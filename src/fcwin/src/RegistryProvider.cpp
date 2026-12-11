#include "fcwin/RegistryProvider.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include <windows.h>

namespace fc::win {
namespace {

constexpr std::size_t initialNameBufferChars = 1024;
constexpr std::size_t maxNameBufferChars = 65536;
constexpr int maxValueReadAttempts = 16;

struct HiveMapping
{
    HKEY root = nullptr;
    bool valid = false;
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
    }
    else if (matches(QLatin1String("HKCU")) || matches(QLatin1String("HKEY_CURRENT_USER")))
    {
        mapping.root = HKEY_CURRENT_USER;
    }
    else if (matches(QLatin1String("HKCR")) || matches(QLatin1String("HKEY_CLASSES_ROOT")))
    {
        mapping.root = HKEY_CLASSES_ROOT;
    }
    else if (matches(QLatin1String("HKU")) || matches(QLatin1String("HKEY_USERS")))
    {
        mapping.root = HKEY_USERS;
    }
    else if (matches(QLatin1String("HKCC")) || matches(QLatin1String("HKEY_CURRENT_CONFIG")))
    {
        mapping.root = HKEY_CURRENT_CONFIG;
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

} // namespace

RegistryProvider::RegistryProvider(const QString& authority)
{
    const HiveMapping mapping = hiveMappingFor(authority);
    hiveRoot_ = reinterpret_cast<void*>(mapping.root);
    hiveValid_ = mapping.valid && mapping.root != nullptr;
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
    if (maxBytes > 0 && static_cast<std::uint64_t>(converted.size()) > maxBytes)
    {
        converted.resize(static_cast<qsizetype>(maxBytes));
    }
    return converted;
}

std::expected<void, QString> RegistryProvider::writeFile(const QString&, const QByteArray&)
{
    return std::unexpected(QStringLiteral("registry provider is read-only"));
}

std::expected<void, QString> RegistryProvider::makeDirectory(const QString&)
{
    return std::unexpected(QStringLiteral("registry provider is read-only"));
}

std::expected<void, QString> RegistryProvider::removePath(const QString&, bool)
{
    return std::unexpected(QStringLiteral("registry provider is read-only"));
}

std::expected<void, QString> RegistryProvider::renamePath(const QString&, const QString&)
{
    return std::unexpected(QStringLiteral("registry provider is read-only"));
}

std::unique_ptr<VfsProvider> createRegistryProvider(const QString& authority)
{
    return std::make_unique<RegistryProvider>(authority);
}

} // namespace fc::win
