"""T-FV96: find the game's inlined fixed_vector<T, 96>::push_back overflow paths (patched by patches.py).

The game's mm_mtl/fixed_vector.h push_back is inlined everywhere as

    ldr  xC, [B, #off]        ; size, stored right after the elements
    cmp  xC, #0x60            ; size() < capacity()
    b.lo ok                   ; (or b.hs to an out-of-line assert block)
    adrp/add x0 "size() < capacity()"; adrp/add x1 "fixed_vector.h"; mov w2, #0xe3
    bl   assert               ; f_70005ab020: a no-op in the shipped build
    ok: ...store the element at B + size * stride...
    add  xK, xK, #1
    str  xK, [B, #off]        ; size + 1

With the assert compiled out, a full list writes its 97th element over its own size and the next push goes to a wild
address (crash 2026-12-20, f_70003eb990, actor_distance 3x boss fight). The patch sits on the last plain instruction
before the assert call, which only runs on the overflow path, and jumps past the size store: the push is skipped and
logged (runtime/hle/fixed_vector.c). A site is accepted only when every step above is proven, and every register or
flag the skipped instructions write is dead where the jump lands; anything else is listed as rejected, never guessed.

Run: python games/xcde/fixed_vector_sites.py   (prints patches.py's _FV96_SITES block and the rejected sites)
Needs the dump (targets/exefs/main) and the lifted sources (generated/main) for function bounds; patches.py keeps the
printed table, so the player's build needs neither this file nor capstone.
"""
import os
import re
import sys

import capstone
from capstone import arm64_const as A

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
sys.path.insert(0, os.path.join(ROOT, 'tools', 'lifter'))
from nso import Nso  # noqa: E402

BASE = 0x7000000000
ASSERT_FN = 0x70005ab020
MSG_CAPACITY = 0x70009a8b02    # "size() < capacity()"
FILE_FIXED_VECTOR = 0x70009a89b6  # ".../mm_mtl/fixed_vector.h"
LINE_PUSH = 0xe3
CAPACITY = 0x60

_md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
_md.detail = True
_FLAGS = 'nzcv'
# Read flags (condition codes in the operand list are not reported as register reads by capstone).
_FLAG_READERS = re.compile(r'^(b\.|csel|csinc|csinv|csneg|cset|csetm|cinc|cinv|cneg|ccmp|ccmn|fcsel|fccmp|adc|sbc|ngc)')
_FLAG_WRITERS = re.compile(r'^(adds|subs|cmp|cmn|tst|ands|bics|negs|ngcs|adcs|sbcs|fcmp|fcmpe|ccmp|ccmn|fccmp)$')


def _reg(name):
    """Canonical register name: w8 -> x8; s0/d0/q0/v0 -> v0; zero registers and sp -> None."""
    if name in ('xzr', 'wzr', 'sp', 'wsp'):
        return None
    m = re.fullmatch(r'[xw](\d+)', name)
    if m:
        return 'x' + m.group(1)
    m = re.fullmatch(r'[bhsdqv](\d+)', name)
    if m:
        return 'v' + m.group(1)
    return name


class Image:
    def __init__(self, nso_path):
        self.nso = Nso(nso_path)
        self.text_lo = BASE + self.nso.text[0]
        self.text_hi = self.text_lo + self.nso.text[1]
        self._cache = {}

    def word(self, a):
        return self.nso.u32(a - BASE)

    def insn(self, a):
        if a not in self._cache:
            got = list(_md.disasm(bytes(self.nso.image[a - BASE:a - BASE + 4]), a))
            self._cache[a] = got[0] if got else None
        return self._cache[a]


def _access(i):
    """(reads, writes) as canonical names, flags as 'nzcv'."""
    r, w = i.regs_access()
    reads = {_reg(i.reg_name(x)) for x in r} - {None}
    writes = {_reg(i.reg_name(x)) for x in w} - {None}
    if _FLAG_READERS.match(i.mnemonic):
        reads.add(_FLAGS)
    if _FLAG_WRITERS.match(i.mnemonic):
        writes.add(_FLAGS)
    return reads, writes


