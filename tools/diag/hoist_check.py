"""T-STG-HOIST measurement: could the vertex-store "writer" draws of a render pass run before that pass?

Input: the `[hoist]` lines of a run with XCDE_HOIST_LOG=<from>-<to> (runtime/nvn/vulkan/exec.c, hoist_log_on).
For each frame it splits the draws into segments with the same render targets (the pass the writers interrupt today),
then for every writer (a draw whose vertex shader stores to memory) checks what moving it to the start of its segment
would break:

  WAR   an earlier draw of the segment reads (or writes) what the writer writes: hoisting needs renaming (a slice of
        its own for this writer, its readers pointed there)
  RAW   the writer reads something an earlier draw of the segment writes: no hoist (inputs not ready before the pass)
  free  neither: a plain hoist is enough

Write ranges: the writer's first storage buffer from first*48 to (first+count)*48 when --stride (default 48) is given,
else the whole binding. Read ranges: every storage buffer of a draw that accesses global memory, and every vertex
stream (the indices it fetches, or its instances).

usage: hoist_check.py <game.log or extracted lines> [--stride 48] [--verbose]
"""
import re
import sys
from collections import defaultdict

DRAW = re.compile(r"\[hoist\] f (\d+) seq (\d+) in (\d) vs (\w+) fs (\w+) wst (\w+) w (\d) rd (\d) gm (\d) st (\d)(\d)(\d) "
                  r"tex (\d+) rt (\w+)/(\w+)/(\d+) ix (\d) first (\d+) count (\d+) bv (-?\d+) inst (\d+) binst (\d+) "
                  r"idx (\d+)-(\d+)(.*)")
OTHER = re.compile(r"\[hoist\] f (\d+) (BARRIER|UBUPDATE|COPY|CLEARBUF|DISPATCH)(.*)")
SB = re.compile(r"sb(\d)\.(\d+) (\w+)\+(\d+)")
VB = re.compile(r"vb(\d+) (\w+)\+(\d+)/(\d+)/(\d+)")


def overlap(a, b):
    return a[0] < b[1] and b[0] < a[1]


def parse(path):
    frames = defaultdict(list)
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = DRAW.search(line)
            if m:
                g = m.groups()
                d = dict(kind="draw", f=int(g[0]), seq=int(g[1]), vs=g[3], fs=g[4], wst=int(g[5], 16), stg=int(g[6]),
                         rd=int(g[7]), gm=int(g[8]), vstore=g[9] == "1", fstore=g[10] == "1", gstore=g[11] == "1",
                         rt=(g[13], g[14], int(g[15])), first=int(g[17]), count=int(g[18]), bv=int(g[19]),
                         inst=int(g[20]), binst=int(g[21]), ilo=int(g[22]), ihi=int(g[23]), rest=g[24])
                d["sb"] = [(int(s), int(i), int(a, 16), int(z)) for s, i, a, z in SB.findall(g[24])]
                d["vb"] = [(int(s), int(a, 16), int(z), int(st), int(dv)) for s, a, z, st, dv in VB.findall(g[24])]
                frames[d["f"]].append(d)
                continue
            m = OTHER.search(line)
            if m:
                frames[int(m.group(1))].append(dict(kind=m.group(2), rest=m.group(3).strip()))
    return frames


def reads(d):
    r = []
    if d["gm"]:
        r += [(a, a + z) for s, i, a, z in d["sb"]]
    for s, a, z, stride, div in d["vb"]:
        if not stride:
            continue
        if div:
            lo, hi = d["binst"] // div, (d["binst"] + d["inst"] + div - 1) // div
        else:
            lo, hi = d["ilo"] + d["bv"], d["ihi"] + d["bv"]
        r.append((a + lo * stride, min(a + z, a + hi * stride)))
    return r


XFB = re.compile(r" xfb (\w+)\+(\d+)")


def is_xfb(d):
    return XFB.search(d["rest"]) is not None


def writes(d, stride):
    if not (d["vstore"] or d["fstore"] or d["gstore"]):
        return []
    m = XFB.search(d["rest"])
    if m:  # transform feedback (emulated with stores): the capture buffer, not the storage buffers
        a = int(m.group(1), 16)
        return [(a, a + int(m.group(2)))]
    sb0 = [x for x in d["sb"] if x[0] == 0 and x[1] == 0]
    if d["vstore"] and stride and sb0 and not d["fstore"] and not d["gstore"]:
        a = sb0[0][2]
        return [(a + d["first"] * stride, a + (d["first"] + d["count"]) * stride)]
    return [(a, a + z) for s, i, a, z in d["sb"]]  # (unknown layout: everything bound)


