"""Critical path of each frame from a XCDE_CRIT recording (runtime/kernel.c kernel_crit_present).

    python tools/diag/crit_path.py crit.bin [--top N] [--frames]

Walks back from every present on the presenting guest thread to the previous one. While the thread runs, sleeps or
sits in a host wait (render queue full, waiting for the render worker, waiting for the GPU), the time goes to that
thread and state. When it waits on a guest object (lock, condition variable, address arbiter, WaitSynchronization),
the wake that ended the wait names the waker: the time from that signal to the end of the wait is wake latency, and the
walk goes on on the waker at the moment it signalled. (The game paces itself by spinning on the clock, as on the
Switch: the limiter's naps are "host: frame limiter sleep", the spin between them stays "run".) A wait no guest thread ended (a timeout, a host thread's signal
such as vsync or audio) counts whole. The sums per frame add up to the frame interval.

--frames also lists the slowest frames with their own breakdown.

Ported from xcx-recomp's tools/crit_path.py (same file format), without numpy, with Monado's host-wait causes.
"""
import argparse
import bisect
import struct
from collections import Counter, defaultdict

STATES = ['off', 'run', 'core', 'host', 'sleep', 'sync', 'cv', 'lock', 'addr']
S_OFF, S_RUN, S_CORE, S_HOST, S_SLEEP = 0, 1, 2, 3, 4
CRIT_STATE, CRIT_WAKE, CRIT_FRAME = 0, 1, 2
HOST_CAUSE = {1: 'host: render queue full', 2: 'host: waits for render worker', 3: 'host: waits for GPU',
              4: 'host: frame limiter sleep'}
EV = struct.Struct('<QQIIHHI')  # ts, obj, a, b, kind, st, pad (runtime/kernel.c CritEv)


def load(path):
    data = open(path, 'rb').read()
    if data[:4] != b'CRIT':
        raise SystemExit(f'{path}: not a XCDE_CRIT recording')
    nt, ne = struct.unpack_from('<II', data, 4)
    threads = {}
    for i in range(nt):
        h, prio, flags, tid = struct.unpack_from('<IiII', data, 12 + 16 * i)
        threads[h] = (prio, flags, tid)
    off = 12 + 16 * nt
    ev = [EV.unpack_from(data, off + EV.size * i) for i in range(ne)]
    ev.sort(key=lambda e: e[0])  # (host waits record without the kernel lock: put them in time order)
    whys = []  # trailer (newer recordings): the host-wait labels, index 1.. in obj bits 8-15
    off += EV.size * ne
    if data[off:off + 4] == b'WHY ':
        (nw,) = struct.unpack_from('<I', data, off + 4)
        off += 8
        for _ in range(nw):
            (ln,) = struct.unpack_from('<H', data, off)
            whys.append(data[off + 2:off + 2 + ln].decode('utf-8', 'replace'))
            off += 2 + ln
    return threads, ev, whys


def label(h, threads):
    prio, flags, _ = threads.get(h, (0, 0, 0))
    role = ' present' if flags & 2 else ''
    return f'{h:#x} p{prio}{role}' if h else 'host'


def host_label(obj, b, whys, sites):
    """A host wait: its cause, why (newer recordings) and, with --sites, the guest call site and its caller."""
    cause, why, lr = obj & 0xff, (obj >> 8) & 0xff, obj >> 32
    s = HOST_CAUSE.get(cause, f'host: cause {cause}')
    if why and why <= len(whys):
        s += f' [{whys[why - 1]}]'
    if sites:
        site = lambda o: f'{0x7000000000 + o:x}' if o not in (0, 0xffffffff) else '-'
        s += f' at {site(lr)} <- {site(b)}'
    return s


