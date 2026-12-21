"""Log or change values inside the game's own functions, with a relink of seconds instead of a full game build.

  prepare  build a game library and keep its generated C (gamebuild.py deletes it):
             guest_probe.py prepare --targets <dump> --resources build/gb_resN --out build/gb_probe
  find     show the generated C at a guest address (name, file, the lines after it):
             guest_probe.py find --out build/gb_probe 7000336a0c
  apply    put the probes of a file into the C, recompile the chunks that changed and relink:
             guest_probe.py apply --resources build/gb_resN --out build/gb_probe probes.txt

Every apply starts from the untouched C, so a probe file is the whole state; an empty one gives the original back.
Run the result with LARECOMP_GAME_LIB=<out>/lasgame.dll and an exe of the same game id. Never deploy that library:
a real fix goes in games/xcde/patches.py.

Probe file ('#' lines before the first '@' are comments; the C runs to the next '@' line):

  @ 7000336ae0
  { uint64_t f = diag_route_frame(diag_frame());
    if (f < 8000) rt_logf("[mark] %llu %x\\n", f, LD32(x0 + 0x28)); }

  @replace 7000336a0c c->x[9] = (uint32_t)(0x402ull);
  c->x[9] = 0x400u;

'@ <address>' inserts right after the label L_<address>. '@replace <address> <text>' replaces the first <text> after
that label. Only branch targets and function entries have labels. Some guest registers are C locals (x0, x20) and the
others c->x[n], per function: run `find` first and copy what the code there uses. diag_route_frame counts from the
loaded save (UINT64_MAX before it), so log lines of two runs of one route can be compared by frame.
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'gamebuild'))

HEADER = ('#include <stdint.h>\n'
          'extern void rt_logf(const char *, ...);\n'
          'extern uint64_t diag_frame(void), diag_route_frame(uint64_t);\n')


def parse_probes(text):
    """[(address, old text or None, C code)] of a probe file."""
    probes = []
    for number, line in enumerate(text.splitlines(), 1):
        if line.startswith('@'):
            match = re.fullmatch(r'@(replace)?\s+(?:0x)?([0-9a-fA-F]+)(?:\s+(.*\S))?\s*', line)
            if not match or bool(match[1]) != bool(match[3]):
                raise SystemExit(f'guest_probe: line {number}: expected "@ <address>" or "@replace <address> <text>"')
            probes.append((match[2].lower(), match[3], []))
        elif probes:
            probes[-1][2].append(line)
        elif line.strip() and not line.startswith('#'):
            raise SystemExit(f'guest_probe: line {number}: code before the first "@" line')
    return [(address, old, '\n'.join(code)) for address, old, code in probes]


def inject(source, probes):
    """The C text with the probes of this file in it. Labels are looked up again for each probe."""
    for address, old, code in probes:
        label = f'L_{address}:;\n'
        at = source.find('\n' + label)
        if at < 0:
            raise SystemExit(f'guest_probe: no label L_{address}')
        at += 1 + len(label)
        if old is None:
            source = source[:at] + code + '\n' + source[at:]
            continue
        end = source.find('\n}\n', at)  # stay inside the function
        hit = source.find(old, at, end if end >= 0 else len(source))
        if hit < 0:
            raise SystemExit(f'guest_probe: "{old}" not found after L_{address}')
        source = source[:hit] + code + source[hit + len(old):]
    return HEADER + source


def originals(out):
    """The untouched generated C, copied aside on first use."""
    generated, original = out / 'generated', out / 'original'
    if not original.is_dir():
        if not generated.is_dir():
            raise SystemExit(f'guest_probe: no generated C in {out}; run prepare first')
        partial = out / 'original.tmp'
        shutil.rmtree(partial, ignore_errors=True)
        shutil.copytree(generated, partial)
        partial.rename(original)
    return original


def locate(original, address):
    label = f'\nL_{address}:;\n'
    for path in sorted(original.glob('*/*.c')):
        text = path.read_text(encoding='utf-8')
        if label in text:
            return path, text
    raise SystemExit(f'guest_probe: no label L_{address} in the generated C (not a branch target or function entry)')


def prepare(args):
    import gamebuild
    # gamebuild.main drops the generated C at the end; keep it for this one call.
    remove = gamebuild.shutil.rmtree
    keep = args.out / 'generated'
    gamebuild.shutil.rmtree = lambda path, *a, **k: None if Path(path) == keep else remove(path, *a, **k)
    try:
        command = ['--root', str(args.targets), '--out', str(args.out), '--resources', str(args.resources), '--force']
        code = gamebuild.main(command + (['--jobs', str(args.jobs)] if args.jobs else []))
    finally:
        gamebuild.shutil.rmtree = remove
    if not code:
        remove(args.out / 'original', ignore_errors=True)
        originals(args.out)
    return code


def find(args):
    path, text = locate(originals(args.out), args.address.lower().removeprefix('0x'))
    lines = text.splitlines()
    at = lines.index(f'L_{args.address.lower().removeprefix("0x")}:;')
    name = next((lines[i] for i in range(at, -1, -1) if re.match(r'void f_\w+\(Cpu \*restrict', lines[i])), '?')
    print(f'{path.parent.name}/{path.name}:{at + 1}  in {name}')
    print('\n'.join(lines[at:at + args.lines]))
    return 0


def apply(args):
    import gamebuild
    original = originals(args.out)
    by_file = {}
    for probe in parse_probes(args.probes.read_text(encoding='utf-8')):
        by_file.setdefault(locate(original, probe[0])[0], []).append(probe)
    changed = {path: inject(path.read_text(encoding='utf-8'), probes) for path, probes in by_file.items()}
    for path in sorted(original.glob('*/*.c')):
        target = args.out / 'generated' / path.relative_to(original)
        data = changed[path].encode('utf-8') if path in changed else path.read_bytes()
        if not target.is_file() or target.read_bytes() != data:
            target.write_bytes(data)
    # A probed library must not pass for the real build ("up to date") in a later gamebuild.py run.
    (args.out / 'build.json').unlink(missing_ok=True)
    link = json.loads((args.resources / 'link.json').read_text(encoding='utf-8'))
    with (args.out / 'gamebuild.log').open('w', encoding='utf-8', errors='replace') as log:
        units = gamebuild.compile_units(args.resources, args.out, link, args.jobs or gamebuild.default_jobs(), log)
        library = gamebuild.link_library(args.resources, args.out, link, units, log)
    print(f'guest_probe: {library} ({sum(map(len, by_file.values()))} probe(s) in {len(by_file)} file(s))')
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    for name, run in (('prepare', prepare), ('find', find), ('apply', apply)):
        sub = commands.add_parser(name)
        sub.set_defaults(run=run)
        sub.add_argument('--out', type=lambda p: Path(p).resolve(), required=True)
        if name != 'find':
            sub.add_argument('--resources', type=lambda p: Path(p).resolve(), required=True)
            sub.add_argument('--jobs', type=int)
        if name == 'prepare':
            sub.add_argument('--targets', type=Path, required=True)
        elif name == 'find':
            sub.add_argument('address')
            sub.add_argument('--lines', type=int, default=20)
        else:
            sub.add_argument('probes', type=Path)
    args = parser.parse_args(argv)
    return args.run(args)


if __name__ == '__main__':
    sys.exit(main())
