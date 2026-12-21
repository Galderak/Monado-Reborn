#!/usr/bin/env python3
"""Replay isolated XCDE saves, compare RT on/off, and summarize per-present coverage."""

import argparse
import csv
import json
import os
import re
import shutil
import statistics
import subprocess
import tempfile
import time
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ROUTES = ROOT / "tests/routes"
SCENARIOS = {
    "battle": ("battle_a", 3800),
    "walk": ("load_walk", 4250),
    "cutscene": ("cutscene_walk", 8800),
}
CHANNELS = [
    "refl_rays",
    "refl_hits",
    "cache_hits",
    "textured_hits",
    "gi_pixels",
    "gi_lit",
    "ddgi_rays",
    "ddgi_lit",
    "gi_history",
    "gi_rejected",
    "refl_history",
    "refl_rejected",
]
MATERIAL_CHANNELS = ["screen_hits", "material_hits", "unresolved_hits", "pbr_hits"]


def inputs(path):
    return [
        line for line in path.read_text().splitlines() if line and line[0].isdigit()
    ]


def route(extra, scenario):
    offset = 1300 if extra else 0
    lines = inputs(ROUTES / ("rt_extra_story.txt" if extra else "load_a.txt"))

    def tap(frame, button):
        lines.extend(
            [f"{frame + offset} {button} 0 0 0 0", f"{frame + offset + 6} 0 0 0 0 0"]
        )

    still = [2350]
    shots = []
    if scenario in SCENARIOS:
        name, end = SCENARIOS[scenario]
        for line in inputs(ROUTES / (name + ".txt")):
            frame, rest = line.split(" ", 1)
            if int(frame) > 1806:
                lines.append(f"{int(frame) + offset} {rest}")
        shots += list(range(2750, end, 450))
        still.append(end)
    elif scenario in ("spin", "stability", "clock"):
        lines.extend([f"{2450 + offset} 0 0 0 -16000 0", f"{3100 + offset} 0 0 0 0 0"])
        shots += list(range(2500, 3100, 90))
        still.append(3220)
        if scenario == "clock":
            for start in (3350, 4850, 6350):
                tap(start, "4")
                for i in range(5):
                    tap(start + 100 + i * 60, "8000")
                tap(start + 400, "1")
                for i in range(6):
                    tap(start + 540 + i * 38, "4000")
                shots.append(start + 780)
                tap(start + 820, "1")
                tap(start + 930, "1")
                tap(start + 1060, "2")
                tap(start + 1160, "2")
                still.append(start + 1380)
    burst = 12 if scenario == "stability" else 3
    shots += [f + i for f in still for i in range(burst)]
    return (
        "\n".join(lines) + "\n",
        sorted(f + offset for f in shots),
        [f + offset for f in still],
    )


def tour_jobs(name, first, limit):
    """Split the repository's labeled area, combat and event tours into independent runs."""
    path = ROOT / "tests/tours" / (name + ".txt")
    entries = re.split(r"(?m)(?=^#)", path.read_text())
    jobs = []
    for entry in entries:
        steps = entry.strip().splitlines()
        if not any(line.startswith("warp ") for line in steps):
            continue
        # Request the event on its map without changing live quest/story progress.
        steps = [line for line in steps if not line.startswith("story ")]
        if steps[-1].startswith("look "):
            steps[-1] = "look 420"
        jobs.append("\n".join(steps) + "\n")
    if first < 1 or first > len(jobs) or (limit is not None and limit < 1):
        raise ValueError("invalid tour range")
    return enumerate(
        jobs[first - 1 : None if limit is None else first - 1 + limit], first
    )


