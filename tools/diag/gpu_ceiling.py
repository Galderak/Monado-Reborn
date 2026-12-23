#!/usr/bin/env python3
"""Summarize XCDE_CEILING=sweep logs and export Vulkan executable statistics."""
import argparse
import csv
import re
from collections import defaultdict
from pathlib import Path
from statistics import median


def parse(lines, feedback=None, empty_passes=None):
    probes, shaders, frames = [], [], []
    current = None
    bounds = None
    for line in lines:
        if "[shader-stats] " in line:
            header, *fields = line.split("[shader-stats] ", 1)[1].strip().split("|")
            row = dict(item.split("=", 1) for item in header.split() if "=" in item)
            row.update(item.rsplit("=", 1) for item in fields if "=" in item)
            shaders.append(row)
        elif "[ceiling] " in line:
            probes.append(dict(item.split("=", 1) for item in line.split("[ceiling] ")[1].split()))
        elif "[gpuprof] frame " in line:
            bounds = None
            match = re.search(r"frame (\d+): (\d+) marks, ([\d.]+) ms", line)
            current = None
            if match and int(match[2]) < 1023:
                current = defaultdict(float, frame_ms=float(match[3]))
                frames.append(current)
                if empty_passes is not None:
                    empty_passes.append(0)
        elif current is not None and "[gpuprof]" in line:
            if empty_passes is not None and re.search(r"%\s+pass: \d+ color .*depth (?:yes|no)\s*$", line):
                empty_passes[-1] += 1
            if feedback is not None:
                # Only pair adjacent intervals. Single-reader probes can also
                # appear in this frame, and the number of readers can change.
                if bounds is not None:
                    copy = re.search(r"\[gpuprof\]\s+([\d.]+) ms .*feedback bounded copies \(4\), readers (\d+)", line)
                    if copy:
                        feedback[int(copy[2])].append((bounds, float(copy[1])))
                draw = re.search(r"\[gpuprof\]\s+([\d.]+) ms .*feedback bounds draw", line)
                bounds = float(draw[1]) if draw else None
            match = re.search(r"\[gpuprof\]\s+([\d.]+) ms .*?\(hash ([0-9a-f]{16})\).*?, 1 draws\s*$", line)
            if match:
                current[match[2]] += float(match[1])
    return probes, shaders, frames


def paired(probes):
    savings = defaultdict(list)
    base = None
    for row in probes:
        if int(row["marks"]) >= 1023:
            base = None
            continue
        if row["mode"] == "base":
            base = row
            continue
        if base and int(row["hits"]) and int(row["frame"]) > int(base["frame"]):
            savings[row["mode"]].append(float(base["ms"]) - float(row["ms"]))
        base = None
    return savings


def timeline(lines):
    """Last four complete 240-frame windows preceding the first GPU probe."""
    windows = []
    for line in lines:
        if "[gpuprof] frame " in line:
            break
        if "[tl] frames " in line:
            data = dict(re.findall(r"(?:\): |, )([a-zA-Z0-9 ]+) (-?[0-9.]+)", line))
            if all(key in data for key in ("frame", "GPU busy", "GPU idle before frame")):
                windows.append(data)
    if not windows:
        return {}
    recent = windows[-4:]
    return {key: median(float(w[key]) for w in recent)
            for key in ("frame", "GPU busy", "GPU idle before frame", "worker to 1st submit",
                        "GPU gaps between submissions") if all(key in w for w in recent)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--csv", type=Path, help="write one row per reported executable")
    args = parser.parse_args()
    with args.log.open(errors="replace") as stream:
        feedback = defaultdict(list)
        empty_passes = []
        probes, shaders, frames = parse(stream, feedback, empty_passes)
        stream.seek(0)
        times = timeline(stream)
    if times:
        print("Pre-profile timeline (ms, median of up to four windows)")
        print("  ".join(f"{key} {value:.3f}" for key, value in times.items()))
    if not (probes or shaders or frames or times):
        parser.error("no GPU profiles or executable statistics found")
    if probes:
        groups = defaultdict(list)
        for p in probes:
            if int(p["marks"]) < 1023 and (p["mode"] == "base" or int(p["hits"])):
                groups[p["mode"]].append(float(p["ms"]))
        print("mode       valid  median ms   paired saving ms (median +/- MAD)")
        pairs = paired(probes)
        for mode, samples in groups.items():
            deltas = pairs.get(mode)
            saving = ""
            if deltas:
                m = median(deltas)
                mad = median(abs(x - m) for x in deltas)
                saving = f"{m:+.3f} +/- {mad:.3f} ({len(deltas)} pairs)"
            print(f"{mode:10} {len(samples):5}  {median(samples):9.3f}   {saving}")
        lost = len(probes) - sum(map(len, groups.values()))
        if lost:
            print(f"Excluded {lost} zero-hit or truncated samples")
    elif frames:
        print(f"Profile span {median(f['frame_ms'] for f in frames):.3f} ms ({len(frames)} frames)")
        print(f"Color/depth passes without recorded draws per frame (median) {median(empty_passes):g}")
        for readers, samples in sorted(feedback.items()):
            draw, copy = zip(*samples)
            total = median(a + b for a, b in samples)
            print(f"Feedback ({readers} readers, {len(samples)} groups) median ms "
                  f"coverage {median(draw):.3f}  copy {median(copy):.3f}  combined {total:.3f}")
        hashes = set().union(*frames) - {"frame_ms", "0000000000000000"}
        times = [(median(f.get(h, 0) for f in frames), h) for h in hashes]
        print("Median summed single-draw intervals by FS (ms)")
        for ms, h in sorted(times, reverse=True)[:12]:
            print(f"{h} {ms:.3f}")
    if shaders:
        print(f"{len(shaders)} executable records, {len({s['fs'] for s in shaders})} guest fragment hashes")
    if args.csv:
        if not shaders:
            parser.error("no [shader-stats] records to export")
        with args.csv.open("w", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=list(dict.fromkeys(k for s in shaders for k in s)))
            writer.writeheader()
            writer.writerows(shaders)


if __name__ == "__main__":
    main()
