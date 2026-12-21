#!/usr/bin/env python3
"""Hidden RT smoke test at one destination per map in XCDE's location tours."""

import argparse
import json
import math
import re
from pathlib import Path

if __package__:
    from . import rt_sweep as sweep
else:
    import rt_sweep as sweep

WAIT = 240
TURN = 90


def destinations():
    maps = {}
    for name in ("maps_all", "fc_all", "full_all"):
        for _, steps in sweep.tour_jobs(name, 1, None):
            warp = next(line for line in steps.splitlines() if line.startswith("warp "))
            key = tuple(map(int, warp.split()[1:3]))
            maps.setdefault(key, warp)
    # First landmarks here put the camera inside a gate or out in open sky.
    # Use alternate coordinates from maps_all and full_fix.
    maps[8, 1] = "warp 8 1 -321.6 801.26 649.09 0"
    maps[12, 1] = "warp 12 1 -45 0 0 270"
    maps[12, 2] = "warp 12 2 -45 0 0 270"
    maps[26, 1] = "warp 26 1 -142.4 69 -386.28 0"
    return dict(sorted(maps.items()))


def analyze(folder, warps, start):
    log = (folder / "on/log").read_text(errors="replace")
    observed = set(re.findall(r"\[tour\] frame (\d+): step \d+ (warp [^\r\n]+)", log))
    cameras = [
        (int(frame), tuple(map(float, coords.split(","))))
        for frame, coords in re.findall(
            r"\[rt-diag\] frame (\d+) .*?cam_ok=1 cam=\(([^)]*)\)", log
        )
    ]
    for index, warp in enumerate(warps):
        begin = start + index * (WAIT + TURN)
        frame = begin + WAIT - 10
        a, b = map(int, warp.split()[1:3])
        name = f"ma{a:02d}{b:02d}"
        row = sweep.coverage(folder / "on/frames.csv", frame - 60, frame)
        row.update(warp=warp, capture=f"{folder.name}/on/{frame}.png")
        issues = row["issues"] = []
        if (str(begin), warp) not in observed:
            issues.append("warp missing or delayed")
        target = tuple(map(float, warp.split()[3:6]))
        nearest = min((math.dist(pos, target) for t, pos in cameras
                       if begin + 60 <= t <= frame), default=None)
        row["nearest_camera_m"] = round(nearest, 2) if nearest is not None else None
        if nearest is None or nearest > 35:
            issues.append("camera arrival unconfirmed")
        if row["status"] != {"ok": 61} or not row["samples"]:
            issues.append("incomplete RT telemetry")
        if row.get("unresolved_hits") != 0:
            issues.append("missing reflection material data or counters")
        geo = row["geometry"]
        if not geo or not geo["eligible"] or geo["missed_draws"]:
            issues.append("incomplete geometry")
        # The last shot ends the process. Every earlier stop also has a
        # camera turn before the next jump. Count rejects throughout it.
        if index + 1 < len(warps):
            turn = sweep.coverage(folder / "on/frames.csv", begin + WAIT, begin + WAIT + TURN - 1)
            fields = ("status", "yaw_bins", "geometry", "samples", "refl_hits", "unresolved_hits")
            row["turn"] = {key: turn.get(key) for key in fields}
            if not turn["samples"] or turn.get("unresolved_hits") is None:
                issues.append("incomplete reflection counters during turn")
            elif turn["unresolved_hits"]:
                issues.append("missing reflection material data during turn")
            if turn["geometry"] and turn["geometry"]["missed_draws"]:
                issues.append("missed draws during turn")
        pixels = sweep.luma(folder / "on", frame)
        row["luma"] = round(float(pixels.mean()), 3)
        if pixels.std() < 1:
            issues.append("flat capture")
        yield name, row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--exe", type=Path, default=sweep.ROOT / "build/linux/monado")
    parser.add_argument("--saves", type=Path, default=sweep.ROOT / "save/save_0")
    parser.add_argument("--window", default="1280x720")
    parser.add_argument("--timeout", type=int, default=1200)
    parser.add_argument("--analyze", action="store_true")
    parser.set_defaults(full_res=False, signature_only=False, neutral=False)
    args = parser.parse_args()
    args.exe = args.exe.resolve()
    root = args.output.resolve()
    if not args.analyze:
        root.mkdir(parents=True)
    maps = destinations()
    report = {}
    for extra, group, seed in [(False, "main", "bfsgame00a"), (True, "fc", "bfsmeria00a")]:
        folder = root / group
        warps = [w for (a, b), w in maps.items() if (a >= 50) == extra]
        start = 3650 if extra else 2350
        steps = "".join(f"{w}\nlook {TURN}\n" for w in warps)
        if not args.analyze:
            folder.mkdir()
            (folder / "tour.txt").write_text(steps)
            shots = [start + i * (WAIT + TURN) + WAIT - 10 for i in range(len(warps))]
            save = args.saves / (seed + ".sav")
            if not save.is_file():
                parser.error(f"missing save {save}")
            sweep.run(args, save, folder / "on", sweep.route(extra, "still")[0],
                      shots, True, steps, warp_wait=WAIT)
        if (folder / "tour.txt").read_text() != steps:
            parser.error(f"{folder} was recorded with different destinations")
        for name, row in analyze(folder, warps, start):
            report[name] = row
            print(name, row["issues"] or "OK", flush=True)
        (root / "maps.json").write_text(json.dumps(report, indent=2) + "\n")
    return int(any(row["issues"] for row in report.values()))


if __name__ == "__main__":
    raise SystemExit(main())