def _branch_target(i):
    if i.operands and i.operands[-1].type == A.ARM64_OP_IMM and (
            i.mnemonic in ('b', 'bl', 'cbz', 'cbnz', 'tbz', 'tbnz') or i.mnemonic.startswith('b.')):
        return i.operands[-1].imm
    return None


def _is_cond_branch(i):
    return i.mnemonic.startswith('b.') or i.mnemonic in ('cbz', 'cbnz', 'tbz', 'tbnz')


def _mem(i):
    """(base register, displacement) of a [base, #imm] memory operand, else None."""
    for op in i.operands:
        if op.type == A.ARM64_OP_MEM and op.mem.index == 0:
            return _reg(i.reg_name(op.mem.base)), op.mem.disp
    return None


def _dead_at(img, start, regs, lo, hi, budget=96):
    """True when every name in regs is written before it is read on every path from start (inside [lo, hi))."""
    seen = set()
    work = [(start, frozenset(regs))]
    steps = 0
    while work:
        a, live = work.pop()
        while live:
            if (a, live) in seen:
                break
            seen.add((a, live))
            steps += 1
            if steps > budget or not lo <= a < hi:
                return False
            i = img.insn(a)
            if i is None:
                return False
            m = i.mnemonic
            reads, writes = _access(i)
            if m in ('bl', 'blr'):
                # A call reads its arguments (x0-x7, x8 indirect result; blr also its target register) and clobbers
                # x0-x18, v0-v7/v16-v31 and the flags (AAPCS64).
                if live & ({f'x{n}' for n in range(9)} | {f'v{n}' for n in range(8)} | reads):
                    return False
                live = live - {f'x{n}' for n in range(19)} - {f'v{n}' for n in range(8)} \
                    - {f'v{n}' for n in range(16, 32)} - {_FLAGS}
                a += 4
                continue
            if m in ('ret',):
                return not (live & ({'x0', 'x1'} | {f'v{n}' for n in range(4)} | {f'x{n}' for n in range(19, 31)}))
            if m in ('br', 'brk', 'udf', 'hlt'):
                return False
            if live & reads:
                return False
            live = live - writes
            t = _branch_target(i)
            if m == 'b':
                a = t
            elif _is_cond_branch(i):
                work.append((t, live))
                a += 4
            else:
                a += 4
    return True


def _assert_args(img, bl, lo):
    """The x0 / x1 / w2 constants set in the straight-line block before the assert call, and the block's first
    instruction (where control enters from the capacity check)."""
    vals = {}
    a = bl - 4
    first = bl
    while a >= lo and bl - a <= 4 * 8:
        i = img.insn(a)
        if i is None or _branch_target(i) is not None or i.mnemonic in ('br', 'blr', 'ret'):
            break
        ops = i.operands
        if i.mnemonic == 'adrp' and ops[0].type == A.ARM64_OP_REG:
            r = _reg(i.reg_name(ops[0].reg))
            vals.setdefault(r + ':page', ops[1].imm)
        elif i.mnemonic == 'add' and len(ops) == 3 and ops[2].type == A.ARM64_OP_IMM:
            r = _reg(i.reg_name(ops[0].reg))
            if r == _reg(i.reg_name(ops[1].reg)):
                vals.setdefault(r + ':off', ops[2].imm)
        elif i.mnemonic == 'mov' and len(ops) == 2 and ops[1].type == A.ARM64_OP_IMM:
            vals.setdefault(_reg(i.reg_name(ops[0].reg)), ops[1].imm)
        first = a
        a -= 4
    out = {}
    for r in ('x0', 'x1'):
        if r + ':page' in vals and r + ':off' in vals:
            out[r] = vals[r + ':page'] + vals[r + ':off']
    if 'x2' in vals:
        out['x2'] = vals['x2']
    return out, first


