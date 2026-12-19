#include "fcwin/WfxHost.h"

#include "fcwin/PluginSdk.h"

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QStringList>
#include <QThread>
#include <QTime>
#include <QVariant>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

namespace fc::win {
namespace {

// FsDefaultParamStruct interface version reported to WFX plugins (the Double
// Commander VFSInit convention: PluginInterfaceVersionLow = 0,
// PluginInterfaceVersionHi = 2).
constexpr TcDword kWfxInterfaceVersionLow = 0;
constexpr TcDword kWfxInterfaceVersionHi = 2;

constexpr int kRootNameBufferSize = MAX_PATH; // 256 bytes, as Double Commander allocates

// Safety cap for content-field enumeration; real plugins stay far below this.
constexpr int kMaxSupportedFieldProbes = 10000;
constexpr int kSupportedFieldBufferChars = 1024;
// Passed to FsContentGetValue(W) as maxlen, in bytes. Wide results are read
// up to kContentValueBufferChars wchar_t.
constexpr int kContentValueBufferMaxLen = 8192;
constexpr int kContentValueBufferChars = kContentValueBufferMaxLen / static_cast<int>(sizeof(wchar_t));
// FsExecuteFile(W) may rewrite the remote name in place for FS_EXEC_SYMLINK.
// WFX 2.0 supports long names up to 1023 characters (plus terminator).
constexpr int kExecutePathBufferChars = 1024;

// FILETIME epoch (1601-01-01) to Unix epoch (1970-01-01), in 100 ns ticks.
constexpr quint64 kFileTimeEpochOffsetTicks = 116444736000000000ULL;
constexpr quint64 kFileTimeTicksPerMillisecond = 10000ULL;

std::atomic<int>& nextWfxPluginNumber()
{
    static std::atomic<int> counter{1};
    return counter;
}

QString win32ErrorText(DWORD code)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buffer.data(),
                                        static_cast<DWORD>(buffer.size()), nullptr);
    if (length > 0)
    {
        return QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed();
    }
    return QStringLiteral("Win32 error %1").arg(code);
}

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

QString wfxFileErrorName(int code)
{
    switch (code)
    {
    case FS_FILE_OK:
        return QStringLiteral("success");
    case FS_FILE_EXISTS:
        return QStringLiteral("file exists");
    case FS_FILE_NOTFOUND:
        return QStringLiteral("file not found");
    case FS_FILE_READERROR:
        return QStringLiteral("read error");
    case FS_FILE_WRITEERROR:
        return QStringLiteral("write error");
    case FS_FILE_USERABORT:
        return QStringLiteral("aborted by user");
    case FS_FILE_NOTSUPPORTED:
        return QStringLiteral("not supported");
    case FS_FILE_EXISTSRESUMEALLOWED:
        return QStringLiteral("file exists, resume allowed");
    default:
        return QStringLiteral("unknown error");
    }
}

// VFS-style remote path ('/' separators, relative to the plugin root) to the
// plugin's path format: '\' separators with a leading '\'. "" and "/" map to
// "\". "." segments and empty segments are dropped.
QString wfxPluginPath(const QString& remotePath)
{
    QString path = remotePath;
    path.replace(u'\\', u'/');
    const QStringList parts = path.split(u'/', Qt::SkipEmptyParts);
    QStringList segments;
    segments.reserve(parts.size());
    for (const QString& part : parts)
    {
        if (part == QStringLiteral("."))
        {
            continue;
        }
        segments.append(part);
    }
    if (segments.isEmpty())
    {
        return QStringLiteral("\\");
    }
    return QLatin1Char('\\') + segments.join(QLatin1Char('\\'));
}

// Inverse of wfxPluginPath for FS_EXEC_SYMLINK targets: plugin path
// ('\' separators, leading '\') back to the VFS-style remote path.
// "\" maps back to "" (the plugin root).
QString wfxRemotePathFromPluginPath(const QString& pluginPath)
{
    QString path = pluginPath;
    path.replace(u'\\', u'/');
    const QStringList parts = path.split(u'/', Qt::SkipEmptyParts);
    QStringList segments;
    segments.reserve(parts.size());
    for (const QString& part : parts)
    {
        if (part != QStringLiteral("."))
        {
            segments.append(part);
        }
    }
    return segments.join(u'/');
}

QVariant decodeContentValue(int result, const std::array<std::byte, kContentValueBufferMaxLen>& buffer,
                            int fieldIndex, const QString& remotePath, QString* error)
{
    const auto fail = [error](const QString& message) -> QVariant {
        if (error != nullptr)
        {
            *error = message;
        }
        return {};
    };
    const auto* const raw = reinterpret_cast<const char*>(buffer.data());
    switch (result)
    {
    case ft_nosuchfield:
        return fail(QStringLiteral("WFX plugin has no content field %1").arg(fieldIndex));
    case ft_fileerror:
        return fail(QStringLiteral("WFX plugin reported a file error for content field %1 in '%2'")
                        .arg(fieldIndex)
                        .arg(remotePath));
    case ft_fieldempty:
        return fail(QStringLiteral("Content field %1 is empty for '%2'").arg(fieldIndex).arg(remotePath));
    case ft_ondemand:
        return fail(QStringLiteral("Content field %1 is only available on demand for '%2'")
                        .arg(fieldIndex)
                        .arg(remotePath));
    case ft_notsupported:
        return fail(QStringLiteral("Content field %1 is not supported for '%2'").arg(fieldIndex).arg(remotePath));
    case ft_setcancel:
        return fail(QStringLiteral("WFX plugin cancelled content field %1 for '%2'").arg(fieldIndex).arg(remotePath));
    case ft_delayed:
        return fail(QStringLiteral("WFX plugin delayed content field %1 for '%2' and returned no value")
                        .arg(fieldIndex)
                        .arg(remotePath));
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
            return fail(QStringLiteral("WFX plugin returned an invalid date for content field %1").arg(fieldIndex));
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
            return fail(QStringLiteral("WFX plugin returned an invalid time for content field %1").arg(fieldIndex));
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
        return QVariant(narrowTextFromBuffer(raw, kContentValueBufferMaxLen));
    case ft_datetime: {
        const std::optional<QDateTime> dateTime = dateTimeFromBuffer(buffer.data());
        if (!dateTime.has_value())
        {
            return fail(QStringLiteral("WFX plugin returned an out-of-range FILETIME for content field %1")
                            .arg(fieldIndex));
        }
        return QVariant(*dateTime);
    }
    case ft_stringw:
    case ft_fulltextw:
        return QVariant(wideTextFromBuffer(reinterpret_cast<const wchar_t*>(buffer.data()), kContentValueBufferChars));
    default:
        return fail(QStringLiteral("WFX plugin returned unsupported content field type %1 for field %2")
                        .arg(result)
                        .arg(fieldIndex));
    }
}

