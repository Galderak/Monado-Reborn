"""Reproduce the local Ultra benchmark using fresh destinations and exact comparison."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

root = Path(__file__).resolve().parents[2]
os.chdir(root)
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('area', nargs='?', default='ma2101')
parser.add_argument('--repeat', type=int, default=1)
args = parser.parse_args()
maps = json.loads(Path('build/area/maps.json').read_text())
records = json.loads(Path('build/area/catalog.json').read_text())[0]
keys = maps[args.area]
for i in range(args.repeat):
    modes = ['0', 'strict']
    if i % 2:
        modes.reverse()
    for mode in modes:
        with tempfile.TemporaryDirectory(dir='build/native-ultra') as dest:
            env = dict(os.environ, XCDE_ULTRA_NATIVE=mode, XCDE_AREA_OUTPUT=dest,
                       OPENBLAS_NUM_THREADS='1')
            start = time.monotonic()
            result = subprocess.run([sys.executable,'build/area/stream.py',*keys],
                                    env=env, text=True, capture_output=True)
            elapsed = time.monotonic() - start
            if result.returncode or 'Stream failed' in result.stdout:
                sys.exit(result.stdout + result.stderr)
            for key in keys:
                with (Path(dest)/(key+'.dds.zst')).open('rb') as f:
                    if hashlib.file_digest(f,'sha256').hexdigest() != records[key][3]:
                        sys.exit(f'Mismatch {key}')
            print(args.area, 'original' if mode=='0' else 'native', f'{elapsed:.3f}s',
                  len(keys), 'verified', flush=True)