def main():
    args = sys.argv[1:]
    stride = 48
    verbose = "--verbose" in args
    if "--stride" in args:
        stride = int(args[args.index("--stride") + 1])
    path = [a for a in args if not a.startswith("--") and not a.isdigit()][0]
    frames = parse(path)
    tot = defaultdict(int)
    for fno in sorted(frames):
        ev = frames[fno]
        # segments: consecutive draws with the same colour 0 / depth targets (barriers and others stay inside)
        segs, cur, key = [], [], None
        others = defaultdict(int)
        for e in ev:
            if e["kind"] != "draw":
                others[e["kind"] + (" " + e["rest"].split()[0] if e["kind"] == "BARRIER" else "")] += 1
                if e["kind"] in ("COPY", "CLEARBUF", "DISPATCH") and cur:
                    cur.append(e)
                continue
            k = e["rt"][:2]
            if k != key and cur:
                segs.append(cur)
                cur = []
            key = k
            cur.append(e)
        if cur:
            segs.append(cur)
        print(f"frame {fno}: {sum(1 for e in ev if e['kind'] == 'draw')} draws, {len(segs)} target segments, other: {dict(others)}")
        scratch = 0
        for si, seg in enumerate(segs):
            draws = [e for e in seg if e["kind"] == "draw"]
            ws = [i for i, e in enumerate(seg) if e["kind"] == "draw" and writes(e, stride)]
            if not ws:
                continue
            seqs = len({e["seq"] for e in draws})
            res = defaultdict(int)
            detail = []
            for wi in ws:
                w = seg[wi]
                wr = writes(w, stride)
                war = raw = False
                barrier_between = False
                for j in range(wi):
                    e = seg[j]
                    if e["kind"] in ("COPY", "CLEARBUF", "DISPATCH"):
                        raw = True  # (guest memory changed by the CPU / compute before it: be strict)
                        continue
                    if any(overlap(x, y) for x in reads(e) + writes(e, stride) for y in wr):
                        war = True
                    if any(overlap(x, y) for x in writes(e, stride) for y in reads(w)):
                        raw = True
                kind = "RAW" if raw else "WAR" if war else "free"
                res[kind] += 1
                if kind == "WAR":
                    scratch += sum(b - a for a, b in wr)
                # consumers: later draws of the frame reading the writer's range before another write to it, inside
                # the segment and after it; and who overwrites it next (in the segment or later)
                cons = after = 0
                how = set()
                over = "none"
                in_seg = {id(e) for e in seg}
                for e in ev[ev.index(w) + 1:]:
                    if e["kind"] != "draw":
                        continue
                    if writes(e, stride) and any(overlap(x, y) for x in writes(e, stride) for y in wr):
                        over = ("xfb" if is_xfb(e) else "store") + (" in seg" if id(e) in in_seg else " later")
                        break
                    hit_sb = e["gm"] and any(overlap((a, a + z), y) for s, i, a, z in e["sb"] for y in wr)
                    hit_vb = [f"vb/{st}" for s, a, z, st, dv in e["vb"] if st and any(overlap((a, a + z), y) for y in wr)]
                    if hit_sb or hit_vb:
                        if id(e) in in_seg: cons += 1
                        else: after += 1
                        how.update(["sb"] if hit_sb else hit_vb)
                wk = "xfb" if is_xfb(w) else "ld" if w["gm"] else "store-only"
                detail.append(f"    {w['vs']} {wk} stg {w['stg']} first {w['first']} count {w['count']} -> {kind}, "
                              f"{cons} consumers in seg + {after} after ({','.join(sorted(how))}), next write: {over}")
            for k, v in res.items():
                tot[k] += v
            print(f"  seg {si}: rt {seg[0]['rt'][2]} colour targets, {len(draws)} draws, {seqs} passes today, "
                  f"{len(ws)} writers: {dict(res)}")
            if verbose:
                print("\n".join(detail))
        print(f"  renaming scratch needed this frame: {scratch} bytes")
    print(f"total writers: {dict(tot)}")


if __name__ == "__main__":
    main()
