#include "fcwin/ExplorerIntegration.h"

#include <QDir>
#include <QProcess>
#include <QStringList>

#include <array>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

namespace fc::win {
namespace {

constexpr const wchar_t* kDirectoryShellKey = L"Software\\Classes\\Directory\\shell";
constexpr const wchar_t* kDirectoryVerbKey = L"Software\\Classes\\Directory\\shell\\FileCommander";
constexpr const wchar_t* kDirectoryVerbCommandKey =
    L"Software\\Classes\\Directory\\shell\\FileCommander\\command";
constexpr const wchar_t* kFolderShellKey = L"Software\\Classes\\Folder\\shell";
constexpr const wchar_t* kFolderVerbKey = L"Software\\Classes\\Folder\\shell\\FileCommander";
constexpr const wchar_t* kFolderVerbCommandKey =
    L"Software\\Classes\\Folder\\shell\\FileCommander\\command";
constexpr const wchar_t* kClsidShellKey =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell";
constexpr const wchar_t* kClsidOpenNewWindowKey =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow";
constexpr const wchar_t* kClsidCommandKey =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow\\command";
constexpr const wchar_t* kBackupKey = L"Software\\FileCommander\\ExplorerIntegrationBackup";
constexpr const wchar_t* kVerb = L"FileCommander";

// Backup format versions. Each level only adds fields; older backups are
// upgraded in place by upgradeBackupWithRedirects() when apply(true) runs.
//   2: first release with Folder/Directory open+explore verb redirects.
//   3: adds opennewwindow/opennewprocess/Drive redirects and ddeexec
//      neutralization for every redirected verb.
constexpr DWORD kBackupFormatVersionRedirects = 2;
constexpr DWORD kBackupFormatVersionDde = 3;
constexpr DWORD kBackupFormatVersionCurrent = kBackupFormatVersionDde;

// Shell verbs the shell reaches directly on some folder-opening paths,
// bypassing the "FileCommander" default verb and launching Windows Explorer
// next to FileCommander:
//   - open/explore: classic double click and context-menu commands.
//   - opennewwindow/opennewprocess: Windows 11 uses them for "Open in new
//     window", folder double clicks from Start/desktop and ShellExecute
//     paths; in HKLM they carry DelegateExecute pointing to Explorer's COM
//     delegate {11dbb47c-a525-400b-9e80-a54615a090c0}, which starts Explorer
//     in parallel/with a delay.
//   - Drive\shell\open/explore: opening a drive root goes through the Drive
//     verbs rather than the Folder/Directory ones.
// Redirecting their command and clearing DelegateExecute keeps the shell from
// falling back to the Explorer COM handler. The matching ddeexec key is also
// neutralized (see installVerbRedirect) so the merged HKCR view cannot start
// Explorer through DDE.
struct VerbRedirectSpec
{
    const wchar_t* verbKey;
    const wchar_t* commandKey;
    const wchar_t* backupPrefix;
    const wchar_t* label;
    DWORD introducedVersion; // first backup format version that recorded this verb
};

constexpr VerbRedirectSpec kVerbRedirects[] = {
    {L"Software\\Classes\\Folder\\shell\\open",
     L"Software\\Classes\\Folder\\shell\\open\\command", L"FolderOpen", L"Folder\\shell\\open",
     kBackupFormatVersionRedirects},
    {L"Software\\Classes\\Folder\\shell\\explore",
     L"Software\\Classes\\Folder\\shell\\explore\\command", L"FolderExplore", L"Folder\\shell\\explore",
     kBackupFormatVersionRedirects},
    {L"Software\\Classes\\Directory\\shell\\open",
     L"Software\\Classes\\Directory\\shell\\open\\command", L"DirectoryOpen", L"Directory\\shell\\open",
     kBackupFormatVersionRedirects},
    {L"Software\\Classes\\Directory\\shell\\explore",
     L"Software\\Classes\\Directory\\shell\\explore\\command", L"DirectoryExplore", L"Directory\\shell\\explore",
     kBackupFormatVersionRedirects},
    {L"Software\\Classes\\Folder\\shell\\opennewwindow",
     L"Software\\Classes\\Folder\\shell\\opennewwindow\\command", L"FolderOpenNewWindow",
     L"Folder\\shell\\opennewwindow", kBackupFormatVersionDde},
    {L"Software\\Classes\\Folder\\shell\\opennewprocess",
     L"Software\\Classes\\Folder\\shell\\opennewprocess\\command", L"FolderOpenNewProcess",
     L"Folder\\shell\\opennewprocess", kBackupFormatVersionDde},
    {L"Software\\Classes\\Directory\\shell\\opennewwindow",
     L"Software\\Classes\\Directory\\shell\\opennewwindow\\command", L"DirectoryOpenNewWindow",
     L"Directory\\shell\\opennewwindow", kBackupFormatVersionDde},
    {L"Software\\Classes\\Directory\\shell\\opennewprocess",
     L"Software\\Classes\\Directory\\shell\\opennewprocess\\command", L"DirectoryOpenNewProcess",
     L"Directory\\shell\\opennewprocess", kBackupFormatVersionDde},
    {L"Software\\Classes\\Drive\\shell\\open",
     L"Software\\Classes\\Drive\\shell\\open\\command", L"DriveOpen", L"Drive\\shell\\open",
     kBackupFormatVersionDde},
    {L"Software\\Classes\\Drive\\shell\\explore",
     L"Software\\Classes\\Drive\\shell\\explore\\command", L"DriveExplore", L"Drive\\shell\\explore",
     kBackupFormatVersionDde},
};
constexpr std::size_t kVerbRedirectCount = sizeof(kVerbRedirects) / sizeof(kVerbRedirects[0]);

// ddeexec paths derived from the redirected verb key (HKCU only).
std::wstring ddeexecKeyFor(const VerbRedirectSpec& spec)
{
    std::wstring key(spec.verbKey);
    key += L"\\ddeexec";
    return key;
}

std::wstring ddeexecChildKeyFor(const VerbRedirectSpec& spec, const wchar_t* child)
{
    std::wstring key = ddeexecKeyFor(spec);
    key += L"\\";
    key += child;
    return key;
}

// Backup value names under HKCU\Software\FileCommander\ExplorerIntegrationBackup.
constexpr const wchar_t* kBackupValid = L"Valid";
constexpr const wchar_t* kBackupFormatVersion = L"FormatVersion";
constexpr const wchar_t* kBackupDirectoryPresent = L"DirectoryShellDefaultPresent";
constexpr const wchar_t* kBackupDirectoryValue = L"DirectoryShellDefault";
constexpr const wchar_t* kBackupFolderPresent = L"FolderShellDefaultPresent";
constexpr const wchar_t* kBackupFolderValue = L"FolderShellDefault";
constexpr const wchar_t* kBackupClsidExisted = L"ClsidCommandExisted";
constexpr const wchar_t* kBackupClsidDefaultPresent = L"ClsidCommandDefaultPresent";
constexpr const wchar_t* kBackupClsidDefaultValue = L"ClsidCommandDefault";
constexpr const wchar_t* kBackupClsidDelegatePresent = L"ClsidCommandDelegatePresent";
constexpr const wchar_t* kBackupClsidDelegateValue = L"ClsidCommandDelegate";

QString verbText()
{
    return QString::fromWCharArray(kVerb);
}

QString keyDisplay(const wchar_t* subKey)
{
    return QStringLiteral("HKCU\\") + QString::fromWCharArray(subKey);
}

QString win32ErrorText(DWORD code)
{
    wchar_t buffer[512]{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr,
                                        code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        buffer,
                                        static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])),
                                        nullptr);
    if (length == 0)
    {
        return QStringLiteral("Windows error %1").arg(static_cast<qulonglong>(code));
    }
    return QString::fromWCharArray(buffer, static_cast<qsizetype>(length)).trimmed();
}

QString regStatusText(const wchar_t* subKey, LSTATUS status)
{
    const QString message = QStringLiteral("%1 (error %2)")
                                .arg(win32ErrorText(static_cast<DWORD>(status)))
                                .arg(static_cast<qulonglong>(static_cast<DWORD>(status)));
    if (subKey == nullptr)
    {
        return message;
    }
    return keyDisplay(subKey) + QStringLiteral(": ") + message;
}

bool setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
    return false;
}

