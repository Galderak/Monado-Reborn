"""Stage a fresh add-on from an explicit file list. Never copy a development build tree."""

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

from ultra_index import references

ROOT = Path(__file__).resolve().parents[2]
os.chdir(ROOT)
NATIVE = Path("build/native-ultra")
TOOLS = Path("tools/texture_pack")
RELEASE = Path("build/release")


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def copy(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, dst)
    shutil.copymode(src, dst)


def runtime(dest, win):
    def ignore(folder, children):
        return [
            s
            for s in children
            if s
            in (
                "idlelib",
                "mypy.ini",
                "tkinter",
                "turtledemo",
                "__pycache__",
                "tests",
                "test",
                "site-packages",
                "bin",
            )
            or s.endswith((".pyc", ".pyo"))
        ]

    packages = Path("build/ultra-python") if win else NATIVE / "linux-wheels"
    expected = {
        "ispc_texcomp-1.0.1",
        "numpy-2.5.5",
        "opencv_python_headless-5.1.0.95",
        "pillow-13.0.0",
        "zstandard-0.26.0",
    }
    if {p.stem for p in packages.glob("*.dist-info")} != expected:
        raise ValueError(f"Unexpected runtime packages in {packages}")
    if any(p.is_symlink() for p in packages.rglob("*")):
        raise ValueError(f"Unexpected link in {packages}")
    if win:
        shutil.copytree("build/ultra-python", dest, ignore=ignore, dirs_exist_ok=True)
    else:
        py = Path((NATIVE / "python-root").read_text().strip())
        copy(py / "bin/python3.13", dest / "bin/python3.13")
        copy(py / "lib/libpython3.13.so.1.0", dest / "lib/libpython3.13.so.1.0")
        lib = dest / "lib/python3.13"
        shutil.copytree(py / "lib/python3.13", lib, ignore=ignore)
        shutil.copytree(NATIVE / "linux-wheels", lib / "site-packages", ignore=ignore)


def unpack_pin(directory, header, win, dest):
    # Consume the exact published, platform-specific helpers and their licenses.
    # No unreviewed development model directories or system libraries are copied.
    text = (Path("tools/launcher") / header).read_text()
    hashes = re.findall(r'_sha\[\] = "([0-9a-f]{64})"', text)
    sha = hashes[0 if win else -1]
    archive = directory / (sha + ".tar.gz")
    if digest(archive) != sha:
        raise ValueError(f"Incorrect digest for {archive}")
    with tarfile.open(archive) as tar:
        # The Linux archive has a duplicate glibc license symlink. The
        # canonical COPYING.LESSERv2 file is already included.
        members = [
            m
            for m in tar
            if not (
                m.issym()
                and m.name == "./licenses/glibc/COPYING.LIB"
                and m.linkname == "COPYING.LESSERv2"
            )
        ]
        if any(not (m.isfile() or m.isdir()) for m in members):
            raise ValueError(f"Unexpected link in {archive}")
        tar.extractall(dest, members=members, filter="data")


def stage(output, win, with_fitted=False, inputs=RELEASE, reuse_ultra=False):
    addon = output
    if reuse_ultra:
        unpack_pin(inputs, "ultra_release.h", win, addon)
    copy("tools/extract/nup.py", addon / TOOLS / "nup.py")
    scripts = [
        "texture_rom.py",
        "source.py",
        "ultra_encode.py",
        "ultra_worker.py",
        "ultra_index.py",
        "ultra_stream.py",
    ]
    if with_fitted:
        scripts.extend(
            [
                "generate.py",
                "pack_lock.py",
                "remove.py",
                "storage.py",
                "variants.py",
                "finish.py",
                "corrections.py",
                "hdr.py",
                "reconstruction.py",
                "verify.py",
            ]
        )
    for name in scripts:
        copy(TOOLS / name, addon / TOOLS / name)
    if with_fitted:
        with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
            src = Path(tmp)
            unpack_pin(
                inputs,
                "texture_release_windows.h" if win else "texture_release.h",
                win,
                src,
            )
            for name in ("build/texture-model", "licenses"):
                shutil.copytree(
                    src / name,
                    addon / ("licenses/fitted" if name == "licenses" else name),
                )
            copy(src / "build/reviewed_keys.txt", addon / "build/reviewed_keys.txt")
            if win:
                for name in ("libzlib1.dll", "libzstd.dll"):
                    copy(src / name, addon / "build/ultra-python" / name)
            else:
                for name in ("bin", "lib"):
                    shutil.copytree(src / name, addon / name)
    copy(TOOLS / "ULTRA.txt", addon / "ULTRA.txt")
    if not reuse_ultra:
        native_stage(addon, win)
    check_stage(output, with_fitted)


