"""Offline Ultra worker for the launcher. Run from the installation root."""

import hashlib
import json
import os
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

AREA = Path("build/area")
CATEGORIES = ("characters", "world", "npcs", "enemies", "props", "weapons")
COMPONENTS = CATEGORIES + ("interface", "materials")
PREFIX = "zzzzzzz-ultra-"
SUFFIX = ".dds.zst"


def component(row):
    if row["item"][0].startswith("chr/pc/"):
        return "materials" if row["data"] else "pc"
    return "interface"


LANGUAGES = ("gb", "sp", "fr", "ge", "it", "jp", "kr", "cn", "tw", "all")


def interface_matches(row, language):
    """Filter localized artwork while retaining shared keys and fallback fonts."""
    if language not in LANGUAGES:
        raise ValueError("Invalid interface language")
    if language == "all":
        return True
    path = Path(row["item"][0])
    if path.parent.name.startswith("tutorial_"):
        # Identical artwork across locales has one recipe under the first
        # directory. Repeated adjacent entries can be local to a single file.
        entries = row["entries"]
        shared = max(entries) - min(entries) + 1 > len(entries)
        return shared or path.parent.name == "tutorial_" + language
    if path.parent.name == "font":
        suffix = path.stem.rsplit("_", 1)[-1]
        return suffix not in LANGUAGES or suffix == language
    if path.stem.startswith(("mnu001_cont04_", "titlelogo_aoc_")):
        region = "en" if language in ("gb", "sp", "fr", "ge", "it") else language
        return path.stem.rsplit("_", 1)[-1] == region
    if path.stem.startswith("mnu046_img02_"):
        # Two keys shared by CN/JP/TW and English/Korean respectively.
        return path.stem.endswith("_cn" if language in ("cn", "jp", "tw") else "_eg")
    return True


