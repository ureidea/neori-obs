"""Build and check the Windows installer on Weave (Ubuntu 24.04 x86-64)."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
import zipfile

from check_chrome import check_native, check_store, extension_files
from kit import chrome_archives, output, packaging, root, source_archive, version
from payload import payload

cache = Path(os.environ.get("NEORI_BUILD_CACHE", root / "release/neori-cross")).resolve()
deps = json.loads((packaging / "dependencies.json").read_text())
crt, sdk = "14.44.17.14", "10.0.26100"
obs_dlls = ("obs.dll", "obs-frontend-api.dll", "Qt6Core.dll", "Qt6Gui.dll",
            "Qt6Widgets.dll", "Qt6Network.dll")


def run(*args, **options):
    return subprocess.run(args, check=True, **options)


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def fetch(name):
    dep = deps[name]
    url = dep["url"]
    file = cache / "archives" / url.split("/")[-1]
    if not file.is_file():
        file.parent.mkdir(parents=True, exist_ok=True)
        part = file.with_suffix(".download")
        run("curl", "--fail", "--location", "--retry", "2", "-o", part, url)
        if digest(part) != dep["sha256"]:
            raise ValueError(f"Download SHA-256 mismatch: {url}")
        part.replace(file)
    elif digest(file) != dep["sha256"]:
        raise ValueError(f"Invalid cached archive: {file}")
    return file


def tools(work):
    local = cache / "tools"
    if not local.exists():
        run("bash", packaging / "weave-tools.sh", work / "tools")
        (work / "tools").rename(local)
    usr = local / "usr"
    os.environ["PATH"] = os.pathsep.join([str(usr / d) for d in
        ("lib/llvm-20/bin", "lib/7zip", "bin")] + [os.environ["PATH"]])
    os.environ["LD_LIBRARY_PATH"] = str(usr / "lib/x86_64-linux-gnu")
    os.environ["NSISDIR"] = str(usr / "share/nsis")
    # No implicit licence acceptance. xwin prompts on initial SDK installation.
    msvc = cache / f"msvc-{crt}-{sdk}"
    if not msvc.exists():
        run("tar", "-xzf", fetch("xwin"), "-C", work, "--strip-components=1")
        run(work / "xwin", "--arch", "x86_64", "--cache-dir", cache / "downloads",
            "--manifest-version", "17", "--crt-version", crt, "--sdk-version", sdk,
            "--http-retry", "2", "-t", "150s", "splat", "--output", work / "msvc")
        (work / "msvc").rename(msvc)
    os.environ["NEORI_MSVC"] = str(msvc)


def build(work):
    src = fetch("obs")
    base = src.name.removesuffix(".tar.gz").lower()
    run("tar", "-xzf", src, "-C", work, *(f"{base}/{p}" for p in
        ("libobs", "frontend/api", "deps/w32-pthreads")))
    qt = work / "qt"
    with zipfile.ZipFile(fetch("qt")) as z:
        for path in z.namelist():
            if path.startswith(("include/", "mkspecs/win32-msvc/")) or re.fullmatch(
                    r"lib/Qt6(Core|Gui|Widgets|Network)\.lib", path):
                z.extract(path, qt)
    build_dir = work / "build"
    run("cmake", "-S", root / "neori", "-B", build_dir, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release", f"-DOBS_SRC={work / base}", f"-DOBS_QT={qt}",
        f"-DCMAKE_TOOLCHAIN_FILE={packaging / 'windows-clang.cmake'}")
    run("cmake", "--build", build_dir, "--parallel", "4")
    run("cmake", "--install", build_dir, "--prefix", work / "neori")


def pe(path, option):
    info = subprocess.check_output(["llvm-readobj", option, path], text=True)
    if "Format: COFF-x86-64" not in info:
        raise ValueError(f"Not Windows x64: {path}")
    return info


def exports(path):
    return set(re.findall(r"^  Name: (.+)$", pe(path, "--coff-exports"), re.M))


def check_binaries(work, dll, host):
    for binary in (dll, host):
        data = binary.read_bytes()
        if any(str(root).encode(enc) in data for enc in ("utf-8", "utf-16-le")):
            raise ValueError(f"Local build path embedded in {binary.name}")
    required = {"obs_module_load", "obs_module_unload", "obs_module_ver", "obs_module_set_pointer"}
    if not required <= exports(dll):
        raise ValueError("Missing OBS module exports")
    if re.findall(r"^  Name: (.+)$", pe(host, "--coff-imports"), re.M) != ["KERNEL32.dll"]:
        raise ValueError("Unexpected native host dependency")
    imports = pe(dll, "--coff-imports")
    with zipfile.ZipFile(fetch("windows")) as z:
        for name in obs_dlls:
            path = Path(z.extract(f"bin/64bit/{name}", work))
            block = imports.partition("  Name: " + name + "\n")[2].split("}", 1)[0]
            used = set(re.findall(r"^  Symbol: (.+) \(\d+\)$", block, re.M))
            missing = used - exports(path)
            path.unlink()
            if not used or missing:
                raise ValueError(f"{name} import mismatch: {sorted(missing)}")
            print(f"{name}: {len(used)} symbols verified")


def stage_engine(work):
    target = work / "engine"
    build_dir = work / "engine-build"
    run("cmake", "-S", root / "neori/engine", "-B", build_dir, "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_TOOLCHAIN_FILE={packaging / 'windows-clang.cmake'}")
    run("cmake", "--build", build_dir)
    run("cmake", "--install", build_dir, "--prefix", target)
    imports = pe(target / "neori-engine.exe", "--coff-imports")
    if re.findall(r"^  Name: (.+)$", imports, re.M) != ["KERNEL32.dll"]:
        raise ValueError("Unexpected engine launcher dependencies")
    node = fetch("node")
    with zipfile.ZipFile(node) as z:
        for src, dest in (("node.exe", "node.exe"), ("LICENSE", "Node-LICENSE.txt")):
            with z.open(node.stem + "/" + src) as f, (target / dest).open("wb") as sink:
                shutil.copyfileobj(f, sink)
    for item in (packaging / "runtime.txt").read_text().splitlines():
        dest = target / item
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(root / item, dest)
    # Stage has no Qt, OBS, plugin data or repository-relative fallback paths.
    cli = ["node", "--no-addons", "neori/engine/cli.mjs"]
    if json.loads(subprocess.check_output([*cli, "describe"], cwd=target))["version"] != version:
        raise ValueError("Engine version mismatch")
    import struct
    packets = b"".join(struct.pack("<8I", i, 1, 1, 1, 7 | (35 << 8), 100, 100, 100)
                       + bytes(2880) for i in range(204))
    data = subprocess.check_output([*cli, "stream", "--protocol", "1"], cwd=target,
                                   input=packets, timeout=15)
    header, _, replies = data.partition(b"\n")
    if header != b"NEORI-PCM 1 48000 240 48000 2912 3860" or len(replies) != 3860 * 5:
        raise ValueError("Bad engine handshake or latency")
    for i in range(5):
        frame = replies[i * 3860:(i + 1) * 3860]
        if struct.unpack_from("<4I", frame) != (i, 1, 1, 1) or any(frame[20:]):
            raise ValueError("Unexpected reply")


def stage_plugin(work):
    build(work)
    data = work / "neori/data"
    host = data / "neori-host.exe"
    check_binaries(work, work / "neori/bin/64bit/neori.dll", host)
    pe(data / "neori-reference.exe", "--coff-imports")
    for item in ("app.neori.audio.json", "GPL-2.0.txt", "NOTICES.md"):
        shutil.copyfile(packaging / item, data / item)
    check_native(data)


def installer(work, name):
    if name == "setup":
        script, result = "setup.nsi", "neori-setup.exe"
        expected = {f"neori-{k}-setup.exe": work / f"neori-{k}-setup.exe" for k in ("plugin", "engine")}
    else:
        script = "installer.nsi"
        result = "neori-engine-setup.exe" if name == "engine" else "neori-plugin-setup.exe"
        expected = {k: work / name / k for k in payload(work, name)}
    run("makensis", "-V2", f"-DROOT={work}", f"-DNEORI_VERSION={version}",
        f"-DCOMPONENT={name}", packaging / script)
    exe = work / result
    with TemporaryDirectory(dir=work) as folder:
        unpacked = Path(folder)
        run(cache / "tools/usr/lib/7zip/7z", "x", "-tNsis", "-y", f"-o{unpacked}", exe,
            stdout=subprocess.DEVNULL)
        for rel, path in expected.items():
            actual = unpacked / (rel + ".neori-new") if name != "setup" else unpacked / "$PLUGINSDIR" / rel
            if not actual.is_file() or digest(path) != digest(actual):
                raise ValueError(f"Installer payload mismatch: {rel} in {list(unpacked.iterdir())}")
    print(result, len(expected), "files checked")
    shutil.copyfile(exe, output / result)
    return output / result


def package(work, component):
    tools(work)
    output.mkdir(parents=True, exist_ok=True)
    files = []
    if component != "plugin":
        stage_engine(work)
        files.append(installer(work, "engine"))
    if component != "engine":
        stage_plugin(work)
        files.extend([installer(work, "neori"), source_archive()])
    if component == "all":
        setup = installer(work, "setup")
        dev, store = chrome_archives()
        files.extend([setup, dev, store])
        docs = [root / "neori" / name for name in
                ("README.md", "VERIFICATION.md", "WINDOWS-TEST.md", "tests/check.html",
                 "tests/carriers.py", "tests/inspect-nvenc.py", "tests/packet_times.py")]
        for doc in docs:
            shutil.copyfile(doc, output / doc.name)
        release_files = [setup, *docs, output / "neori-chrome.zip", output / "neori-obs-source.zip"]
        manifest = output / "SHA256SUMS.txt"
        manifest.write_text("".join(f"{digest(f)}  {f.name}\n" for f in release_files))
        bundle = output / f"neori-{version}-windows-x64.zip"
        with zipfile.ZipFile(bundle, "w", zipfile.ZIP_DEFLATED) as z:
            for f in [*release_files, manifest]:
                z.write(f, f.name)
        check_store(store, extension_files(bundle))
        bundle_sha = bundle.with_suffix(".zip.sha256")
        bundle_sha.write_text(f"{digest(bundle)}  {bundle.name}\n")
        files.append(bundle)
    sums = "".join(f"{digest(f)}  {f.name}\n" for f in files)
    (output / f"SHA256SUMS-{component}.txt").write_text(sums)
    print(sums)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--component", choices=["engine", "plugin", "all"],
                        default="all" if (root / "neori/engine/cli.mjs").is_file() else "plugin")
    args = parser.parse_args()
    cache.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=cache) as tmp:
        package(Path(tmp), args.component)
