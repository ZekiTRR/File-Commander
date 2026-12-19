#include "fcwin/WcxHost.h"

#include "fcwin/DetectString.h"
#include "fcwin/PluginSdk.h"

#include "fccore/Settings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

namespace fc::win {
namespace {

// WCX interface version passed through PackSetDefaultParams (the Double
// Commander convention, uwcxmodule.pas: PluginInterfaceVersionLow = 22,
// PluginInterfaceVersionHi = 2). TcPluginApi.h documents 0/2 for the
// "2.0" interface; the packer ABI actually reports Low = 22.
constexpr TcDword kWcxInterfaceVersionLow = 22;
constexpr TcDword kWcxInterfaceVersionHi = 2;

constexpr std::uint64_t defaultReadCap = 512ull * 1024ull * 1024ull; // 512 MiB when maxBytes == 0
constexpr int kMaxArchiveEntries = 1000000; // safety cap against a runaway plugin
constexpr int kMaxShapeBufferChars = 1024; // tHeaderDataEx(W) file name buffers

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

// Bounded text extraction from fixed-size plugin buffers: never scans past
// `maxChars` / `maxBytes` (a buggy plugin may omit the NUL terminator).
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

void setLoadError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

// Converts a list of relative names to the double-NUL terminated UTF-16 list
// the WCX PackFiles/DeleteFiles ABI expects. Empty entries are skipped; the
// result always ends with two NULs (an empty list is returned as a single NUL
// and rejected by the callers). Separators are normalized to native form.
std::vector<wchar_t> buildWideDoubleNulList(const QStringList& items)
{
    std::vector<wchar_t> buffer;
    for (const QString& item : items)
    {
        if (item.isEmpty())
        {
            continue;
        }
        const std::wstring native = QDir::toNativeSeparators(item).toStdWString();
        buffer.insert(buffer.end(), native.begin(), native.end());
        buffer.push_back(L'\0');
    }
    buffer.push_back(L'\0');
    return buffer;
}

QByteArray buildNarrowDoubleNulList(const QStringList& items)
{
    QByteArray buffer;
    for (const QString& item : items)
    {
        if (item.isEmpty())
        {
            continue;
        }
        const QByteArray native = QDir::toNativeSeparators(item).toLocal8Bit();
        buffer.append(native);
        buffer.append('\0');
    }
    buffer.append('\0');
    return buffer;
}

// Extension tokens from a pluginst.inf defaultExtension/extension value:
// comma/semicolon/space separated, optional leading '*'/'.' stripped,
// lowercased, deduplicated.
QStringList extensionTokens(const QString& raw)
{
    QStringList result;
    QString current;
    const auto flush = [&result, &current]() {
        QString token = current.trimmed();
        current.clear();
        while (token.startsWith(u'*') || token.startsWith(u'.'))
        {
            token.remove(0, 1);
        }
        token = token.toLower();
        if (!token.isEmpty() && token != QStringLiteral("*") && !result.contains(token))
        {
            result.append(token);
        }
    };
    for (const QChar ch : raw)
    {
        if (ch == u',' || ch == u';' || ch.isSpace())
        {
            flush();
        }
        else
        {
            current.append(ch);
        }
    }
    flush();
    return result;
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

QString wcxErrorName(int code)
{
    switch (code)
    {
    case E_SUCCESS:
        return QStringLiteral("success");
    case E_END_ARCHIVE:
        return QStringLiteral("end of archive");
    case E_NO_MEMORY:
        return QStringLiteral("out of memory");
    case E_BAD_DATA:
        return QStringLiteral("bad data");
    case E_BAD_ARCHIVE:
        return QStringLiteral("bad archive");
    case E_UNKNOWN_FORMAT:
        return QStringLiteral("unknown archive format");
    case E_EOPEN:
        return QStringLiteral("cannot open file");
    case E_ECREATE:
        return QStringLiteral("cannot create file");
    case E_ECLOSE:
        return QStringLiteral("cannot close file");
    case E_EREAD:
        return QStringLiteral("read error");
    case E_EWRITE:
        return QStringLiteral("write error");
    case E_SMALL_BUF:
        return QStringLiteral("buffer too small");
    case E_EABORTED:
        return QStringLiteral("operation aborted");
    case E_NO_FILES:
        return QStringLiteral("no files");
    case E_TOO_MANY_FILES:
        return QStringLiteral("too many files");
    case E_NOT_SUPPORTED:
        return QStringLiteral("not supported");
    default:
        return QStringLiteral("unknown error");
    }
}

// DOS date/time (packed in a signed int: high 16 bits date, low 16 bits time,
// in local time) -> FILETIME ticks in UTC. 0 when unset/unconvertible.
std::int64_t dosDateTimeToTicks(int dosDateTime)
{
    if (dosDateTime == 0)
    {
        return 0;
    }
    const WORD dosDate = static_cast<WORD>(static_cast<unsigned int>(dosDateTime) >> 16);
    const WORD dosTime = static_cast<WORD>(static_cast<unsigned int>(dosDateTime) & 0xFFFFu);
    FILETIME localTime{};
    if (DosDateTimeToFileTime(dosDate, dosTime, &localTime) == FALSE)
    {
        return 0;
    }
    FILETIME utcTime{};
    if (LocalFileTimeToFileTime(&localTime, &utcTime) == FALSE)
    {
        return 0;
    }
    const std::uint64_t ticks = (static_cast<std::uint64_t>(utcTime.dwHighDateTime) << 32)
                                | static_cast<std::uint64_t>(utcTime.dwLowDateTime);
    return static_cast<std::int64_t>(ticks);
}

// Archive path normalization: '\' -> '/', drop empty and "." segments,
// collapse duplicate slashes. Leading and trailing slashes are removed;
// ".." segments are preserved (the archive backend rejects them with a
// warning, see fcui/WcxArchiveBridge.cpp).
QString normalizeArchivePath(const QString& raw)
{
    QString path = raw;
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
    return segments.join(u'/');
}

bool headerLooksLikeDirectory(const QString& rawName, std::uint32_t attributes)
{
    if ((attributes & static_cast<std::uint32_t>(FILE_ATTRIBUTE_DIRECTORY)) != 0)
    {
        return true;
    }
    return rawName.endsWith(u'/') || rawName.endsWith(u'\\');
}

bool pathHasParentEscape(const QString& path)
{
    const QStringList segments = path.split(u'/');
    for (const QString& segment : segments)
    {
        if (segment == QStringLiteral(".."))
        {
            return true;
        }
    }
    return false;
}

// --- Host callbacks (invoked synchronously by the plugin while the host
// mutex is held). They never call back into the host. ----------------------

struct WcxCallbackContext
{
    QString password;
    const std::function<bool()>* isCancelled = nullptr;
    bool cancelled = false;
};

thread_local WcxCallbackContext* tlsCallbackContext = nullptr;

class WcxCallbackScope final
{
public:
    explicit WcxCallbackScope(WcxCallbackContext* context) noexcept : m_previous(tlsCallbackContext)
    {
        tlsCallbackContext = context;
    }

    ~WcxCallbackScope()
    {
        tlsCallbackContext = m_previous;
    }

    WcxCallbackScope(const WcxCallbackScope&) = delete;
    WcxCallbackScope& operator=(const WcxCallbackScope&) = delete;

private:
    WcxCallbackContext* m_previous = nullptr;
};

// Shared by ProcessDataProc(W) and the header loops: 1 = continue, 0 = cancel.
int wcxContinueTransfer()
{
    try
    {
        WcxCallbackContext* context = tlsCallbackContext;
        if (context == nullptr)
        {
            return 1;
        }
        if (!context->cancelled && context->isCancelled != nullptr && context->isCancelled->operator bool())
        {
            try
            {
                if ((*context->isCancelled)())
                {
                    context->cancelled = true;
                }
            }
            catch (...)
            {
                // A throwing cancellation predicate is treated as "keep going".
            }
        }
        return context->cancelled ? 0 : 1;
    }
    catch (...)
    {
        return 1;
    }
}

int FC_PLUGIN_CALL wcxProcessDataProcA(char* fileName, int size)
{
    Q_UNUSED(fileName);
    Q_UNUSED(size);
    return wcxContinueTransfer();
}

int FC_PLUGIN_CALL wcxProcessDataProcW(wchar_t* fileName, int size)
{
    Q_UNUSED(fileName);
    Q_UNUSED(size);
    return wcxContinueTransfer();
}

// ChangeVolProc: 0 for PK_VOL_ASK (decline asking for another volume),
// 1 for PK_VOL_NOTIFY.
int FC_PLUGIN_CALL wcxChangeVolProcA(char* arcName, int mode)
{
    Q_UNUSED(arcName);
    return mode == PK_VOL_ASK ? 0 : 1;
}

int FC_PLUGIN_CALL wcxChangeVolProcW(wchar_t* arcName, int mode)
{
    Q_UNUSED(arcName);
    return mode == PK_VOL_ASK ? 0 : 1;
}

// PkCryptCallback: supplies the per-operation password from the TLS context.
// The Double Commander convention: on E_SUCCESS with a non-null Password
// buffer the host copies up to MaxLen characters (including the NUL
// terminator); when no password is available the load modes fail with
// E_NO_FILES (22). Other modes (save/copy/move/delete) succeed as no-ops.
int FC_PLUGIN_CALL wcxCryptProcA(int cryptoNr, int mode, char* archiveName, char* password, int maxLen)
{
    Q_UNUSED(cryptoNr);
    Q_UNUSED(archiveName);
    try
    {
        if (mode != PK_CRYPT_LOAD_PASSWORD && mode != PK_CRYPT_LOAD_PASSWORD_NO_UI)
        {
            return E_SUCCESS;
        }
        const WcxCallbackContext* context = tlsCallbackContext;
        if (context == nullptr || context->password.isEmpty() || password == nullptr || maxLen <= 0)
        {
            return E_NO_FILES;
        }
        const QByteArray local = context->password.toLocal8Bit();
        const qsizetype capacity = static_cast<qsizetype>(maxLen);
        const qsizetype count = qMin<qsizetype>(local.size(), capacity - 1);
        if (count > 0)
        {
            std::memcpy(password, local.constData(), static_cast<size_t>(count));
        }
        password[count] = '\0';
        return E_SUCCESS;
    }
    catch (...)
    {
        return E_EABORTED;
    }
}

int FC_PLUGIN_CALL wcxCryptProcW(int cryptoNr, int mode, wchar_t* archiveName, wchar_t* password, int maxLen)
{
    Q_UNUSED(cryptoNr);
    Q_UNUSED(archiveName);
    try
    {
        if (mode != PK_CRYPT_LOAD_PASSWORD && mode != PK_CRYPT_LOAD_PASSWORD_NO_UI)
        {
            return E_SUCCESS;
        }
        const WcxCallbackContext* context = tlsCallbackContext;
        if (context == nullptr || context->password.isEmpty() || password == nullptr || maxLen <= 0)
        {
            return E_NO_FILES;
        }
        const std::wstring wide = context->password.toStdWString();
        const qsizetype capacity = static_cast<qsizetype>(maxLen);
        const qsizetype count = qMin<qsizetype>(static_cast<qsizetype>(wide.size()), capacity - 1);
        if (count > 0)
        {
            std::memcpy(password, wide.data(), static_cast<size_t>(count) * sizeof(wchar_t));
        }
        password[count] = L'\0';
        return E_SUCCESS;
    }
    catch (...)
    {
        return E_EABORTED;
    }
}

// Always closes an archive handle through CloseArchive (result ignored, as in
// Double Commander) even when a header loop returns early with an error.
class WcxArchiveCloser final
{
public:
    WcxArchiveCloser(TcHandle handle, TcCloseArchiveFn closeFn) noexcept : m_handle(handle), m_closeFn(closeFn)
    {
    }

    ~WcxArchiveCloser()
    {
        if (m_handle != nullptr && m_closeFn != nullptr)
        {
            m_closeFn(m_handle);
        }
    }

    WcxArchiveCloser(const WcxArchiveCloser&) = delete;
    WcxArchiveCloser& operator=(const WcxArchiveCloser&) = delete;

private:
    TcHandle m_handle = nullptr;
    TcCloseArchiveFn m_closeFn = nullptr;
};

} // namespace

WcxPluginHost::~WcxPluginHost()
{
    unload();
}

void WcxPluginHost::unloadLocked()
{
    if (m_module != nullptr)
    {
        // The WCX ABI has no plugin-unloading callback; FreeLibrary is all.
        FreeLibrary(static_cast<HMODULE>(m_module));
        m_module = nullptr;
    }
    m_openArchiveW = nullptr;
    m_openArchiveA = nullptr;
    m_readHeaderExW = nullptr;
    m_readHeaderExA = nullptr;
    m_readHeaderA = nullptr;
    m_processFileW = nullptr;
    m_processFileA = nullptr;
    m_closeArchive = nullptr;
    m_packFilesW = nullptr;
    m_packFilesA = nullptr;
    m_deleteFilesW = nullptr;
    m_deleteFilesA = nullptr;
    m_getPackerCaps = nullptr;
    m_canYouHandleW = nullptr;
    m_canYouHandleA = nullptr;
    m_packSetDefaultParams = nullptr;
    m_setChangeVolProcW = nullptr;
    m_setChangeVolProcA = nullptr;
    m_setProcessDataProcW = nullptr;
    m_setProcessDataProcA = nullptr;
    m_setCryptCallbackW = nullptr;
    m_setCryptCallbackA = nullptr;
    m_dllPath.clear();
    m_detectString.clear();
    m_capabilities = 0;
}

void WcxPluginHost::unload()
{
    const std::lock_guard<QMutex> lock(m_mutex);
    unloadLocked();
}

bool WcxPluginHost::isLoaded() const noexcept
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_module != nullptr;
}

QString WcxPluginHost::dllPath() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_dllPath;
}

