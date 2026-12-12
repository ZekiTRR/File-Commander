#pragma once

#include <QString>

namespace fc {

// Bridge to external previewers (QuickLook, Seer, Peek, qlite, ...). The previewer
// is just a command template from settings; the file path is appended as one
// argument, so any program that accepts a path works.
//
// qlite is special-cased (verified against qlite 0.1.8, Dec 2026):
// - Its `--helper` process installs a global keyboard hook, but only reacts to
//   the preview key in Explorer/desktop/common-dialog windows (and, when the
//   matching experimental switches are on, Everything/File Pilot/One Commander).
//   Space in a Qt window such as FileCommander is ignored by the hook, so
//   FileCommander must invoke the preview itself.
// - With `quicklook_apps = true` in qlite's settings the helper also listens on
//   QuickLook's named pipe (see previewViaRunningInstance()).
// - `qlite.exe --toggle <path>` opens a preview, switches the already-open
//   preview to another file, and closes it again when called with the file
//   already shown. Plain `qlite.exe <path>` opens/switches but never closes.
class ExternalPreviewer final
{
public:
    ExternalPreviewer() = delete;

    // Launches the configured previewer for `path`. Returns false when no
    // command is configured or the process could not be started.
    //
    // When the configured command resolves to qlite, the running instance is
    // asked first (previewViaRunningInstance()); if no instance answers on the
    // pipe, qlite is launched with `--toggle <path>` so repeated Space presses
    // toggle open/switch/close exactly as they do under Explorer.
    static bool preview(const QString& path);

    // Sends one QuickLook-protocol message to the instance listening on
    // `\\.\pipe\QuickLook.App.Pipe.<user SID>` and returns true when the
    // message was written. qlite's helper answers on this pipe in QuickLook's
    // place when its `quicklook_apps` setting is on (real QuickLook answers
    // too, with the same Toggle/Switch/Close semantics).
    //
    // The wire format is a single UTF-8 line per connection:
    // `QuickLook.App.PipeMessages.<Message>|<path>\r\n`.
    // These functions never probe the pipe: a connection is only made when a
    // complete message is ready to send (connecting and disconnecting without
    // sending data is known to wedge real QuickLook's pipe server).
    //
    // previewViaRunningInstance() uses Toggle (open, switch, or close when the
    // same path is shown again). Returns false when no SID can be determined,
    // no instance is listening, or the write fails; callers should then fall
    // back to launching the executable.
    static bool previewViaRunningInstance(const QString& path);

    // Sends Switch: move the open preview to `path` (no-op for the receiver
    // when nothing is open). For following the selection while a preview is
    // shown. Same delivery/false-on-failure contract as above.
    static bool switchViaRunningInstance(const QString& path);

    // Sends Close with an empty path. Same delivery/false-on-failure contract
    // as above.
    static bool closeViaRunningInstance();

    // Best-effort autodetection of an installed previewer; empty when none.
    // qlite candidates are tried first (PATH, D:\Tools\qlite*\qlite.exe,
    // %LOCALAPPDATA%\Programs\qlite, %ProgramFiles%\qlite), then the
    // QuickLook/Seer/Peek locations.
    [[nodiscard]] static QString detectCommand();
};

} // namespace fc