class Progress:
    def __init__(self, path, steps):
        self.path, self.steps = path, steps
        self.step = self.last = 0
        self.start = time.monotonic()

    def report(self, label, units=0):
        self.last = max(self.last, min(999, (1000 * self.step + units) // self.steps))
        elapsed = time.monotonic() - self.start
        eta = ""
        if self.last and elapsed >= 5:
            seconds = round(elapsed * (1000 - self.last) / self.last)
            eta = f"  ·  ~{seconds // 60}m {seconds % 60:02d}s left"
        publish(self.path, f"{self.last}|{label}{eta}")


def uninstall(mods, work, status):
    # Only remove files recorded by this worker. Preserve user additions.
    folders = [mods / (PREFIX + n) for n in COMPONENTS] + [work / "fitted-pc"]
    for folder in folders:
        inventory = folder / ".ultra-files"
        if linked(folder) or linked(inventory) or not inventory.is_file():
            continue
        paths = [folder / ".ultra-ready"]
        for rel in json.loads(inventory.read_text()):
            f = folder / rel
            if (
                not rel
                or Path(rel).is_absolute()
                or ".." in Path(rel).parts
                or f.resolve() == folder
                or folder not in f.resolve().parents
                or linked(f)
                or any(linked(d) for d in f.parents if d != folder)
            ):
                raise ValueError("Unsafe generated file")
            paths.append(f)
        for f in paths:
            f.unlink(missing_ok=True)
        inventory.unlink()
        for d in sorted(
            {p for f in paths for p in f.parents if folder in p.parents} | {folder},
            reverse=True,
        ):
            try:
                d.rmdir()
            except OSError:
                pass
    for name in ("resume", "retry", "skipped.json"):
        (work / name).unlink(missing_ok=True)
    publish(status, "Ultra uninstalled. Other files and legacy packs were preserved.")


def remember(folder, files):
    inventory = folder / ".ultra-files"
    if linked(inventory) or linked(inventory.with_suffix(".tmp")):
        raise ValueError("Unsafe component inventory")
    publish(inventory, json.dumps(sorted(files)))


def has_fitted():
    return Path("build/texture-model/pack.json").is_file()


def run_fitted(dump, mods, status, stop, only, dest):
    if not has_fitted():
        raise ValueError(
            "This worker does not include Fitted textures. Update the worker or clear UI, fonts & materials."
        )
    cmd = [
        sys.executable,
        *(["-E", "-s", "-B"] if Path("ULTRA.txt").is_file() else []),
        str(Path(__file__).with_name("generate.py")),
        str(dump),
        "--mods",
        str(mods),
    ]
    stage = dest.parent / ("." + dest.name + "-staging")
    fitted_status = stage / ".status"
    if linked(dest) or linked(stage):
        raise ValueError("Unsafe component directory")
    cmd += ["--only", only, "--dest", str(dest)]
    if only == "interface":
        cmd += ["--language", os.getenv("XCDE_ULTRA_LANGUAGE", "all")]
    label = "Preparing main characters" if only == "pc" else "Building " + only
    status.report(label)
    env = dict(os.environ)
    bin_dir = Path("bin").resolve()
    if bin_dir.is_dir():
        env["PATH"] = str(bin_dir) + os.pathsep + env.get("PATH", "")
    proc = subprocess.Popen(cmd, env=env, start_new_session=os.name != "nt")
    try:
        while proc.poll() is None:
            if stop.exists():
                for folder in (stage, dest):
                    if (
                        folder.is_dir()
                        and not linked(folder)
                        and not linked(folder / ".stop")
                    ):
                        (folder / ".stop").touch()
                time.sleep(0.2)
                continue
            if dest.is_dir():
                fitted_status = dest / ".status"
            if fitted_status.is_file() and not linked(fitted_status):
                msg = fitted_status.read_text(errors="replace").strip()
                if msg:
                    units, _, detail = msg.partition("|")
                    if units.isdecimal():
                        status.report(
                            label + "  " + detail.split("About ")[0], int(units)
                        )
            time.sleep(0.4)
    finally:
        if proc.poll() is None:
            if os.name == "nt":
                kill = Path(os.environ["SystemRoot"]) / "System32/taskkill.exe"
                subprocess.run([kill, "/T", "/F", "/PID", str(proc.pid)], check=False)
            else:
                os.killpg(proc.pid, signal.SIGTERM)
            proc.wait()
    if stop.exists():
        publish(status.path, "Paused. Completed files saved.")
        return False
    if proc.returncode:
        raise RuntimeError(f"Fitted generation failed ({only}). See build/ultra.log")
    return True


def infer(recipe_file):
    import ultra_stream

    recipes = json.loads(Path(recipe_file).read_text())
    category = next(iter(recipes.values()))[0]
    tile = 200 if category == "pc" else 288 if category in ("world", "detail") else 256
    ultra_stream.stream(set(recipes), recipes, tile)


def linked(path):
    return path.is_symlink() or (os.name == "nt" and path.is_junction())


def matches(path, digest):
    if not path.is_file() or path.is_symlink():
        return False
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest() == digest


def publish(path, text):
    publish_bytes(path, text.encode("utf-8"))


def publish_bytes(path, content):
    import tempfile

    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as handle:
        handle.write(content)
        tmp = Path(handle.name)
    for attempt in range(10):
        try:
            tmp.replace(path)
            return
        except PermissionError:
            if os.name != "nt" or attempt == 9:
                raise
            time.sleep(0.02)


def run(dump, mods, names, remove=False):
    if (not names and not remove) or not set(names) <= set(COMPONENTS):
        raise ValueError("Select at least one Ultra category")
    from texture_rom import romfs

    dump = Path(dump).resolve()
    rom = None if remove else romfs(dump)
    if not remove and dump.is_dir() and not (dump / "exefs/main").is_file():
        raise ValueError("Missing exefs/main")
    mods = Path(mods).resolve()
    work = mods / ".ultra-work"
    if linked(work):
        raise ValueError("Unsafe Ultra work directory")
    work.mkdir(parents=True, exist_ok=True)
    if any(
        linked(work / name)
        for name in (
            "lock",
            "status.tmp",
            "batch.json",
            "outputs",
            "catalog.json",
            "catalog.tmp",
            "skipped.json",
            "skipped.tmp",
            "batch-skipped.json",
            "batch-skipped.tmp",
            "resume",
            "resume.tmp",
            "retry",
            "retry.tmp",
            "status",
            "fitted-pc",
            ".fitted-pc-staging",
        )
    ):
        raise ValueError("Unsafe Ultra work file")
    with (work / "lock").open("a") as lock:
        if os.name == "nt":
            import msvcrt

            lock.seek(0)
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl

            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        _run(dump, mods, names, remove, work, rom)


def mark_ready(folder, name, dump):
    # The launcher checks this small receipt on Play. Repair verifies every file.
    version = os.getenv("XCDE_ULTRA_VERSION", "local")
    language = os.getenv("XCDE_ULTRA_LANGUAGE", "all") if name == "interface" else "-"
    publish(folder / ".ultra-ready", f"{version} {language}")


def _run(dump, mods, names, remove, work, rom):
    status = work / "status"
    stop = work / "stop"
    if not os.getenv("XCDE_ULTRA_BOOTSTRAP"):
        stop.unlink(missing_ok=True)
    if remove:
        return uninstall(mods, work, status)
    mask = sum(1 << COMPONENTS.index(n) for n in names)
    publish(work / "resume", str(mask))
    parts = [n for n in ("interface", "materials") if n in names]
    names = [n for n in names if n in CATEGORIES]
    meter = Progress(
        status,
        len(parts) + int(bool(names)) + int("characters" in names and has_fitted()),
    )
    for part in parts:
        dest = mods / (PREFIX + part)
        if not run_fitted(dump, mods, meter, stop, only=part, dest=dest):
            return
        mark_ready(dest, part, dump)
        meter.step += 1
    if not names:
        (work / "resume").unlink()
        publish(
            status, "Ultra ready. " + " and ".join(parts).capitalize() + " verified."
        )
        return
    if "characters" in names and has_fitted():
        base = work / "fitted-pc"
        if not run_fitted(dump, mods, meter, stop, only="pc", dest=base):
            return
        meter.step += 1
    catalog_file = (
        work / "catalog.json"
        if os.getenv("XCDE_ULTRA_BOOTSTRAP")
        else AREA / "catalog.json"
    )
    os.environ["XCDE_ULTRA_CATALOG"] = str(catalog_file)
    if Path("ULTRA.txt").is_file():
        from ultra_index import discover, references

        checks = json.loads((AREA / "versions.json").read_text())

        def scanning(message):
            if stop.exists():
                publish(status, "Stopped during indexing.")
                raise SystemExit(0)
            meter.report(message)

        cached = None
        if catalog_file.is_file():
            cached = json.loads(catalog_file.read_text())
            if references(*cached) != checks:
                cached = None
        if cached is None:
            cached = discover(rom, checks, scanning)
            publish(catalog_file, json.dumps(cached))
        catalog, aliases = cached
    else:
        catalog, aliases = json.loads(catalog_file.read_text())
    total = sum(v[0] in names for v in catalog.values())
    done = reused = 0
    skipped_record = work / "skipped.json"
    skipped_all = (
        json.loads(skipped_record.read_text()) if skipped_record.is_file() else {}
    )
    prior_skips = set(skipped_all)
    skipped_all = {k: v for k, v in skipped_all.items() if v["category"] not in names}
    rejected = 0

    def progress(label, count=0):
        current = done + count + rejected
        meter.report(f"{label}    {current} / {total}", 1000 * current // max(1, total))

    def stopping():
        if stop.exists():
            publish(status, "Stopped. Completed files saved. Generate again to resume.")
            return True
        return False

    for name in names:
        final = mods / ("zzzzzzz-ultra-" + name)
        stage = work / name
        folder = final if final.exists() else stage
        marker = folder / ".ultra-v1"
        if (
            linked(folder)
            or linked(marker)
            or (folder.exists() and not marker.is_file())
        ):
            raise ValueError(f"Unrecognized Ultra folder {folder}")
        folder.mkdir(exist_ok=True)
        marker.touch()
        out = folder / "textures"
        if linked(out):
            raise ValueError(f"Unexpected symlink {out}")
        out.mkdir(exist_ok=True)
        keys = [k for k, v in catalog.items() if v[0] == name]
        missing = []
        for i, k in enumerate(keys):
            if i % 16 == 0:
                if stopping():
                    return
                progress("Checking " + name)
            digest = catalog[k][3]
            dst = out / (k + SUFFIX)
            if not matches(dst, digest):
                missing.append(k)
                continue
            done += 1
            reused += 1

        # Keep incompatible recipes separate. The original tile boundary affects the result.
        for pc in (True, False):
            todo = [k for k in missing if (catalog[k][2][0] == "pc") == pc]
            if pc and todo:
                fitted_dir = (
                    work / "fitted-pc" if has_fitted() else mods / "upscaled-textures"
                )
                if any(
                    not (fitted_dir / "textures" / (k + SUFFIX)).is_file() for k in todo
                ):
                    raise ValueError(
                        "Missing character base. Generate the fitted pack before Main characters."
                    )
            while todo:
                if stopping():
                    return
                batch = {}
                pixels = 0
                while todo and pixels < 48_000_000 and len(batch) < 512:
                    k = todo.pop()
                    recipe = catalog[k][2]
                    w, h = recipe[2][3:5]
                    pixels += (w + 24) * (h + 24)
                    batch[k] = recipe
                scratch = work / "outputs"
                scratch.mkdir(exist_ok=True)
                # RGB input and 4x RGB output can coexist until compression catches up.
                if shutil.disk_usage("build").free < pixels * 52 + (256 << 20):
                    raise OSError(
                        "Insufficient temporary disk space. Free at least 3 GiB and resume."
                    )
                for k in batch:
                    (scratch / (k + SUFFIX)).unlink(missing_ok=True)
                spec = work / "batch.json"
                spec.write_text(json.dumps(batch))
                batch_skipped = work / "batch-skipped.json"
                batch_skipped.unlink(missing_ok=True)
                env = dict(
                    os.environ,
                    XCDE_AREA_OUTPUT=str(scratch),
                    XCDE_ULTRA_SKIPPED=str(batch_skipped),
                    XCDE_ULTRA_VERIFIED=str(
                        done or int(bool(prior_skips.intersection(batch)))
                    ),
                    OPENBLAS_NUM_THREADS="1",
                    ULTRA_DUMP=str(dump),
                    ULTRA_ROMFS=str(dump / "romfs"),
                    ULTRA_MODS=str(mods),
                    **({"ULTRA_FITTED_DIR": str(fitted_dir)} if pc else {}),
                )
                proc = subprocess.Popen(
                    [
                        sys.executable,
                        *(["-E", "-s", "-B"] if (Path("ULTRA.txt")).is_file() else []),
                        __file__,
                        "--infer",
                        str(spec),
                    ],
                    env=env,
                    start_new_session=os.name != "nt",
                )
                pending = set(batch)
                try:
                    while True:
                        ended = proc.poll() is not None
                        for k in list(pending):
                            f = scratch / (k + SUFFIX)
                            if f.is_file():
                                if not matches(f, catalog[k][3]):
                                    raise ValueError(
                                        f"Ultra quality check failed for {k}"
                                    )
                                f.replace(out / f.name)
                                pending.remove(k)
                                done += 1
                        progress("Generating " + name)
                        if stopping():
                            return
                        if ended:
                            break
                        time.sleep(0.4)
                finally:
                    if proc.poll() is None:
                        if os.name == "nt":
                            kill = (
                                Path(os.environ["SystemRoot"]) / "System32/taskkill.exe"
                            )
                            subprocess.run(
                                [kill, "/T", "/F", "/PID", str(proc.pid)], check=False
                            )
                        else:
                            os.killpg(proc.pid, signal.SIGTERM)
                        proc.wait()
                if (
                    not proc.returncode
                    and batch_skipped.is_file()
                    and not linked(batch_skipped)
                ):
                    reported = json.loads(batch_skipped.read_text())
                    for k, info in reported.items():
                        if k in pending and info.get("expected") == catalog[k][3]:
                            pending.remove(k)
                            skipped_all[k] = dict(info, category=name)
                            rejected += 1
                            (out / (k + SUFFIX)).unlink(missing_ok=True)
                batch_skipped.unlink(missing_ok=True)
                if proc.returncode or pending:
                    raise RuntimeError(f"Incomplete {name} batch. See build/ultra.log")
        for low, k in aliases.items():
            if catalog[k][0] != name:
                continue
            src, dst = out / (k + SUFFIX), out / (low + SUFFIX)
            if not src.is_file():
                if k in skipped_all:
                    dst.unlink(missing_ok=True)
                    continue
                raise FileNotFoundError(f"Missing Ultra texture {src}")
            if not linked(dst) and dst.exists() and dst.samefile(src):
                continue
            tmp = dst.with_suffix(".part")
            tmp.unlink(missing_ok=True)
            try:
                os.link(src, tmp)
            except OSError:
                shutil.copyfile(src, tmp)
            tmp.replace(dst)
        files = {".ultra-v1"} | {"textures/" + k + SUFFIX for k in keys}
        files.update(
            "textures/" + lo + SUFFIX
            for lo, k in aliases.items()
            if catalog[k][0] == name
        )
        if name == "characters" and has_fitted():
            overrides = work / "fitted-pc" / "romfs"
            for src in overrides.rglob("*"):
                if src.is_file():
                    rel = src.relative_to(overrides.parent)
                    target = folder / rel
                    if folder not in target.resolve().parents or linked(target):
                        raise ValueError("Unsafe character override")
                    target.parent.mkdir(parents=True, exist_ok=True)
                    publish_bytes(target, src.read_bytes())
                    files.add(rel.as_posix())
        remember(folder, files)
        if folder == stage:
            stage.rename(final)
        mark_ready(final, name, dump)
    (work / "resume").unlink()
    if parts:
        done += sum(
            json.loads((mods / (PREFIX + n) / "summary.json").read_text())["files"]
            for n in parts
        )
    if skipped_all:
        publish(
            work / "retry",
            str(
                sum(
                    1 << COMPONENTS.index(n)
                    for n in {v["category"] for v in skipped_all.values()}
                )
            ),
        )
        publish(skipped_record, json.dumps(skipped_all, sort_keys=True))
        publish(
            status,
            f"Ultra ready. {done} textures, {reused} reused, {len(skipped_all)} skipped. See build/ultra.log.",
        )
    else:
        (work / "retry").unlink(missing_ok=True)
        skipped_record.unlink(missing_ok=True)
        publish(
            status,
            f"Ultra ready. {done} textures, {reused} reused. Changes apply on next launch.",
        )


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[2]
    if (root / "ULTRA.txt").is_file():
        if sys.argv[1] != "--infer":
            sys.argv[1:3] = [str(Path(p).resolve()) for p in sys.argv[1:3]]
        os.chdir(root)
    if sys.argv[1] == "--infer":
        infer(sys.argv[2])
    elif sys.argv[3] == "--mask":
        mask = int(sys.argv[4])
        if not 1 <= mask <= 256:
            raise ValueError("Invalid category selection")
        os.environ["XCDE_ULTRA_BOOTSTRAP"] = "1"
        run(
            sys.argv[1],
            sys.argv[2],
            [name for i, name in enumerate(COMPONENTS) if mask & (1 << i)],
            remove=mask == 256,
        )
    else:
        run(sys.argv[1], sys.argv[2], sys.argv[3:])
