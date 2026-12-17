"""Preserve normalized UVs and source channels on overrides with unsafe fits."""
from functools import lru_cache
from pathlib import Path
import math
from PIL import Image


@lru_cache(maxsize=1)
def flagged_keys():
    path = Path(__file__).resolve().parents[2] / 'build/reviewed_keys.txt'
    return frozenset(path.read_text().split())


def correction(row):
    """Return a versioned reason for invalidating a cached fitted output."""
    kind = row.get('finish', {}).get('type')
    # Preserve the special decoder for padded BC7, the HDR path and the
    # intentional repair of a corrupted source burst.
    if 'hdr' in row or kind in ('shadow_stride', 'burst'):
        return None
    # These 50px BC7 strips have two padded rows. The fitted profiles
    # already compensate for the block layout in the native sampler.
    if row['id'] in range(6467, 6473):
        return None
    if row['id'] == 5930:
        return 'enemy nameplate mask'
    if row['id'] in (6293, 6294):
        return 'main menu transition masks'
    if row.get('mode') == 'trim':
        return 'cropped edges'
    if kind == 'donor':
        return 'alternate outfit palette'
    if row['item'][0].startswith('chr/obj/oj91'):
        return 'flashback exposure and framing'
    if row.get('interface', {}).get('mode') in ('mirror X', 'mirror XY', 'atlas first rows'):
        return 'sprite duplication or missing rows'
    if row.get('menu_fit', {}).get('shape') == 'reflect':
        return 'reflected layout'
    if row['key'] in flagged_keys():
        return 'channel or local drift'
    return None


def prepare(row):
    if 'source_scale_v1' in row:
        return row
    reason = correction(row)
    if not reason:
        return row
    w, h = row['item'][3:5]
    # The game still samples the full Switch 1 rectangle. Keep texel centers
    # and atlas boundaries on an integer grid even for previously trimmed DDSs.
    factor = min(4, max(2, round(math.sqrt(math.prod(row['size']) / (w*h)))))
    # These thin masks and HUD strips rely on straight-channel hardware
    # interpolation. Odd scale aligns every original texel center exactly.
    if row['id'] in {5930, 6293, 6294, 6478, 6648, 6649, 6791, 10231}:
        return dict(row, size=[3*w, 3*h], source_scale_v1='linear grid')
    return dict(row, size=[factor*w, factor*h], source_scale_v1=reason)


def render(im, row):
    size = tuple(row['size'])
    if row.get('source_scale_v1') == 'linear grid':
        return Image.merge('RGBA', [c.resize(size, Image.Resampling.BILINEAR)
                                    for c in im.split()])
    if row['data']:
        # A is a material input, not opacity. Never multiply one plane by another.
        return Image.merge('RGBA', [c.resize(size, Image.Resampling.BICUBIC)
                                    for c in im.split()])
    # Pillow filters RGBA in premultiplied space, avoiding colored fringes.
    return im.resize(size, Image.Resampling.BICUBIC)