QString WcxPluginHost::detectString() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_detectString;
}

int WcxPluginHost::capabilities() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_capabilities;
}

bool WcxPluginHost::hasCanYouHandle() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return m_canYouHandleW != nullptr || m_canYouHandleA != nullptr;
}

bool WcxPluginHost::canPackNew() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return (m_capabilities & PK_CAPS_NEW) != 0 && (m_packFilesW != nullptr || m_packFilesA != nullptr);
}

bool WcxPluginHost::canDelete() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return (m_capabilities & PK_CAPS_DELETE) != 0 && (m_deleteFilesW != nullptr || m_deleteFilesA != nullptr);
}

bool WcxPluginHost::canModify() const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    return (m_capabilities & PK_CAPS_MODIFY) != 0;
}

bool WcxPluginHost::canHandleFile(const QString& filePath) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr)
    {
        return false;
    }
    if (m_canYouHandleW != nullptr)
    {
        std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
        return m_canYouHandleW(widePath.data()) != 0;
    }
    if (m_canYouHandleA != nullptr)
    {
        QByteArray localPath = QDir::toNativeSeparators(filePath).toLocal8Bit();
        return m_canYouHandleA(localPath.data()) != 0;
    }
    if (!m_detectString.isEmpty())
    {
        return detectStringMatches(m_detectString, filePath);
    }
    return false;
}

