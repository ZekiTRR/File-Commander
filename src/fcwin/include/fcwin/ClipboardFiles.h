#pragma once

#include <QStringList>

namespace fc::win {

// Places files on the clipboard as CF_HDROP + CFSTR_PREFERREDDROPEFFECT
// (DROPEFFECT_COPY or DROPEFFECT_MOVE) via OleSetClipboard with a custom
// IDataObject. Returns false on failure (caller falls back to Qt mime).
// Must be called from a thread usable for OLE clipboard ownership (GUI/STA
// thread); if the thread is not OLE-initialized it is initialized here and
// intentionally left initialized for the lifetime of the process.
bool setFileClipboardData(const QStringList& paths, bool moveAction);

// True when the current clipboard owner declared DROPEFFECT_MOVE in its
// preferred-drop-effect format (e.g. a Cut in Explorer). False when the
// format is absent or declares copy/link.
[[nodiscard]] bool clipboardPreferredEffectIsMove();

} // namespace fc::win
