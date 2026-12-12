#pragma once

#include <QList>
#include <QString>

namespace fc::win {

struct SendToItem
{
    QString name; // leaf file name of the entry (extension kept, e.g. "Notepad.lnk")
    QString path; // the .lnk/.exe entry itself in the SendTo folder (not resolved)
};

// Enumerates the files in %APPDATA%\Microsoft\Windows\SendTo, sorted by
// name (case-insensitive). Entries are not resolved in any way and are
// returned verbatim (including hidden files such as desktop.ini, when
// present). Returns an empty list when APPDATA is unset or the folder
// does not exist.
[[nodiscard]] QList<SendToItem> sendToItems();

} // namespace fc::win