bool isKeyNotFound(LSTATUS status)
{
    return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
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

struct RawValue
{
    DWORD type = REG_NONE;
    std::vector<BYTE> data;
};

std::expected<std::optional<UniqueHKey>, QString> openExistingKey(HKEY root,
                                                                  const wchar_t* subKey,
                                                                  REGSAM access,
                                                                  const QString& action)
{
    HKEY raw = nullptr;
    const LSTATUS status = RegOpenKeyExW(root, subKey, 0, access, &raw);
    if (status == ERROR_SUCCESS)
    {
        return std::optional<UniqueHKey>(UniqueHKey(raw));
    }
    if (isKeyNotFound(status))
    {
        return std::optional<UniqueHKey>();
    }
    return std::unexpected(action + QStringLiteral(": ") + regStatusText(subKey, status));
}

std::expected<UniqueHKey, QString> createKey(HKEY root, const wchar_t* subKey, const QString& action)
{
    HKEY raw = nullptr;
    DWORD disposition = 0;
    const LSTATUS status = RegCreateKeyExW(root,
                                           subKey,
                                           0,
                                           nullptr,
                                           REG_OPTION_NON_VOLATILE,
                                           KEY_QUERY_VALUE | KEY_SET_VALUE,
                                           nullptr,
                                           &raw,
                                           &disposition);
    if (status != ERROR_SUCCESS)
    {
        return std::unexpected(action + QStringLiteral(": ") + regStatusText(subKey, status));
    }
    return UniqueHKey(raw);
}

std::expected<std::optional<RawValue>, QString> readValue(HKEY key,
                                                          const wchar_t* valueName,
                                                          const QString& context)
{
    std::vector<BYTE> buffer(256);
    DWORD type = REG_NONE;
    for (int attempt = 0; attempt < 16; ++attempt)
    {
        DWORD size = static_cast<DWORD>(buffer.size());
        const LSTATUS status = RegQueryValueExW(key, valueName, nullptr, &type, buffer.data(), &size);
        if (status == ERROR_SUCCESS)
        {
            buffer.resize(static_cast<std::size_t>(size));
            RawValue value;
            value.type = type;
            value.data = std::move(buffer);
            return std::optional<RawValue>(std::move(value));
        }
        if (status == ERROR_FILE_NOT_FOUND)
        {
            return std::optional<RawValue>();
        }
        if (status == ERROR_MORE_DATA)
        {
            if (size > 16u * 1024u * 1024u)
            {
                return std::unexpected(QStringLiteral("Failed to read %1: value is too large.").arg(context));
            }
            buffer.resize(static_cast<std::size_t>(size));
            continue;
        }
        return std::unexpected(QStringLiteral("Failed to read %1: %2")
                                   .arg(context, regStatusText(nullptr, status)));
    }
    return std::unexpected(QStringLiteral("Failed to read %1: registry value kept growing.").arg(context));
}

QString rawValueToString(const RawValue& raw)
{
    if (raw.type != REG_SZ && raw.type != REG_EXPAND_SZ)
    {
        return {};
    }
    const std::size_t charCount = raw.data.size() / sizeof(wchar_t);
    if (charCount == 0)
    {
        return {};
    }
    std::vector<wchar_t> wide(charCount);
    std::memcpy(wide.data(), raw.data.data(), charCount * sizeof(wchar_t));
    QString text = QString::fromWCharArray(wide.data(), static_cast<qsizetype>(charCount));
    while (text.endsWith(QChar(u'\0')))
    {
        text.chop(1);
    }
    return text;
}

bool equalsVerb(const QString& text)
{
    return text.compare(verbText(), Qt::CaseInsensitive) == 0;
}

bool looksLikeQuotedExecutable(const QString& command)
{
    const QString trimmed = command.trimmed();
    if (trimmed.size() < 3)
    {
        return false;
    }
    if (!trimmed.startsWith(QLatin1Char('"')) || !trimmed.endsWith(QLatin1Char('"')))
    {
        return false;
    }
    const QString inner = trimmed.mid(1, trimmed.size() - 2);
    if (inner.isEmpty() || inner.contains(QLatin1Char('"')))
    {
        return false;
    }
    return inner.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive);
}

// Accepts either a bare quoted executable (older installs) or our
// "--from-shell \"%1\"" command line (quoted executable followed by the
// shell hand-off switch), so isInstalled()/rollback keep recognizing the
// CLSID key after the command was changed to forward the folder path.
bool looksLikeFileCommanderClsidCommand(const QString& command)
{
    const QString trimmed = command.trimmed();
    if (looksLikeQuotedExecutable(trimmed))
    {
        return true;
    }
    if (!trimmed.startsWith(QLatin1Char('"')))
    {
        return false;
    }
    const qsizetype closingQuote = trimmed.indexOf(QLatin1Char('"'), 1);
    if (closingQuote <= 1)
    {
        return false;
    }
    const QString executable = trimmed.mid(1, closingQuote - 1);
    if (executable.contains(QLatin1Char('"'))
        || !executable.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive))
    {
        return false;
    }
    const QString rest = trimmed.mid(closingQuote + 1).trimmed();
    return rest.compare(QStringLiteral("--from-shell \"%1\""), Qt::CaseInsensitive) == 0;
}

// Conservative "is this our CLSID opennewwindow command key?" probe used both
// for rollback without a backup and by isInstalled(): only a quoted executable
// command (optionally with our --from-shell hand-off) with an empty REG_SZ
// DelegateExecute counts as FileCommander's.
std::expected<bool, QString> isFileCommanderClsidCommandKey()
{
    const auto key =
        openExistingKey(HKEY_CURRENT_USER, kClsidCommandKey, KEY_QUERY_VALUE,
                        QStringLiteral("Failed to inspect the Explorer opennewwindow command key"));
    if (!key)
    {
        return std::unexpected(key.error());
    }
    if (!key->has_value())
    {
        return false;
    }
    const UniqueHKey& existing = key.value().value();
    const auto defaultValue =
        readValue(existing.get(), nullptr, QStringLiteral("opennewwindow command default value"));
    if (!defaultValue)
    {
        return std::unexpected(defaultValue.error());
    }
    if (!defaultValue->has_value())
    {
        return false;
    }
    const auto delegateValue = readValue(existing.get(), L"DelegateExecute",
                                         QStringLiteral("opennewwindow DelegateExecute value"));
    if (!delegateValue)
    {
        return std::unexpected(delegateValue.error());
    }
    if (!delegateValue->has_value())
    {
        return false;
    }
    const RawValue& def = defaultValue.value().value();
    const RawValue& del = delegateValue.value().value();
    const bool defTypeOk = def.type == REG_SZ || def.type == REG_EXPAND_SZ;
    const bool delTypeOk = del.type == REG_SZ;
    return defTypeOk && delTypeOk && rawValueToString(del).isEmpty()
           && looksLikeFileCommanderClsidCommand(rawValueToString(def));
}

// Same conservative probe for one of the redirected folder open/explore
// command keys: empty DelegateExecute plus our "--from-shell "%1"" command.
std::expected<bool, QString> isFileCommanderVerbRedirectCommandKey(const VerbRedirectSpec& spec)
{
    const QString label = QString::fromWCharArray(spec.label);
    const auto key = openExistingKey(HKEY_CURRENT_USER, spec.commandKey, KEY_QUERY_VALUE,
                                     QStringLiteral("Failed to inspect the ") + label
                                         + QStringLiteral(" command key"));
    if (!key)
    {
        return std::unexpected(key.error());
    }
    if (!key->has_value())
    {
        return false;
    }
    const UniqueHKey& existing = key.value().value();
    const auto defaultValue =
        readValue(existing.get(), nullptr, label + QStringLiteral(" command default value"));
    if (!defaultValue)
    {
        return std::unexpected(defaultValue.error());
    }
    if (!defaultValue->has_value())
    {
        return false;
    }
    const auto delegateValue = readValue(existing.get(), L"DelegateExecute",
                                         label + QStringLiteral(" command DelegateExecute value"));
    if (!delegateValue)
    {
        return std::unexpected(delegateValue.error());
    }
    if (!delegateValue->has_value())
    {
        return false;
    }
    const RawValue& def = defaultValue.value().value();
    const RawValue& del = delegateValue.value().value();
    const bool defTypeOk = def.type == REG_SZ || def.type == REG_EXPAND_SZ;
    const bool delTypeOk = del.type == REG_SZ;
    return defTypeOk && delTypeOk && rawValueToString(del).isEmpty()
           && rawValueToString(def).contains(QStringLiteral("--from-shell \"%1\""), Qt::CaseInsensitive);
}

// Conservative probe for the ddeexec neutralization written by
// installVerbRedirect(): (Default) is an empty REG_SZ and both the
// application and topic subkeys exist with empty REG_SZ defaults. Used only
// by rollback without a backup and isInstalled(); never deletes anything that
// does not match our exact footprint.
std::expected<bool, QString> isFileCommanderDdeExecKey(const VerbRedirectSpec& spec)
{
    const QString label = QString::fromWCharArray(spec.label);
    const std::wstring ddeKeyName = ddeexecKeyFor(spec);
    const auto key = openExistingKey(HKEY_CURRENT_USER, ddeKeyName.c_str(), KEY_QUERY_VALUE,
                                     QStringLiteral("Failed to inspect ") + label
                                         + QStringLiteral("\\ddeexec"));
    if (!key)
    {
        return std::unexpected(key.error());
    }
    if (!key->has_value())
    {
        return false;
    }
    const auto isEmptyRegSzDefault = [](const UniqueHKey& keyHandle, const QString& context)
        -> std::expected<bool, QString> {
        const auto raw = readValue(keyHandle.get(), nullptr, context);
        if (!raw)
        {
            return std::unexpected(raw.error());
        }
        if (!raw->has_value())
        {
            return false;
        }
        const RawValue& value = raw.value().value();
        return value.type == REG_SZ && rawValueToString(value).isEmpty();
    };
    const UniqueHKey& existing = key.value().value();
    const auto ddeDefault =
        isEmptyRegSzDefault(existing, label + QStringLiteral("\\ddeexec default value"));
    if (!ddeDefault)
    {
        return std::unexpected(ddeDefault.error());
    }
    if (!*ddeDefault)
    {
        return false;
    }
    const wchar_t* const children[] = {L"application", L"topic"};
    for (const wchar_t* child : children)
    {
        const QString childLabel = label + QStringLiteral("\\ddeexec\\") + QString::fromWCharArray(child);
        const std::wstring childKeyName = ddeexecChildKeyFor(spec, child);
        const auto childKey = openExistingKey(HKEY_CURRENT_USER, childKeyName.c_str(), KEY_QUERY_VALUE,
                                              QStringLiteral("Failed to inspect ") + childLabel);
        if (!childKey)
        {
            return std::unexpected(childKey.error());
        }
        if (!childKey->has_value())
        {
            return false;
        }
        const auto childDefault =
            isEmptyRegSzDefault(childKey.value().value(), childLabel + QStringLiteral(" default value"));
        if (!childDefault)
        {
            return std::unexpected(childDefault.error());
        }
        if (!*childDefault)
        {
            return false;
        }
    }
    return true;
}