def walk(t0, t1, p1, seg, wakes, whys=(), sites=False):
    """The breakdown of one frame interval (t0, t1], ending at thread p1's present."""
    x, t, steps = p1, t1, 0
    acc = Counter()
    while t > t0 and steps < 100000:
        steps += 1
        starts, states, objs, bs = seg[x]
        i = bisect.bisect_left(starts, t) - 1
        if i < 0:
            acc[(x, 'unknown (before the recording)')] += t - t0
            break
        st, lo = states[i], max(starts[i], t0)
        if st == S_HOST:
            acc[(x, host_label(objs[i], bs[i], whys, sites))] += t - lo
            t = lo
            continue
        if st in (S_RUN, S_CORE, S_SLEEP, S_OFF) or st >= len(STATES):
            acc[(x, STATES[st] if st < len(STATES) else f's{st}')] += t - lo
            t = lo
            continue
        # a wait from starts[i] to the next state change: the last signal for x inside it ended it
        end = starts[i + 1] if i + 1 < len(starts) else t
        ws, wk = wakes[x]
        j = bisect.bisect_right(ws, end) - 1
        if j >= 0 and ws[j] >= starts[i] and wk[j]:
            w = ws[j]
            if w <= t0:
                acc[(x, 'wake latency')] += t - t0
                break
            acc[(x, 'wake latency')] += max(0, t - w)
            x, t = wk[j], min(t, w)
        else:
            acc[(x, 'wait ' + STATES[st] + ' (no guest waker)')] += t - lo
            t = lo
    return acc


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('crit')
    ap.add_argument('--top', type=int, default=30)
    ap.add_argument('--frames', type=int, default=0, metavar='N', help='also break down the N slowest frames')
    ap.add_argument('--sites', action='store_true', help='split host waits by guest call site (lr <- caller)')
    a = ap.parse_args()
    threads, ev, whys = load(a.crit)
    seg = defaultdict(lambda: ([], [], [], []))  # per thread: starts, states, objects (host cause), b (host: caller)
    wakes = defaultdict(lambda: ([], []))    # per thread: signal times, wakers
    frames = []
    for ts, obj, ta, tb, kind, st, _ in ev:
        if kind == CRIT_STATE:
            s = seg[ta]
            s[0].append(ts)
            s[1].append(st)
            s[2].append(obj)
            s[3].append(tb)
        elif kind == CRIT_WAKE:
            w = wakes[ta]
            w[0].append(ts)
            w[1].append(tb)
        else:
            frames.append((ts, ta, obj))
    tot = Counter()
    per = []
    for (t0, _, _), (t1, p1, f1) in zip(frames, frames[1:]):
        acc = walk(t0, t1, p1, seg, wakes, whys, a.sites)
        tot.update(acc)
        per.append((t1 - t0, f1, acc))
    n = len(per)
    if not n:
        raise SystemExit('fewer than two presents recorded')
    total = sum(p[0] for p in per)
    print(f'{n} frames (presents {frames[0][2]}-{frames[-1][2]}), mean interval {total / n / 1e6:.2f} ms, '
          f'worst {max(p[0] for p in per) / 1e6:.1f} ms; critical path per frame (ms, share):')
    for (h, kind), ns in tot.most_common(a.top):
        print(f'  {ns / n / 1e6:7.3f}  {100 * ns / total:5.1f}%  {label(h, threads):24} {kind}')
    by_kind = Counter()
    by_thread = Counter()
    for (h, kind), ns in tot.items():
        by_kind[kind] += ns
        by_thread[h] += ns
    print('by kind: ' + ', '.join(f'{k} {v / n / 1e6:.2f}' for k, v in by_kind.most_common()))
    print('by thread: ' + ', '.join(f'{label(h, threads)} {v / n / 1e6:.2f}' for h, v in by_thread.most_common(10)))
    for dt, f, acc in sorted(per, key=lambda p: -p[0])[:a.frames]:
        print(f'present {f}: {dt / 1e6:.1f} ms: ' +
              ', '.join(f'{label(h, threads)} {k} {v / 1e6:.1f}' for (h, k), v in acc.most_common(5)))


if __name__ == '__main__':
    main()
