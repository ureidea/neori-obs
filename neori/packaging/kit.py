"""Explicit source allowlist. Never export repository history, recordings or the official DSP."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import zipfile

from check_chrome import check_store, development_files

packaging = Path(__file__).resolve().parent
root = packaging.parents[1]
version = (root / "neori/VERSION").read_text().strip()
output = root / "release/neori" / version
ext = ["neori/extension/" + f for f in
       ("manifest.json", "action.js", "audio.html", "audio.js", "capture.js", "status.html", "status.js",
        "icon-16.png", "icon-24.png", "icon-32.png", "icon-48.png", "icon-128.png")]
public = ["neori/" + f for f in (
    "CMakeLists.txt", "VERSION", "PUBLIC-BUILD.md", "protocol/README.md", "protocol/frames.hpp",
    "reference/main.cpp", "tests/host_origin.py", "tests/obs/pending.cpp", "tests/live.cpp", "tests/protocol.cpp",
    "packaging/app.neori.audio.json", "packaging/windows.ps1", "packaging/dependencies.json",
    "packaging/installer.nsi", "packaging/setup.nsi", "packaging/legacy.nsh",
    "packaging/kit.py", "packaging/check_chrome.py", "packaging/payload.py", "packaging/weave.py", "packaging/weave-tools.sh",
    "packaging/windows-clang.cmake", "packaging/obs.def", "packaging/obs-frontend-api.def",
    "packaging/GPL-2.0.txt", "packaging/NOTICES.md",
    "live/module.cpp", "live/dock.cpp", "live/studio.hpp", "live/settings.hpp",
    "live/sources.hpp", "live/sources.cpp", "live/encoder.hpp", "live/encoder.cpp",
    "live/avc.hpp", "live/avc.cpp", "live/output.hpp", "live/output.cpp",
    "live/alignment.hpp", "live/input.hpp", "live/mix.hpp", "live/events.hpp", "live/obs.hpp",
    "live/worker.hpp", "live/program.hpp",
    "plugin/bridge.hpp", "plugin/appearance.hpp", "plugin/host.cpp", "plugin/tab.cpp",
    "plugin/tab.hpp", "plugin/timeline.hpp",
)]


def contents(include, strip=""):
    files = {}
    for item in include:
        path = root / item
        name = item.removeprefix(strip)
        if (path.resolve() != path or not path.is_file() or not path.is_relative_to(root)
                or name in files or not item.startswith(strip)):
            raise ValueError(item)
        files[name] = path.read_bytes()
    return files


def archive(filename, files):
    filename.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(filename, "w") as z:
        for name, data in sorted(files.items()):
            # Do not expose local timestamps, permissions or paths.
            entry = zipfile.ZipInfo(name)
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            z.writestr(entry, data, compress_type=zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(filename) as z:
        if sorted(z.namelist()) != sorted(files) or any(z.read(k) != v for k, v in files.items()):
            raise ValueError(f"Invalid archive: {filename.name}")
    print(sha256(filename.read_bytes()).hexdigest(), filename.name)
    return filename


def source_archive(folder=output):
    for name in public:
        if (not name.startswith("neori/") or name.startswith(("neori/engine/", "neori/extension/"))
                or Path(name).suffix not in {".md", ".txt", ".cpp", ".hpp", ".def", ".nsi", ".nsh",
                                             ".py", ".ps1", ".sh", ".cmake", ".json", ""}):
            raise ValueError(name)
    files = contents(public)
    files["README.md"] = files["neori/PUBLIC-BUILD.md"]
    files["COPYING"] = files["neori/packaging/GPL-2.0.txt"]
    return archive(folder / "neori-obs-source.zip", files)


def chrome_archives(folder=output):
    dev = archive(folder / "neori-chrome.zip", contents(ext, "neori/"))
    files = development_files(dev)
    manifest = json.loads(files["manifest.json"])
    del manifest["key"]
    store_files = dict(files)
    store_files["manifest.json"] = (json.dumps(manifest, ensure_ascii=False, indent=2) + "\n").encode()
    store = archive(folder / f"neori-chrome-store-{manifest['version']}.zip", store_files)
    check_store(store, files)
    return dev, store


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=output)
    args = parser.parse_args()
    source_archive(args.output)
    if (root / "neori/extension/manifest.json").exists():
        chrome_archives(args.output)