std::expected<void, QString> setValueBytes(HKEY key,
                                           const wchar_t* valueName,
                                           DWORD type,
                                           const void* data,
                                           std::size_t sizeBytes,
                                           const QString& context)
{
    static constexpr BYTE empty = 0;
    const DWORD size = static_cast<DWORD>(sizeBytes);
    const BYTE* bytes = size == 0 ? &empty : static_cast<const BYTE*>(data);
    const LSTATUS status = RegSetValueExW(key, valueName, 0, type, bytes, size);
    if (status != ERROR_SUCCESS)
    {
        return std::unexpected(QStringLiteral("Failed to write %1: %2")
                                   .arg(context, regStatusText(nullptr, status)));
    }
    return {};
}

std::expected<void, QString> setStringValue(HKEY key,
                                            const wchar_t* valueName,
                                            const QString& value,
                                            const QString& context)
{
    const std::wstring wide = value.toStdWString();
    return setValueBytes(key, valueName, REG_SZ, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t),
                         context);
}

std::expected<void, QString> setEmptyStringValue(HKEY key,
                                                 const wchar_t* valueName,
                                                 const QString& context)
{
    static constexpr wchar_t empty[] = L"";
    return setValueBytes(key, valueName, REG_SZ, empty, sizeof(empty), context);
}

std::expected<void, QString> setDwordValue(HKEY key,
                                           const wchar_t* valueName,
                                           DWORD value,
                                           const QString& context)
{
    return setValueBytes(key, valueName, REG_DWORD, &value, sizeof(value), context);
}

std::expected<void, QString> deleteValue(HKEY key, const wchar_t* valueName, const QString& context)
{
    const LSTATUS status = RegDeleteValueW(key, valueName);
    if (status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND)
    {
        return {};
    }
    return std::unexpected(QStringLiteral("Failed to delete %1: %2")
                               .arg(context, regStatusText(nullptr, status)));
}

std::expected<void, QString> deleteKeyTree(HKEY root, const wchar_t* subKey, const QString& action)
{
    const LSTATUS status = RegDeleteTreeW(root, subKey);
    if (status == ERROR_SUCCESS || isKeyNotFound(status))
    {
        return {};
    }
    return std::unexpected(action + QStringLiteral(": ") + regStatusText(subKey, status));
}

std::expected<bool, QString> keyExists(HKEY root, const wchar_t* subKey)
{
    HKEY raw = nullptr;
    const LSTATUS status = RegOpenKeyExW(root, subKey, 0, KEY_QUERY_VALUE, &raw);
    if (status == ERROR_SUCCESS)
    {
        RegCloseKey(raw);
        return true;
    }
    if (isKeyNotFound(status))
    {
        return false;
    }
    return std::unexpected(QStringLiteral("Failed to inspect ") + keyDisplay(subKey) +
                           QStringLiteral(": ") + regStatusText(subKey, status));
}

std::expected<bool, QString> isKeyEmpty(HKEY root, const wchar_t* subKey)
{
    HKEY raw = nullptr;
    const LSTATUS openStatus = RegOpenKeyExW(root, subKey, 0, KEY_READ, &raw);
    if (isKeyNotFound(openStatus))
    {
        return false;
    }
    if (openStatus != ERROR_SUCCESS)
    {
        return std::unexpected(QStringLiteral("Failed to inspect ") + keyDisplay(subKey) +
                               QStringLiteral(": ") + regStatusText(subKey, openStatus));
    }
    const UniqueHKey key(raw);
    DWORD subKeyCount = 0;
    DWORD valueCount = 0;
    const LSTATUS queryStatus = RegQueryInfoKeyW(key.get(), nullptr, nullptr, nullptr, &subKeyCount,
                                                 nullptr, nullptr, &valueCount, nullptr, nullptr,
                                                 nullptr, nullptr);
    if (queryStatus != ERROR_SUCCESS)
    {
        return std::unexpected(QStringLiteral("Failed to inspect ") + keyDisplay(subKey) +
                               QStringLiteral(": ") + regStatusText(subKey, queryStatus));
    }
    return subKeyCount == 0 && valueCount == 0;
}

std::expected<void, QString> deleteKeyIfEmpty(HKEY root, const wchar_t* subKey, const QString& action)
{
    const auto empty = isKeyEmpty(root, subKey);
    if (!empty)
    {
        return std::unexpected(empty.error());
    }
    if (!*empty)
    {
        return {};
    }
    const LSTATUS status = RegDeleteKeyW(root, subKey);
    if (status == ERROR_SUCCESS || isKeyNotFound(status))
    {
        return {};
    }
    return std::unexpected(action + QStringLiteral(": ") + regStatusText(subKey, status));
}

// Removes the CLSID parent keys only when they are empty; never touches
// non-empty keys or values that belong to someone else.
std::expected<void, QString> cleanupEmptyClsidParents()
{
    const wchar_t* const parents[] = {kClsidOpenNewWindowKey, kClsidShellKey};
    for (const wchar_t* parent : parents)
    {
        const auto empty = isKeyEmpty(HKEY_CURRENT_USER, parent);
        if (!empty)
        {
            return std::unexpected(empty.error());
        }
        if (!*empty)
        {
            continue;
        }
        const LSTATUS status = RegDeleteKeyW(HKEY_CURRENT_USER, parent);
        if (status == ERROR_SUCCESS || isKeyNotFound(status))
        {
            continue;
        }
        return std::unexpected(QStringLiteral("Failed to remove empty key ") + keyDisplay(parent) +
                               QStringLiteral(": ") + regStatusText(parent, status));
    }
    return {};
}

std::expected<bool, QString> backupIsValid()
{
    const auto key = openExistingKey(HKEY_CURRENT_USER, kBackupKey, KEY_QUERY_VALUE,
                                     QStringLiteral("Failed to open the Explorer integration backup key"));
    if (!key)
    {
        return std::unexpected(key.error());
    }
    if (!key->has_value())
    {
        return false;
    }
    const UniqueHKey& existing = key.value().value();
    const auto raw = readValue(existing.get(), kBackupValid, QStringLiteral("backup validity flag"));
    if (!raw)
    {
        return std::unexpected(raw.error());
    }
    if (!raw->has_value())
    {
        return false;
    }
    const RawValue& value = raw.value().value();
    if (value.type != REG_DWORD || value.data.size() < sizeof(DWORD))
    {
        return false;
    }
    DWORD flag = 0;
    std::memcpy(&flag, value.data.data(), sizeof(flag));
    return flag != 0;
}

struct CapturedShellDefault
{
    bool present = false;
    RawValue value;
};

std::expected<CapturedShellDefault, QString> captureShellDefault(const wchar_t* shellKey,
                                                                 const QString& label)
{
    CapturedShellDefault result;
    const auto key = openExistingKey(HKEY_CURRENT_USER, shellKey, KEY_QUERY_VALUE,
                                     QStringLiteral("Failed to inspect ") + label);
    if (!key)
    {
        return std::unexpected(key.error());
    }
    if (!key->has_value())
    {
        return result;
    }
    const UniqueHKey& existing = key.value().value();
    const auto raw = readValue(existing.get(), nullptr, label + QStringLiteral(" default value"));
    if (!raw)
    {
        return std::unexpected(raw.error());
    }
    if (!raw->has_value())
    {
        return result;
    }
    const RawValue& value = raw.value().value();
    if (equalsVerb(rawValueToString(value)))
    {
        // Leftover from an earlier installation without a backup: treat the
        // original value as absent so rollback removes it instead of keeping our verb.
        return result;
    }
    result.present = true;
    result.value = value;
    return result;
}

struct CapturedClsidCommand
{
    bool keyExisted = false;
    bool defaultPresent = false;
    RawValue defaultValue;
    bool delegatePresent = false;
    RawValue delegateValue;
};

std::expected<CapturedClsidCommand, QString> captureClsidCommand()
{
    CapturedClsidCommand result;
    const auto key =
        openExistingKey(HKEY_CURRENT_USER, kClsidCommandKey, KEY_QUERY_VALUE,
                        QStringLiteral("Failed to inspect the Explorer opennewwindow command key"));
    if (!key)
    {
        return std::unexpected(key.error());
    }
    if (!key->has_value())
    {
        return result;
    }
    result.keyExisted = true;
    const UniqueHKey& commandKey = key.value().value();
    const auto defaultValue =
        readValue(commandKey.get(), nullptr, QStringLiteral("opennewwindow command default value"));
    if (!defaultValue)
    {
        return std::unexpected(defaultValue.error());
    }
    if (defaultValue->has_value())
    {
        result.defaultPresent = true;
        result.defaultValue = defaultValue.value().value();
    }
    const auto delegateValue = readValue(commandKey.get(), L"DelegateExecute",
                                         QStringLiteral("opennewwindow DelegateExecute value"));
    if (!delegateValue)
    {
        return std::unexpected(delegateValue.error());
    }
    if (delegateValue->has_value())
    {
        result.delegatePresent = true;
        result.delegateValue = delegateValue.value().value();
    }
    return result;
}

std::expected<void, QString> writeBackupRaw(HKEY backup,
                                            const wchar_t* name,
                                            const RawValue& value,
                                            const QString& context)
{
    return setValueBytes(backup, name, value.type, value.data.data(), value.data.size(), context);
}

struct CapturedKeyDefault
{
    bool keyExisted = false;
    bool present = false;
    RawValue value;
};

std::expected<CapturedKeyDefault, QString> captureKeyDefault(const wchar_t* subKey, const QString& context)
{
    CapturedKeyDefault result;
    const auto key = openExistingKey(HKEY_CURRENT_USER, subKey, KEY_QUERY_VALUE,
                                     QStringLiteral("Failed to inspect ") + context);
    if (!key)
    {
        return std::unexpected(key.error());
    }
    if (!key->has_value())
    {
        return result;
    }
    result.keyExisted = true;
    const UniqueHKey& existing = key.value().value();
    const auto raw = readValue(existing.get(), nullptr, context + QStringLiteral(" default value"));
    if (!raw)
    {
        return std::unexpected(raw.error());
    }
    if (raw->has_value())
    {
        result.present = true;
        result.value = raw.value().value();
    }
    return result;
}