// --- Per-plugin callback state registry -----------------------------------
// The plugin identifies itself in callbacks only by the plugin number passed
// to FsInit(W), so RequestProc resolves credentials through this registry by
// plugin number. The registry has its own mutex and is never held while
// calling into a host (host -> registry lock order only), so callbacks that
// run while the host mutex is held cannot deadlock.

struct WfxCallbackState
{
    VfsCredentials credentials;
};

QMutex& wfxStateMutex()
{
    static QMutex mutex;
    return mutex;
}

QHash<int, WfxCallbackState>& wfxStates()
{
    static QHash<int, WfxCallbackState> states;
    return states;
}

void registerWfxState(int pluginNr, const VfsCredentials& credentials)
{
    const std::lock_guard<QMutex> lock(wfxStateMutex());
    WfxCallbackState state;
    state.credentials = credentials;
    wfxStates().insert(pluginNr, state);
}

void unregisterWfxState(int pluginNr)
{
    const std::lock_guard<QMutex> lock(wfxStateMutex());
    wfxStates().remove(pluginNr);
}

void updateWfxCredentials(int pluginNr, const VfsCredentials& credentials)
{
    const std::lock_guard<QMutex> lock(wfxStateMutex());
    const auto it = wfxStates().find(pluginNr);
    if (it != wfxStates().end())
    {
        it.value().credentials = credentials;
    }
}

// --- Host callbacks passed to FsInit(W) -----------------------------------

// TC WFX convention: return 0 to continue, non-zero to abort. Cancellation is
// not exposed at the host API level, so progress always continues.
int FC_PLUGIN_CALL wfxProgressProcA(int pluginNr, char* sourceName, char* targetName, int percentDone)
{
    Q_UNUSED(pluginNr);
    Q_UNUSED(sourceName);
    Q_UNUSED(targetName);
    Q_UNUSED(percentDone);
    return 0;
}

int FC_PLUGIN_CALL wfxProgressProcW(int pluginNr, wchar_t* sourceName, wchar_t* targetName, int percentDone)
{
    Q_UNUSED(pluginNr);
    Q_UNUSED(sourceName);
    Q_UNUSED(targetName);
    Q_UNUSED(percentDone);
    return 0;
}

void FC_PLUGIN_CALL wfxLogProcA(int pluginNr, int msgType, char* logString)
{
    Q_UNUSED(pluginNr);
    Q_UNUSED(msgType);
    Q_UNUSED(logString);
}

void FC_PLUGIN_CALL wfxLogProcW(int pluginNr, int msgType, wchar_t* logString)
{
    Q_UNUSED(pluginNr);
    Q_UNUSED(msgType);
    Q_UNUSED(logString);
}

// RequestProc: answers RT_UserName and RT_Password from the host's stored
// credentials; every other request type is declined (0). The returned text
// is bounded by maxLen characters/bytes and always NUL-terminated.
TcBool FC_PLUGIN_CALL wfxRequestProcA(int pluginNr, int requestType, char* customTitle, char* customText,
                                       char* returnedText, int maxLen)
{
    Q_UNUSED(customTitle);
    Q_UNUSED(customText);
    try
    {
        if (returnedText == nullptr || maxLen <= 0)
        {
            return 0;
        }
        if (requestType != RT_UserName && requestType != RT_Password)
        {
            return 0;
        }
        QString value;
        {
            const std::lock_guard<QMutex> lock(wfxStateMutex());
            const auto it = wfxStates().constFind(pluginNr);
            if (it == wfxStates().constEnd())
            {
                return 0;
            }
            value = requestType == RT_UserName ? it.value().credentials.username
                                               : it.value().credentials.password;
        }
        const QByteArray local = value.toLocal8Bit();
        const qsizetype capacity = static_cast<qsizetype>(maxLen);
        const qsizetype count = qMin<qsizetype>(local.size(), capacity - 1);
        if (count > 0)
        {
            std::memcpy(returnedText, local.constData(), static_cast<size_t>(count));
        }
        returnedText[count] = '\0';
        return 1;
    }
    catch (...)
    {
        return 0;
    }
}

TcBool FC_PLUGIN_CALL wfxRequestProcW(int pluginNr, int requestType, wchar_t* customTitle, wchar_t* customText,
                                       wchar_t* returnedText, int maxLen)
{
    Q_UNUSED(customTitle);
    Q_UNUSED(customText);
    try
    {
        if (returnedText == nullptr || maxLen <= 0)
        {
            return 0;
        }
        if (requestType != RT_UserName && requestType != RT_Password)
        {
            return 0;
        }
        QString value;
        {
            const std::lock_guard<QMutex> lock(wfxStateMutex());
            const auto it = wfxStates().constFind(pluginNr);
            if (it == wfxStates().constEnd())
            {
                return 0;
            }
            value = requestType == RT_UserName ? it.value().credentials.username
                                               : it.value().credentials.password;
        }
        const std::wstring wide = value.toStdWString();
        const qsizetype capacity = static_cast<qsizetype>(maxLen);
        const qsizetype count = qMin<qsizetype>(static_cast<qsizetype>(wide.size()), capacity - 1);
        if (count > 0)
        {
            std::memcpy(returnedText, wide.data(), static_cast<size_t>(count) * sizeof(wchar_t));
        }
        returnedText[count] = L'\0';
        return 1;
    }
    catch (...)
    {
        return 0;
    }
}