def native_stage(addon, win):
    for src, name in [
        ("LICENSE", "Monado"),
        ("NOTICE.md", "NOTICE"),
        ("third_party/imgui/LICENSE.txt", "ImGui"),
        (NATIVE / "upstream/LICENSE", "Real-ESRGAN"),
        (NATIVE / "upstream/src/ncnn/LICENSE.txt", "ncnn"),
        (NATIVE / "upstream/src/ncnn/glslang/LICENSE.txt", "glslang"),
        (NATIVE / "bc7enc/LICENSE", "bc7enc"),
        ("/usr/share/licenses/spdx/CC-BY-NC-SA-4.0.txt", "UltraSharp"),
        ("/usr/share/licenses/gcc/RUNTIME.LIBRARY.EXCEPTION", "GCC-exception"),
        ("/usr/share/licenses/spdx/GPL-3.0-only.txt", "GPL-3"),
    ]:
        copy(src, addon / "licenses" / (name + ".txt"))
    packages = Path("build/ultra-python") if win else NATIVE / "linux-wheels"
    expected = {
        "ispc_texcomp-1.0.1",
        "numpy-2.5.5",
        "opencv_python_headless-5.1.0.95",
        "pillow-13.0.0",
        "zstandard-0.26.0",
    }
    if {p.stem for p in packages.glob("*.dist-info")} != expected:
        raise ValueError(f"Unexpected runtime packages in {packages}")
    if any(p.is_symlink() for p in packages.rglob("*")):
        raise ValueError(f"Unexpected link in {packages}")
    if win:
        shutil.copytree(
            "/usr/share/licenses/mingw-w64-winpthreads", addon / "licenses/mingw"
        )
        copy(
            "/usr/share/licenses/spdx/Zlib.txt"
            if Path("/usr/share/licenses/spdx/Zlib.txt").exists()
            else "/usr/share/licenses/zlib-ng/LICENSE.md",
            addon / "licenses/zlib.txt",
        )
    for name in (
        ["ultra-vulkan.exe", "ultra-bc7.dll"]
        if win
        else ["ultra-vulkan", "ultra-bc7.so"]
    ):
        copy(NATIVE / name, addon / NATIVE / name)
    codec = "texture_codec.dll" if win else "build/linux/texture_codec.so"
    copy(codec, addon / codec)
    for suffix, expected in [
        ("bin", "fb3e279d40d4cddb44db4e684d59e68d0aa39852c8cc14dc3f23ccc7e6eee9c1"),
        ("param", "0136ca83686809a8f17f7111f11b951e8db93610e24b7f4137c9ffe4dbc4a806"),
    ]:
        model = Path("build/expansion/models/ultrasharp-4x." + suffix)
        if digest(model) != expected:
            raise ValueError(f"Unexpected model {model}")
        copy(model, addon / model)
    checks = references(*json.loads(Path("build/area/catalog.json").read_text()))
    if tuple(map(len, checks)) != (6092, 4444):
        raise ValueError("Incomplete release reference set")
    versions = addon / "build/area/versions.json"
    versions.parent.mkdir(parents=True)
    versions.write_text(json.dumps(checks, sort_keys=True))
    runtime(addon / "build/ultra-python", win)


def check_stage(output, with_fitted):
    subprocess.run(
        [sys.executable, "tools/package/package_guard.py", output], check=True
    )
    for f in output.rglob("*"):
        if (
            with_fitted
            and f == output / "build/texture-model/pack.json"
            and not f.is_symlink()
        ):
            continue
        if f.is_symlink() or f.name.lower().endswith(
            (
                ".dds",
                ".zst",
                ".sav",
                ".wismt",
                ".wismda",
                ".wismhd",
                ".bmp",
                ".png",
                ".jpg",
                ".wimdo",
                ".bfnt",
                ".log",
                ".ini",
                "catalog.json",
                "pack.json",
            )
        ):
            raise ValueError(f"Unexpected content {f}")


def package(platform, with_fitted=False, inputs=RELEASE, reuse_ultra=False):
    RELEASE.mkdir(parents=True, exist_ok=True)
    archive = RELEASE / f"monado-ultra-{platform}-x86_64.tar.gz"
    with tempfile.TemporaryDirectory(dir=RELEASE) as tmp:
        root = Path(tmp) / "stage"
        stage(root, platform == "windows", with_fitted, inputs, reuse_ultra)
        candidate = Path(tmp) / archive.name
        subprocess.run(
            [
                "tar",
                "--sort=name",
                "--mtime=@0",
                "--owner=0",
                "--group=0",
                "--numeric-owner",
                "-czf",
                candidate,
                "-C",
                root,
                ".",
            ],
            check=True,
        )
        with tarfile.open(candidate) as tar:
            for member in tar:
                if not (member.isfile() or member.isdir()):
                    raise ValueError(member.name)
        candidate.replace(archive)
        checksum = digest(archive)
        archive.with_suffix(".gz.sha256").write_text(f"{checksum}  {archive.name}\n")
        print(archive, archive.stat().st_size)
        return archive.name, checksum, archive.stat().st_size


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tag", help="Worker release tag, e.g. monado-ultra-v2")
    parser.add_argument(
        "--with-fitted",
        action="store_true",
        help="Bundle Fitted model and scripts so one archive serves both packs",
    )
    parser.add_argument(
        "--inputs",
        type=Path,
        default=RELEASE,
        help="Directory of pinned <sha256>.tar.gz workers",
    )
    parser.add_argument(
        "--reuse-ultra",
        action="store_true",
        help="Reuse pinned Ultra native runtime and version checks",
    )
    parser.add_argument(
        "--header", type=Path, default=Path("tools/launcher/ultra_release.h")
    )
    args = parser.parse_args()
    tag = args.tag
    if not re.fullmatch(r"monado-ultra-v[0-9]+", tag):
        raise SystemExit("Pass a new worker release tag, e.g. monado-ultra-v1")
    lines = [
        "// Generated by package_ultra.py. Publish these assets before enabling Ultra.",
    ]
    if args.with_fitted:
        lines.append("#define MONADO_ULTRA_UNIFIED 1")
    lines.append("#ifdef _WIN32")
    for platform in ["windows", "linux"]:
        name, checksum, size = package(
            platform,
            with_fitted=args.with_fitted,
            inputs=args.inputs,
            reuse_ultra=args.reuse_ultra,
        )
        url = f"https://github.com/Ivanprestef2/Monado-Reborn/releases/download/{tag}/{name}"
        lines.extend(
            [
                f'static constexpr char ultra_url[] = "{url}";',
                f'static constexpr char ultra_sha[] = "{checksum}";',
                f'static constexpr char ultra_bytes[] = "{size}";',
                "#else" if platform == "windows" else "#endif",
            ]
        )
    args.header.write_text("\n".join(lines) + "\n")