struct CapturedDde
{
    bool ddeKeyExisted = false;
    bool defaultPresent = false;
    RawValue defaultValue;
    bool applicationKeyExisted = false;
    bool applicationPresent = false;
    RawValue applicationValue;
    bool topicKeyExisted = false;
    bool topicPresent = false;
    RawValue topicValue;
};

std::expected<CapturedDde, QString> captureDdeExec(const VerbRedirectSpec& spec)
{
    const QString label = QString::fromWCharArray(spec.label);
    CapturedDde result;
    const std::wstring ddeKeyName = ddeexecKeyFor(spec);
    const auto dde = captureKeyDefault(ddeKeyName.c_str(), label + QStringLiteral("\\ddeexec"));
    if (!dde)
    {
        return std::unexpected(dde.error());
    }
    result.ddeKeyExisted = dde->keyExisted;
    result.defaultPresent = dde->present;
    if (dde->present)
    {
        result.defaultValue = dde->value;
    }
    const std::wstring applicationKeyName = ddeexecChildKeyFor(spec, L"application");
    const auto application =
        captureKeyDefault(applicationKeyName.c_str(), label + QStringLiteral("\\ddeexec\\application"));
    if (!application)
    {
        return std::unexpected(application.error());
    }
    result.applicationKeyExisted = application->keyExisted;
    result.applicationPresent = application->present;
    if (application->present)
    {
        result.applicationValue = application->value;
    }
    const std::wstring topicKeyName = ddeexecChildKeyFor(spec, L"topic");
    const auto topic = captureKeyDefault(topicKeyName.c_str(), label + QStringLiteral("\\ddeexec\\topic"));
    if (!topic)
    {
        return std::unexpected(topic.error());
    }
    result.topicKeyExisted = topic->keyExisted;
    result.topicPresent = topic->present;
    if (topic->present)
    {
        result.topicValue = topic->value;
    }
    return result;
}

struct CapturedRedirect
{
    bool verbKeyExisted = false;
    bool commandKeyExisted = false;
    bool defaultPresent = false;
    RawValue defaultValue;
    bool delegatePresent = false;
    RawValue delegateValue;
    CapturedDde dde;
};

std::wstring redirectBackupName(const VerbRedirectSpec& spec, const wchar_t* field)
{
    std::wstring name(spec.backupPrefix);
    name += field;
    return name;
}

std::expected<CapturedRedirect, QString> captureRedirect(const VerbRedirectSpec& spec)
{
    CapturedRedirect result;
    const QString label = QString::fromWCharArray(spec.label);
    const auto verbKey = openExistingKey(HKEY_CURRENT_USER, spec.verbKey, KEY_QUERY_VALUE,
                                         QStringLiteral("Failed to inspect ") + label);
    if (!verbKey)
    {
        return std::unexpected(verbKey.error());
    }
    result.verbKeyExisted = verbKey->has_value();
    const auto key =
        openExistingKey(HKEY_CURRENT_USER, spec.commandKey, KEY_QUERY_VALUE,
                        QStringLiteral("Failed to inspect ") + label + QStringLiteral("\\command"));
    if (!key)
    {
        return std::unexpected(key.error());
    }
    if (key->has_value())
    {
        result.commandKeyExisted = true;
        const UniqueHKey& commandKey = key.value().value();
        const auto defaultValue =
            readValue(commandKey.get(), nullptr, label + QStringLiteral("\\command default value"));
        if (!defaultValue)
        {
            return std::unexpected(defaultValue.error());
        }
        if (defaultValue->has_value())
        {
            result.defaultPresent = true;
            result.defaultValue = defaultValue.value().value();
        }
        const auto delegateValue = readValue(commandKey.get(), L"DelegateExecute",
                                             label + QStringLiteral("\\command DelegateExecute value"));
        if (!delegateValue)
        {
            return std::unexpected(delegateValue.error());
        }
        if (delegateValue->has_value())
        {
            result.delegatePresent = true;
            result.delegateValue = delegateValue.value().value();
        }
    }
    auto dde = captureDdeExec(spec);
    if (!dde)
    {
        return std::unexpected(dde.error());
    }
    result.dde = std::move(dde.value());
    return result;
}

std::expected<void, QString> writeDdeBackup(HKEY backup, const VerbRedirectSpec& spec,
                                            const CapturedDde& dde)
{
    const QString label = QString::fromWCharArray(spec.label);
    const auto writeFlag = [&](const wchar_t* field, bool flag, const QString& what)
        -> std::expected<void, QString> {
        return setDwordValue(backup, redirectBackupName(spec, field).c_str(), flag ? DWORD{1} : DWORD{0},
                             label + QStringLiteral(" backup ") + what);
    };
    if (auto result = writeFlag(L"DdeKeyExisted", dde.ddeKeyExisted,
                                QStringLiteral("ddeexec key existence"));
        !result)
    {
        return result;
    }
    if (auto result = writeFlag(L"DdeDefaultPresent", dde.defaultPresent,
                                QStringLiteral("ddeexec default presence"));
        !result)
    {
        return result;
    }
    if (dde.defaultPresent)
    {
        if (auto result = writeBackupRaw(backup, redirectBackupName(spec, L"DdeDefaultValue").c_str(),
                                         dde.defaultValue,
                                         label + QStringLiteral(" backup ddeexec default value"));
            !result)
        {
            return result;
        }
    }
    if (auto result = writeFlag(L"DdeApplicationKeyExisted", dde.applicationKeyExisted,
                                QStringLiteral("ddeexec\\application key existence"));
        !result)
    {
        return result;
    }
    if (auto result = writeFlag(L"DdeApplicationPresent", dde.applicationPresent,
                                QStringLiteral("ddeexec\\application default presence"));
        !result)
    {
        return result;
    }
    if (dde.applicationPresent)
    {
        if (auto result = writeBackupRaw(backup, redirectBackupName(spec, L"DdeApplicationValue").c_str(),
                                         dde.applicationValue,
                                         label + QStringLiteral(" backup ddeexec\\application default value"));
            !result)
        {
            return result;
        }
    }
    if (auto result = writeFlag(L"DdeTopicKeyExisted", dde.topicKeyExisted,
                                QStringLiteral("ddeexec\\topic key existence"));
        !result)
    {
        return result;
    }
    if (auto result = writeFlag(L"DdeTopicPresent", dde.topicPresent,
                                QStringLiteral("ddeexec\\topic default presence"));
        !result)
    {
        return result;
    }
    if (dde.topicPresent)
    {
        if (auto result = writeBackupRaw(backup, redirectBackupName(spec, L"DdeTopicValue").c_str(),
                                         dde.topicValue,
                                         label + QStringLiteral(" backup ddeexec\\topic default value"));
            !result)
        {
            return result;
        }
    }
    return {};
}

std::expected<void, QString> writeRedirectBackup(HKEY backup, const VerbRedirectSpec& spec,
                                                 const CapturedRedirect& captured)
{
    const QString label = QString::fromWCharArray(spec.label);
    if (auto result = setDwordValue(backup,
                                    redirectBackupName(spec, L"VerbKeyExisted").c_str(),
                                    captured.verbKeyExisted ? DWORD{1} : DWORD{0},
                                    label + QStringLiteral(" backup verb key existence"));
        !result)
    {
        return result;
    }
    if (auto result = setDwordValue(backup,
                                    redirectBackupName(spec, L"CommandKeyExisted").c_str(),
                                    captured.commandKeyExisted ? DWORD{1} : DWORD{0},
                                    label + QStringLiteral(" backup command key existence"));
        !result)
    {
        return result;
    }
    if (auto result = setDwordValue(backup,
                                    redirectBackupName(spec, L"DefaultPresent").c_str(),
                                    captured.defaultPresent ? DWORD{1} : DWORD{0},
                                    label + QStringLiteral(" backup command default presence"));
        !result)
    {
        return result;
    }
    if (captured.defaultPresent)
    {
        if (auto result = writeBackupRaw(backup,
                                         redirectBackupName(spec, L"DefaultValue").c_str(),
                                         captured.defaultValue,
                                         label + QStringLiteral(" backup command default value"));
            !result)
        {
            return result;
        }
    }
    if (auto result = setDwordValue(backup,
                                    redirectBackupName(spec, L"DelegatePresent").c_str(),
                                    captured.delegatePresent ? DWORD{1} : DWORD{0},
                                    label + QStringLiteral(" backup command DelegateExecute presence"));
        !result)
    {
        return result;
    }
    if (captured.delegatePresent)
    {
        if (auto result = writeBackupRaw(backup,
                                         redirectBackupName(spec, L"DelegateValue").c_str(),
                                         captured.delegateValue,
                                         label + QStringLiteral(" backup command DelegateExecute value"));
            !result)
        {
            return result;
        }
    }
    return writeDdeBackup(backup, spec, captured.dde);
}