// FsSetCryptCallback handlers: no password-manager integration; report
// E_SUCCESS (0) for every mode.
int FC_PLUGIN_CALL wfxCryptProcA(int pluginNr, int cryptoNr, int mode, char* connectionName, char* password,
                                 int maxLen)
{
    Q_UNUSED(pluginNr);
    Q_UNUSED(cryptoNr);
    Q_UNUSED(mode);
    Q_UNUSED(connectionName);
    Q_UNUSED(password);
    Q_UNUSED(maxLen);
    return 0;
}

int FC_PLUGIN_CALL wfxCryptProcW(int pluginNr, int cryptoNr, int mode, wchar_t* connectionName, wchar_t* password,
                                 int maxLen)
{
    Q_UNUSED(pluginNr);
    Q_UNUSED(cryptoNr);
    Q_UNUSED(mode);
    Q_UNUSED(connectionName);
    Q_UNUSED(password);
    Q_UNUSED(maxLen);
    return 0;
}

bool isInvalidFindHandle(TcHandle handle)
{
    return handle == nullptr || reinterpret_cast<std::intptr_t>(handle) == static_cast<std::intptr_t>(-1);
}

void appendFindEntryW(std::vector<WfxEntry>& entries, const TcWin32FindDataW& data)
{
    const QString name = wideTextFromBuffer(data.cFileName, kTcMaxPath);
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral(".."))
    {
        return;
    }
    WfxEntry entry;
    entry.name = name;
    const TcDword attributes = data.dwFileAttributes;
    entry.isDirectory = (attributes & FS_FILE_ATTRIBUTE_DIRECTORY) != 0;
    entry.isLink = (attributes & FS_FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    entry.attributes = attributes & ~FS_FILE_ATTRIBUTE_UNIX_MODE;
    entry.size = entry.isDirectory
                     ? 0
                     : ((static_cast<std::uint64_t>(data.nFileSizeHigh) << 32)
                        | static_cast<std::uint64_t>(data.nFileSizeLow));
    const std::uint64_t ticks = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32)
                                | static_cast<std::uint64_t>(data.ftLastWriteTime.dwLowDateTime);
    entry.modifiedTicks = static_cast<std::int64_t>(ticks);
    entries.push_back(std::move(entry));
}

void appendFindEntryA(std::vector<WfxEntry>& entries, const TcWin32FindDataA& data)
{
    const QString name = narrowTextFromBuffer(data.cFileName, kTcMaxPath);
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral(".."))
    {
        return;
    }
    WfxEntry entry;
    entry.name = name;
    const TcDword attributes = data.dwFileAttributes;
    entry.isDirectory = (attributes & FS_FILE_ATTRIBUTE_DIRECTORY) != 0;
    entry.isLink = (attributes & FS_FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    entry.attributes = attributes & ~FS_FILE_ATTRIBUTE_UNIX_MODE;
    entry.size = entry.isDirectory
                     ? 0
                     : ((static_cast<std::uint64_t>(data.nFileSizeHigh) << 32)
                        | static_cast<std::uint64_t>(data.nFileSizeLow));
    const std::uint64_t ticks = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32)
                                | static_cast<std::uint64_t>(data.ftLastWriteTime.dwLowDateTime);
    entry.modifiedTicks = static_cast<std::int64_t>(ticks);
    entries.push_back(std::move(entry));
}

class WfxFindCloser final
{
public:
    WfxFindCloser(TcHandle handle, TcFsFindCloseFn closeFn) noexcept : m_handle(handle), m_closeFn(closeFn)
    {
    }

    ~WfxFindCloser()
    {
        if (m_handle != nullptr && m_closeFn != nullptr)
        {
            m_closeFn(m_handle);
        }
    }

    WfxFindCloser(const WfxFindCloser&) = delete;
    WfxFindCloser& operator=(const WfxFindCloser&) = delete;

private:
    TcHandle m_handle = nullptr;
    TcFsFindCloseFn m_closeFn = nullptr;
};

} // namespace

WfxPluginHost::~WfxPluginHost()
{
    unload();
}

void WfxPluginHost::unloadLocked()
{
    ++m_generation;
    m_initializedThreads.clear();
    if (m_pluginNr != 0)
    {
        unregisterWfxState(m_pluginNr);
        m_pluginNr = 0;
    }
    if (m_module != nullptr)
    {
        FreeLibrary(static_cast<HMODULE>(m_module));
        m_module = nullptr;
    }
    m_initW = nullptr;
    m_initA = nullptr;
    m_findFirstW = nullptr;
    m_findFirstA = nullptr;
    m_findNextW = nullptr;
    m_findNextA = nullptr;
    m_findClose = nullptr;
    m_getFileW = nullptr;
    m_getFileA = nullptr;
    m_putFileW = nullptr;
    m_putFileA = nullptr;
    m_mkDirW = nullptr;
    m_mkDirA = nullptr;
    m_deleteFileW = nullptr;
    m_deleteFileA = nullptr;
    m_removeDirW = nullptr;
    m_removeDirA = nullptr;
    m_renMovW = nullptr;
    m_renMovA = nullptr;
    m_statusInfoW = nullptr;
    m_statusInfoA = nullptr;
    m_setDefaultParams = nullptr;
    m_getDefRootName = nullptr;
    m_setCryptW = nullptr;
    m_setCryptA = nullptr;
    m_executeFileW = nullptr;
    m_executeFileA = nullptr;
    m_contentGetSupportedField = nullptr;
    m_contentGetSupportedFieldFlags = nullptr;
    m_contentGetValueW = nullptr;
    m_contentGetValueA = nullptr;
    m_contentFields.clear();
    m_contentFieldsValid = false;
    m_dllPath.clear();
    m_rootName.clear();
    m_credentials = {};
}