bool WcxPluginHost::load(const QString& dllPath, QString* error)
{
    return load(dllPath, QString{}, error);
}

bool WcxPluginHost::load(const QString& dllPath, const QString& iniPath, QString* error)
{
    const std::lock_guard<QMutex> lock(m_mutex);
    unloadLocked();

    if (dllPath.isEmpty())
    {
        setLoadError(error, QStringLiteral("WCX plugin path is empty"));
        return false;
    }
    if (!QFileInfo::exists(dllPath))
    {
        setLoadError(error, QStringLiteral("WCX plugin '%1' does not exist").arg(dllPath));
        return false;
    }

    // Reject wrong-bitness / non-DLL files with a plain reason before
    // LoadLibraryExW runs any plugin code.
    QString bitnessError;
    if (!checkPluginBitness(dllPath, &bitnessError))
    {
        setLoadError(error, QStringLiteral("WCX plugin rejected before load: %1").arg(bitnessError));
        return false;
    }

    const std::wstring widePath = QDir::toNativeSeparators(dllPath).toStdWString();
    SetLastError(0);
    // LOAD_WITH_ALTERED_SEARCH_PATH: the plugin's own folder is searched for
    // its dependencies, without adding the folder to the process-wide DLL
    // search path.
    HMODULE module = LoadLibraryExW(widePath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (module == nullptr)
    {
        const DWORD code = GetLastError();
        setLoadError(error,
                     QStringLiteral("failed to load WCX plugin '%1': %2 (Win32 error %3)")
                         .arg(dllPath, win32ErrorText(code), QString::number(code)));
        return false;
    }

    WcxOpenArchiveWFn openArchiveW = resolveExport<WcxOpenArchiveWFn>(module, "OpenArchiveW");
    WcxOpenArchiveFn openArchiveA = nullptr;
    if (openArchiveW == nullptr)
    {
        openArchiveA = resolveExport<WcxOpenArchiveFn>(module, "OpenArchive");
    }

    TcReadHeaderExWFn readHeaderExW = resolveExport<TcReadHeaderExWFn>(module, "ReadHeaderExW");
    TcReadHeaderExFn readHeaderExA = nullptr;
    TcReadHeaderFn readHeaderA = nullptr;
    if (readHeaderExW == nullptr)
    {
        readHeaderExA = resolveExport<TcReadHeaderExFn>(module, "ReadHeaderEx");
        if (readHeaderExA == nullptr)
        {
            readHeaderA = resolveExport<TcReadHeaderFn>(module, "ReadHeader");
        }
    }

    WcxProcessFileWFn processFileW = resolveExport<WcxProcessFileWFn>(module, "ProcessFileW");
    WcxProcessFileFn processFileA = nullptr;
    if (processFileW == nullptr)
    {
        processFileA = resolveExport<WcxProcessFileFn>(module, "ProcessFile");
    }

    TcCloseArchiveFn closeArchive = resolveExport<TcCloseArchiveFn>(module, "CloseArchive");

    QStringList missing;
    if (openArchiveW == nullptr && openArchiveA == nullptr)
    {
        missing.append(QStringLiteral("OpenArchiveW or OpenArchive"));
    }
    if (readHeaderExW == nullptr && readHeaderExA == nullptr && readHeaderA == nullptr)
    {
        missing.append(QStringLiteral("ReadHeaderExW, ReadHeaderEx or ReadHeader"));
    }
    if (processFileW == nullptr && processFileA == nullptr)
    {
        missing.append(QStringLiteral("ProcessFileW or ProcessFile"));
    }
    if (closeArchive == nullptr)
    {
        missing.append(QStringLiteral("CloseArchive"));
    }
    if (!missing.isEmpty())
    {
        setLoadError(error, QStringLiteral("WCX plugin '%1' is missing required exports: %2")
                                .arg(dllPath, missing.join(QStringLiteral(", "))));
        FreeLibrary(module);
        return false;
    }

    m_module = static_cast<void*>(module);
    m_openArchiveW = openArchiveW;
    m_openArchiveA = openArchiveA;
    m_readHeaderExW = readHeaderExW;
    m_readHeaderExA = readHeaderExA;
    m_readHeaderA = readHeaderA;
    m_processFileW = processFileW;
    m_processFileA = processFileA;
    m_closeArchive = closeArchive;
    m_packFilesW = resolveExport<TcPackFilesWFn>(module, "PackFilesW");
    if (m_packFilesW == nullptr)
    {
        m_packFilesA = resolveExport<TcPackFilesFn>(module, "PackFiles");
    }
    m_deleteFilesW = resolveExport<TcDeleteFilesWFn>(module, "DeleteFilesW");
    if (m_deleteFilesW == nullptr)
    {
        m_deleteFilesA = resolveExport<TcDeleteFilesFn>(module, "DeleteFiles");
    }
    m_getPackerCaps = resolveExport<TcGetPackerCapsFn>(module, "GetPackerCaps");
    m_canYouHandleW = resolveExport<WcxCanYouHandleThisFileWFn>(module, "CanYouHandleThisFileW");
    if (m_canYouHandleW == nullptr)
    {
        m_canYouHandleA = resolveExport<WcxCanYouHandleThisFileFn>(module, "CanYouHandleThisFile");
    }
    m_packSetDefaultParams = resolveExport<TcPackSetDefaultParamsFn>(module, "PackSetDefaultParams");
    m_setChangeVolProcW = resolveExport<TcSetChangeVolProcWFn>(module, "SetChangeVolProcW");
    m_setChangeVolProcA = resolveExport<TcSetChangeVolProcFn>(module, "SetChangeVolProc");
    m_setProcessDataProcW = resolveExport<TcSetProcessDataProcWFn>(module, "SetProcessDataProcW");
    m_setProcessDataProcA = resolveExport<TcSetProcessDataProcFn>(module, "SetProcessDataProc");
    m_setCryptCallbackW = resolveExport<WcxSetCryptCallbackWFn>(module, "PkSetCryptCallbackW");
    m_setCryptCallbackA = resolveExport<WcxSetCryptCallbackAFn>(module, "PkSetCryptCallback");
    m_dllPath = dllPath;
    m_detectString.clear();
    m_capabilities = 0;

    // PackDefaultParamStruct (272 bytes) with the WCX interface version
    // report (Low = 22, Hi = 2), sent right after load.
    if (m_packSetDefaultParams != nullptr)
    {
        PackDefaultParamStruct params{};
        params.size = static_cast<int>(sizeof(params));
        params.PluginInterfaceVersionLow = kWcxInterfaceVersionLow;
        params.PluginInterfaceVersionHi = kWcxInterfaceVersionHi;
        fillDefaultIniName(params.DefaultIniName, dllPath, iniPath);
        m_packSetDefaultParams(&params);
    }

    if (m_getPackerCaps != nullptr)
    {
        m_capabilities = m_getPackerCaps();
    }

    // Module-wide crypt callback (no archive handle in the real ABI).
    if (m_setCryptCallbackW != nullptr)
    {
        m_setCryptCallbackW(&wcxCryptProcW, 0, 0);
    }
    if (m_setCryptCallbackA != nullptr)
    {
        m_setCryptCallbackA(&wcxCryptProcA, 0, 0);
    }

    return true;
}

std::expected<TcHandle, QString> WcxPluginHost::openArchiveLocked(const QString& archivePath, int openMode) const
{
    TcHandle handle = nullptr;
    int openResult = E_SUCCESS;

    if (m_openArchiveW != nullptr)
    {
        tOpenArchiveDataW data{};
        std::wstring wideName = QDir::toNativeSeparators(archivePath).toStdWString();
        data.ArcName = wideName.data();
        data.OpenMode = openMode;
        data.OpenResult = E_SUCCESS;
        handle = m_openArchiveW(&data);
        openResult = data.OpenResult;
    }
    else if (m_openArchiveA != nullptr)
    {
        tOpenArchiveData data{};
        QByteArray localName = QDir::toNativeSeparators(archivePath).toLocal8Bit();
        data.ArcName = localName.data();
        data.OpenMode = openMode;
        data.OpenResult = E_SUCCESS;
        handle = m_openArchiveA(&data);
        openResult = data.OpenResult;
    }
    else
    {
        return std::unexpected(QStringLiteral("WCX plugin is not loaded"));
    }

    // TC / Double Commander semantics: a null return value signals failure and
    // OpenResult holds the E_* code; a non-null handle means the archive is
    // open and OpenResult is ignored.
    if (handle == nullptr)
    {
        return std::unexpected(QStringLiteral("Cannot open WCX archive '%1': %2 (code %3)")
                                   .arg(archivePath, wcxErrorName(openResult), QString::number(openResult)));
    }

    if (m_setProcessDataProcW != nullptr)
    {
        m_setProcessDataProcW(handle, &wcxProcessDataProcW);
    }
    else if (m_setProcessDataProcA != nullptr)
    {
        m_setProcessDataProcA(handle, &wcxProcessDataProcA);
    }
    if (m_setChangeVolProcW != nullptr)
    {
        m_setChangeVolProcW(handle, &wcxChangeVolProcW);
    }
    else if (m_setChangeVolProcA != nullptr)
    {
        m_setChangeVolProcA(handle, &wcxChangeVolProcA);
    }
    return handle;
}

int WcxPluginHost::readRawHeaderLocked(TcHandle handle, RawHeader& header) const
{
    header = RawHeader{};

    if (m_readHeaderExW != nullptr)
    {
        tHeaderDataExW data{};
        const int result = m_readHeaderExW(handle, &data);
        if (result != E_SUCCESS)
        {
            return result;
        }
        header.arcName = wideTextFromBuffer(data.ArcName, kMaxShapeBufferChars);
        header.fileName = wideTextFromBuffer(data.FileName, kMaxShapeBufferChars);
        header.flags = data.Flags;
        header.unpackedSize = static_cast<std::uint64_t>(data.UnpSize)
                              | (static_cast<std::uint64_t>(data.UnpSizeHigh) << 32);
        header.packedSize = static_cast<std::uint64_t>(data.PackSize)
                            | (static_cast<std::uint64_t>(data.PackSizeHigh) << 32);
        header.crc = static_cast<std::uint32_t>(data.FileCRC);
        header.attributes = static_cast<std::uint32_t>(data.FileAttr);
        header.modifiedTicks = data.MfileTime > 0 ? static_cast<std::int64_t>(data.MfileTime)
                                                  : dosDateTimeToTicks(data.FileTime);
        return result;
    }

    if (m_readHeaderExA != nullptr)
    {
        tHeaderDataEx data{};
        const int result = m_readHeaderExA(handle, &data);
        if (result != E_SUCCESS)
        {
            return result;
        }
        header.arcName = narrowTextFromBuffer(data.ArcName, kMaxShapeBufferChars);
        header.fileName = narrowTextFromBuffer(data.FileName, kMaxShapeBufferChars);
        header.flags = data.Flags;
        header.unpackedSize = static_cast<std::uint64_t>(data.UnpSize)
                              | (static_cast<std::uint64_t>(data.UnpSizeHigh) << 32);
        header.packedSize = static_cast<std::uint64_t>(data.PackSize)
                            | (static_cast<std::uint64_t>(data.PackSizeHigh) << 32);
        header.crc = static_cast<std::uint32_t>(data.FileCRC);
        header.attributes = static_cast<std::uint32_t>(data.FileAttr);
        header.modifiedTicks = dosDateTimeToTicks(data.FileTime);
        return result;
    }

    if (m_readHeaderA == nullptr)
    {
        return E_NOT_SUPPORTED;
    }
    tHeaderData data{};
    const int result = m_readHeaderA(handle, &data);
    if (result != E_SUCCESS)
    {
        return result;
    }
    header.arcName = narrowTextFromBuffer(data.ArcName, kTcMaxPath);
    header.fileName = narrowTextFromBuffer(data.FileName, kTcMaxPath);
    header.flags = data.Flags;
    header.unpackedSize = static_cast<std::uint32_t>(data.UnpSize);
    header.packedSize = static_cast<std::uint32_t>(data.PackSize);
    header.crc = static_cast<std::uint32_t>(data.FileCRC);
    header.attributes = static_cast<std::uint32_t>(data.FileAttr);
    header.modifiedTicks = dosDateTimeToTicks(data.FileTime);
    return result;
}

int WcxPluginHost::processFileLocked(TcHandle handle, int operation, const QString& destPath,
                                     const QString& destName) const
{
    if (m_processFileW != nullptr)
    {
        // DestPath is passed as nullptr (the Double Commander convention):
        // zip family plugins derive the base directory from DestName.
        std::wstring wideDestPath;
        if (!destPath.isEmpty())
        {
            wideDestPath = QDir::toNativeSeparators(destPath).toStdWString();
        }
        std::wstring wideDestName;
        if (!destName.isEmpty())
        {
            wideDestName = QDir::toNativeSeparators(destName).toStdWString();
        }
        wchar_t* const destPathPtr = wideDestPath.empty() ? nullptr : wideDestPath.data();
        wchar_t* const destNamePtr = wideDestName.empty() ? nullptr : wideDestName.data();
        return m_processFileW(handle, operation, destPathPtr, destNamePtr);
    }
    if (m_processFileA != nullptr)
    {
        QByteArray localDestPath;
        if (!destPath.isEmpty())
        {
            localDestPath = QDir::toNativeSeparators(destPath).toLocal8Bit();
        }
        QByteArray localDestName;
        if (!destName.isEmpty())
        {
            localDestName = QDir::toNativeSeparators(destName).toLocal8Bit();
        }
        char* const destPathPtr = localDestPath.isEmpty() ? nullptr : localDestPath.data();
        char* const destNamePtr = localDestName.isEmpty() ? nullptr : localDestName.data();
        return m_processFileA(handle, operation, destPathPtr, destNamePtr);
    }
    return E_NOT_SUPPORTED;
}

std::expected<std::vector<WcxEntry>, QString> WcxPluginHost::listArchive(const QString& archivePath,
                                                                         const QString& password) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr || (m_openArchiveW == nullptr && m_openArchiveA == nullptr)
        || (m_processFileW == nullptr && m_processFileA == nullptr) || m_closeArchive == nullptr)
    {
        return std::unexpected(QStringLiteral("WCX plugin is not loaded"));
    }
    if (archivePath.isEmpty())
    {
        return std::unexpected(QStringLiteral("WCX archive path is empty"));
    }

    WcxCallbackContext context;
    context.password = password;
    const WcxCallbackScope callbackScope(&context);

    const std::expected<TcHandle, QString> opened = openArchiveLocked(archivePath, PK_OM_LIST);
    if (!opened)
    {
        return std::unexpected(opened.error());
    }
    const TcHandle handle = *opened;
    const WcxArchiveCloser closer(handle, m_closeArchive);

    // First pass: read every header, normalize and merge duplicates.
    std::vector<WcxEntry> rawEntries;
    QHash<QString, qsizetype> rawIndexByKey;
    for (int entryCount = 0;; ++entryCount)
    {
        if (entryCount >= kMaxArchiveEntries)
        {
            return std::unexpected(QStringLiteral("WCX archive '%1' exceeds the %2 entry safety limit")
                                       .arg(archivePath)
                                       .arg(kMaxArchiveEntries));
        }
        RawHeader header;
        const int result = readRawHeaderLocked(handle, header);
        if (result == E_END_ARCHIVE)
        {
            break;
        }
        if (result != E_SUCCESS)
        {
            return std::unexpected(QStringLiteral("Cannot read WCX archive header from '%1': %2 (code %3)")
                                       .arg(archivePath, wcxErrorName(result), QString::number(result)));
        }

        const QString rawName = header.fileName.isEmpty() ? header.arcName : header.fileName;
        const bool isDirectory = headerLooksLikeDirectory(rawName, header.attributes);
        const QString path = normalizeArchivePath(rawName);
        if (path.isEmpty())
        {
            continue;
        }

        const QString key = path.toLower();
        const auto existingIt = rawIndexByKey.constFind(key);
        if (existingIt != rawIndexByKey.constEnd())
        {
            WcxEntry& existing = rawEntries[static_cast<size_t>(existingIt.value())];
            if (isDirectory)
            {
                existing.isDirectory = true;
            }
            existing.isEncrypted = existing.isEncrypted || (header.flags & RHDF_ENCRYPTED) != 0;
            continue;
        }

        WcxEntry entry;
        entry.path = path;
        entry.isDirectory = isDirectory;
        entry.size = header.unpackedSize;
        entry.packedSize = header.packedSize;
        entry.modifiedTicks = header.modifiedTicks;
        entry.crc = header.crc;
        entry.attributes = header.attributes;
        entry.isEncrypted = (header.flags & RHDF_ENCRYPTED) != 0;
        rawIndexByKey.insert(key, static_cast<qsizetype>(rawEntries.size()));
        rawEntries.push_back(std::move(entry));
    }

    // Second pass: parents-first output with synthesized missing directories.
    std::vector<WcxEntry> entries;
    entries.reserve(rawEntries.size());
    QHash<QString, qsizetype> outputIndexByKey;

    const auto ensureDirectory = [&entries, &outputIndexByKey](auto&& self, const QString& directoryPath) -> void {
        if (directoryPath.isEmpty() || pathHasParentEscape(directoryPath))
        {
            return;
        }
        const QString key = directoryPath.toLower();
        if (outputIndexByKey.contains(key))
        {
            return;
        }
        const qsizetype slash = directoryPath.lastIndexOf(u'/');
        if (slash > 0)
        {
            self(self, directoryPath.left(slash));
        }
        WcxEntry directory;
        directory.path = directoryPath;
        directory.isDirectory = true;
        directory.attributes = static_cast<std::uint32_t>(FILE_ATTRIBUTE_DIRECTORY);
        outputIndexByKey.insert(key, static_cast<qsizetype>(entries.size()));
        entries.push_back(std::move(directory));
    };

    for (WcxEntry& rawEntry : rawEntries)
    {
        const qsizetype slash = rawEntry.path.lastIndexOf(u'/');
        if (slash > 0)
        {
            ensureDirectory(ensureDirectory, rawEntry.path.left(slash));
        }
        const QString key = rawEntry.path.toLower();
        const auto existingIt = outputIndexByKey.constFind(key);
        if (existingIt != outputIndexByKey.constEnd())
        {
            WcxEntry& existing = entries[static_cast<size_t>(existingIt.value())];
            if (rawEntry.isDirectory)
            {
                existing.isDirectory = true;
            }
            existing.size = rawEntry.size;
            existing.packedSize = rawEntry.packedSize;
            existing.modifiedTicks = rawEntry.modifiedTicks;
            existing.crc = rawEntry.crc;
            existing.attributes = rawEntry.attributes;
            existing.isEncrypted = existing.isEncrypted || rawEntry.isEncrypted;
            continue;
        }
        outputIndexByKey.insert(key, static_cast<qsizetype>(entries.size()));
        entries.push_back(std::move(rawEntry));
    }

    return entries;
}

