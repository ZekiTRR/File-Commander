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

ComPtr<IShellLinkW> makeLink(const QString& exePath, const QString& args, const QString& description)
{
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
    {
        return link;
    }
    link->SetPath(exePath.toStdWString().c_str());
    if (!args.isEmpty())
    {
        link->SetArguments(args.toStdWString().c_str());
    }
    link->SetDescription(description.toStdWString().c_str());
    link->SetIconLocation(exePath.toStdWString().c_str(), 0);
    return link;
}

ComPtr<IShellLinkW> makeFolderLink(const QString& exePath, const QString& folder)
{
    const QString quoted = u'"' + QDir::toNativeSeparators(folder) + u'"';
    return makeLink(exePath, quoted, QDir::toNativeSeparators(folder));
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

    const QString exePath = QCoreApplication::applicationFilePath();

    // User tasks: published even when there are no recent folders, so
    // clearing recents does not remove them. Best effort: a failure here
    // must not prevent the category below or CommitList from running.
    {
        ComPtr<IObjectCollection> tasks;
        if (SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&tasks))))
        {
            if (ComPtr<IShellLinkW> link =
                    makeLink(exePath, QString{}, QStringLiteral("Open FileCommander"));
                link != nullptr)
            {
                tasks->AddObject(link.Get());
            }
            if (ComPtr<IShellLinkW> link =
                    makeLink(exePath, QStringLiteral("-w"),
                             QStringLiteral("Open a new FileCommander window"));
                link != nullptr)
            {
                tasks->AddObject(link.Get());
            }
            (void)destList->AddUserTasks(tasks.Get());
        }
    }

    if (!folders.isEmpty())
    {
        ComPtr<IObjectCollection> collection;
        if (SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&collection))))
        {
            for (const QString& folder : folders)
            {
                if (ComPtr<IShellLinkW> link = makeFolderLink(exePath, folder); link != nullptr)
                {
                    collection->AddObject(link.Get());
                }
            }
            (void)destList->AppendCategory(L"Recent Folders", collection.Get());
        }
    }
    return SUCCEEDED(destList->CommitList());
}

} // namespace fc::win