void WfxPluginHost::unload()
{
    const std::lock_guard<QMutex> lock(m_mutex);
    unloadLocked();
}

bool WfxPluginHost::isLoaded() const noexcept
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_module != nullptr;
}

QString WfxPluginHost::dllPath() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_dllPath;
}

QString WfxPluginHost::pluginName() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return QFileInfo(m_dllPath).completeBaseName();
}

QString WfxPluginHost::rootName() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_rootName;
}

void WfxPluginHost::setCredentials(const VfsCredentials& credentials)
{
    const std::lock_guard<QMutex> lock(m_mutex);
    m_credentials = credentials;
    if (m_module != nullptr && m_pluginNr != 0)
    {
        updateWfxCredentials(m_pluginNr, m_credentials);
    }
}

VfsCredentials WfxPluginHost::credentials() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_credentials;
}

bool WfxPluginHost::load(const QString& dllPath, QString* error)
{
    return load(dllPath, QString{}, error);
}

bool WfxPluginHost::load(const QString& dllPath, const QString& iniPath, QString* error)
{
    const std::lock_guard<QMutex> lock(m_mutex);
    unloadLocked();

    if (dllPath.isEmpty())
    {
        setLoadError(error, QStringLiteral("WFX plugin path is empty"));
        return false;
    }
    if (!QFileInfo::exists(dllPath))
    {
        setLoadError(error, QStringLiteral("WFX plugin '%1' does not exist").arg(dllPath));
        return false;
    }

    // Reject wrong-bitness / non-DLL files with a plain reason before
    // LoadLibraryExW runs any plugin code.
    QString bitnessError;
    if (!checkPluginBitness(dllPath, &bitnessError))
    {
        setLoadError(error, QStringLiteral("WFX plugin rejected before load: %1").arg(bitnessError));
        return false;
    }

    const std::wstring widePath = QDir::toNativeSeparators(dllPath).toStdWString();
    SetLastError(0);
    HMODULE module = LoadLibraryExW(widePath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (module == nullptr)
    {
        const DWORD code = GetLastError();
        setLoadError(error,
                     QStringLiteral("failed to load WFX plugin '%1': %2 (Win32 error %3)")
                         .arg(dllPath, win32ErrorText(code), QString::number(code)));
        return false;
    }

    TcFsInitWFn initW = resolveExport<TcFsInitWFn>(module, "FsInitW");
    TcFsInitFn initA = nullptr;
    if (initW == nullptr)
    {
        initA = resolveExport<TcFsInitFn>(module, "FsInit");
    }

    TcFsFindFirstWFn findFirstW = resolveExport<TcFsFindFirstWFn>(module, "FsFindFirstW");
    TcFsFindFirstFn findFirstA = nullptr;
    if (findFirstW == nullptr)
    {
        findFirstA = resolveExport<TcFsFindFirstFn>(module, "FsFindFirst");
    }
    TcFsFindNextWFn findNextW = resolveExport<TcFsFindNextWFn>(module, "FsFindNextW");
    TcFsFindNextFn findNextA = nullptr;
    if (findNextW == nullptr)
    {
        findNextA = resolveExport<TcFsFindNextFn>(module, "FsFindNext");
    }
    TcFsFindCloseFn findClose = resolveExport<TcFsFindCloseFn>(module, "FsFindClose");

    TcFsGetFileWFn getFileW = resolveExport<TcFsGetFileWFn>(module, "FsGetFileW");
    TcFsGetFileFn getFileA = nullptr;
    if (getFileW == nullptr)
    {
        getFileA = resolveExport<TcFsGetFileFn>(module, "FsGetFile");
    }

    QStringList missing;
    if (initW == nullptr && initA == nullptr)
    {
        missing.append(QStringLiteral("FsInitW or FsInit"));
    }
    if (findFirstW == nullptr && findFirstA == nullptr)
    {
        missing.append(QStringLiteral("FsFindFirstW or FsFindFirst"));
    }
    if (findNextW == nullptr && findNextA == nullptr)
    {
        missing.append(QStringLiteral("FsFindNextW or FsFindNext"));
    }
    if (findClose == nullptr)
    {
        missing.append(QStringLiteral("FsFindClose"));
    }
    if (getFileW == nullptr && getFileA == nullptr)
    {
        missing.append(QStringLiteral("FsGetFileW or FsGetFile"));
    }
    if (!missing.isEmpty())
    {
        setLoadError(error, QStringLiteral("WFX plugin '%1' is missing required exports: %2")
                                .arg(dllPath, missing.join(QStringLiteral(", "))));
        FreeLibrary(module);
        return false;
    }

    m_module = static_cast<void*>(module);
    m_initW = initW;
    m_initA = initA;
    m_findFirstW = findFirstW;
    m_findFirstA = findFirstA;
    m_findNextW = findNextW;
    m_findNextA = findNextA;
    m_findClose = findClose;
    m_getFileW = getFileW;
    m_getFileA = getFileA;

    m_putFileW = resolveExport<TcFsPutFileWFn>(module, "FsPutFileW");
    if (m_putFileW == nullptr)
    {
        m_putFileA = resolveExport<TcFsPutFileFn>(module, "FsPutFile");
    }
    m_mkDirW = resolveExport<TcFsMkDirWFn>(module, "FsMkDirW");
    if (m_mkDirW == nullptr)
    {
        m_mkDirA = resolveExport<TcFsMkDirFn>(module, "FsMkDir");
    }
    m_deleteFileW = resolveExport<TcFsDeleteFileWFn>(module, "FsDeleteFileW");
    if (m_deleteFileW == nullptr)
    {
        m_deleteFileA = resolveExport<TcFsDeleteFileFn>(module, "FsDeleteFile");
    }
    m_removeDirW = resolveExport<TcFsRemoveDirWFn>(module, "FsRemoveDirW");
    if (m_removeDirW == nullptr)
    {
        m_removeDirA = resolveExport<TcFsRemoveDirFn>(module, "FsRemoveDir");
    }
    m_renMovW = resolveExport<TcFsRenMovFileWFn>(module, "FsRenMovFileW");
    if (m_renMovW == nullptr)
    {
        m_renMovA = resolveExport<TcFsRenMovFileFn>(module, "FsRenMovFile");
    }
    m_statusInfoW = resolveExport<TcFsStatusInfoWFn>(module, "FsStatusInfoW");
    if (m_statusInfoW == nullptr)
    {
        m_statusInfoA = resolveExport<TcFsStatusInfoFn>(module, "FsStatusInfo");
    }
    m_setDefaultParams = resolveExport<TcFsSetDefaultParamsFn>(module, "FsSetDefaultParams");
    m_getDefRootName = resolveExport<TcFsGetDefRootNameFn>(module, "FsGetDefRootName");
    m_setCryptW = resolveExport<TcFsSetCryptCallbackWFn>(module, "FsSetCryptCallbackW");
    if (m_setCryptW == nullptr)
    {
        m_setCryptA = resolveExport<TcFsSetCryptCallbackFn>(module, "FsSetCryptCallback");
    }
    m_executeFileW = resolveExport<TcFsExecuteFileWFn>(module, "FsExecuteFileW");
    if (m_executeFileW == nullptr)
    {
        m_executeFileA = resolveExport<TcFsExecuteFileFn>(module, "FsExecuteFile");
    }
    // The WFX content ABI only defines the ANSI FsContentGetSupportedField.
    m_contentGetSupportedField =
        resolveExport<TcFsContentGetSupportedFieldFn>(module, "FsContentGetSupportedField");
    m_contentGetSupportedFieldFlags =
        resolveExport<TcFsContentGetSupportedFieldFlagsFn>(module, "FsContentGetSupportedFieldFlags");
    m_contentGetValueW = resolveExport<TcFsContentGetValueWFn>(module, "FsContentGetValueW");
    if (m_contentGetValueW == nullptr)
    {
        m_contentGetValueA = resolveExport<TcFsContentGetValueFn>(module, "FsContentGetValue");
    }

    m_dllPath = dllPath;
    m_rootName.clear();
    m_credentials = {};
    // A fresh load always starts with no initialized threads; bump the
    // generation so any stale per-thread marker from a previous load is
    // ignored even if the map were somehow not cleared.
    ++m_generation;
    m_initializedThreads.clear();
    m_pluginNr = nextWfxPluginNumber().fetch_add(1, std::memory_order_relaxed);
    if (m_pluginNr <= 0)
    {
        m_pluginNr = nextWfxPluginNumber().fetch_add(1, std::memory_order_relaxed);
    }
    registerWfxState(m_pluginNr, m_credentials);

    // FsDefaultParamStruct (272 bytes) with the WFX interface version
    // (Low = 0, Hi = 2), sent right after load.
    if (m_setDefaultParams != nullptr)
    {
        FsDefaultParamStruct params{};
        params.size = static_cast<int>(sizeof(params));
        params.PluginInterfaceVersionLow = kWfxInterfaceVersionLow;
        params.PluginInterfaceVersionHi = kWfxInterfaceVersionHi;
        fillDefaultIniName(params.DefaultIniName, dllPath, iniPath);
        m_setDefaultParams(&params);
    }

    // Module-wide crypt callback (no plugin number in the real ABI).
    if (m_setCryptW != nullptr)
    {
        m_setCryptW(&wfxCryptProcW, 0, 0);
    }
    if (m_setCryptA != nullptr)
    {
        m_setCryptA(&wfxCryptProcA, 0, 0);
    }

    if (m_getDefRootName != nullptr)
    {
        std::array<char, kRootNameBufferSize> buffer{};
        m_getDefRootName(buffer.data(), static_cast<int>(buffer.size()));
        m_rootName = narrowTextFromBuffer(buffer.data(), static_cast<qsizetype>(buffer.size()));
    }

    return true;
}

bool WfxPluginHost::ensureInitializedLocked() const
{
    if (m_module == nullptr || m_pluginNr == 0)
    {
        return false;
    }
    const Qt::HANDLE threadId = QThread::currentThreadId();
    const auto initializedIt = m_initializedThreads.constFind(threadId);
    if (initializedIt != m_initializedThreads.constEnd() && initializedIt.value() == m_generation)
    {
        return true;
    }
    int result = 0;
    if (m_initW != nullptr)
    {
        result = m_initW(m_pluginNr, &wfxProgressProcW, &wfxLogProcW, &wfxRequestProcW);
    }
    else if (m_initA != nullptr)
    {
        result = m_initA(m_pluginNr, &wfxProgressProcA, &wfxLogProcA, &wfxRequestProcA);
    }
    if (result == 0)
    {
        return false;
    }
    m_initializedThreads.insert(threadId, m_generation);
    return true;
}

std::expected<std::vector<WfxEntry>, QString> WfxPluginHost::listDirectory(const QString& remotePath) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    if (!ensureInitializedLocked())
    {
        return std::unexpected(
            QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }

    const bool useWide = m_findFirstW != nullptr && m_findNextW != nullptr;
    const bool useAnsi = m_findFirstA != nullptr && m_findNextA != nullptr;
    if (!useWide && !useAnsi)
    {
        return std::unexpected(QStringLiteral("WFX plugin does not export a matching FsFindFirst/FsFindNext pair"));
    }

    const QString pluginPath = wfxPluginPath(remotePath);
    std::vector<WfxEntry> entries;

    if (useWide)
    {
        std::wstring widePath = pluginPath.toStdWString();
        TcWin32FindDataW data{};
        const TcHandle findHandle = m_findFirstW(widePath.data(), &data);
        if (isInvalidFindHandle(findHandle))
        {
            return std::unexpected(QStringLiteral("Cannot list WFX directory '%1'").arg(remotePath));
        }
        const WfxFindCloser closer(findHandle, m_findClose);
        appendFindEntryW(entries, data);
        for (;;)
        {
            TcWin32FindDataW next{};
            if (m_findNextW(findHandle, &next) == 0)
            {
                break;
            }
            appendFindEntryW(entries, next);
        }
        return entries;
    }

    QByteArray localPath = pluginPath.toLocal8Bit();
    TcWin32FindDataA data{};
    const TcHandle findHandle = m_findFirstA(localPath.data(), &data);
    if (isInvalidFindHandle(findHandle))
    {
        return std::unexpected(QStringLiteral("Cannot list WFX directory '%1'").arg(remotePath));
    }
    const WfxFindCloser closer(findHandle, m_findClose);
    appendFindEntryA(entries, data);
    for (;;)
    {
        TcWin32FindDataA next{};
        if (m_findNextA(findHandle, &next) == 0)
        {
            break;
        }
        appendFindEntryA(entries, next);
    }
    return entries;
}

std::expected<void, QString> WfxPluginHost::getFile(const QString& remotePath, const QString& localPath,
                                                    int copyFlags) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    if (m_getFileW == nullptr && m_getFileA == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin does not support downloading files"));
    }
    if (!ensureInitializedLocked())
    {
        return std::unexpected(
            QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }
    if (localPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("WFX download local path is empty"));
    }

    const QString pluginPath = wfxPluginPath(remotePath);
    int result = FS_FILE_NOTSUPPORTED;
    if (m_getFileW != nullptr)
    {
        std::wstring remoteWide = pluginPath.toStdWString();
        std::wstring localWide = QDir::toNativeSeparators(localPath).toStdWString();
        result = m_getFileW(remoteWide.data(), localWide.data(), copyFlags, nullptr);
    }
    else
    {
        QByteArray remoteLocal = pluginPath.toLocal8Bit();
        QByteArray localLocal = QDir::toNativeSeparators(localPath).toLocal8Bit();
        result = m_getFileA(remoteLocal.data(), localLocal.data(), copyFlags, nullptr);
    }
    if (result != FS_FILE_OK)
    {
        return std::unexpected(QStringLiteral("Cannot download WFX file '%1': %2 (code %3)")
                                   .arg(remotePath, wfxFileErrorName(result))
                                   .arg(result));
    }
    return {};
}