std::expected<void, QString> WcxPluginHost::extractFile(const QString& archivePath, const QString& innerPath,
                                                        const QString& destPath, const QString& password,
                                                        std::function<bool()> isCancelled) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr || (m_openArchiveW == nullptr && m_openArchiveA == nullptr)
        || (m_processFileW == nullptr && m_processFileA == nullptr) || m_closeArchive == nullptr)
    {
        return std::unexpected(QStringLiteral("WCX plugin is not loaded"));
    }
    if (archivePath.isEmpty())
    {
        return std::unexpected(QStringLiteral("WCX archive path is empty"));
    }
    const QString wantedPath = normalizeArchivePath(innerPath);
    if (wantedPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("WCX archive entry path is empty"));
    }
    if (destPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("WCX extraction destination path is empty"));
    }

    const QString absoluteDest = QFileInfo(destPath).absoluteFilePath();

    WcxCallbackContext context;
    context.password = password;
    const bool hasCancelPredicate = static_cast<bool>(isCancelled);
    if (hasCancelPredicate)
    {
        context.isCancelled = &isCancelled;
    }
    const WcxCallbackScope callbackScope(&context);

    const std::expected<TcHandle, QString> opened = openArchiveLocked(archivePath, PK_OM_EXTRACT);
    if (!opened)
    {
        return std::unexpected(opened.error());
    }
    const TcHandle handle = *opened;
    const WcxArchiveCloser closer(handle, m_closeArchive);

    bool found = false;
    bool foundDirectory = false;
    for (int headerCount = 0;; ++headerCount)
    {
        if (headerCount >= kMaxArchiveEntries)
        {
            return std::unexpected(QStringLiteral("WCX archive '%1' exceeds the %2 entry safety limit")
                                       .arg(archivePath)
                                       .arg(kMaxArchiveEntries));
        }
        if (wcxContinueTransfer() == 0)
        {
            context.cancelled = true;
            return std::unexpected(QStringLiteral("WCX extraction of '%1' from '%2' was cancelled")
                                       .arg(innerPath, archivePath));
        }

        RawHeader header;
        const int result = readRawHeaderLocked(handle, header);
        if (result == E_END_ARCHIVE)
        {
            break;
        }
        if (result != E_SUCCESS)
        {
            return std::unexpected(QStringLiteral("Cannot read WCX archive header from '%1': %2 (code %3)")
                                       .arg(archivePath, wcxErrorName(result), QString::number(result)));
        }

        const QString rawName = header.fileName.isEmpty() ? header.arcName : header.fileName;
        const bool isDirectory = headerLooksLikeDirectory(rawName, header.attributes);
        const QString headerPath = normalizeArchivePath(rawName);
        const bool matches = !headerPath.isEmpty() && headerPath.compare(wantedPath, Qt::CaseInsensitive) == 0;

        if (!matches)
        {
            const int skipResult = processFileLocked(handle, PK_SKIP, QString(), QString());
            if (skipResult != E_SUCCESS)
            {
                return std::unexpected(QStringLiteral("Cannot skip WCX archive entry '%1' in '%2': %3 (code %4)")
                                           .arg(headerPath, archivePath, wcxErrorName(skipResult))
                                           .arg(skipResult));
            }
            continue;
        }
        if (isDirectory)
        {
            foundDirectory = true;
            continue;
        }

        found = true;
        const QString destDirectory = QFileInfo(absoluteDest).absolutePath();
        if (!destDirectory.isEmpty() && !QDir().mkpath(destDirectory))
        {
            return std::unexpected(
                QStringLiteral("Cannot create WCX extraction directory '%1'").arg(destDirectory));
        }

        const int extractResult = processFileLocked(handle, PK_EXTRACT, QString(), absoluteDest);
        if (extractResult != E_SUCCESS)
        {
            QFile::remove(absoluteDest);
            if (extractResult == E_EABORTED || context.cancelled || wcxContinueTransfer() == 0)
            {
                return std::unexpected(QStringLiteral("WCX extraction of '%1' from '%2' was cancelled")
                                           .arg(innerPath, archivePath));
            }
            return std::unexpected(QStringLiteral("Cannot extract WCX archive entry '%1' from '%2': %3 (code %4)")
                                       .arg(innerPath, archivePath, wcxErrorName(extractResult))
                                       .arg(extractResult));
        }
        if (context.cancelled || wcxContinueTransfer() == 0)
        {
            QFile::remove(absoluteDest);
            return std::unexpected(QStringLiteral("WCX extraction of '%1' from '%2' was cancelled")
                                       .arg(innerPath, archivePath));
        }
        break;
    }

    if (!found)
    {
        if (foundDirectory)
        {
            return std::unexpected(
                QStringLiteral("WCX archive entry '%1' in '%2' is a directory").arg(innerPath, archivePath));
        }
        return std::unexpected(
            QStringLiteral("WCX archive entry '%1' was not found in '%2'").arg(innerPath, archivePath));
    }
    return {};
}

