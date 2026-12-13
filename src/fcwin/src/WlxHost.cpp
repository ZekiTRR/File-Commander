#include "fcwin/WlxHost.h"

#include "fcwin/PluginSdk.h"

#include <QDir>
#include <QFileInfo>

#include <array>
#include <string>
#include <utility>

#include <windows.h>

namespace fc::win {
namespace {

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

// FARPROC -> typed function pointer. MSVC warns C4191 for the direct
// cast; GetProcAddress is documented to return function pointers.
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
    m_dllPath.clear();
}

bool WlxPluginHost::load(const QString& dllPath, QString* error)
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

    ListLoadWFn listLoadW = resolveExport<ListLoadWFn>(module, "ListLoadW");
    ListLoadAFn listLoadA = nullptr;
    if (listLoadW == nullptr)
    {
        listLoadA = resolveExport<ListLoadAFn>(module, "ListLoad");
    }
    if (listLoadW == nullptr && listLoadA == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' does not export ListLoadW or ListLoad").arg(dllPath));
        FreeLibrary(module);
        return false;
    }

    m_module = static_cast<void*>(module);
    m_listLoadW = listLoadW;
    m_listLoadA = listLoadA;
    m_listLoadNextW = resolveExport<ListLoadNextWFn>(module, "ListLoadNextW");
    if (m_listLoadNextW == nullptr)
    {
        m_listLoadNextA = resolveExport<ListLoadNextAFn>(module, "ListLoadNext");
    }
    m_closeWindow = resolveExport<ListCloseWindowFn>(module, "ListCloseWindow");
    m_dllPath = dllPath;
    return true;
}

void* WlxPluginHost::loadViewer(void* parentHwnd, const QString& filePath, bool showBorder, QString* error) const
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
        const std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
        child = m_listLoadW(parentHwnd, widePath.c_str(), showBorder ? 1 : 0);
    }
    else
    {
        const std::string localPath = QDir::toNativeSeparators(filePath).toLocal8Bit().toStdString();
        child = m_listLoadA(parentHwnd, localPath.c_str(), showBorder ? 1 : 0);
    }

    if (child == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' declined to view '%2'").arg(m_dllPath, filePath));
    }
    return child;
}

void* WlxPluginHost::loadNextViewer(void* parentHwnd, void* currentChildHwnd, const QString& filePath,
                                    bool showBorder, QString* error) const
{
    if (m_module == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin is not loaded"));
        return nullptr;
    }
    if (m_listLoadNextW == nullptr && m_listLoadNextA == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' does not export ListLoadNextW or ListLoadNext")
                                 .arg(m_dllPath));
        return nullptr;
    }
    if (parentHwnd == nullptr || currentChildHwnd == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX loadNextViewer needs a parent and a current viewer window"));
        return nullptr;
    }

    void* child = nullptr;
    if (m_listLoadNextW != nullptr)
    {
        const std::wstring widePath = QDir::toNativeSeparators(filePath).toStdWString();
        child = m_listLoadNextW(parentHwnd, currentChildHwnd, widePath.c_str(), showBorder ? 1 : 0);
    }
    else
    {
        const std::string localPath = QDir::toNativeSeparators(filePath).toLocal8Bit().toStdString();
        child = m_listLoadNextA(parentHwnd, currentChildHwnd, localPath.c_str(), showBorder ? 1 : 0);
    }

    if (child == nullptr)
    {
        setLoadError(error, QStringLiteral("WLX plugin '%1' declined to view '%2'").arg(m_dllPath, filePath));
    }
    return child;
}

void WlxPluginHost::closeViewer(void* childHwnd) const
{
    if (childHwnd != nullptr && m_closeWindow != nullptr)
    {
        m_closeWindow(childHwnd);
    }
}

} // namespace fc::win