std::expected<void, QString> writeBackup()
{
    const auto directoryResult = captureShellDefault(kDirectoryShellKey, QStringLiteral("Directory\\shell"));
    if (!directoryResult)
    {
        return std::unexpected(directoryResult.error());
    }
    const auto folderResult = captureShellDefault(kFolderShellKey, QStringLiteral("Folder\\shell"));
    if (!folderResult)
    {
        return std::unexpected(folderResult.error());
    }
    const auto clsidResult = captureClsidCommand();
    if (!clsidResult)
    {
        return std::unexpected(clsidResult.error());
    }
    std::array<CapturedRedirect, kVerbRedirectCount> redirects{};
    for (std::size_t i = 0; i < kVerbRedirectCount; ++i)
    {
        auto captured = captureRedirect(kVerbRedirects[i]);
        if (!captured)
        {
            return std::unexpected(captured.error());
        }
        redirects[i] = std::move(captured.value());
    }
    const CapturedShellDefault& directory = directoryResult.value();
    const CapturedShellDefault& folder = folderResult.value();
    const CapturedClsidCommand& clsid = clsidResult.value();

    // Discard any stale or half-written backup before writing the new one.
    if (auto removed = deleteKeyTree(HKEY_CURRENT_USER, kBackupKey,
                                     QStringLiteral("Failed to reset the Explorer integration backup"));
        !removed)
    {
        return removed;
    }
    auto backupKeyResult =
        createKey(HKEY_CURRENT_USER, kBackupKey, QStringLiteral("Failed to create the Explorer integration backup key"));
    if (!backupKeyResult)
    {
        return std::unexpected(backupKeyResult.error());
    }
    const HKEY backup = backupKeyResult->get();

    QString failure;
    const auto recordError = [&failure](const QString& message) {
        if (failure.isEmpty())
        {
            failure = message;
        }
    };
    const auto record = [&recordError](const std::expected<void, QString>& result) {
        if (!result)
        {
            recordError(result.error());
        }
    };

    record(setDwordValue(backup, kBackupDirectoryPresent, directory.present ? DWORD{1} : DWORD{0},
                         QStringLiteral("backup directory shell default presence")));
    if (directory.present)
    {
        record(writeBackupRaw(backup, kBackupDirectoryValue, directory.value,
                              QStringLiteral("backup directory shell default value")));
    }
    record(setDwordValue(backup, kBackupFolderPresent, folder.present ? DWORD{1} : DWORD{0},
                         QStringLiteral("backup folder shell default presence")));
    if (folder.present)
    {
        record(writeBackupRaw(backup, kBackupFolderValue, folder.value,
                              QStringLiteral("backup folder shell default value")));
    }
    record(setDwordValue(backup, kBackupClsidExisted, clsid.keyExisted ? DWORD{1} : DWORD{0},
                         QStringLiteral("backup opennewwindow command key existence")));
    record(setDwordValue(backup, kBackupClsidDefaultPresent, clsid.defaultPresent ? DWORD{1} : DWORD{0},
                         QStringLiteral("backup opennewwindow command default presence")));
    if (clsid.defaultPresent)
    {
        record(writeBackupRaw(backup, kBackupClsidDefaultValue, clsid.defaultValue,
                              QStringLiteral("backup opennewwindow command default value")));
    }
    record(setDwordValue(backup, kBackupClsidDelegatePresent, clsid.delegatePresent ? DWORD{1} : DWORD{0},
                         QStringLiteral("backup opennewwindow DelegateExecute presence")));
    if (clsid.delegatePresent)
    {
        record(writeBackupRaw(backup, kBackupClsidDelegateValue, clsid.delegateValue,
                              QStringLiteral("backup opennewwindow DelegateExecute value")));
    }
    for (std::size_t i = 0; i < kVerbRedirectCount; ++i)
    {
        record(writeRedirectBackup(backup, kVerbRedirects[i], redirects[i]));
    }
    record(setDwordValue(backup, kBackupFormatVersion, kBackupFormatVersionCurrent,
                         QStringLiteral("backup format version")));
    // The validity flag is written last so a partial backup is never treated as valid.
    record(setDwordValue(backup, kBackupValid, DWORD{1}, QStringLiteral("backup validity flag")));
    if (!failure.isEmpty())
    {
        backupKeyResult->reset(); // close the key before removing the backup tree
        RegDeleteTreeW(HKEY_CURRENT_USER, kBackupKey);
        return std::unexpected(failure);
    }
    return {};
}

std::expected<void, QString> installShellVerb(const wchar_t* shellKey,
                                              const wchar_t* verbKey,
                                              const wchar_t* verbCommandKey,
                                              const QString& command)
{
    const auto shell = createKey(HKEY_CURRENT_USER, shellKey, QStringLiteral("Failed to open the shell key"));
    if (!shell)
    {
        return std::unexpected(shell.error());
    }
    if (auto result = setStringValue(shell->get(), nullptr, verbText(),
                                     QStringLiteral("shell default verb"));
        !result)
    {
        return result;
    }

    const auto verb = createKey(HKEY_CURRENT_USER, verbKey, QStringLiteral("Failed to create the FileCommander verb key"));
    if (!verb)
    {
        return std::unexpected(verb.error());
    }
    if (auto result = setStringValue(verb->get(), nullptr, QStringLiteral("Open in FileCommander"),
                                     QStringLiteral("verb display name"));
        !result)
    {
        return result;
    }

    const auto commandKey =
        createKey(HKEY_CURRENT_USER, verbCommandKey, QStringLiteral("Failed to create the FileCommander command key"));
    if (!commandKey)
    {
        return std::unexpected(commandKey.error());
    }
    return setStringValue(commandKey->get(), nullptr, command, QStringLiteral("verb command"));
}

std::expected<void, QString> installVerbRedirect(const VerbRedirectSpec& spec, const QString& command)
{
    const QString label = QString::fromWCharArray(spec.label);
    const auto commandKey = createKey(
        HKEY_CURRENT_USER, spec.commandKey,
        QStringLiteral("Failed to create the %1 command key").arg(label));
    if (!commandKey)
    {
        return std::unexpected(commandKey.error());
    }
    if (auto result = setStringValue(commandKey->get(), nullptr, command,
                                     label + QStringLiteral(" command default value"));
        !result)
    {
        return result;
    }
    if (auto result = setEmptyStringValue(commandKey->get(), L"DelegateExecute",
                                           label + QStringLiteral(" command DelegateExecute value"));
        !result)
    {
        return result;
    }

    // Neutralize shell DDE for this verb. HKCR merges HKLM and HKCU, and the
    // HKLM verb often carries a ddeexec subkey that activates the running
    // Explorer through DDE ("Folders" application), opening an Explorer window
    // with a delay. Writing empty defaults in HKCU overrides the merged values
    // without touching HKLM: the empty ddeexec message disables DDE activation
    // and the empty application/topic subkeys make any remaining DDE attempt
    // unable to reach Explorer. The original HKCU state is saved in backup.
    const std::wstring ddeKeyName = ddeexecKeyFor(spec);
    const auto ddeKey = createKey(
        HKEY_CURRENT_USER, ddeKeyName.c_str(),
        QStringLiteral("Failed to create the %1 ddeexec key").arg(label));
    if (!ddeKey)
    {
        return std::unexpected(ddeKey.error());
    }
    if (auto result = setEmptyStringValue(ddeKey->get(), nullptr,
                                          label + QStringLiteral(" ddeexec default value"));
        !result)
    {
        return result;
    }
    const wchar_t* const ddeChildren[] = {L"application", L"topic"};
    for (const wchar_t* child : ddeChildren)
    {
        const QString childLabel = label + QStringLiteral("\\ddeexec\\") + QString::fromWCharArray(child);
        const std::wstring childKeyName = ddeexecChildKeyFor(spec, child);
        const auto childKey = createKey(
            HKEY_CURRENT_USER, childKeyName.c_str(),
            QStringLiteral("Failed to create the %1 key").arg(childLabel));
        if (!childKey)
        {
            return std::unexpected(childKey.error());
        }
        if (auto result = setEmptyStringValue(childKey->get(), nullptr,
                                              childLabel + QStringLiteral(" default value"));
            !result)
        {
            return result;
        }
    }
    return {};
}

std::expected<void, QString> installIntegration(const QString& executablePath)
{
    const QString exe = QDir::toNativeSeparators(executablePath);
    const QString verbCommand = QLatin1Char('"') + exe + QStringLiteral("\" --from-shell \"%1\"");
    // Forward the folder like the verb redirects do: the running instance
    // then activates the already-open tab/window with the path selected
    // (instead of either spawning a duplicate window or, without %1, having
    // no folder to hand to the existing window).
    const QString clsidCommand = verbCommand;

    if (auto result = installShellVerb(kDirectoryShellKey, kDirectoryVerbKey, kDirectoryVerbCommandKey,
                                       verbCommand);
        !result)
    {
        return result;
    }
    if (auto result = installShellVerb(kFolderShellKey, kFolderVerbKey, kFolderVerbCommandKey, verbCommand);
        !result)
    {
        return result;
    }

    const auto commandKey =
        createKey(HKEY_CURRENT_USER, kClsidCommandKey,
                  QStringLiteral("Failed to create the Explorer opennewwindow command key"));
    if (!commandKey)
    {
        return std::unexpected(commandKey.error());
    }
    if (auto result = setStringValue(commandKey->get(), nullptr, clsidCommand,
                                     QStringLiteral("opennewwindow command default value"));
        !result)
    {
        return result;
    }
    if (auto result = setEmptyStringValue(commandKey->get(), L"DelegateExecute",
                                          QStringLiteral("opennewwindow DelegateExecute value"));
        !result)
    {
        return result;
    }
    for (const VerbRedirectSpec& spec : kVerbRedirects)
    {
        if (auto result = installVerbRedirect(spec, verbCommand); !result)
        {
            return result;
        }
    }
    return {};
}

std::expected<DWORD, QString> readBackupDword(HKEY backup, const wchar_t* name, const QString& context)
{
    const auto raw = readValue(backup, name, context);
    if (!raw)
    {
        return std::unexpected(raw.error());
    }
    if (!raw->has_value())
    {
        return DWORD{0};
    }
    const RawValue& value = raw.value().value();
    if (value.type != REG_DWORD || value.data.size() < sizeof(DWORD))
    {
        return std::unexpected(QStringLiteral("Backup value %1 has an unexpected type.").arg(context));
    }
    DWORD result = 0;
    std::memcpy(&result, value.data.data(), sizeof(result));
    return result;
}