std::expected<void, QString> WfxPluginHost::putFile(const QString& localPath, const QString& remotePath,
                                                    int copyFlags) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    if (m_putFileW == nullptr && m_putFileA == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin does not support uploading files"));
    }
    if (!ensureInitializedLocked())
    {
        return std::unexpected(
            QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }
    if (localPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("WFX upload local path is empty"));
    }

    const QString pluginPath = wfxPluginPath(remotePath);
    int result = FS_FILE_NOTSUPPORTED;
    if (m_putFileW != nullptr)
    {
        std::wstring remoteWide = pluginPath.toStdWString();
        std::wstring localWide = QDir::toNativeSeparators(localPath).toStdWString();
        result = m_putFileW(localWide.data(), remoteWide.data(), copyFlags);
    }
    else
    {
        QByteArray remoteLocal = pluginPath.toLocal8Bit();
        QByteArray localLocal = QDir::toNativeSeparators(localPath).toLocal8Bit();
        result = m_putFileA(localLocal.data(), remoteLocal.data(), copyFlags);
    }
    if (result != FS_FILE_OK)
    {
        return std::unexpected(QStringLiteral("Cannot upload WFX file '%1': %2 (code %3)")
                                   .arg(remotePath, wfxFileErrorName(result))
                                   .arg(result));
    }
    return {};
}

