#include "fcwin/WlxHost.h"

#include "fcwin/DetectString.h"
#include "fcwin/PluginSdk.h"

#include <QDir>
#include <QFileInfo>

#include <array>
#include <cstring>
#include <string>
#include <utility>

#include <windows.h>

namespace fc::win {
namespace {

constexpr int kDetectStringBufferSize = 2048;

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

// Bounded narrow text: never scans past maxBytes (a plugin may fill the
// whole buffer without NUL-terminating).
QString narrowTextFromBuffer(const char* buffer, qsizetype maxBytes)
{
    qsizetype length = 0;
    while (length < maxBytes && buffer[length] != '\0')
    {
        ++length;
    }
    return QString::fromLocal8Bit(buffer, length);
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

} // namespace

WlxPluginHost::~WlxPluginHost()
{
    unload();
}

void WlxPluginHost::unload()
{
    if (m_module != nullptr)
    {
        FreeLibrary(static_cast<HMODULE>(m_module));
        m_module = nullptr;
    }
    m_listLoadW = nullptr;
    m_listLoadA = nullptr;
    m_listLoadNextW = nullptr;
    m_listLoadNextA = nullptr;
    m_closeWindow = nullptr;
    m_getDetectString = nullptr;
    m_searchTextW = nullptr;
    m_searchTextA = nullptr;
    m_searchDialog = nullptr;
    m_sendCommand = nullptr;
    m_printW = nullptr;
    m_printA = nullptr;
    m_notificationReceived = nullptr;
    m_setDefaultParams = nullptr;
    m_previewBitmapW = nullptr;
    m_previewBitmapA = nullptr;
    m_dllPath.clear();
    m_detectString.clear();
}

bool WlxPluginHost::load(const QString& dllPath, QString* error)
{
    return load(dllPath, QString{}, error);
}

bool WlxPluginHost::load(const QString& dllPath, const QString& iniPath, QString* error)
{
    unload();

    if (dllPath.isEmpty())
    {
        setLoadError(error, QStringLiteral("WLX plugin path is empty"));
        return false;
    }
    if (!QFileInfo::exists(dllPath))
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' does not exist").arg(dllPath));
        return false;
    }

    // Reject wrong-bitness / non-DLL files with a plain reason before
    // LoadLibrary gets a chance to run any plugin code.
    QString bitnessError;
    if (!checkPluginBitness(dllPath, &bitnessError))
    {
        setLoadError(error, QStringLiteral("WLX plugin rejected before load: %1").arg(bitnessError));
        return false;
    }

