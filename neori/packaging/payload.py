"""Produce NSIS install/rollback/uninstall steps from the same closed file list."""
from pathlib import Path, PureWindowsPath
import re
import sys

plugin = ("bin/64bit/neori.dll", "data/neori-host.exe", "data/neori-reference.exe",
          "data/app.neori.audio.json", "data/GPL-2.0.txt", "data/NOTICES.md")


def payload(work, name):
    folder = work / name
    if name == "engine":
        items = ["node.exe", "Node-LICENSE.txt", "neori-engine.exe",
                 *(Path(__file__).with_name("runtime.txt").read_text().splitlines())]
    elif name == "neori":
        items = list(plugin)
    else:
        raise ValueError(name)
    found = {p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.is_file()}
    if found != set(items) or len(set(items)) != len(items):
        raise ValueError(f"Unexpected payload: {found ^ set(items)}")
    dirs = set()
    lines = ["!macro Files action"]
    for item in [*items, "uninstall.exe"]:
        if not re.fullmatch(r"[a-zA-Z0-9_./-]+", item) or ".." in item or item.startswith("/"):
            raise ValueError(item)
        path = PureWindowsPath(item)
        dirs.update(str(d) for d in path.parents if str(d) != ".")
        lines.append(f'  !insertmacro ${{action}} "{path}"')
    lines += ["!macroend", "!macro Directories action"]
    for d in sorted(dirs, key=lambda d: (-len(d), d)):
        lines.append(f'  !insertmacro ${{action}} "{d}"')
    lines.append("!macroend")
    (work / f"{name}.nsh").write_text("\n".join(lines) + "\n", encoding="utf8")
    return items


if __name__ == "__main__":
    payload(Path(sys.argv[1]), sys.argv[2])