std::expected<void, QString> WfxPluginHost::makeDirectory(const QString& remotePath) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    if (m_mkDirW == nullptr && m_mkDirA == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin does not support creating directories"));
    }
    if (!ensureInitializedLocked())
    {
        return std::unexpected(
            QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }

    const QString pluginPath = wfxPluginPath(remotePath);
    if (pluginPath == QStringLiteral("\\"))
    {
        return std::unexpected(QStringLiteral("Cannot create the WFX root directory"));
    }
    const qsizetype separator = pluginPath.lastIndexOf(u'\\');
    const QString parentPluginPath = separator > 0 ? pluginPath.left(separator) : QStringLiteral("\\");

    const auto statusInfo = [this](const QString& directory, int startEnd, int operation) {
        if (m_statusInfoW != nullptr)
        {
            std::wstring wide = directory.toStdWString();
            m_statusInfoW(wide.data(), startEnd, operation);
        }
        else if (m_statusInfoA != nullptr)
        {
            QByteArray local = directory.toLocal8Bit();
            m_statusInfoA(local.data(), startEnd, operation);
        }
    };

    statusInfo(parentPluginPath, FS_STATUS_START, FS_STATUS_OP_MKDIR);
    bool created = false;
    if (m_mkDirW != nullptr)
    {
        std::wstring widePath = pluginPath.toStdWString();
        created = m_mkDirW(widePath.data()) != 0;
    }
    else
    {
        QByteArray localPath = pluginPath.toLocal8Bit();
        created = m_mkDirA(localPath.data()) != 0;
    }
    statusInfo(parentPluginPath, FS_STATUS_END, FS_STATUS_OP_MKDIR);

    if (!created)
    {
        return std::unexpected(QStringLiteral("Cannot create WFX directory '%1'").arg(remotePath));
    }
    return {};
}

