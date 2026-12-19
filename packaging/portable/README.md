# FileCommander - portable distribution

The portable distribution is a plain folder copy: `filecommander.exe` plus
the Qt runtime (DLLs and plugins such as `platforms/`) that `windeployqt`
deploys next to the executable at build time (POST_BUILD step in
`apps/filecommander/CMakeLists.txt`). No installer and no Qt on `PATH` are
required - just copy the whole folder somewhere writable and run the exe.

Syntax highlighting in Ctrl+Q and F3 uses statically linked Lexilla 5.6.0
built with Scintilla 5.6.0 headers. The portable distribution includes
their shared license in `licenses/Lexilla-Scintilla.txt`.
The build also copies the repository `icons/` folder (`.icl` libraries and
Miranda `.dll` icon packs) next to `filecommander.exe`. The Settings →
Interface → Toolbars & Icons **Icon Pack** page opens it by default, and
paths inside it are stored relative to the executable so the portable
folder can be moved.
Right-click the text and open **Syntax highlighting** to select **Auto**,
a language, or **Plain Text** to turn highlighting off. Opening another file
resets the choice to **Auto**. The highlighter uses limited context around
the visible text and skips lines longer than 131,072 UTF-16 code units
and any highlighting ranges beyond its limit.

## Portable mode

Place a `FileCommander.ini` next to `filecommander.exe` (an empty file is
enough to start; settings are written into it). Its presence switches the
app to portable mode:

- settings live in that `FileCommander.ini` (the "Default" profile;
  `profile.txt` and configuration profiles are ignored/disabled);
- all mutable data stays in the same folder: the search index in
  `index\*.db`, the operations files `operations-history.jsonl` and
  `operations-queue.json`, and `dumps\` if present.

Without `FileCommander.ini` next to the exe the app runs in its normal
(non-portable) profile mode instead.

`unrar64.dll` is optional: copy it next to `filecommander.exe` (the legacy
`unrar.dll` name also works) if you want RAR archive support. Everything
else (ZIP, etc.) works without it.

## Build locally

From a Visual Studio 2022 shell (Qt 6.8+ `msvc2022_64` and Ninja on `PATH`;
`scripts/build.ps1` currently hardcodes the local dev paths
`E:\Visual Studio\...` and `E:\Qt\6.12.0\...`):

```powershell
.\scripts\build.ps1 -Preset msvc-release
```

Then copy the contents of `build\msvc-release\apps\filecommander\` to a new
folder, drop a `FileCommander.ini` next to `filecommander.exe`, and run it.
GitHub Actions publishes the same folder as a `FileCommander-portable.zip`
artifact from the `msvc-release` job (Release, `/O2`, no LTO). The Debug
`msvc-ci` job (`/WX`) runs the same full test suite but does not publish the
bundle; use a local Release build (or the Release artifact) for everyday use.
The experimental LTO build (`msvc-release-lto`) runs in its own workflow
(nightly, version tags and manual dispatch) and is not part of the regular
push/PR builds.

## Updating

1. Close FileCommander.
2. Replace `filecommander.exe` and the deployed Qt DLLs/plugins with the
   new build output, **keeping** your existing `FileCommander.ini`,
   `index\` folder, operations files (and `unrar64.dll`, if you use it).
   Do not overwrite `FileCommander.ini` with the empty template from a
   fresh bundle, or your settings reset to defaults.
3. To move the app to another machine/drive, copy the whole folder.

The folder must be writable: portable mode stores settings, the index and
operations data next to the exe, so avoid protected locations such as
`Program Files`.