    const std::wstring widePath = QDir::toNativeSeparators(dllPath).toStdWString();
    SetLastError(0);
    // LOAD_WITH_ALTERED_SEARCH_PATH: dependencies resolve from the
    // plugin's own folder without widening the process search path.
    HMODULE module = LoadLibraryExW(widePath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (module == nullptr)
    {
        const DWORD code = GetLastError();
        setLoadError(error,
                     QStringLiteral("failed to load WLX plugin '%1': %2 (Win32 error %3)")
                         .arg(dllPath, win32ErrorText(code), QString::number(code)));
        return false;
    }

    TcListLoadWFn listLoadW = resolveExport<TcListLoadWFn>(module, "ListLoadW");
    TcListLoadFn listLoadA = nullptr;
    if (listLoadW == nullptr)
    {
        listLoadA = resolveExport<TcListLoadFn>(module, "ListLoad");
    }
    if (listLoadW == nullptr && listLoadA == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' does not export ListLoadW or ListLoad").arg(dllPath));
        FreeLibrary(module);
        return false;
    }

    TcListLoadNextWFn listLoadNextW = resolveExport<TcListLoadNextWFn>(module, "ListLoadNextW");
    TcListLoadNextFn listLoadNextA = nullptr;
    if (listLoadNextW == nullptr)
    {
        listLoadNextA = resolveExport<TcListLoadNextFn>(module, "ListLoadNext");
    }

    m_module = static_cast<void*>(module);
    m_listLoadW = listLoadW;
    m_listLoadA = listLoadA;
    m_listLoadNextW = listLoadNextW;
    m_listLoadNextA = listLoadNextA;
    m_closeWindow = resolveExport<TcListCloseWindowFn>(module, "ListCloseWindow");
    m_getDetectString = resolveExport<TcListGetDetectStringFn>(module, "ListGetDetectString");
    m_searchTextW = resolveExport<TcListSearchTextWFn>(module, "ListSearchTextW");
    if (m_searchTextW == nullptr)
    {
        m_searchTextA = resolveExport<TcListSearchTextFn>(module, "ListSearchText");
    }
    m_searchDialog = resolveExport<TcListSearchDialogFn>(module, "ListSearchDialog");
    m_sendCommand = resolveExport<TcListSendCommandFn>(module, "ListSendCommand");
    m_printW = resolveExport<TcListPrintWFn>(module, "ListPrintW");
    if (m_printW == nullptr)
    {
        m_printA = resolveExport<TcListPrintFn>(module, "ListPrint");
    }
    m_notificationReceived = resolveExport<TcListNotificationReceivedFn>(module, "ListNotificationReceived");
    m_setDefaultParams = resolveExport<TcListSetDefaultParamsFn>(module, "ListSetDefaultParams");
    m_previewBitmapW = resolveExport<TcListGetPreviewBitmapWFn>(module, "ListGetPreviewBitmapW");
    if (m_previewBitmapW == nullptr)
    {
        m_previewBitmapA = resolveExport<TcListGetPreviewBitmapFn>(module, "ListGetPreviewBitmap");
    }
    m_dllPath = dllPath;

    // ListSetDefaultParams must be called immediately after loading the DLL,
    // before any ListLoad. Layout matches TC's ListDefaultParamStruct (272
    // bytes) with interface version 2.0.
    if (m_setDefaultParams != nullptr)
    {
        TcListDefaultParamStruct params{};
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

bool WlxPluginHost::matchesFile(const QString& filePath, int showFlags, bool force) const
{
    return detectStringMatches(m_detectString, filePath, showFlags, force);
}

void* WlxPluginHost::loadViewer(void* parentHwnd, const QString& filePath, bool showBorder, QString* error,
                                bool darkMode) const
{
    int showFlags = showBorder ? lcp_wraptext : 0;
    if (darkMode)
    {
        showFlags |= lcp_darkmode;
    }
    return loadViewerWithFlags(parentHwnd, filePath, showFlags, error);
}

void* WlxPluginHost::loadViewerWithFlags(void* parentHwnd, const QString& filePath, int showFlags,
                                         QString* error) const
{
    if (m_module == nullptr || (m_listLoadW == nullptr && m_listLoadA == nullptr))
    {
        setLoadError(error, QStringLiteral("WLX plugin is not loaded"));
        return nullptr;
    }
    if (parentHwnd == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin needs a parent window to load '%1'").arg(filePath));
        return nullptr;
    }

    void* child = nullptr;
    if (m_listLoadW != nullptr)
    {
        std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
        child = m_listLoadW(parentHwnd, widePath.data(), showFlags);
    }
    else
    {
        QByteArray localPath = QDir::toNativeSeparators(filePath).toLocal8Bit();
        child = m_listLoadA(parentHwnd, localPath.data(), showFlags);
    }

    if (child == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' declined to view '%2'").arg(m_dllPath, filePath));
    }
    return child;
}

void* WlxPluginHost::loadNextViewer(void* parentHwnd, void* currentChildHwnd, const QString& filePath,
                                    bool showBorder, QString* error, bool darkMode) const
{
    int showFlags = showBorder ? lcp_wraptext : 0;
    if (darkMode)
    {
        showFlags |= lcp_darkmode;
    }
    const int result = loadNextViewerResult(parentHwnd, currentChildHwnd, filePath, showFlags, error);
    if (result != LISTPLUGIN_OK)
    {
        return nullptr;
    }
    return currentChildHwnd;
}

int WlxPluginHost::loadNextViewerResult(void* parentHwnd, void* currentChildHwnd, const QString& filePath,
                                        int showFlags, QString* error) const
{
    if (m_module == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin is not loaded"));
        return LISTPLUGIN_ERROR;
    }
    if (m_listLoadNextW == nullptr && m_listLoadNextA == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' does not export ListLoadNextW or ListLoadNext")
                                 .arg(m_dllPath));
        return LISTPLUGIN_ERROR;
    }
    if (parentHwnd == nullptr || currentChildHwnd == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX loadNextViewer needs a parent and a current viewer window"));
        return LISTPLUGIN_ERROR;
    }

    // ListLoadNext(W) returns LISTPLUGIN_OK (0) or LISTPLUGIN_ERROR (1),
    // not a window handle; the existing viewer window is reused.
    int result = LISTPLUGIN_ERROR;
    if (m_listLoadNextW != nullptr)
    {
        std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
        result = m_listLoadNextW(parentHwnd, currentChildHwnd, widePath.data(), showFlags);
    }
    else
    {
        QByteArray localPath = QDir::toNativeSeparators(filePath).toLocal8Bit();
        result = m_listLoadNextA(parentHwnd, currentChildHwnd, localPath.data(), showFlags);
    }

    if (result != LISTPLUGIN_OK)
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' declined to view '%2'").arg(m_dllPath, filePath));
    }
    return result;
}

void WlxPluginHost::closeViewer(void* childHwnd) const
{
    // A plugin may have destroyed its own window already (or the parent
    // window is gone): calling ListCloseWindow / DestroyWindow with a
    // stale HWND is unsafe, so ignore non-live handles.
    if (childHwnd == nullptr || !::IsWindow(static_cast<HWND>(childHwnd)))
    {
        return;
    }
    if (m_closeWindow != nullptr)
    {
        m_closeWindow(childHwnd);
        return;
    }
    // No ListCloseWindow export: destroy the plugin child window directly.
    DestroyWindow(static_cast<HWND>(childHwnd));
}

int WlxPluginHost::searchText(void* childHwnd, const QString& text, int searchParams, QString* error) const
{
    if (m_module == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin is not loaded"));
        return LISTPLUGIN_ERROR;
    }
    if (childHwnd == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX searchText needs a viewer window"));
        return LISTPLUGIN_ERROR;
    }
    if (m_searchTextW != nullptr)
    {
        std::wstring wideText = text.toStdWString();
        return m_searchTextW(childHwnd, wideText.data(), searchParams);
    }
    if (m_searchTextA != nullptr)
    {
        QByteArray localText = text.toLocal8Bit();
        return m_searchTextA(childHwnd, localText.data(), searchParams);
    }
    setLoadError(error, QStringLiteral("WLX plugin '%1' does not export ListSearchTextW or ListSearchText")
                           .arg(m_dllPath));
    return LISTPLUGIN_ERROR;
}

int WlxPluginHost::searchDialog(void* childHwnd, int findNext) const
{
    if (m_module == nullptr || m_searchDialog == nullptr || childHwnd == nullptr)
    {
        return LISTPLUGIN_ERROR;
    }
    return m_searchDialog(childHwnd, findNext);
}

int WlxPluginHost::sendCommand(void* childHwnd, int command, int parameter) const
{
    if (m_module == nullptr || m_sendCommand == nullptr || childHwnd == nullptr)
    {
        return LISTPLUGIN_ERROR;
    }
    return m_sendCommand(childHwnd, command, parameter);
}

int WlxPluginHost::print(void* childHwnd, const QString& filePath, const QString& defPrinter, int printFlags,
                         TcRect* margins) const
{
    if (m_module == nullptr || childHwnd == nullptr)
    {
        return LISTPLUGIN_ERROR;
    }
    if (m_printW != nullptr)
    {
        std::wstring wideFile = QDir::toNativeSeparators(filePath).toStdWString();
        std::wstring widePrinter = defPrinter.toStdWString();
        return m_printW(childHwnd, wideFile.data(), widePrinter.data(), printFlags, margins);
    }
    if (m_printA != nullptr)
    {
        QByteArray localFile = QDir::toNativeSeparators(filePath).toLocal8Bit();
        QByteArray localPrinter = defPrinter.toLocal8Bit();
        return m_printA(childHwnd, localFile.data(), localPrinter.data(), printFlags, margins);
    }
    return LISTPLUGIN_ERROR;
}

int WlxPluginHost::notificationReceived(void* childHwnd, int message, int wParam, int lParam) const
{
    if (m_module == nullptr || m_notificationReceived == nullptr || childHwnd == nullptr)
    {
        return 0;
    }
    const TcWParam wideParam = static_cast<TcWParam>(static_cast<std::uint32_t>(wParam));
    const TcLParam longParam = static_cast<TcLParam>(lParam);
    return m_notificationReceived(childHwnd, message, wideParam, longParam);
}

void* WlxPluginHost::previewBitmap(const QString& filePath, int width, int height, const QByteArray& content) const
{
    if (m_module == nullptr || (m_previewBitmapW == nullptr && m_previewBitmapA == nullptr))
    {
        return nullptr;
    }
    QByteArray contentCopy = content;
    char* contentPtr = contentCopy.isEmpty() ? nullptr : contentCopy.data();
    const int contentLength = static_cast<int>(contentCopy.size());
    if (m_previewBitmapW != nullptr)
    {
        std::wstring wideFile = QDir::toNativeSeparators(filePath).toStdWString();
        return m_previewBitmapW(wideFile.data(), width, height, contentPtr, contentLength);
    }
    QByteArray localFile = QDir::toNativeSeparators(filePath).toLocal8Bit();
    return m_previewBitmapA(localFile.data(), width, height, contentPtr, contentLength);
}

} // namespace fc::win