def function_starts(generated_dir):
    """Lifted function entry points (generated/main/main_NNN.c), for same-function checks."""
    starts = set()
    pat = re.compile(r'^void f_([0-9a-f]+)\(Cpu \*restrict c\) \{', re.M)
    for name in os.listdir(generated_dir):
        if re.fullmatch(r'main_\d+\.c', name):
            with open(os.path.join(generated_dir, name), encoding='utf-8') as f:
                starts.update(int(m.group(1), 16) for m in pat.finditer(f.read()))
    return sorted(starts)


def _function_of(starts, a):
    import bisect
    k = bisect.bisect_right(starts, a) - 1
    return (starts[k], starts[k + 1] if k + 1 < len(starts) else 1 << 62) if k >= 0 else None


def analyse(img, bl, starts):
    """Return (site, reason): site = dict(patch, word, target, check, store) or None with the rejection reason."""
    fn = _function_of(starts, bl)
    if fn is None:
        return None, 'no lifted function'
    lo, hi = fn
    args, first = _assert_args(img, bl, lo)
    if args.get('x0') != MSG_CAPACITY:
        return None, 'not a capacity assert'
    if args.get('x1') != FILE_FIXED_VECTOR or args.get('x2') != LINE_PUSH:
        return None, 'assert args not in the block (fixed_vector.h:227)'
    # The capacity check: `cmp xC, #cap` + a conditional branch whose failing edge enters `first`.
    check = None
    for a in range(max(lo, first - 4 * 12), first, 4):
        i = img.insn(a)
        if i is None or not i.mnemonic.startswith('b.'):
            continue
        t = _branch_target(i)
        cond = i.mnemonic[2:]
        fails_to = None
        if cond in ('lo', 'cc', 'ls') and a + 4 == first:
            fails_to = first
        elif cond in ('hs', 'cs', 'hi') and t == first:
            fails_to = first
        if fails_to is None:
            continue
        c = img.insn(a - 4)
        if c is None or c.mnemonic != 'cmp' or c.operands[1].type != A.ARM64_OP_IMM:
            continue
        cap = c.operands[1].imm + (1 if cond in ('ls', 'hi') else 0)
        size_reg = _reg(c.reg_name(c.operands[0].reg))
        # The size load: up to 3 instructions before the compare, none in between writing the size register
        # (the compiler schedules unrelated moves there, e.g. `mov w19, w2`).
        mem = None
        for back in range(8, 8 + 4 * 3, 4):
            ld = img.insn(a - back)
            if ld is None or _branch_target(ld) is not None:
                break
            if ld.mnemonic == 'ldr' and _reg(ld.reg_name(ld.operands[0].reg)) == size_reg:
                mem = _mem(ld)
                if mem and any(mem[0] in _access(img.insn(x))[1] for x in range(a - back + 4, a - 4, 4)):
                    mem = None   # the list base changes between the load and the compare
                break
            if size_reg in _access(ld)[1]:
                break
        if mem is None:
            continue
        check = dict(branch=a, cap=cap, base=mem[0], off=mem[1])
    if check is None:
        return None, 'capacity check not found'
    if check['cap'] != CAPACITY:
        return None, f'capacity {check["cap"]}'
    if first == bl:
        return None, 'no plain instruction before the assert call'
    patch = bl - 4
    # Nothing else may branch into the assert block (it must be reachable only from the failed check).
    for a in range(lo, min(hi, img.text_hi), 4):
        i = img.insn(a)
        t = i and _branch_target(i)
        if t is not None and first < t <= bl and a != check['branch']:
            return None, f'branch into the assert block from {a:#x}'
        if t == first and a != check['branch'] and a != first - 4:
            return None, f'second entry into the assert block from {a:#x}'
    # Walk from the assert call's return to the size store.
    path, a, store = [], bl + 4, None
    while len(path) < 16:
        i = img.insn(a)
        if i is None or not lo <= a < hi:
            break
        m = i.mnemonic
        if m in ('bl', 'blr', 'br', 'ret', 'brk', 'udf'):
            return None, f'{m} before the size store'
        path.append(a)
        if m == 'b':
            a = _branch_target(i)
            continue
        mem = _mem(i)
        if m == 'str' and mem == (check['base'], check['off']):
            prev = img.insn(a - 4)
            src = _reg(i.reg_name(i.operands[0].reg))
            if not (prev and prev.mnemonic == 'add' and _reg(prev.reg_name(prev.operands[0].reg)) == src and
                    _reg(prev.reg_name(prev.operands[1].reg)) == src and prev.operands[2].type == A.ARM64_OP_IMM and
                    prev.operands[2].imm == 1):
                return None, 'size store is not size + 1'
            store = a
            break
        a += 4
    if store is None:
        return None, 'size store not found'
    # The base register must not change on the walked path (the store must hit the same list).
    written = set()
    stores = 0
    for p in path:
        i = img.insn(p)
        reads, writes = _access(i)
        if check['base'] in writes:
            return None, 'list base register rewritten before the size store'
        t = _branch_target(i)
        if _is_cond_branch(i) and t not in path:
            return None, f'branch out of the push at {p:#x}'
        if i.mnemonic.startswith('st'):
            stores += 1
        written |= writes
    if stores > 4:
        return None, f'{stores} stores in the push'
    target = store + 4
    if not lo <= target < hi:
        return None, 'jump target outside the function'
    pi = img.insn(patch)
    if pi is None or _branch_target(pi) is not None or pi.mnemonic in ('br', 'blr', 'ret'):
        return None, 'patch site is not a plain instruction'
    if not _dead_at(img, target, written, lo, hi):
        return None, 'registers written by the push are live after it: ' + ','.join(sorted(written))
    return dict(patch=patch, word=img.word(patch), target=target, check=check['branch'], store=store,
                function=lo), None


