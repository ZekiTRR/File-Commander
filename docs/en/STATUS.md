# Project status

Verified against the current code and a full test run: `msvc-debug` and
`msvc-release` build successfully and **20/20 CTest tests pass**.

## What works

| Area | State |
|---|---|
| Two-panel UI, tabs, 4 panels, quick view (`Ctrl+Q`) | Works |
| Copy/move/delete/Recycle Bin, conflict policies, undo/redo | Works; operation journal and queue snapshot |
| ZIP/TAR/GZ/ISO/CAB/RAR/7Z/XZ/BZIP2 archives, `archive://` | Works; editing for ZIP/TAR/TAR.GZ/7Z and external MultiArc |
| VFS: WebDAV, FTP/FTPS, SFTP, MTP, Registry, SMB, WSL, Libraries | Works; access to one provider is serialized |
| Search by name/metadata/content and SQLite FTS5+USN index | Works |
| Text/hex/image/PE viewer, async preview pane | Works |
| WDX/WLX plugins, Lua scripts, TC/DC toolbars, themes, terminal | Works |
| Git status/history, LAN transfer, sync, disk analysis | Works |

## Limitations (honest)

- **The project license is not chosen yet** — there is no root `LICENSE`;
  vendored library licenses live in their directories (`docs/third_party.md`).
- **No UI translations** — the `.ts → .qm` framework is ready but no
  translation files exist; the UI shows its source strings.
- **RAR** needs an external `unrar64.dll` (next to the exe, on PATH or in
  settings); the project does not ship it.
- **AES/multi-volume 7z** needs an external `7z.exe`. The password is passed
  on its command line: 7z does not read a password from stdin, and libarchive
  cannot encrypt 7z output. Avoid this path where process command lines are
  readable by untrusted users.
- **Media** (video/audio) shows a metadata stub; there is no built-in player.
  PDFs render as raw bytes on Text/Hex or through a WLX plugin.
- **LAN transfer** is plain TCP with a 6-digit confirmation code and a
  SHA-256 post-check: no TLS and no device authentication, for trusted LANs.
- **MTP** is protected by the provider mutex, but COM objects are
  apartment-bound: alternating threads may reconnect (correctness is kept,
  speed suffers).
- **Elevated terminal** inside ConPTY is impossible; an elevated shell is
  available as a separate `runas` window.
- **Network** access (SMB/WSL/FTP/SFTP/WebDAV) obeys firewalls, VPNs and
  server policies; the app does not bypass them.

## Historical documents

Merge reports and one-off audits were moved to [../archive/](../archive/) and
do not describe the current state. Current documentation starts at
[../README.md](../README.md).
