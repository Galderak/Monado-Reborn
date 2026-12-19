"""Generate a local, resumable texture override mod from the user's extracted Switch 1 dump."""
import os
for name in ('OPENBLAS_NUM_THREADS','OMP_NUM_THREADS','MKL_NUM_THREADS'):
    os.environ[name]='1'
import argparse
from collections import deque
from concurrent.futures import ProcessPoolExecutor, wait
from pack_lock import lock, linked
import hashlib
import json
from multiprocessing import get_context
from pathlib import Path
import shutil
import struct
import sys
import time
import tempfile
from PIL import Image
from source import MODEL, ROOT, codec, decode

sys.path.insert(0,str(MODEL))
import upscale
import reconstruction
import finish
import variants
import corrections
import storage

NAME='upscaled-textures'
def atomic(path, content):
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix='.partial-', delete=False) as tmp:
        tmp.write(content)
    # A launcher poll can briefly hold the status file open on Windows.
    for attempt in range(10):
        try:
            Path(tmp.name).replace(path)
            return
        except PermissionError:
            if os.name != 'nt' or attempt == 9:
                raise
            time.sleep(.025)

def dds(im, data, first_mip=None):
    w,h=im.size
    levels=max(w,h).bit_length()
    header=[124,0x2100f,h,w,w*4,0,levels]+[0]*11+[32,4,0x30315844,0,0,0,0,0]+[0x401008,0,0,0,0]+[28,3,0,1,0]
    parts=[b'DDS '+struct.pack('<36I',*header)]
    im=im.convert('RGBA')
    for level in range(levels):
        if level:
            size=max(1,w>>level),max(1,h>>level)
            # Packed material channels are independent. UI colors use alpha-weighted filtering.
            if level == 1 and first_mip is not None:
                if first_mip.size != size:
                    raise ValueError("Shared profile dimensions do not match the first mip")
                im = first_mip.convert('RGBA')
            elif data:
                im=Image.merge('RGBA',[c.resize(size,Image.Resampling.BOX) for c in im.split()])
            else:
                im=im.resize(size,Image.Resampling.BOX)
        parts.append(im.tobytes())
    return b''.join(parts)

def validate(path, row, blob):
    w,h=row['size']
    return len(blob)<=256<<20 and codec.validate(path.name.encode(),int(row['key'],16),blob,len(blob),w,h,max(w,h).bit_length(),int("hdr" in row))

def recipe_hash(row):
    return hashlib.sha256(json.dumps(row,sort_keys=True).encode()).hexdigest()

def generate(row):
    row = corrections.prepare(row)
    name=row['key']+'.dds'
    old=stage/'textures'/name
    dest=old.with_suffix('.dds.zst')
    tag=stage/'checks'/(name+'.sha256')
    recipe=recipe_hash(row)
    key,im=decode(rom,row['item'])
    if key!=row.get('variant',row)['key'] or hashlib.sha256(im.tobytes()).hexdigest()!=row['sha']:
        raise ValueError(f"Switch 1 texture mismatch for {row['item'][0]} / {row['id']}")
    companion = finish.validate_inputs(rom, row)
    if any(p.is_symlink() for p in (dest, old, tag)):
        raise ValueError('Unexpected symbolic link')
    # The digest covers the DDS so interrupted raw builds can resume losslessly.
    if tag.exists():
        for path in (dest, old):
            if not path.exists():
                continue
            try:
                data = path.read_bytes()
                blob = storage.decode(data) if path == dest else data
            except ValueError:
                continue
            if (validate(path, row, blob) and
                    tag.read_text() == recipe+' '+hashlib.sha256(blob).hexdigest()):
                if path == old:
                    data = storage.encode(blob)
                    atomic(dest, data)
                old.unlink(missing_ok=True)
                return len(data), len(blob)
    if 'source_scale_v1' in row:
        result = corrections.render(im, row)
    elif 'hdr' in row:
        import hdr
        blob=hdr.render(im,row)
    elif 'finish' in row:
        result=finish.render(im,row,companion)
    elif 'menu_fit' in row or 'planes' in row or 'interface' in row:
        result=reconstruction.render(im,row)
    elif 'method' in row:
        size=tuple(row['size'])
        extent=(im.width*2,im.height*2) if row['mode']=='trim' else size
        result=im.resize(extent,Image.Resampling[row['method']]).crop((0,0,*size))
    else:
        result=upscale.render(im,row['id'])
    first_mip = None
    if 'source_scale_v1' in row:
        if result.width == 2 * im.width:
            first_mip = im
    elif 'level_one' in row:
        # The same source has matches at both 2x and 4x. Fit each level independently.
        first_mip = reconstruction.render(im, row['level_one'])
    elif 'shared_mip' in row:
        # Keep the old 2x profile intact at its original level. Only planes with a
        # finer match require new content on the 4x surface.
        first_mip = upscale.render(im, row['shared_mip']).convert('RGBA')
        layers = list(result.split())
        for channel in row['coarse_slots']:
            layers[channel] = first_mip.getchannel(channel).resize(result.size, Image.Resampling.BICUBIC)
        result = Image.merge('RGBA', layers)
    if 'hdr' not in row:
        blob=dds(result,row['data'],first_mip)
    if not validate(dest,row,blob):
        raise ValueError('Override validation failed at '+name)
    data = storage.encode(blob)
    atomic(dest,data)
    atomic(tag,(recipe+' '+hashlib.sha256(blob).hexdigest()).encode())
    old.unlink(missing_ok=True)
    return len(data), len(blob)

