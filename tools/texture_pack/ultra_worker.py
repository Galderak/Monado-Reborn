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
SUFFIX = ".dds.zst"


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
    tmp = path.with_suffix(".tmp")
    tmp.write_text(text)
    for attempt in range(10):
        try:
            tmp.replace(path)
            return
        except PermissionError:
            if os.name != "nt" or attempt == 9:
                raise
            time.sleep(0.02)


def run(dump, mods, names):
    if not names or not set(names) <= set(CATEGORIES):
        raise ValueError("Select at least one Ultra category")
    rom = Path(dump).resolve() / "romfs"
    if not rom.is_dir() or not (rom.parent / "exefs/main").is_file():
        raise ValueError("Select an extracted game containing romfs and exefs/main.")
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
        )
    ):
        raise ValueError("Unsafe Ultra work file")
    lock = (work / "lock").open("a")
    if os.name == "nt":
        import msvcrt

        lock.seek(0)
        msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
    else:
        import fcntl

        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    status = work / "status"
    stop = work / "stop"
    if not os.getenv("XCDE_ULTRA_BOOTSTRAP"):
        stop.unlink(missing_ok=True)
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
            publish(status, "0|" + message)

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
    skipped_all = {}

    def progress(label, count=0):
        current = done + count
        publish(status, f"{1000 * current // total}|{label}    {current} / {total}")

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
            if pc and any(
                not (mods / "upscaled-textures/textures" / (k + SUFFIX)).is_file()
                for k in todo
            ):
                raise ValueError("Generate the fitted pack before Main characters.")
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
                    OPENBLAS_NUM_THREADS="1",
                    ULTRA_ROMFS=str(rom),
                    ULTRA_MODS=str(mods),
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
                if not proc.returncode and batch_skipped.is_file() and not linked(batch_skipped):
                    reported = json.loads(batch_skipped.read_text())
                    for k, info in reported.items():
                        if k in pending and info.get("expected") == catalog[k][3]:
                            pending.remove(k)
                            skipped_all[k] = dict(info, category=name)
                batch_skipped.unlink(missing_ok=True)
                if proc.returncode or pending:
                    raise RuntimeError(f"Incomplete {name} batch. See build/ultra.log")
        for low, k in aliases.items():
            if catalog[k][0] != name:
                continue
            src, dst = out / (k + SUFFIX), out / (low + SUFFIX)
            if not src.is_file():
                if k in skipped_all:
                    continue
                raise FileNotFoundError(f"Missing Ultra texture {src}")
            if dst.exists() and dst.samefile(src):
                continue
            tmp = dst.with_suffix(".part")
            tmp.unlink(missing_ok=True)
            try:
                os.link(src, tmp)
            except OSError:
                shutil.copyfile(src, tmp)
            tmp.replace(dst)
        if folder == stage:
            stage.rename(final)
    skipped_record = work / "skipped.json"
    if skipped_all:
        publish(skipped_record, json.dumps(skipped_all, sort_keys=True))
        publish(
            status,
            f"Ultra ready. {done} textures, {reused} reused, {len(skipped_all)} skipped. See build/ultra.log.",
        )
    else:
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
        if not 1 <= mask < 1 << len(CATEGORIES):
            raise ValueError("Invalid category selection")
        os.environ["XCDE_ULTRA_BOOTSTRAP"] = "1"
        run(
            sys.argv[1],
            sys.argv[2],
            [name for i, name in enumerate(CATEGORIES) if mask & (1 << i)],
        )
    else:
        run(sys.argv[1], sys.argv[2], sys.argv[3:])
