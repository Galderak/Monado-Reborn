"""One UltraSharp process per area. Dispatch finished images to the existing Ultra encoder."""

import concurrent.futures as cf
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

if os.name != "nt" and Path("build/fusion/lib").is_dir():
    sys.path.append("build/fusion/lib")
from ultra_encode import D, Image, W, decode, encode, np, pad, path


def stage(job):
    key, category, item, source = job
    actual, image = decode(item, key)
    if actual != key:
        raise ValueError(f"wrong source for {key}")
    r = pad(category, *image.size)
    rgb = np.asarray(image.convert("RGB"))
    if r:
        rgb = np.pad(rgb, ((r, r), (r, r), (0, 0)), mode="wrap")
    Image.fromarray(rgb).save(source, compress_level=0)


EXE = ".exe" if os.name == "nt" else ""
NATIVE = Path("build/native-ultra/ultra-vulkan" + EXE)
ORIGINAL = D / ("realesrgan-ncnn-vulkan" + EXE)


def staging_base(pixels):
    shared = Path("/dev/shm")
    if sys.platform == "linux" and shared.is_dir() and os.access(shared, os.W_OK):
        try:
            available = (
                int(
                    Path("/proc/meminfo")
                    .read_text()
                    .split("MemAvailable:")[1]
                    .split()[0]
                )
                * 1024
            )
            if min(shutil.disk_usage(shared).free, available) > 2 * (
                pixels * 56 + (1 << 30)
            ):
                return shared
        except (OSError, IndexError, ValueError):
            pass
    return W


def checked_encode(key, category, item, image, digest):
    if digest is None:
        return encode(key, category, item, image)
    # Keep a mismatching candidate outside the active cache, even on cancellation.
    dest = path(key, category)
    previous = os.environ.get("XCDE_AREA_OUTPUT")
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        try:
            os.environ["XCDE_AREA_OUTPUT"] = tmp
            result = encode(key, category, item, image)
            candidate = path(key, category)
            with candidate.open("rb") as f:
                if hashlib.file_digest(f, "sha256").hexdigest() != digest:
                    raise ValueError(f"Ultra output mismatch for {key}")
            candidate.replace(dest)
            return result
        finally:
            if previous is None:
                os.environ.pop("XCDE_AREA_OUTPUT", None)
            else:
                os.environ["XCDE_AREA_OUTPUT"] = previous


def stream(selected, manifest=None, tile=288):
    option = os.getenv("XCDE_ULTRA_NATIVE", "auto")
    catalog = Path(os.getenv("XCDE_ULTRA_CATALOG", "build/area/catalog.json"))
    records = None
    if catalog.is_file():
        records = json.loads(catalog.read_text())[0]
        if not selected <= records.keys():
            records = None
    if records and option != "0" and os.access(NATIVE, os.X_OK):
        try:
            return batch(selected, manifest, tile, records, NATIVE)
        except Exception as error:
            if option == "strict" or not ORIGINAL.is_file():
                raise
            print("Native retry with original worker", repr(error), flush=True)
    if option == "strict":
        raise RuntimeError("Native worker unavailable")
    return batch(selected, manifest, tile, records, None)


def batch(selected, manifest, tile, records, native):
    if manifest is None:
        manifest = (
            {k: records[k][2] for k in selected}
            if records
            else json.loads((W / "jobs.json").read_text())
        )
    W.mkdir(parents=True, exist_ok=True)
    jobs = [
        (k, c, t)
        for k, (c, _, t) in manifest.items()
        if k in selected and not path(k, c).exists()
    ]
    if not jobs:
        return
    jobs.sort(key=lambda job: job[2][3] * job[2][4], reverse=True)
    # Validate a small real texture before committing to a long batch on a new driver.
    if records and len(jobs) > 1:
        jobs.insert(0, jobs.pop())
    pixels = sum((t[3] + 24) * (t[4] + 24) for _, _, t in jobs)
    # Bound RAM use even if the encoder falls behind or verbose output changes.
    base = staging_base(pixels)
    print("Backend", native or "original", flush=True)
    suffix = ".ppm" if native else ".png"
    start = time.monotonic()
    with (
        tempfile.TemporaryDirectory(dir=base) as tmp,
        cf.ProcessPoolExecutor(min(len(jobs), 4, os.cpu_count() or 1)) as pool,
    ):
        stage_dir = Path(os.path.relpath(tmp)) if os.name == "nt" else Path(tmp)
        source, out = stage_dir / "in", stage_dir / "out"
        source.mkdir()
        out.mkdir()
        pending = {f"{i:05d}{suffix}": job for i, job in enumerate(jobs)}
        for _ in pool.map(
            stage, [(*job, source / name) for name, job in pending.items()]
        ):
            pass
        print("staged", len(jobs), round(time.monotonic() - start, 2), flush=True)
        cmd = [
            ORIGINAL,
            "-i",
            source,
            "-o",
            out,
            "-m",
            D / "models",
            "-n",
            "ultrasharp-4x",
            "-s",
            "4",
            "-g",
            os.getenv("XCDE_ULTRA_GPU", "0"),
            "-j",
            "1:1:2",
            "-t",
            str(tile),
            "-f",
            "png",
            "-v",
        ]
        if native:
            cmd = [
                native,
                D / "models/ultrasharp-4x",
                str(tile),
                source,
                out,
                str(len(jobs)),
            ]
        futures = []

        def submit(name):
            k, c, t = pending.pop(name)
            futures.append(
                (
                    k,
                    pool.submit(
                        checked_encode,
                        k,
                        c,
                        t,
                        out / name,
                        records[k][3] if records else None,
                    ),
                )
            )

        with subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            errors="replace",
        ) as gpu:
            for line in gpu.stdout:
                if line.rstrip().endswith(" done") and " -> " in line:
                    name = Path(line.rstrip()[:-5].rsplit(" -> ", 1)[1]).name
                    if name in pending:
                        submit(name)
                        try:
                            if records and len(futures) == 1:
                                futures[0][1].result()
                            for _, future in futures:
                                if future.done():
                                    future.result()
                        except Exception:
                            gpu.kill()
                            raise
                elif not line.rstrip().endswith("%"):
                    print(line.rstrip(), flush=True)
            if gpu.wait():
                raise subprocess.CalledProcessError(gpu.returncode, cmd)
        print(
            "inference complete",
            round(time.monotonic() - start, 2),
            "streamed",
            len(futures),
            flush=True,
        )
        for name in list(pending):
            submit(name)
        for k, f in futures:
            print(k, "ok", f.result(), flush=True)
    print("encoded", len(jobs), round(time.monotonic() - start, 2), flush=True)


def main():
    selected = set(sys.argv[1:])
    if not selected or not os.getenv("XCDE_AREA_OUTPUT"):
        sys.exit("Expected an area cache and texture keys")
    stream(selected)


if __name__ == "__main__":
    main()
