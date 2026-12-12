#include "fcwin/JumpList.h"

#include "fccore/PathUtils.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

#include <wrl/client.h>
#include <windows.h>
#include <ObjectArray.h>
#include <shobjidl.h>
#include <shellapi.h>

namespace fc::win {
namespace {

using Microsoft::WRL::ComPtr;

// Balanced CoInitializeEx: uninitializes only when this call initialized.
struct ComInitGuard
{
    bool initialized = false;
    ComInitGuard()
    {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized = (result == S_OK || result == S_FALSE);
    }
    ~ComInitGuard()
    {
        if (initialized)
        {
            CoUninitialize();
        }
    }
};

ComPtr<IShellLinkW> makeFolderLink(const QString& exePath, const QString& folder)
{
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
    {
        return link;
    }
    link->SetPath(exePath.toStdWString().c_str());
    const QString quoted = u'"' + QDir::toNativeSeparators(folder) + u'"';
    link->SetArguments(quoted.toStdWString().c_str());
    link->SetDescription(QDir::toNativeSeparators(folder).toStdWString().c_str());
    link->SetIconLocation(exePath.toStdWString().c_str(), 0);
    return link;
}

} // namespace

void setExplicitAppUserModelId()
{
    // Result ignored: without an explicit AUMID the jump list simply will
    // not associate with our windows.
    (void)SetCurrentProcessExplicitAppUserModelID(kAppUserModelId);
}

bool updateJumpList(const QStringList& recentFolders)
{
    QStringList folders;
    for (const QString& folder : recentFolders)
    {
        if (folders.size() >= 10)
        {
            break;
        }
        const QString cleaned = QDir::cleanPath(folder);
        if (QFileInfo(cleaned).isDir() && !folders.contains(cleaned, Qt::CaseInsensitive))
        {
            folders.append(cleaned);
        }
    }

    const ComInitGuard com;
    ComPtr<ICustomDestinationList> destList;
    if (FAILED(CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&destList))))
    {
        return false;
    }
    if (FAILED(destList->SetAppID(kAppUserModelId)))
    {
        return false;
    }

    UINT minSlots = 0;
    ComPtr<IObjectArray> skipped;
    if (FAILED(destList->BeginList(&minSlots, IID_PPV_ARGS(&skipped))))
    {
        return false;
    }

    if (!folders.isEmpty())
    {
        ComPtr<IObjectCollection> collection;
        if (FAILED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&collection))))
        {
            return false;
        }
        const QString exePath = QCoreApplication::applicationFilePath();
        for (const QString& folder : folders)
        {
            if (ComPtr<IShellLinkW> link = makeFolderLink(exePath, folder); link != nullptr)
            {
                collection->AddObject(link.Get());
            }
        }
        if (FAILED(destList->AppendCategory(L"Recent Folders", collection.Get())))
        {
            return false;
        }
    }
    return SUCCEEDED(destList->CommitList());
}

} // namespace fc::win