std::expected<RawValue, QString> readBackupRaw(HKEY backup, const wchar_t* name, const QString& context)
{
    const auto raw = readValue(backup, name, context);
    if (!raw)
    {
        return std::unexpected(raw.error());
    }
    if (!raw->has_value())
    {
        return std::unexpected(QStringLiteral("Backup value %1 is missing.").arg(context));
    }
    return raw.value().value();
}

std::expected<CapturedDde, QString> readDdeBackup(HKEY backup, const VerbRedirectSpec& spec)
{
    const QString label = QString::fromWCharArray(spec.label);
    CapturedDde captured;
    const auto readFlag = [&](const wchar_t* field, const QString& what, bool& out)
        -> std::expected<void, QString> {
        const auto value = readBackupDword(backup, redirectBackupName(spec, field).c_str(),
                                           label + QStringLiteral(" backup ") + what);
        if (!value)
        {
            return std::unexpected(value.error());
        }
        out = value.value() != 0;
        return {};
    };
    const auto readRawIfPresent = [&](const wchar_t* field, const QString& what, RawValue& out)
        -> std::expected<void, QString> {
        auto raw = readBackupRaw(backup, redirectBackupName(spec, field).c_str(),
                                 label + QStringLiteral(" backup ") + what);
        if (!raw)
        {
            return std::unexpected(raw.error());
        }
        out = std::move(raw.value());
        return {};
    };
    if (auto result = readFlag(L"DdeKeyExisted", QStringLiteral("ddeexec key existence"),
                               captured.ddeKeyExisted);
        !result)
    {
        return std::unexpected(result.error());
    }
    if (auto result = readFlag(L"DdeDefaultPresent", QStringLiteral("ddeexec default presence"),
                               captured.defaultPresent);
        !result)
    {
        return std::unexpected(result.error());
    }
    if (captured.defaultPresent)
    {
        if (auto result = readRawIfPresent(L"DdeDefaultValue", QStringLiteral("ddeexec default value"),
                                           captured.defaultValue);
            !result)
        {
            return std::unexpected(result.error());
        }
    }
    if (auto result = readFlag(L"DdeApplicationKeyExisted",
                               QStringLiteral("ddeexec\\application key existence"),
                               captured.applicationKeyExisted);
        !result)
    {
        return std::unexpected(result.error());
    }
    if (auto result = readFlag(L"DdeApplicationPresent",
                               QStringLiteral("ddeexec\\application default presence"),
                               captured.applicationPresent);
        !result)
    {
        return std::unexpected(result.error());
    }
    if (captured.applicationPresent)
    {
        if (auto result = readRawIfPresent(L"DdeApplicationValue",
                                           QStringLiteral("ddeexec\\application default value"),
                                           captured.applicationValue);
            !result)
        {
            return std::unexpected(result.error());
        }
    }
    if (auto result = readFlag(L"DdeTopicKeyExisted", QStringLiteral("ddeexec\\topic key existence"),
                               captured.topicKeyExisted);
        !result)
    {
        return std::unexpected(result.error());
    }
    if (auto result = readFlag(L"DdeTopicPresent", QStringLiteral("ddeexec\\topic default presence"),
                               captured.topicPresent);
        !result)
    {
        return std::unexpected(result.error());
    }
    if (captured.topicPresent)
    {
        if (auto result = readRawIfPresent(L"DdeTopicValue", QStringLiteral("ddeexec\\topic default value"),
                                           captured.topicValue);
            !result)
        {
            return std::unexpected(result.error());
        }
    }
    return captured;
}

std::expected<CapturedRedirect, QString> readRedirectBackup(HKEY backup,
                                                            const VerbRedirectSpec& spec,
                                                            bool includeDde)
{
    const QString label = QString::fromWCharArray(spec.label);
    CapturedRedirect captured;
    const auto verbExisted = readBackupDword(
        backup, redirectBackupName(spec, L"VerbKeyExisted").c_str(),
        label + QStringLiteral(" backup verb key existence"));
    if (!verbExisted)
    {
        return std::unexpected(verbExisted.error());
    }
    const auto commandExisted = readBackupDword(
        backup, redirectBackupName(spec, L"CommandKeyExisted").c_str(),
        label + QStringLiteral(" backup command key existence"));
    if (!commandExisted)
    {
        return std::unexpected(commandExisted.error());
    }
    captured.verbKeyExisted = verbExisted.value() != 0;
    captured.commandKeyExisted = commandExisted.value() != 0;
    if (captured.commandKeyExisted)
    {
        const auto defaultPresent = readBackupDword(
            backup, redirectBackupName(spec, L"DefaultPresent").c_str(),
            label + QStringLiteral(" backup command default presence"));
        if (!defaultPresent)
        {
            return std::unexpected(defaultPresent.error());
        }
        const auto delegatePresent = readBackupDword(
            backup, redirectBackupName(spec, L"DelegatePresent").c_str(),
            label + QStringLiteral(" backup command DelegateExecute presence"));
        if (!delegatePresent)
        {
            return std::unexpected(delegatePresent.error());
        }
        captured.defaultPresent = defaultPresent.value() != 0;
        captured.delegatePresent = delegatePresent.value() != 0;
        if (captured.defaultPresent)
        {
            auto raw = readBackupRaw(backup, redirectBackupName(spec, L"DefaultValue").c_str(),
                                     label + QStringLiteral(" backup command default value"));
            if (!raw)
            {
                return std::unexpected(raw.error());
            }
            captured.defaultValue = std::move(raw.value());
        }
        if (captured.delegatePresent)
        {
            auto raw = readBackupRaw(backup, redirectBackupName(spec, L"DelegateValue").c_str(),
                                     label + QStringLiteral(" backup command DelegateExecute value"));
            if (!raw)
            {
                return std::unexpected(raw.error());
            }
            captured.delegateValue = std::move(raw.value());
        }
    }
    if (includeDde)
    {
        auto dde = readDdeBackup(backup, spec);
        if (!dde)
        {
            return std::unexpected(dde.error());
        }
        captured.dde = std::move(dde.value());
    }
    return captured;
}

std::expected<void, QString> restoreDdeExec(const VerbRedirectSpec& spec, const CapturedDde& dde)
{
    const QString label = QString::fromWCharArray(spec.label);
    QString firstError;
    const auto recordError = [&firstError](const QString& message) {
        if (firstError.isEmpty())
        {
            firstError = message;
        }
    };
    const auto record = [&recordError](const std::expected<void, QString>& result) {
        if (!result)
        {
            recordError(result.error());
        }
    };
    const std::wstring ddeKeyName = ddeexecKeyFor(spec);
    if (!dde.ddeKeyExisted)
    {
        record(deleteKeyTree(HKEY_CURRENT_USER, ddeKeyName.c_str(),
                             QStringLiteral("Failed to remove the FileCommander %1 ddeexec key").arg(label)));
        if (!firstError.isEmpty())
        {
            return std::unexpected(firstError);
        }
        return {};
    }
    const auto restoreDefault = [&](const wchar_t* subKey, const QString& what, bool present,
                                    const RawValue& value) {
        const auto key = createKey(HKEY_CURRENT_USER, subKey,
                                   QStringLiteral("Failed to restore %1").arg(what));
        if (!key)
        {
            recordError(key.error());
            return;
        }
        if (present)
        {
            record(setValueBytes(key->get(), nullptr, value.type, value.data.data(), value.data.size(),
                                 what + QStringLiteral(" default value")));
        }
        else
        {
            record(deleteValue(key->get(), nullptr, what + QStringLiteral(" default value")));
        }
    };
    restoreDefault(ddeKeyName.c_str(), label + QStringLiteral("\\ddeexec"), dde.defaultPresent,
                   dde.defaultValue);
    const auto restoreChild = [&](const wchar_t* child, bool keyExisted, bool present,
                                  const RawValue& value) {
        const QString childLabel = label + QStringLiteral("\\ddeexec\\") + QString::fromWCharArray(child);
        const std::wstring childKeyName = ddeexecChildKeyFor(spec, child);
        if (!keyExisted)
        {
            record(deleteKeyTree(HKEY_CURRENT_USER, childKeyName.c_str(),
                                 QStringLiteral("Failed to remove the FileCommander %1 key").arg(childLabel)));
            return;
        }
        restoreDefault(childKeyName.c_str(), childLabel, present, value);
    };
    restoreChild(L"application", dde.applicationKeyExisted, dde.applicationPresent, dde.applicationValue);
    restoreChild(L"topic", dde.topicKeyExisted, dde.topicPresent, dde.topicValue);
    if (!firstError.isEmpty())
    {
        return std::unexpected(firstError);
    }
    return {};
}