std::expected<void, QString> WfxPluginHost::deleteFile(const QString& remotePath) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    if (m_deleteFileW == nullptr && m_deleteFileA == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin does not support deleting files"));
    }
    if (!ensureInitializedLocked())
    {
        return std::unexpected(
            QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }

    const QString pluginPath = wfxPluginPath(remotePath);
    bool deleted = false;
    if (m_deleteFileW != nullptr)
    {
        std::wstring widePath = pluginPath.toStdWString();
        deleted = m_deleteFileW(widePath.data()) != 0;
    }
    else
    {
        QByteArray localPath = pluginPath.toLocal8Bit();
        deleted = m_deleteFileA(localPath.data()) != 0;
    }
    if (!deleted)
    {
        return std::unexpected(QStringLiteral("Cannot delete WFX file '%1'").arg(remotePath));
    }
    return {};
}

std::expected<void, QString> WfxPluginHost::removeDirectory(const QString& remotePath) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    if (m_removeDirW == nullptr && m_removeDirA == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin does not support removing directories"));
    }
    if (!ensureInitializedLocked())
    {
        return std::unexpected(
            QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }

    const QString pluginPath = wfxPluginPath(remotePath);
    bool removed = false;
    if (m_removeDirW != nullptr)
    {
        std::wstring widePath = pluginPath.toStdWString();
        removed = m_removeDirW(widePath.data()) != 0;
    }
    else
    {
        QByteArray localPath = pluginPath.toLocal8Bit();
        removed = m_removeDirA(localPath.data()) != 0;
    }
    if (!removed)
    {
        return std::unexpected(QStringLiteral("Cannot remove WFX directory '%1'").arg(remotePath));
    }
    return {};
}

std::expected<void, QString> WfxPluginHost::rename(const QString& fromPath, const QString& toPath, bool move,
                                                   bool overwrite) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    if (m_renMovW == nullptr && m_renMovA == nullptr)
    {
        return std::unexpected(QStringLiteral("WFX plugin does not support renaming files"));
    }
    if (!ensureInitializedLocked())
    {
        return std::unexpected(
            QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }
    if (fromPath.isEmpty() || toPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("WFX rename path is empty"));
    }

    const QString fromPluginPath = wfxPluginPath(fromPath);
    const QString toPluginPath = wfxPluginPath(toPath);
    int result = FS_FILE_NOTSUPPORTED;
    if (m_renMovW != nullptr)
    {
        std::wstring fromWide = fromPluginPath.toStdWString();
        std::wstring toWide = toPluginPath.toStdWString();
        result = m_renMovW(fromWide.data(), toWide.data(), move ? 1 : 0, overwrite ? 1 : 0, nullptr);
    }
    else
    {
        QByteArray fromLocal = fromPluginPath.toLocal8Bit();
        QByteArray toLocal = toPluginPath.toLocal8Bit();
        result = m_renMovA(fromLocal.data(), toLocal.data(), move ? 1 : 0, overwrite ? 1 : 0, nullptr);
    }
    if (result != FS_FILE_OK)
    {
        return std::unexpected(QStringLiteral("Cannot rename WFX path '%1' to '%2': %3 (code %4)")
                                   .arg(fromPath, toPath, wfxFileErrorName(result))
                                   .arg(result));
    }
    return {};
}