def find_assert_calls(img):
    """Every `bl ASSERT_FN` in .text."""
    out = []
    lo, hi = img.text_lo, img.text_hi
    for a in range(lo, hi, 4):
        w = img.word(a)
        if w >> 26 == 0x25:  # BL
            imm = w & 0x3ffffff
            if imm & 0x2000000:
                imm -= 0x4000000
            if a + imm * 4 == ASSERT_FN:
                out.append(a)
    return out


def scan(nso_path, generated_dir):
    img = Image(nso_path)
    starts = function_starts(generated_dir)
    sites, rejected = [], []
    for bl in find_assert_calls(img):
        site, reason = analyse(img, bl, starts)
        if site:
            sites.append(site)
        elif reason not in ('not a capacity assert',) and not reason.startswith('capacity '):
            rejected.append((bl, reason))
    return sites, rejected


def as_tuples(sites):
    """The rows of patches.py's _FV96_SITES."""
    return tuple((s['patch'], s['word'], s['target'], s['check'], s['function']) for s in sites)


def render_table(sites):
    lines = ['_FV96_SITES = (']
    for row in as_tuples(sites):
        lines.append('    (0x{:x}, 0x{:08x}, 0x{:x}, 0x{:x}, 0x{:x}),'.format(*row))
    lines.append(')')
    return '\n'.join(lines)


def main():
    nso_path = os.path.join(ROOT, 'targets', 'exefs', 'main')
    sites, rejected = scan(nso_path, os.path.join(ROOT, 'generated', 'main'))
    for bl, reason in rejected:
        print(f'# rejected {bl:#x}: {reason}')
    print(f'# {len(sites)} sites, {len(rejected)} rejected (other capacities are not listed)')
    print(render_table(sites))


if __name__ == '__main__':
    main()