std::expected<QByteArray, QString> WcxPluginHost::readFile(const QString& archivePath, const QString& innerPath,
                                                           std::uint64_t maxBytes, const QString& password) const
{
    const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    if (!QDir().mkpath(tempBase))
    {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory under the executable folder: %1").arg(tempBase));
    }
    QTemporaryDir tempDir(QDir(tempBase).filePath(QStringLiteral("fc-wcx-XXXXXX")));
    if (!tempDir.isValid())
    {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory for WCX extraction: %1").arg(tempDir.errorString()));
    }
    const QString extractedPath = QDir(tempDir.path()).filePath(QStringLiteral("entry.bin"));

    const std::expected<void, QString> extracted = extractFile(archivePath, innerPath, extractedPath, password);
    if (!extracted)
    {
        return std::unexpected(extracted.error());
    }

    const QFileInfo info(extractedPath);
    if (!info.exists())
    {
        return std::unexpected(QStringLiteral("WCX plugin did not extract '%1' from '%2'").arg(innerPath, archivePath));
    }
    if (info.isDir())
    {
        return std::unexpected(QStringLiteral("%1 is a directory").arg(innerPath));
    }
    const std::uint64_t cap = maxBytes == 0 ? defaultReadCap : maxBytes;
    if (static_cast<std::uint64_t>(info.size()) > cap)
    {
        return std::unexpected(QStringLiteral("File '%1' exceeds the %2 byte read limit").arg(innerPath).arg(cap));
    }

    QFile file(extractedPath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::unexpected(
            QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(extractedPath), file.errorString()));
    }
    QByteArray data = file.readAll();
    if (static_cast<std::uint64_t>(data.size()) > cap)
    {
        return std::unexpected(QStringLiteral("File '%1' exceeds the %2 byte read limit").arg(innerPath).arg(cap));
    }
    return data;
}

