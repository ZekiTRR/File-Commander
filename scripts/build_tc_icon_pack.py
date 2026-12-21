#!/usr/bin/env python3
"""Build the TC icon pack for FileCommander from TCClone assets.

Reads TCClone/assets/wcmicons (WCMICONS.DLL extraction: idxNNN_idMMM_{16,24,32}.png
+ .ico) and TCClone/assets/maps/command_icon_map.json (cm_* -> 0-based WCMICONS
index), copies the 16px, 24px and 32px PNGs into icons/tcicons/, writes
icons/tcicons/tcicons.qrc and tc_icon_map.json ({FC action id: icon_index})
using the curated FC_ACTION_TO_CM table below. Stdlib only; rerunnable and
deterministic.
"""
import json
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC_ICONS = ROOT / "TCClone" / "assets" / "wcmicons"
SRC_MAP = ROOT / "TCClone" / "assets" / "maps" / "command_icon_map.json"
OUT_DIR = ROOT / "icons" / "tcicons"
OUT_QRC = OUT_DIR / "tcicons.qrc"
OUT_MAP = ROOT / "src" / "fcui" / "resources" / "tc_icon_map.json"

# FC action id (registerToolbarAction key) -> TC cm_* command name, or a
# direct 0-based WCMICONS index (int) where the command map has no entry
# but ToolbarTcBar's equivalence table pins one. Names are matched
# case-insensitively against command_icon_map.json.
FC_ACTION_TO_CM = {
    # default.bar / vertical.bar buttons (TCClone/data/*.bar)
    "refresh": "cm_RereadSource",
    "briefView": "cm_SrcShort",
    "detailsView": "cm_SrcLong",
    "thumbsView": "cm_SrcThumbs",
    "separateTree": "cm_SwitchSeparateTree",
    "flatView": "cm_DirBranch",
    "invertSelection": "cm_ExchangeSelection",
    "back": "cm_GoToPreviousDir",
    "forward": "cm_GoToNextDir",
    "createArchive": "cm_PackFiles",
    "unpackArchive": "cm_UnpackFiles",
    "networkConnect": "cm_FtpConnect",
    "networkConnectNew": "cm_FtpNew",
    "find": "cm_SearchFor",
    "multiRename": "cm_MultiRenameFiles",
    "sync": "cm_FileSync",
    "copyFullNames": "cm_CopyFullNamesToClip",
    "view": "cm_List",
    "edit": "cm_Edit",
    "copy": "cm_Copy",
    "move": "cm_RenMov",
    "newFolder": "cm_MkDir",
    # Other common FC actions (menu/toolbar icon coverage):
    "up": "cm_GoToParent",
    "delete": "cm_Delete",
    "rename": "cm_RenameOnly",
    "duplicate": 62,       # TcBar: cm_CopySamepanel -> idx 62
    "settings": 34,        # TcBar pin (cm_Options has no map entry)
    "newFile": "cm_EditNewFile",
    "selectAll": "cm_SelectAll",
    "compareDirs": "cm_CompareDirs",
    "hashDialog": 61,      # TcBar pin (second row; first-match -1 trap)
    "copyPath": "cm_CopySrcPathToClip",
    "copyNames": "cm_CopyNamesToClip",
    "selectMask": "cm_SpreadSelection",
    "attributes": 33,      # TcBar pin
    "shortcut": "cm_CreateShortcut",
    "testArchive": 60,     # TcBar pin
    "compareFiles": "cm_CompareFilesByContent",
    "toggleViewer": "cm_SrcQuickView",
    "split": 68,           # TcBar pin
    "combine": 69,         # TcBar pin
    "commandPalette": 82,  # TcBar pin
    "folderSizes": 36,     # TcBar pin
}


def main() -> int:
    if not SRC_ICONS.is_dir() or not SRC_MAP.is_file():
        print(f"missing TCClone assets: {SRC_ICONS} / {SRC_MAP}", file=sys.stderr)
        return 1

    records = json.loads(SRC_MAP.read_text(encoding="utf-8"))
    by_command = {}
    for rec in records:
        name = rec.get("command")
        if isinstance(name, str):
            by_command.setdefault(name.lower(), rec)

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    qrc_entries = []
    copied = 0
    for idx in range(87):
        for size in (16, 24, 32):
            matches = sorted(SRC_ICONS.glob(f"idx{idx:03d}_id*_{size}.png"))
            if not matches:
                print(f"warning: no {size}px PNG for icon index {idx}", file=sys.stderr)
                continue
            src = matches[0]
            dst = OUT_DIR / src.name
            shutil.copyfile(src, dst)
            copied += 1
            # Paths are relative to the qrc file itself (icons/tcicons/), so
            # the runtime names stay :/tcicons/idxNNN_idMMM_NN.png.
            qrc_entries.append(f"        <file>{src.name}</file>")

    icon_map = {}
    problems = []
    for fc_id, cm_name in FC_ACTION_TO_CM.items():
        if isinstance(cm_name, int):
            icon_map[fc_id] = cm_name
            continue
        rec = by_command.get(cm_name.lower())
        if rec is None:
            problems.append(f"{fc_id}: command {cm_name} not in map")
            continue
        icon_index = rec.get("icon_index")
        if icon_index is None:
            problems.append(f"{fc_id}: {cm_name} has no icon in map")
            continue
        icon_map[fc_id] = icon_index

    OUT_QRC.write_text(
        "<RCC>\n"
        '    <qresource prefix="/tcicons">\n'
        + "\n".join(qrc_entries)
        + "\n    </qresource>\n</RCC>\n",
        encoding="utf-8",
    )
    OUT_MAP.write_text(
        json.dumps(icon_map, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    print(f"copied {copied} PNGs to {OUT_DIR}")
    print(f"mapped {len(icon_map)} FC actions -> WCMICONS indices")
    for problem in problems:
        print(f"  UNMAPPED: {problem}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