// Backups written by older releases do not contain the redirects/ddeexec
// fields added later. The added keys were untouched by those releases, so
// capturing their current state now still records the pre-integration values.
// For redirects already recorded in format version 2 only the new ddeexec
// fields are captured (re-capturing the command would record our own
// redirected command). Redirects introduced in version 3 are captured fully.
std::expected<void, QString> upgradeBackupWithRedirects()
{
    auto backupKeyResult =
        openExistingKey(HKEY_CURRENT_USER, kBackupKey, KEY_QUERY_VALUE | KEY_SET_VALUE,
                        QStringLiteral("Failed to open the Explorer integration backup key"));
    if (!backupKeyResult)
    {
        return std::unexpected(backupKeyResult.error());
    }
    if (!backupKeyResult->has_value())
    {
        return std::unexpected(QStringLiteral("The Explorer integration backup key is missing."));
    }
    const HKEY backup = backupKeyResult.value().value().get();
    const auto version = readBackupDword(backup, kBackupFormatVersion, QStringLiteral("backup format version"));
    if (!version)
    {
        return std::unexpected(version.error());
    }
    if (version.value() >= kBackupFormatVersionCurrent)
    {
        return {};
    }
    const DWORD fromVersion = version.value();
    for (std::size_t i = 0; i < kVerbRedirectCount; ++i)
    {
        const VerbRedirectSpec& spec = kVerbRedirects[i];
        if (fromVersion < spec.introducedVersion)
        {
            auto captured = captureRedirect(spec);
            if (!captured)
            {
                return std::unexpected(captured.error());
            }
            if (auto written = writeRedirectBackup(backup, spec, captured.value()); !written)
            {
                return std::unexpected(written.error());
            }
        }
        else
        {
            auto dde = captureDdeExec(spec);
            if (!dde)
            {
                return std::unexpected(dde.error());
            }
            if (auto written = writeDdeBackup(backup, spec, dde.value()); !written)
            {
                return std::unexpected(written.error());
            }
        }
    }
    return setDwordValue(backup, kBackupFormatVersion, kBackupFormatVersionCurrent,
                         QStringLiteral("backup format version"));
}

std::expected<void, QString> rollbackWithBackup()
{
    auto backupKeyResult =
        openExistingKey(HKEY_CURRENT_USER, kBackupKey, KEY_QUERY_VALUE,
                        QStringLiteral("Failed to open the Explorer integration backup key"));
    if (!backupKeyResult)
    {
        return std::unexpected(backupKeyResult.error());
    }
    if (!backupKeyResult->has_value())
    {
        return std::unexpected(QStringLiteral("The Explorer integration backup key is missing."));
    }
    const HKEY backup = backupKeyResult.value().value().get();

    const auto directoryPresentResult =
        readBackupDword(backup, kBackupDirectoryPresent, QStringLiteral("directory shell default presence"));
    if (!directoryPresentResult)
    {
        return std::unexpected(directoryPresentResult.error());
    }
    const auto folderPresentResult =
        readBackupDword(backup, kBackupFolderPresent, QStringLiteral("folder shell default presence"));
    if (!folderPresentResult)
    {
        return std::unexpected(folderPresentResult.error());
    }
    const auto clsidExistedResult =
        readBackupDword(backup, kBackupClsidExisted, QStringLiteral("opennewwindow command key existence"));
    if (!clsidExistedResult)
    {
        return std::unexpected(clsidExistedResult.error());
    }

    const bool directoryPresent = directoryPresentResult.value() != 0;
    const bool folderPresent = folderPresentResult.value() != 0;
    const bool clsidExisted = clsidExistedResult.value() != 0;
    const auto formatVersionResult =
        readBackupDword(backup, kBackupFormatVersion, QStringLiteral("backup format version"));
    if (!formatVersionResult)
    {
        return std::unexpected(formatVersionResult.error());
    }
    const bool hasRedirects = formatVersionResult.value() >= kBackupFormatVersionRedirects;
    const bool hasDde = formatVersionResult.value() >= kBackupFormatVersionDde;

    std::optional<RawValue> directoryValue;
    if (directoryPresent)
    {
        auto raw = readBackupRaw(backup, kBackupDirectoryValue,
                                 QStringLiteral("directory shell default value"));
        if (!raw)
        {
            return std::unexpected(raw.error());
        }
        directoryValue = std::move(raw.value());
    }
    std::optional<RawValue> folderValue;
    if (folderPresent)
    {
        auto raw = readBackupRaw(backup, kBackupFolderValue, QStringLiteral("folder shell default value"));
        if (!raw)
        {
            return std::unexpected(raw.error());
        }
        folderValue = std::move(raw.value());
    }

    bool clsidDefaultPresent = false;
    bool clsidDelegatePresent = false;
    std::optional<RawValue> clsidDefaultValue;
    std::optional<RawValue> clsidDelegateValue;
    if (clsidExisted)
    {
        const auto clsidDefaultPresentResult =
            readBackupDword(backup, kBackupClsidDefaultPresent,
                            QStringLiteral("opennewwindow command default presence"));
        if (!clsidDefaultPresentResult)
        {
            return std::unexpected(clsidDefaultPresentResult.error());
        }
        const auto clsidDelegatePresentResult =
            readBackupDword(backup, kBackupClsidDelegatePresent,
                            QStringLiteral("opennewwindow DelegateExecute presence"));
        if (!clsidDelegatePresentResult)
        {
            return std::unexpected(clsidDelegatePresentResult.error());
        }
        clsidDefaultPresent = clsidDefaultPresentResult.value() != 0;
        clsidDelegatePresent = clsidDelegatePresentResult.value() != 0;
        if (clsidDefaultPresent)
        {
            auto raw = readBackupRaw(backup, kBackupClsidDefaultValue,
                                     QStringLiteral("opennewwindow command default value"));
            if (!raw)
            {
                return std::unexpected(raw.error());
            }
            clsidDefaultValue = std::move(raw.value());
        }
        if (clsidDelegatePresent)
        {
            auto raw = readBackupRaw(backup, kBackupClsidDelegateValue,
                                     QStringLiteral("opennewwindow DelegateExecute value"));
            if (!raw)
            {
                return std::unexpected(raw.error());
            }
            clsidDelegateValue = std::move(raw.value());
        }
    }

    std::array<CapturedRedirect, kVerbRedirectCount> redirects{};
    if (hasRedirects)
    {
        for (std::size_t i = 0; i < kVerbRedirectCount; ++i)
        {
            auto captured = readRedirectBackup(backup, kVerbRedirects[i], hasDde);
            if (!captured)
            {
                return std::unexpected(captured.error());
            }
            redirects[i] = std::move(captured.value());
        }
    }

    backupKeyResult->reset(); // all backup values are captured; close the handle before rollback

    QString firstError;
    const auto recordError = [&firstError](const QString& message) {
        if (firstError.isEmpty())
        {
            firstError = message;
        }
    };
    const auto record = [&recordError](const std::expected<void, QString>& result) {
        if (!result)
        {
            recordError(result.error());
        }
    };

    record(deleteKeyTree(HKEY_CURRENT_USER, kDirectoryVerbKey,
                         QStringLiteral("Failed to remove the Directory FileCommander verb")));
    record(deleteKeyTree(HKEY_CURRENT_USER, kFolderVerbKey,
                         QStringLiteral("Failed to remove the Folder FileCommander verb")));

    const auto restoreShell = [&](const wchar_t* shellKey, bool present,
                                  const std::optional<RawValue>& saved, const QString& label) {
        if (present)
        {
            if (!saved)
            {
                recordError(QStringLiteral("Backup is missing the saved %1 default value.").arg(label));
                return;
            }
            const auto key = createKey(HKEY_CURRENT_USER, shellKey, QStringLiteral("Failed to open ") + label);
            if (!key)
            {
                recordError(key.error());
                return;
            }
            record(setValueBytes(key->get(), nullptr, saved->type, saved->data.data(), saved->data.size(),
                                 label + QStringLiteral(" default value")));
        }
        else
        {
            const auto key = openExistingKey(HKEY_CURRENT_USER, shellKey, KEY_QUERY_VALUE | KEY_SET_VALUE,
                                             QStringLiteral("Failed to open ") + label);
            if (!key)
            {
                recordError(key.error());
                return;
            }
            if (!key->has_value())
            {
                return;
            }
            const UniqueHKey& existing = key.value().value();
            record(deleteValue(existing.get(), nullptr, label + QStringLiteral(" default value")));
        }
    };

    restoreShell(kDirectoryShellKey, directoryPresent, directoryValue, QStringLiteral("Directory\\shell"));
    restoreShell(kFolderShellKey, folderPresent, folderValue, QStringLiteral("Folder\\shell"));

    if (clsidExisted)
    {
        const auto commandKey =
            createKey(HKEY_CURRENT_USER, kClsidCommandKey,
                      QStringLiteral("Failed to restore the Explorer opennewwindow command key"));
        if (!commandKey)
        {
            recordError(commandKey.error());
        }
        else
        {
            if (clsidDefaultPresent)
            {
                if (!clsidDefaultValue)
                {
                    recordError(QStringLiteral("Backup is missing the saved opennewwindow command default value."));
                }
                else
                {
                    record(setValueBytes(commandKey->get(), nullptr, clsidDefaultValue->type,
                                         clsidDefaultValue->data.data(), clsidDefaultValue->data.size(),
                                         QStringLiteral("opennewwindow command default value")));
                }
            }
            else
            {
                record(deleteValue(commandKey->get(), nullptr,
                                   QStringLiteral("opennewwindow command default value")));
            }
            if (clsidDelegatePresent)
            {
                if (!clsidDelegateValue)
                {
                    recordError(QStringLiteral("Backup is missing the saved opennewwindow DelegateExecute value."));
                }
                else
                {
                    record(setValueBytes(commandKey->get(), L"DelegateExecute", clsidDelegateValue->type,
                                         clsidDelegateValue->data.data(), clsidDelegateValue->data.size(),
                                         QStringLiteral("opennewwindow DelegateExecute value")));
                }
            }
            else
            {
                record(deleteValue(commandKey->get(), L"DelegateExecute",
                                   QStringLiteral("opennewwindow DelegateExecute value")));
            }
        }
    }
    else
    {
        record(deleteKeyTree(HKEY_CURRENT_USER, kClsidCommandKey,
                             QStringLiteral("Failed to remove the Explorer opennewwindow command key")));
        record(cleanupEmptyClsidParents());
    }

    if (hasRedirects)
    {
        for (std::size_t i = 0; i < kVerbRedirectCount; ++i)
        {
            const VerbRedirectSpec& spec = kVerbRedirects[i];
            const CapturedRedirect& captured = redirects[i];
            const QString label = QString::fromWCharArray(spec.label);
            if (!captured.commandKeyExisted)
            {
                record(deleteKeyTree(
                    HKEY_CURRENT_USER, spec.commandKey,
                    QStringLiteral("Failed to remove the FileCommander %1 command key").arg(label)));
                if (hasDde)
                {
                    record(restoreDdeExec(spec, captured.dde));
                }
                if (!captured.verbKeyExisted)
                {
                    record(deleteKeyIfEmpty(
                        HKEY_CURRENT_USER, spec.verbKey,
                        QStringLiteral("Failed to remove the empty %1 key").arg(label)));
                }
                continue;
            }
            const auto commandKey = createKey(
                HKEY_CURRENT_USER, spec.commandKey,
                QStringLiteral("Failed to restore the %1 command key").arg(label));
            if (!commandKey)
            {
                recordError(commandKey.error());
            }
            else
            {
                if (captured.defaultPresent)
                {
                    record(setValueBytes(commandKey->get(), nullptr, captured.defaultValue.type,
                                         captured.defaultValue.data.data(), captured.defaultValue.data.size(),
                                         label + QStringLiteral(" command default value")));
                }
                else
                {
                    record(deleteValue(commandKey->get(), nullptr,
                                       label + QStringLiteral(" command default value")));
                }
                if (captured.delegatePresent)
                {
                    record(setValueBytes(commandKey->get(), L"DelegateExecute", captured.delegateValue.type,
                                         captured.delegateValue.data.data(), captured.delegateValue.data.size(),
                                         label + QStringLiteral(" command DelegateExecute value")));
                }
                else
                {
                    record(deleteValue(commandKey->get(), L"DelegateExecute",
                                       label + QStringLiteral(" command DelegateExecute value")));
                }
            }
            if (hasDde)
            {
                record(restoreDdeExec(spec, captured.dde));
            }
        }
    }

    if (!firstError.isEmpty())
    {
        return std::unexpected(firstError);
    }
    if (auto removed = deleteKeyTree(HKEY_CURRENT_USER, kBackupKey,
                                     QStringLiteral("Failed to remove the Explorer integration backup key"));
        !removed)
    {
        return removed;
    }
    return {};
}