std::expected<void, QString> WcxPluginHost::packFiles(const QString& packedFile, const QString& subPath,
                                                      const QString& srcPath, const QStringList& addList, int flags,
                                                      std::function<bool()> isCancelled) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr || (m_packFilesW == nullptr && m_packFilesA == nullptr))
    {
        return std::unexpected(QStringLiteral("WCX plugin does not export PackFilesW/PackFiles"));
    }
    if ((m_capabilities & (PK_CAPS_NEW | PK_CAPS_MODIFY)) == 0)
    {
        return std::unexpected(
            QStringLiteral("WCX plugin does not support creating or modifying archives (PK_CAPS_NEW/PK_CAPS_MODIFY)"));
    }
    if (packedFile.isEmpty())
    {
        return std::unexpected(QStringLiteral("WCX archive path is empty"));
    }
    if (srcPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("WCX source directory path is empty"));
    }

    std::vector<wchar_t> wideList;
    QByteArray narrowList;
    if (m_packFilesW != nullptr)
    {
        wideList = buildWideDoubleNulList(addList);
    }
    else
    {
        narrowList = buildNarrowDoubleNulList(addList);
    }
    if ((m_packFilesW != nullptr && wideList.size() < 2) || (m_packFilesW == nullptr && narrowList.size() < 2))
    {
        return std::unexpected(QStringLiteral("WCX pack file list is empty"));
    }

    WcxCallbackContext context;
    const bool hasCancelPredicate = static_cast<bool>(isCancelled);
    if (hasCancelPredicate)
    {
        context.isCancelled = &isCancelled;
    }
    const WcxCallbackScope callbackScope(&context);
    if (wcxContinueTransfer() == 0)
    {
        return std::unexpected(QStringLiteral("WCX packing of '%1' was cancelled").arg(packedFile));
    }

    // Packing has no archive handle: TC installs the process/volume callbacks
    // with a null handle before PackFiles (many plugins store them globally).
    if (m_setProcessDataProcW != nullptr)
    {
        m_setProcessDataProcW(nullptr, &wcxProcessDataProcW);
    }
    else if (m_setProcessDataProcA != nullptr)
    {
        m_setProcessDataProcA(nullptr, &wcxProcessDataProcA);
    }
    if (m_setChangeVolProcW != nullptr)
    {
        m_setChangeVolProcW(nullptr, &wcxChangeVolProcW);
    }
    else if (m_setChangeVolProcA != nullptr)
    {
        m_setChangeVolProcA(nullptr, &wcxChangeVolProcA);
    }

    int result = E_SUCCESS;
    if (m_packFilesW != nullptr)
    {
        std::wstring widePacked = QDir::toNativeSeparators(packedFile).toStdWString();
        std::wstring wideSubPath = QDir::toNativeSeparators(subPath).toStdWString();
        std::wstring wideSrcPath = QDir::toNativeSeparators(srcPath).toStdWString();
        result = m_packFilesW(widePacked.data(), wideSubPath.data(), wideSrcPath.data(), wideList.data(), flags);
    }
    else
    {
        QByteArray narrowPacked = QDir::toNativeSeparators(packedFile).toLocal8Bit();
        QByteArray narrowSubPath = QDir::toNativeSeparators(subPath).toLocal8Bit();
        QByteArray narrowSrcPath = QDir::toNativeSeparators(srcPath).toLocal8Bit();
        result = m_packFilesA(narrowPacked.data(), narrowSubPath.data(), narrowSrcPath.data(), narrowList.data(), flags);
    }

    if (context.cancelled || result == E_EABORTED)
    {
        return std::unexpected(QStringLiteral("WCX packing of '%1' was cancelled").arg(packedFile));
    }
    if (result != E_SUCCESS)
    {
        return std::unexpected(QStringLiteral("Cannot pack WCX archive '%1': %2 (code %3)")
                                   .arg(packedFile, wcxErrorName(result), QString::number(result)));
    }
    return {};
}