def init_worker(source, destination):
    global rom, stage
    rom, stage = source, destination


def build_status(done, total, size, required, elapsed, stored=None):
    # File setup and pixel processing both contribute to the cost.
    fraction = (done / total + size / required) / 2
    if done == total:
        eta = 'Finalizing...'
    elif elapsed < 3 or done < 5:
        eta = 'Estimating time...'
    else:
        remaining = max(1, round(elapsed * (1 - fraction) / fraction))
        minutes, seconds = divmod(remaining, 60)
        eta = f'About {minutes}m {seconds:02d}s remaining'
    if stored is not None:
        size = stored
    return f'{int(fraction * 1000)}|{done:,} / {total:,} files · {size/2**30:.2f} GiB · {eta}'


def run(args):
    global rom, stage
    rom=(args.dump/'romfs').resolve()
    if not rom.is_dir(): raise ValueError('Select the extracted Switch 1 dump containing romfs/')
    index=(MODEL/'pack.json').read_bytes()
    jobs=[corrections.prepare(r) for r in json.loads(index)]
    mods=args.mods.resolve()
    if mods.is_relative_to(args.dump.resolve()):
        raise ValueError('Choose a mods directory outside the game dump')
    if os.name != 'nt' and not shutil.which('nvcompress') and any('hdr' in j for j in jobs):
        raise FileNotFoundError('nvcompress is required for the BC6H texture')
    mods.mkdir(parents=True,exist_ok=True)
    stage=mods/'.xcde-hd-staging'
    final=mods/NAME
    if final.exists() or linked(final): raise FileExistsError(f'Existing mod preserved at {final}')
    if linked(stage): raise ValueError('Staging directory cannot be a symbolic link')
    stage.mkdir(exist_ok=True)
    if (stage/'build.lock').is_symlink():
        raise ValueError('Unexpected symbolic link for build lock')
    with lock(stage/'build.lock'):
        pause = stage / '.pause'
        stop = stage / '.stop'
        pause.unlink(missing_ok=True)
        stop.unlink(missing_ok=True)
        allowed = {'.pause', '.stop', 'textures', 'checks', 'romfs', 'summary.json', 'build.lock', '.enable-on-install'}
        for f in stage.rglob('*'):
            if linked(f):
                raise ValueError(f'Unexpected staging link: {f}')
            if f.name.startswith('.partial-') and f.is_file():
                f.unlink()
            elif f.parent == stage and f.name not in allowed:
                raise ValueError(f'Unexpected staging file: {f}')
        for sub in ('textures','checks'):
            if (stage/sub).is_symlink(): raise ValueError('Unexpected symbolic link')
            (stage/sub).mkdir(exist_ok=True)
        status=mods/'.xcde-hd-status'
        def progress(msg):
            print(msg,flush=True)
            atomic(status,msg.encode())
        progress('Checking Switch 1 files and disk space...')
        expected={j['key']+'.dds' for j in jobs}
        if not jobs or len(expected)!=len(jobs):raise ValueError('Invalid pack index')
        compressed = {name+'.zst' for name in expected}
        allowed = expected | compressed
        if any(f.name not in allowed for f in (stage/'textures').iterdir()):
            raise ValueError('Staging contains unrelated DDS files')
        # Preflight the dump before dispatching workers.
        for rel in {j['item'][0] for j in jobs}:
            if not (rom/rel).is_file():raise FileNotFoundError(rel)
        need=0
        for row in jobs:
            w,h=row['size']
            need+=148
            for level in range(max(w,h).bit_length()):
                x,y=max(1,w>>level),max(1,h>>level)
                need+=((x+3)//4)*((y+3)//4)*16 if 'hdr' in row else x*y*4
        # Measured 7.43 GiB for this index. Recheck during generation since
        # compressed output varies with the input and library version.
        available = shutil.disk_usage(mods).free + sum(
            f.stat().st_size for f in (stage/'textures').glob('*.dds.zst'))
        if available < min(need, 8 << 30) + (512 << 20):
            raise OSError('Not enough space to generate texture mod')
        variants.create(rom,stage,jobs,atomic)
        progress(f'Building {len(jobs):,} textures')
        start = last_update = time.monotonic()
        size=stored=0
        with ProcessPoolExecutor(args.jobs, mp_context=get_context('spawn' if os.name == 'nt' else 'fork'),
                                 initializer=init_worker, initargs=(rom, stage)) as pool:
            # Limit queued work so pause and stop drain only in-flight files.
            pending = deque()
            submitted = 0
            for n in range(1, len(jobs) + 2):
                if pause.exists() and not stop.exists():
                    wait(pending)
                    paused_at = time.monotonic()
                    fraction = build_status(n - 1, len(jobs), size, need, paused_at - start, stored).split('|')[0]
                    progress(f'{fraction}|Paused. Completed files are saved.')
                    while pause.exists() and not stop.exists():
                        time.sleep(0.15)
                    start += time.monotonic() - paused_at
                if stop.exists():
                    progress('Stopping after current files...')
                    pool.shutdown(wait=True, cancel_futures=True)
                    pause.unlink(missing_ok=True)
                    stop.unlink(missing_ok=True)
                    progress('Stopped. Resume to continue from saved files.')
                    return
                if n > len(jobs):
                    break
                while submitted < len(jobs) and len(pending) < args.jobs:
                    pending.append(pool.submit(generate, jobs[submitted]))
                    submitted += 1
                packed, raw = pending.popleft().result()
                stored += packed
                size += raw
                if n % 64 == 0 and shutil.disk_usage(mods).free < (256 << 20):
                    raise OSError('Low disk space. Free space and resume the build.')
                now = time.monotonic()
                if now - last_update >= 0.5 or n == len(jobs):
                    progress(build_status(n, len(jobs), size, need, now - start, stored))
                    last_update = now
        if size!=need or {p.name for p in (stage/'textures').iterdir()}!=compressed:
            raise ValueError('Incomplete texture set')
        summary=dict(files=len(jobs),entries=sum(len(j['entries']) for j in jobs),bytes=stored, raw_bytes=size, compression="zstd",
                     index=hashlib.sha256(index).hexdigest())
        atomic(stage/'summary.json',json.dumps(summary,indent=2).encode())
        if not args.stage:
            if final.exists() or linked(final): raise FileExistsError(final)
            if getattr(args, 'enable', False):
                atomic(stage/'.enable-on-install', b'upscaled-textures')
            stage.rename(final)
        progress(f"{'Staged' if args.stage else 'Installed'} {len(jobs):,} files for {summary['entries']:,} entries · {stored/2**30:.2f} GiB")

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dump',type=Path)
    parser.add_argument('--mods',type=Path,default=ROOT/'mods')
    parser.add_argument('--jobs',type=int,default=min(6,os.cpu_count() or 1))
    parser.add_argument('--stage',action='store_true',help='Keep completed mod hidden for review')
    parser.add_argument('--enable', action='store_true', help='Request one-time activation by the launcher')
    run(parser.parse_args())