bool WfxPluginHost::executeFile(void* mainWindowHwnd, const QString& remotePath, const QString& verb,
                                QString* error, QString* symlinkTarget) const
{
    if (error != nullptr)
    {
        error->clear();
    }
    if (symlinkTarget != nullptr)
    {
        symlinkTarget->clear();
    }
    const std::lock_guard<QMutex> lock(m_mutex);
    const auto fail = [error](const QString& message) {
        setLoadError(error, message);
        return false;
    };
    if (m_module == nullptr)
    {
        return fail(QStringLiteral("WFX plugin is not loaded"));
    }
    if (m_executeFileW == nullptr && m_executeFileA == nullptr)
    {
        return fail(QStringLiteral("WFX plugin does not support executing entries"));
    }
    if (!ensureInitializedLocked())
    {
        return fail(QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }

    // TC always passes a verb ("open", "properties", "chmod", "quote" or a
    // plugin-specific one); an empty verb from our callers means Enter/open.
    const QString effectiveVerb = verb.isEmpty() ? QStringLiteral("open") : verb;
    const QString pluginPath = wfxPluginPath(remotePath);
    const TcHwnd mainWindow = mainWindowHwnd;
    int result = FS_EXEC_ERROR;
    QString pluginTarget;

    if (m_executeFileW != nullptr)
    {
        // Mutable buffer: FsExecuteFile(W) may rewrite remoteName in place
        // to the symlink target when returning FS_EXEC_SYMLINK.
        std::array<wchar_t, kExecutePathBufferChars> remoteBuffer{};
        const std::wstring remoteWide = pluginPath.toStdWString();
        const qsizetype remoteCount =
            qMin<qsizetype>(static_cast<qsizetype>(remoteWide.size()),
                            static_cast<qsizetype>(remoteBuffer.size()) - 1);
        if (remoteCount > 0)
        {
            std::memcpy(remoteBuffer.data(), remoteWide.data(),
                        static_cast<size_t>(remoteCount) * sizeof(wchar_t));
        }
        std::wstring verbWide = effectiveVerb.toStdWString();
        result = m_executeFileW(mainWindow, remoteBuffer.data(), verbWide.data());
        if (result == FS_EXEC_SYMLINK)
        {
            pluginTarget = wideTextFromBuffer(remoteBuffer.data(), static_cast<qsizetype>(remoteBuffer.size()));
        }
    }
    else
    {
        std::array<char, kExecutePathBufferChars> remoteBuffer{};
        const QByteArray remoteLocal = pluginPath.toLocal8Bit();
        const qsizetype remoteCount =
            qMin<qsizetype>(static_cast<qsizetype>(remoteLocal.size()),
                            static_cast<qsizetype>(remoteBuffer.size()) - 1);
        if (remoteCount > 0)
        {
            std::memcpy(remoteBuffer.data(), remoteLocal.constData(), static_cast<size_t>(remoteCount));
        }
        QByteArray verbLocal = effectiveVerb.toLocal8Bit();
        result = m_executeFileA(mainWindow, remoteBuffer.data(), verbLocal.data());
        if (result == FS_EXEC_SYMLINK)
        {
            pluginTarget = narrowTextFromBuffer(remoteBuffer.data(), static_cast<qsizetype>(remoteBuffer.size()));
        }
    }

    switch (result)
    {
    case FS_EXEC_OK:
        return true;
    case FS_EXEC_YOURSELF:
        // Empty error: the caller should perform its normal open/execute action.
        return false;
    case FS_EXEC_SYMLINK:
        if (symlinkTarget != nullptr)
        {
            *symlinkTarget = wfxRemotePathFromPluginPath(pluginTarget);
        }
        // Empty error: the caller should navigate to *symlinkTarget when it was
        // requested and non-empty, otherwise fall back to its normal action.
        return false;
    case FS_EXEC_ERROR:
    default:
        return fail(QStringLiteral("Cannot execute WFX entry '%1' (verb '%2'): plugin reported error (code %3)")
                        .arg(remotePath, effectiveVerb)
                        .arg(result));
    }
}

QVector<WfxField> WfxPluginHost::contentFields() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr || m_contentGetSupportedField == nullptr)
    {
        return {};
    }
    if (m_contentFieldsValid)
    {
        return m_contentFields;
    }
    if (!ensureInitializedLocked())
    {
        return {};
    }

    QVector<WfxField> fields;
    for (int index = 0; index < kMaxSupportedFieldProbes; ++index)
    {
        std::array<char, kSupportedFieldBufferChars> nameBuffer{};
        std::array<char, kSupportedFieldBufferChars> unitsBuffer{};
        const int fieldType =
            m_contentGetSupportedField(index, nameBuffer.data(), unitsBuffer.data(), kSupportedFieldBufferChars);
        if (fieldType == ft_nomorefields || fieldType < 0)
        {
            break;
        }
        WfxField field;
        field.index = index;
        field.name = narrowTextFromBuffer(nameBuffer.data(), static_cast<qsizetype>(nameBuffer.size())).trimmed();
        field.units = narrowTextFromBuffer(unitsBuffer.data(), static_cast<qsizetype>(unitsBuffer.size())).trimmed();
        if (field.name.isEmpty())
        {
            break;
        }
        field.type = fieldType;
        field.flags = m_contentGetSupportedFieldFlags != nullptr ? m_contentGetSupportedFieldFlags(index) : 0;
        fields.append(std::move(field));
    }
    m_contentFields = std::move(fields);
    m_contentFieldsValid = true;
    return m_contentFields;
}

QVariant WfxPluginHost::contentValue(const QString& remotePath, int fieldIndex, int unitIndex, int flags,
                                     QString* error) const
{
    if (error != nullptr)
    {
        error->clear();
    }
    const auto fail = [error](const QString& message) -> QVariant {
        setLoadError(error, message);
        return {};
    };
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return fail(QStringLiteral("WFX plugin is not loaded"));
    }
    if (m_contentGetValueW == nullptr && m_contentGetValueA == nullptr)
    {
        return fail(QStringLiteral("WFX plugin does not support content fields"));
    }
    if (fieldIndex < 0)
    {
        return fail(QStringLiteral("WFX content field index must be non-negative, got %1").arg(fieldIndex));
    }
    if (!ensureInitializedLocked())
    {
        return fail(QStringLiteral("Cannot initialize WFX plugin '%1'").arg(QFileInfo(m_dllPath).completeBaseName()));
    }

    const QString pluginPath = wfxPluginPath(remotePath);
    std::wstring widePath = pluginPath.toStdWString();
    QByteArray localPath = pluginPath.toLocal8Bit();
    std::array<std::byte, kContentValueBufferMaxLen> buffer{};
    const auto callPlugin = [&](int callFlags) -> int {
        buffer.fill(std::byte{0});
        if (m_contentGetValueW != nullptr)
        {
            return m_contentGetValueW(widePath.data(), fieldIndex, unitIndex, buffer.data(),
                                      kContentValueBufferMaxLen, callFlags);
        }
        return m_contentGetValueA(localPath.data(), fieldIndex, unitIndex, buffer.data(), kContentValueBufferMaxLen,
                                  callFlags);
    };

    int result = callPlugin(flags);
    if (result == ft_delayed)
    {
        // Retry once without CONTENT_DELAYIFSLOW (flags = 0).
        result = callPlugin(0);
        if (result == ft_delayed)
        {
            return fail(QStringLiteral("WFX plugin delayed content field %1 for '%2' and returned no value")
                            .arg(fieldIndex)
                            .arg(remotePath));
        }
    }

    QString decodeError;
    const QVariant value = decodeContentValue(result, buffer, fieldIndex, remotePath, &decodeError);
    if (!decodeError.isEmpty())
    {
        setLoadError(error, decodeError);
        return {};
    }
    return value;
}

} // namespace fc::win