std::expected<void, QString> rollbackWithoutBackup()
{
    QString firstError;
    const auto recordError = [&firstError](const QString& message) {
        if (firstError.isEmpty())
        {
            firstError = message;
        }
    };
    const auto record = [&recordError](const std::expected<void, QString>& result) {
        if (!result)
        {
            recordError(result.error());
        }
    };

    record(deleteKeyTree(HKEY_CURRENT_USER, kDirectoryVerbKey,
                         QStringLiteral("Failed to remove the Directory FileCommander verb")));
    record(deleteKeyTree(HKEY_CURRENT_USER, kFolderVerbKey,
                         QStringLiteral("Failed to remove the Folder FileCommander verb")));

    const auto removeVerbDefaultIfOurs = [&](const wchar_t* shellKey, const QString& label) {
        const auto key = openExistingKey(HKEY_CURRENT_USER, shellKey, KEY_QUERY_VALUE | KEY_SET_VALUE,
                                         QStringLiteral("Failed to open ") + label);
        if (!key)
        {
            recordError(key.error());
            return;
        }
        if (!key->has_value())
        {
            return;
        }
        const UniqueHKey& existing = key.value().value();
        const auto raw = readValue(existing.get(), nullptr, label + QStringLiteral(" default value"));
        if (!raw)
        {
            recordError(raw.error());
            return;
        }
        if (!raw->has_value())
        {
            return;
        }
        if (!equalsVerb(rawValueToString(raw.value().value())))
        {
            return;
        }
        record(deleteValue(existing.get(), nullptr, label + QStringLiteral(" default value")));
    };
    removeVerbDefaultIfOurs(kDirectoryShellKey, QStringLiteral("Directory\\shell"));
    removeVerbDefaultIfOurs(kFolderShellKey, QStringLiteral("Folder\\shell"));

    // Without a backup, remove the CLSID command key only when it clearly
    // belongs to FileCommander: empty REG_SZ DelegateExecute + quoted exe path.
    const auto clsidOurs = isFileCommanderClsidCommandKey();
    if (!clsidOurs)
    {
        recordError(clsidOurs.error());
    }
    else if (*clsidOurs)
    {
        record(deleteKeyTree(HKEY_CURRENT_USER, kClsidCommandKey,
                             QStringLiteral("Failed to remove the FileCommander opennewwindow command key")));
        record(cleanupEmptyClsidParents());
    }

    for (const VerbRedirectSpec& spec : kVerbRedirects)
    {
        const QString label = QString::fromWCharArray(spec.label);
        bool changed = false;
        const auto commandOurs = isFileCommanderVerbRedirectCommandKey(spec);
        if (!commandOurs)
        {
            recordError(commandOurs.error());
        }
        else if (*commandOurs)
        {
            record(deleteKeyTree(HKEY_CURRENT_USER, spec.commandKey,
                                 QStringLiteral("Failed to remove the FileCommander %1 command key").arg(label)));
            changed = true;
        }
        const auto ddeOurs = isFileCommanderDdeExecKey(spec);
        if (!ddeOurs)
        {
            recordError(ddeOurs.error());
        }
        else if (*ddeOurs)
        {
            const std::wstring ddeKeyName = ddeexecKeyFor(spec);
            record(deleteKeyTree(HKEY_CURRENT_USER, ddeKeyName.c_str(),
                                 QStringLiteral("Failed to remove the FileCommander %1 ddeexec key").arg(label)));
            changed = true;
        }
        if (changed)
        {
            record(deleteKeyIfEmpty(HKEY_CURRENT_USER, spec.verbKey,
                                    QStringLiteral("Failed to remove the empty %1 key").arg(label)));
        }
    }

    if (!firstError.isEmpty())
    {
        return std::unexpected(firstError);
    }
    return {};
}

} // namespace

bool ExplorerIntegration::apply(bool enabled, const QString& executablePath, QString* error)
{
    if (error != nullptr)
    {
        error->clear();
    }

    if (enabled)
    {
        if (executablePath.trimmed().isEmpty())
        {
            return setError(error, QStringLiteral("The FileCommander executable path is empty."));
        }
        const auto valid = backupIsValid();
        if (!valid)
        {
            return setError(error, valid.error());
        }
        if (!*valid)
        {
            const auto backup = writeBackup();
            if (!backup)
            {
                return setError(error, backup.error());
            }
        }
        else
        {
            const auto upgraded = upgradeBackupWithRedirects();
            if (!upgraded)
            {
                return setError(error, upgraded.error());
            }
        }
        const auto installed = installIntegration(executablePath);
        if (!installed)
        {
            return setError(error, installed.error());
        }
        return true;
    }

    const auto valid = backupIsValid();
    if (!valid)
    {
        return setError(error, valid.error());
    }
    if (*valid)
    {
        const auto rolledBack = rollbackWithBackup();
        if (!rolledBack)
        {
            return setError(error, rolledBack.error());
        }
        return true;
    }
    if (!isInstalled())
    {
        return true; // safe no-op: nothing installed by us and no backup to restore
    }
    const auto rolledBack = rollbackWithoutBackup();
    if (!rolledBack)
    {
        return setError(error, rolledBack.error());
    }
    return true;
}

bool ExplorerIntegration::isInstalled()
{
    const auto directoryCommand = keyExists(HKEY_CURRENT_USER, kDirectoryVerbCommandKey);
    if (directoryCommand && *directoryCommand)
    {
        return true;
    }
    const auto folderCommand = keyExists(HKEY_CURRENT_USER, kFolderVerbCommandKey);
    if (folderCommand && *folderCommand)
    {
        return true;
    }
    // Also detect our CLSID opennewwindow redirection (needed for rollback
    // when the verb keys or the backup were removed or lost).
    const auto clsidOurs = isFileCommanderClsidCommandKey();
    if (clsidOurs && *clsidOurs)
    {
        return true;
    }
    for (const VerbRedirectSpec& spec : kVerbRedirects)
    {
        const auto ours = isFileCommanderVerbRedirectCommandKey(spec);
        if (ours && *ours)
        {
            return true;
        }
        const auto ddeOurs = isFileCommanderDdeExecKey(spec);
        if (ddeOurs && *ddeOurs)
        {
            return true;
        }
    }

    const auto shellDefaultIsVerb = [](const wchar_t* shellKey) {
        const auto key = openExistingKey(HKEY_CURRENT_USER, shellKey, KEY_QUERY_VALUE, QStringLiteral("Failed to inspect"));
        if (!key || !key->has_value())
        {
            return false;
        }
        const UniqueHKey& existing = key.value().value();
        const auto raw = readValue(existing.get(), nullptr, QStringLiteral("shell default value"));
        if (!raw || !raw->has_value())
        {
            return false;
        }
        return equalsVerb(rawValueToString(raw.value().value()));
    };
    return shellDefaultIsVerb(kDirectoryShellKey) || shellDefaultIsVerb(kFolderShellKey);
}

QString ExplorerIntegration::verbName()
{
    return QStringLiteral("FileCommander");
}

bool ExplorerIntegration::isShellNamespacePath(const QString& path)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty())
    {
        return false;
    }
    return trimmed.startsWith(QStringLiteral("::"))
           || trimmed.startsWith(QStringLiteral("shell::"), Qt::CaseInsensitive)
           || trimmed.startsWith(QStringLiteral("shell:"), Qt::CaseInsensitive);
}

bool ExplorerIntegration::openInSystemExplorer(const QString& path)
{
    if (path.trimmed().isEmpty())
    {
        return false;
    }
    return QProcess::startDetached(QStringLiteral("explorer.exe"), QStringList{path});
}

} // namespace fc::win