std::expected<void, QString> WcxPluginHost::deleteFiles(const QString& packedFile, const QStringList& deleteList,
                                                        int flags, std::function<bool()> isCancelled) const
{
    const std::lock_guard<QMutex> lock(m_mutex);
    if (m_module == nullptr || (m_deleteFilesW == nullptr && m_deleteFilesA == nullptr))
    {
        return std::unexpected(QStringLiteral("WCX plugin does not export DeleteFilesW/DeleteFiles"));
    }
    if ((m_capabilities & PK_CAPS_DELETE) == 0)
    {
        return std::unexpected(
            QStringLiteral("WCX plugin does not support deleting entries (PK_CAPS_DELETE is not set)"));
    }
    if (packedFile.isEmpty())
    {
        return std::unexpected(QStringLiteral("WCX archive path is empty"));
    }

    std::vector<wchar_t> wideList;
    QByteArray narrowList;
    if (m_deleteFilesW != nullptr)
    {
        wideList = buildWideDoubleNulList(deleteList);
    }
    else
    {
        narrowList = buildNarrowDoubleNulList(deleteList);
    }
    if ((m_deleteFilesW != nullptr && wideList.size() < 2)
        || (m_deleteFilesW == nullptr && narrowList.size() < 2))
    {
        return std::unexpected(QStringLiteral("WCX delete list is empty"));
    }

    WcxCallbackContext context;
    const bool hasCancelPredicate = static_cast<bool>(isCancelled);
    if (hasCancelPredicate)
    {
        context.isCancelled = &isCancelled;
    }
    const WcxCallbackScope callbackScope(&context);
    if (wcxContinueTransfer() == 0)
    {
        return std::unexpected(QStringLiteral("WCX deletion from '%1' was cancelled").arg(packedFile));
    }

    if (m_setProcessDataProcW != nullptr)
    {
        m_setProcessDataProcW(nullptr, &wcxProcessDataProcW);
    }
    else if (m_setProcessDataProcA != nullptr)
    {
        m_setProcessDataProcA(nullptr, &wcxProcessDataProcA);
    }
    if (m_setChangeVolProcW != nullptr)
    {
        m_setChangeVolProcW(nullptr, &wcxChangeVolProcW);
    }
    else if (m_setChangeVolProcA != nullptr)
    {
        m_setChangeVolProcA(nullptr, &wcxChangeVolProcA);
    }

    int result = E_SUCCESS;
    if (m_deleteFilesW != nullptr)
    {
        std::wstring widePacked = QDir::toNativeSeparators(packedFile).toStdWString();
        result = m_deleteFilesW(widePacked.data(), wideList.data(), flags);
    }
    else
    {
        QByteArray narrowPacked = QDir::toNativeSeparators(packedFile).toLocal8Bit();
        result = m_deleteFilesA(narrowPacked.data(), narrowList.data(), flags);
    }

    if (context.cancelled || result == E_EABORTED)
    {
        return std::unexpected(QStringLiteral("WCX deletion from '%1' was cancelled").arg(packedFile));
    }
    if (result != E_SUCCESS)
    {
        return std::unexpected(QStringLiteral("Cannot delete WCX archive entries from '%1': %2 (code %3)")
                                   .arg(packedFile, wcxErrorName(result), QString::number(result)));
    }
    return {};
}

std::vector<WcxPackFormat> wcxPackFormats()
{
    std::vector<WcxPackFormat> formats;
    try
    {
        for (const std::unique_ptr<WcxPluginHost>& hostPtr : sharedPluginManager().wcxHosts())
        {
            const WcxPluginHost* host = hostPtr.get();
            if (host == nullptr || !host->isLoaded() || !host->canPackNew())
            {
                continue;
            }
            WcxPackFormat format;
            format.dllPath = host->dllPath();
            const QFileInfo info(format.dllPath);
            format.displayName = pluginDescription(format.dllPath).trimmed();
            if (format.displayName.isEmpty())
            {
                format.displayName = info.completeBaseName();
            }
            const std::expected<PluginstInf, QString> manifest = readPluginstInf(format.dllPath);
            if (manifest)
            {
                format.extensions = extensionTokens(manifest->defaultExtension);
            }
            formats.push_back(std::move(format));
        }
    }
    catch (...)
    {
        formats.clear();
    }
    return formats;
}

} // namespace fc::win