def tour_route(extra, steps):
    replay, _, _ = route(extra, "still")
    # Start sampling after the warp and the tour's 600-frame settling interval.
    start = 2350 + (1300 if extra else 0) + 600
    span = 480 if "look " in steps else 1500
    still = [start + span]
    return (
        replay,
        [start + i for i in range(30, span, span // 8)]
        + [still[0] + i for i in range(3)],
        still,
    )


def replay_ini(ini, full_res, neutral):
    config = {
        "fullscreen": 0,
        "vsync": 0,
        "upscaler": "off",
        "fps_overlay": 0,
        "fps": 30,
        "rt_half_res": int(not full_res),
        "rt_debug_view": 0,
    }
    if neutral:
        # Match the live calibration button. The replay still controls on/off via environment.
        config.update(
            rt_gi=1, rt_reflections=1, rt_ddgi=1,
            rt_gi_intensity=0.85, rt_shadow_strength=1.25, rt_roughness_cutoff=0.65,
            rt_reflection_intensity=0.50, rt_rough_reflection_intensity=1.20,
            hdr_contrast_percent=100, hdr_saturation_percent=100, hdr_gamma_percent=100,
            hdr_bloom_percent=100, hdr_lut_percent=100,
        )
    ini = "\n".join(
        l for l in ini.splitlines() if l.partition("=")[0].strip() not in config
    )
    return ini + "\n" + "".join(f"{k} = {v}\n" for k, v in config.items())


def run(args, save, folder, replay, shots, enabled, steps, *, warp_wait=600):
    folder.mkdir()
    isolated = folder / "save/save_0"
    isolated.mkdir(parents=True)
    for src in [save.parent / "bfssystem.sav", save, save.with_suffix(".tmb")]:
        if src.exists():
            shutil.copy2(src, isolated)
    (folder / "input.txt").write_text(replay)
    ini = (ROOT / "xcde.ini").read_text() if (ROOT / "xcde.ini").exists() else ""
    (folder / "test.ini").write_text(replay_ini(ini, args.full_res, args.neutral))
    # Keep XCDE_SHOTS below the parser's 2048-byte and 32-shot limits.
    with tempfile.TemporaryDirectory(prefix="rt-") as tmp:
        spec = ",".join(f"{f}:{tmp}/{f}.png" for f in shots)
        assert len(spec.encode()) < 2048 and len(shots) <= 32
        env = {
            k: v
            for k, v in os.environ.items()
            if not k.startswith(("XCDE_RT_", "XCDE_TOUR"))
        }
        env.update(
            LARECOMP_HIDDEN="1",
            LARECOMP_NO_AUDIO="1",
            LARECOMP_WINDOW=args.window,
            LARECOMP_SAVE_DIR=str(folder / "save"),
            XCDE_INI=str(folder / "test.ini"),
            XCDE_INPUT_REPLAY=str(folder / "input.txt"),
            XCDE_DETERMINISTIC="1",
            XCDE_SHOTS=spec,
            XCDE_EXIT_AFTER_SHOTS="1",
            XCDE_RT_TIMING="1",
            XCDE_RT_COVERAGE=str(folder / "frames.csv"),
            XCDE_RT_DDGI="1",
            XCDE_RT_GI=str(int(enabled)),
            XCDE_RT_REFLECTIONS=str(int(enabled)),
        )
        if steps:
            env.update(
                XCDE_TOUR=str(folder.parent / "tour.txt"),
                XCDE_TOUR_DEFER_INPUT="1",
                XCDE_TOUR_WARP_WAIT=str(warp_wait),
                XCDE_TOUR_START="3650" if save.stem.startswith("bfsmeria") else "2350",
            )
            if "\nevent " in steps:
                env.pop("LARECOMP_NO_AUDIO", None)
                env["LARECOMP_AUDIO_GAIN"] = "0"
        if enabled and args.signature_only:
            env["XCDE_RT_SIGNATURE_ONLY"] = "1"
        if enabled:
            env["XCDE_RT_CAPTURE_DIR"] = str(folder)
        with (folder / "log").open("w") as log:
            result = subprocess.run(
                [args.exe, "targets"],
                check=False,
                cwd=ROOT,
                env=env,
                stdout=log,
                stderr=subprocess.STDOUT,
                timeout=args.timeout,
            )
        for f in shots:
            path = Path(tmp) / f"{f}.png"
            if path.exists():
                shutil.move(path, folder / path.name)
        if result.returncode or not all((folder / f"{f}.png").exists() for f in shots):
            raise RuntimeError(
                f"{folder.name} exited {result.returncode} or missed captures, see {folder}/log"
            )


def coverage(path, start, end):
    with path.open() as stream:
        rows = [
            r
            for r in csv.DictReader(stream)
            if None not in r.values() and start <= int(r["frame"]) <= end
        ]
    counts = Counter(r["status"] for r in rows)
    valid = [r for r in rows if r["camera"] == "1" and r["composite"] == "1"]
    samples = [r for r in rows if int(r["sample_frame"]) >= start]
    metrics = {k: sum(int(r[k]) for r in samples) for k in CHANNELS}
    if rows and "screen_hits" in rows[0]:
        metrics.update({k: sum(int(r[k]) for r in samples) for k in MATERIAL_CHANNELS})
        if (metrics["screen_hits"] + metrics["cache_hits"] + metrics["material_hits"]
                + metrics["unresolved_hits"] != metrics["refl_hits"]
                or metrics["pbr_hits"] > metrics["material_hits"]):
            raise ValueError("reflection material sources do not balance")
    if rows and "water_rays" in rows[0]:
        for key in ("water_rays", "water_hits", "water_tir"):
            metrics[key] = sum(int(r[key]) for r in samples)
        if "water_lit" in rows[0]:
            metrics["water_lit"] = sum(int(r["water_lit"]) for r in samples)
            if metrics["water_lit"] > metrics["water_hits"]:
                raise ValueError("lit water hits exceed secondary hits")
        if not max(metrics["water_hits"], metrics["water_tir"]) <= metrics["water_rays"] <= metrics["material_hits"]:
            raise ValueError("water ray counts do not balance")
    ms = [float(r["gpu_ms"]) for r in valid if float(r["gpu_ms"]) > 0]
    geometry = None
    if rows and "eligible" in rows[0]:
        geometry = {
            k: sum(int(r[k]) for r in rows)
            for k in ("world", "eligible", "captured_draws", "accepted")
        }
        geometry["missed_draws"] = geometry["eligible"] - geometry["captured_draws"]
        if "miss_layout" in rows[0]:
            geometry["miss_reasons"] = {
                k: sum(int(r["miss_" + k]) for r in rows)
                for k in ("layout", "vertex", "range", "builder")
            }
            if sum(geometry["miss_reasons"].values()) != geometry["missed_draws"]:
                raise ValueError("geometry rejection counts do not match missed draws")
    return dict(
        geometry=geometry,
        status=dict(counts),
        frames=len(rows),
        expected=end - start + 1,
        inferred_frames=sum(int(r["inferred"]) for r in valid),
        lights=sorted({round(float(r["light"]), 1) for r in valid}),
        peak_textures=max((int(r["textures"]) for r in valid), default=0),
        peak_blas=max((int(r["blas"]) for r in valid), default=0),
        peak_probes=max((int(r["probes"]) for r in valid), default=0),
        paths=sorted({r["lighting"] + "/" + r["post"] for r in valid}),
        yaw_bins=len({int((float(r["yaw"]) + 180) % 360 // 15) for r in valid}),
        peak_instances=max((int(r["instances"]) for r in valid), default=0),
        peak_retained=max((int(r["retained"]) for r in valid), default=0),
        resets=int(valid[-1]["resets"]) - int(valid[0]["resets"]) if valid else 0,
        gpu_ms_median=round(float(statistics.median(ms)), 3) if ms else None,
        samples=len(samples),
        **metrics,
    )


def luma(folder, frame):
    import numpy as np
    from PIL import Image

    with Image.open(folder / f"{frame}.png") as im:
        return np.asarray(im.convert("L"), dtype=np.float32)


def compare(folder, shots, still):
    import numpy as np

    summary = {}
    for f in shots:
        if f - 1 in shots:
            continue
        row = {}
        for mode in ("off", "on"):
            a = luma(folder / mode, f)
            size = list(a.shape[::-1])
            if row.setdefault("size", size) != size:
                raise ValueError(f"{f} RT on/off capture sizes differ")
            row[mode] = round(float(a.mean()), 3)
            if f in still:
                # Stream the burst so 4K runs need only a few frames in memory.
                prev, cur = a, luma(folder / mode, f + 1)
                flicker = np.zeros_like(a)
                noise = []
                end = f + 3
                while end in shots:
                    end += 1
                for frame in range(f + 2, end):
                    nxt = luma(folder / mode, frame)
                    flicker += np.abs(prev - 2 * cur + nxt) * 0.5
                    noise.append(float(np.std(prev - cur) / np.sqrt(2)))
                    prev, cur = cur, nxt
                row["burst_frames"] = end - f
                flicker /= end - f - 2
                # Preserve the historical first-pair metric on three-frame routes.
                if end - f > 3:
                    noise.append(float(np.std(prev - cur) / np.sqrt(2)))
                row[mode + "_flicker"] = round(float(flicker.mean()), 4)
                # Keep the four margins separate so one clipped lamp cannot
                # disappear into a frame-wide average. Corners affect both sides.
                dx, dy = max(1, size[0] // 10), max(1, size[1] // 10)
                row[mode + "_edge_flicker"] = {
                    "left": round(float(flicker[:, :dx].mean()), 4),
                    "right": round(float(flicker[:, -dx:].mean()), 4),
                    "top": round(float(flicker[:dy].mean()), 4),
                    "bottom": round(float(flicker[-dy:].mean()), 4),
                }
                # Local animation (NPCs, particles) can dominate the frame mean.
                # Track typical background instability alongside the global metric.
                tiles = [
                    tile.mean()
                    for band in np.array_split(flicker, min(9, size[1]))
                    for tile in np.array_split(band, min(16, size[0]), axis=1)
                ]
                row[mode + "_median_tile_flicker"] = round(float(np.median(tiles)), 4)
                row[mode + "_noise"] = round(statistics.mean(noise), 4)
        row["difference"] = round(float(np.abs(a - luma(folder / "off", f)).mean()), 4)
        summary[f] = row
    return summary


def analyze(folder, scenario, shots, still, previous=None):
    start = shots[0] if scenario == "tour" else still[0] - 60
    row = coverage(folder / "on/frames.csv", start, shots[-1])
    row["images"] = compare(folder, shots, still)
    warnings = row["warnings"] = []
    geometry = row["geometry"]
    if geometry and geometry["missed_draws"]:
        warnings.append("incomplete triangle draw capture")
    if scenario == "tour":
        steps = (folder / "tour.txt").read_text()
        row["target"] = steps.splitlines()[0]
        for mode in ("on", "off"):
            log = (folder / mode / "log").read_text(errors="replace")
            if "\nwarp " in steps and not re.search(
                r"\[tour\] frame \d+: step \d+ warp ", log
            ):
                warnings.append(mode + " warp not observed")
            if "battle " in steps and "battle started" not in log:
                warnings.append(mode + " combat not confirmed")
            if "\nevent " in steps:
                event = steps.splitlines()[-1].split()[1]
                if not re.search(
                    r"\[tour\] frame \d+: " + re.escape(event) + r" (started|ended)",
                    log,
                ):
                    warnings.append(mode + " event not confirmed")
        if "look " in steps and row["yaw_bins"] < 22:
            warnings.append("limited post-warp camera coverage")
    if row["frames"] != row["expected"]:
        warnings.append("incomplete telemetry")
    with (folder / "off/frames.csv").open() as stream:
        off = {r["status"] for r in csv.DictReader(stream) if None not in r.values()}
    if off != {"inactive"}:
        warnings.append("invalid RT-off reference")
    if row["status"].get("no_scene", 0) > row["frames"] * 0.10 and scenario in (
        "still",
        "spin",
    ):
        warnings.append("no scene detected for over 10% of frames")
    if not row["status"].get("ok") or not row["samples"]:
        warnings.append("no verified RT samples")
    if scenario in ("spin", "stability", "clock") and row["yaw_bins"] < 24:
        warnings.append("incomplete camera sweep")
    if scenario == "clock" and len(row["lights"]) < 2:
        warnings.append("no directional light change detected")
    if scenario in ("clock", "battle", "cutscene"):
        warnings.append("verify menu or event in captures")
    if any(k.startswith("missing") or k == "partial_light" for k in row["status"]):
        warnings.append("missing stages or lighting inputs")
    if any(not row[k] for k in ("gi_lit", "ddgi_lit", "refl_hits")):
        warnings.append("empty sampled lighting or reflections")
    if row.get("unresolved_hits"):
        warnings.append(f"{row['unresolved_hits']} sampled reflection hits lack a material source")
    if not row["peak_textures"] or not row["textured_hits"]:
        warnings.append("no sampled textured hits")
    if row["peak_retained"] and not row["cache_hits"]:
        warnings.append("no sampled surface reuse")
    if any(
        r.get("on_flicker", 0) > r.get("off_flicker", 0) * 1.5 + 1
        for r in row["images"].values()
    ):
        warnings.append("increased temporal variation")
    if max(r["difference"] for r in row["images"].values()) < 0.05:
        warnings.append("negligible final image change")
    for key in ("gi", "refl"):
        if (
            row[key + "_history"]
            and row[key + "_rejected"] / row[key + "_history"] > 0.5
        ):
            warnings.append(key + " history rejection above 50%")
    if previous and not previous.get("error"):
        for f, im in row["images"].items():
            old = previous.get("images", {}).get(str(f), {})
            if old.get("size", im["size"]) != im["size"]:
                warnings.append("baseline resolution mismatch, skipped comparison")
                return row
        if set(row["paths"]) - set(previous.get("paths", [])):
            warnings.append("new rendering path")
        for key in ["gi_lit", "ddgi_lit", "refl_hits", "cache_hits"]:
            if previous.get(key) and not row[key]:
                warnings.append("lost " + key)
        if (
            previous.get("gpu_ms_median")
            and row["gpu_ms_median"]
            and row["gpu_ms_median"] > 1.2 * previous["gpu_ms_median"]
        ):
            warnings.append("RT GPU time increased over 20%")
        for f, im in row["images"].items():
            old = previous.get("images", {}).get(str(f))
            if not old:
                continue
            if abs(old["off"] - im["off"]) > 3:
                warnings.append(f"{f} baseline scene mismatch")
            elif (
                abs(old["on"] - im["on"]) > 5
                or im.get("on_noise", 0) > 1.5 * old.get("on_noise", 0) + 1
            ):
                warnings.append(f"{f} brightness or noise regression")
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "build/linux/monado")
    parser.add_argument("--saves", type=Path, default=ROOT / "save/save_0")
    parser.add_argument(
        "--slots", nargs="+", help="save stems, e.g. bfsgame00a bfsgame04"
    )
    parser.add_argument(
        "--scenarios",
        nargs="+",
        choices=["still", "spin", "stability", "clock", *SCENARIOS],
        default=["spin"],
    )
    parser.add_argument(
        "--output",
        type=Path,
        default=ROOT / "build/rt-sweeps" / time.strftime("%Y%m%d-%H%M%S"),
    )
    parser.add_argument("--window", default="800x450")
    parser.add_argument("--timeout", type=int, default=240)
    parser.add_argument("--full-res", action="store_true")
    parser.add_argument("--neutral", action="store_true", help="apply neutral RT and HDR calibration to isolated replays")
    parser.add_argument(
        "--baseline", type=Path, help="prior report.json from the same configuration"
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--monitor",
        action="store_true",
        help="launch normal interactive gameplay with opt-in diagnostics",
    )
    mode.add_argument(
        "--analyze",
        action="store_true",
        help="rebuild a report from existing --output without launching",
    )
    parser.add_argument(
        "--strict", action="store_true", help="return nonzero for warnings too"
    )
    parser.add_argument(
        "--signature-only",
        action="store_true",
        help="disable the known clustered-light hash shortcut",
    )
    mode.add_argument(
        "--tour",
        choices=["maps_all", "full_all", "events_all", "battle_types", "fc_all"],
        help="run each labeled destination using one isolated save",
    )
    parser.add_argument(
        "--first", type=int, default=1, help="first tour destination (one-based)"
    )
    parser.add_argument("--limit", type=int, help="maximum number of tour destinations")
    args = parser.parse_args()
    if args.neutral and (args.monitor or args.analyze):
        parser.error("--neutral requires an isolated replay")
    baseline = json.loads(args.baseline.read_text()) if args.baseline else {}
    args.exe = args.exe.resolve()
    if args.monitor:
        root = args.output.resolve()
        root.mkdir(parents=True, exist_ok=False)
        print(f"Recording normal gameplay in {root}", flush=True)
        env = dict(
            os.environ,
            XCDE_RT_COVERAGE=str(root / "frames.csv"),
            XCDE_RT_CAPTURE_DIR=str(root),
            XCDE_RT_TIMING="1",
        )
        return subprocess.run(
            [args.exe, "targets"], cwd=ROOT, env=env, check=False
        ).returncode
    from importlib.util import find_spec

    if not find_spec("numpy") or not find_spec("PIL"):
        parser.error("the paired image comparison requires NumPy and Pillow")
    saves = sorted(
        f
        for f in args.saves.glob("*.sav")
        if re.fullmatch(r"bfs(game|meria)\d+a?", f.stem)
    )
    if args.slots:
        saves = [f for f in saves if f.stem in args.slots]
        if len(set(args.slots)) != len(saves):
            parser.error("unknown save slot")
    if not args.analyze and (not saves or not args.exe.is_file()):
        parser.error("need a game executable and at least one save")
    root = args.output.resolve()
    tours = {}
    if args.tour:
        prefix = "bfsmeria" if args.tour == "fc_all" else "bfsgame"
        eligible = [f for f in saves if f.stem.startswith(prefix)]
        if not eligible or (args.slots and len(saves) != 1):
            parser.error("select one appropriate save for this tour")
        seed = next((f for f in eligible if f.stem.endswith("00a")), eligible[0])
        for number, steps in tour_jobs(args.tour, args.first, args.limit):
            tours[f"{seed.stem}-{args.tour}-{number:04d}-tour"] = steps
        root.mkdir(parents=True, exist_ok=False)
        cases = [(case, seed) for case in tours]
    elif args.analyze:
        cases = [
            (d.name, None)
            for d in sorted(root.iterdir())
            if d.is_dir() and (d / "on").is_dir()
        ]
        if not cases:
            parser.error("no runs found")
    else:
        root.mkdir(parents=True, exist_ok=False)
        cases = [
            (save.stem + "-" + scenario, save)
            for save in saves
            for scenario in dict.fromkeys(args.scenarios)
        ]
    results = {}
    for case, save in cases:
        scenario = case.split("-")[-1]
        folder = root / case
        print(folder, flush=True)
        extra = case.startswith("bfsmeria")
        steps = tours.get(case)
        if args.analyze and scenario == "tour":
            steps = (folder / "tour.txt").read_text()
        replay, shots, still = (
            tour_route(extra, steps) if steps else route(extra, scenario)
        )
        try:
            if not args.analyze:
                folder.mkdir()
                if steps:
                    (folder / "tour.txt").write_text(steps)
                for mode in ("on", "off"):
                    run(args, save, folder / mode, replay, shots, mode == "on", steps)
            row = analyze(folder, scenario, shots, still, baseline.get(case))
        except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as e:
            row = {"error": str(e), "warnings": []}
        results[case] = row
        print(row.get("error", row["warnings"] or "OK"), flush=True)
        (root / "report.json").write_text(json.dumps(results, indent=2) + "\n")
    return int(
        any(
            "error" in row
            or not row.get("samples")
            or (args.strict and row["warnings"])
            for row in results.values()
        )
    )


if __name__ == "__main__":
    raise SystemExit(main())
