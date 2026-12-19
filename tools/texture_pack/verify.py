"""Read-only integrity check of an installed upscaled-textures pack and its Switch 1 sources."""
import argparse
import storage
import variants
import corrections
import finish
import hashlib
import json
from concurrent.futures import ProcessPoolExecutor
from itertools import repeat
from multiprocessing import get_context
from pathlib import Path
from generate import NAME, validate, recipe_hash
from source import MODEL, ROOT, decode


def verify_row(row, rom, mod):
    row = corrections.prepare(row)
    name = row['key'] + '.dds'
    key, im = decode(rom, row['item'])
    if key != row.get('variant',row)['key'] or hashlib.sha256(im.tobytes()).hexdigest() != row['sha']:
        raise ValueError(f'Switch 1 texture mismatch for {name}')
    finish.validate_inputs(rom, row)
    path = mod / 'textures' / (name+'.zst')
    packed = path.read_bytes()
    data = storage.decode(packed)
    signature = recipe_hash(row) + ' ' + hashlib.sha256(data).hexdigest()
    if not validate(path, row, data) or (mod / 'checks' / (name + '.sha256')).read_text() != signature:
        raise ValueError(f'Invalid DDS or checksum for {name}')
    return len(packed), len(data)


def verify(dump, mod, workers):
    index = (MODEL / 'pack.json').read_bytes()
    rows = json.loads(index)
    expected = {r['key'] + '.dds.zst' for r in rows}
    if not rows or len(expected) != len(rows) or expected != {p.name for p in (mod / 'textures').iterdir()}:
        raise ValueError('Override list is incomplete or contains unexpected files')
    variants.create(dump / 'romfs', mod, rows)
    with ProcessPoolExecutor(workers, mp_context=get_context()) as pool:
        sizes = list(pool.map(verify_row, rows, repeat(dump / 'romfs'), repeat(mod), chunksize=8))
    size, raw = map(sum, zip(*sizes))
    summary = dict(raw_bytes=raw, compression="zstd", files=len(rows), entries=sum(len(r['entries']) for r in rows),
                   bytes=size, index=hashlib.sha256(index).hexdigest())
    if summary != json.loads((mod / 'summary.json').read_text()):
        raise ValueError('Summary or model index mismatch')
    print(f"Verified {len(rows):,} source textures and DDS files, {size:,} bytes")


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dump', type=Path)
    parser.add_argument('--mod', type=Path, default=ROOT / 'mods' / NAME)
    parser.add_argument('--jobs', type=int, default=6)
    args = parser.parse_args()
    verify(args.dump, args.mod, args.jobs)
