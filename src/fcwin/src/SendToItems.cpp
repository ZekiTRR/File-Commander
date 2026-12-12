#include "fcwin/SendToItems.h"

#include "fccore/PathUtils.h"

#include <QDir>

#include <algorithm>
#include <memory>
#include <utility>

#include <windows.h>

namespace fc::win {
namespace {

struct FindCloseDeleter
{
    void operator()(void* handle) const noexcept
    {
        FindClose(handle);
    }
};

using FindHandle = std::unique_ptr<void, FindCloseDeleter>;

bool isDotEntry(const wchar_t* name) noexcept
{
    if (name[0] != L'.')
    {
        return false;
    }
    if (name[1] == L'\0')
    {
        return true;
    }
    return name[1] == L'.' && name[2] == L'\0';
}

} // namespace

QList<SendToItem> sendToItems()
{
    const QString appData = qEnvironmentVariable("APPDATA");
    if (appData.isEmpty())
    {
        return {};
    }
    const QString sendToPath = QDir(appData).filePath(QStringLiteral("Microsoft/Windows/SendTo"));

    // Enumerated with Win32 (like DirectoryReader) rather than QDir:
    // QFileInfo/QDir treat .lnk entries as symlinks, so QDir::Files would
    // drop exactly the shortcut entries this list exists for. "Files only"
    // applies to the directory entries themselves, never to their targets.
    const QString pattern = toWin32Path(joinPath(sendToPath, QStringLiteral("*")));
    WIN32_FIND_DATAW data{};
    HANDLE raw = FindFirstFileExW(reinterpret_cast<LPCWSTR>(pattern.utf16()),
                                  FindExInfoBasic,
                                  &data,
                                  FindExSearchNameMatch,
                                  nullptr,
                                  FIND_FIRST_EX_LARGE_FETCH);
    if (raw == INVALID_HANDLE_VALUE)
    {
        return {}; // missing folder (or unreadable): no error channel in this API
    }
    const FindHandle handle(raw);

    QList<SendToItem> items;
    do
    {
        if (isDotEntry(data.cFileName) || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        {
            continue;
        }
        SendToItem item;
        item.name = QString::fromWCharArray(data.cFileName);
        item.path = QDir(sendToPath).filePath(item.name);
        items.append(std::move(item));
    } while (FindNextFileW(handle.get(), &data) != FALSE);

    std::sort(items.begin(), items.end(), [](const SendToItem& lhs, const SendToItem& rhs) {
        const int order = lhs.name.compare(rhs.name, Qt::CaseInsensitive);
        return order != 0 ? order < 0 : lhs.name < rhs.name;
    });
    return items;
}

} // namespace fc::win
