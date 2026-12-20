"""Check the actual user download without trusting the packager's file list."""
from base64 import b64decode
from hashlib import sha256
from html.parser import HTMLParser
from io import BytesIO
import json
from pathlib import Path
from zipfile import ZipFile

STORE_ID = "bhkgliokolhokadpjdcmjedgnlpgpnke"
ORIGIN = f"chrome-extension://{STORE_ID}/"


def check_identity(manifest):
    key = sha256(b64decode(manifest["key"], validate=True)).hexdigest()[:32]
    identity = "".join(chr(97 + int(c, 16)) for c in key)
    if (manifest["manifest_version"], manifest["version"], identity) != (3, "0.2.3", STORE_ID):
        raise ValueError("Unexpected Chrome extension identity")


def check_native(data):
    """Both the Chrome registration and the executable must accept the store origin."""
    registration = json.loads((data / "app.neori.audio.json").read_bytes())
    if (registration["name"] != "app.neori.audio" or registration["type"] != "stdio"
            or registration["path"] != "neori-host.exe" or registration["allowed_origins"] != [ORIGIN]
            or ORIGIN.encode() not in (data / "neori-host.exe").read_bytes()):
        raise ValueError("Native Messaging origin mismatch")
    manifest = Path(__file__).resolve().parents[1] / "extension/manifest.json"
    if manifest.exists():
        check_identity(json.loads(manifest.read_bytes()))


class Scripts(HTMLParser):
    def __init__(self):
        super().__init__()
        self.paths = set()

    def handle_starttag(self, tag, attrs):
        if tag == "script":
            self.paths.add(dict(attrs)["src"])


def extension_files(bundle):
    with ZipFile(bundle) as outer:
        if outer.namelist().count("neori-chrome.zip") != 1:
            raise ValueError("Missing or duplicate Chrome ZIP")
        compressed = outer.read("neori-chrome.zip")
    return development_files(BytesIO(compressed))


def development_files(archive):
    with ZipFile(archive) as inner:
        files = {}
        for path in inner.namelist():
            name = path.removeprefix("extension/")
            if name == path or "/" in name or "\\" in name or name in ("", ".", "..") or name in files:
                raise ValueError(f"Invalid extension entry: {path}")
            files[name] = inner.read(path)
    manifest = json.loads(files["manifest.json"])
    check_identity(manifest)
    # Offscreen page and AudioWorklet are loaded dynamically, outside the manifest.
    pages = {manifest["options_page"], "audio.html"}
    required = {"manifest.json", manifest["background"]["service_worker"], "capture.js",
                "action.js", "status.html", "audio.js", "status.js", *pages}
    for page in pages:
        parser = Scripts()
        parser.feed(files[page].decode("utf-8"))
        required.update(parser.paths)
    for icons in (manifest["icons"], manifest["action"]["default_icon"]):
        for size, path in icons.items():
            required.add(path)
            png = files.get(path, b"")
            if png[:8] != b"\x89PNG\r\n\x1a\n" or png[16:24] != int(size).to_bytes(4, "big") * 2:
                raise ValueError(f"Missing or invalid icon: {path}")
    required.update(f"icon-{size}.png" for size in (16, 24, 32, 48, 128))
    if required != files.keys() or not all(files.values()):
        raise ValueError(f"Invalid Chrome contents: {required.symmetric_difference(files)}")
    return files


def check_store(archive, development):
    """The only allowed content change is dropping the development public key."""
    expected = json.loads(development["manifest.json"])
    del expected["key"]
    with ZipFile(archive) as z:
        if sorted(z.namelist()) != sorted(development):
            raise ValueError("Unexpected store ZIP entries")
        if json.loads(z.read("manifest.json")) != expected:
            raise ValueError("Unexpected store manifest")
        for name, data in development.items():
            if name != "manifest.json" and z.read(name) != data:
                raise ValueError(f"Store file mismatch: {name}")


if __name__ == "__main__":
    import sys
    check_native(Path(sys.argv[1]))
