"""Small Switch 1 only transforms for the final texture groups."""
import sys
import numpy as np
from PIL import Image, ImageFilter
import reconstruction as rec
from source import MODEL


def vision():
    # The local bundle provides the same OpenCV version used to fit the scenes.
    if str(MODEL / 'vision') not in sys.path:
        sys.path.insert(0, str(MODEL / 'vision'))
    import cv2
    cv2.setNumThreads(1)
    return cv2


def sprite(im, size, spec):
    mode, cfg = spec['method'], spec['recipe']
    base = im.resize(size, Image.Resampling.BILINEAR)
    if mode.startswith('aligned'):
        out = rec.menu(im, size, cfg['config'])
        if 'opacity' in mode:
            out.putalpha(base.getchannel('A'))
        return out
    w, h = size
    y, x = np.indices((h, w))
    if mode == 'strip with end caps':
        kernel, delta, margin, alpha = cfg
        color = im.convert('RGB').resize(size, Image.Resampling[kernel])
        a = np.array(base)
        a[:, :, :3] = (np.asarray(color, dtype='i2') + delta).clip(0, 255)
        a[:, :, 3] = np.asarray(alpha)[:, None]
        cap = np.minimum(x, w-1-x) < margin
        a[cap] = np.asarray(base)[cap]
        return Image.fromarray(a)
    if mode == 'radial lighting':
        cy, step, (offset, slope) = cfg
        radius = np.rint(np.hypot(y-cy, x-(w-1)/2)*step).astype(int)
        samples = np.asarray(offset)[radius] + np.asarray(slope)[radius]*((y-cy)/32)[..., None]
        return rec.from_premultiplied(samples)
    if mode == 'symmetric filter':
        radius, _, _, gain, coef = cfg
        dx, dy = 1-2*(x%2), 1-2*(y%2)
    elif mode == 'shared 2x filter':
        radius, _, gain, coef = cfg
        dx = dy = 1
    else:
        raise ValueError(mode)
    pixels = np.asarray(im.convert('RGBa'), 'f')
    prior = np.asarray(base.convert('RGBa'), 'f')
    taps = range(-radius, radius+1)
    features = np.stack([pixels[(y//2+j*dy).clip(0, im.height-1),
                                (x//2+k*dx).clip(0, im.width-1)]
                         for j in taps for k in taps], -1) - prior[..., None]
    if mode == 'symmetric filter':
        delta = features @ np.asarray(coef)
    else:
        pred = prior.copy()
        for phase in range(4):
            region = np.s_[phase//2::2, phase%2::2]
            pred[region] += (features[region] @ np.asarray(coef[phase])).clip(-96, 96)
        delta = pred-prior
    out = rec.from_premultiplied(prior + gain*delta)
    if spec.get('fold'):
        # Keep the native sprite bounds. Fold filter spill into the last covered texels.
        l, t, r, b = [v*2 for v in im.getchannel('A').point(lambda k: 255 if k>=128 else 0).getbbox()]
        a = np.array(out.getchannel('A'), 'i2')
        old = a.copy()
        if t: a[t] += old[t-1]
        if b<h: a[b-1] += old[b]
        if l: a[:, l] += old[:, l-1]
        if r<w: a[:, r-1] += old[:, r]
        a[(x<l)|(x>=r)|(y<t)|(y>=b)] = 0
        out.putalpha(Image.fromarray(a.clip(0, 255).astype('B')))
    return out


def scene(im, size, spec):
    cv = vision()
    w, h = size
    x = np.array(im.convert('RGB'))
    if spec['mode'] == 'align':
        matrix = np.array(spec['M']) * np.array([[w/1280], [h/720]])
        x = cv.warpAffine(x, matrix, size, flags=cv.INTER_CUBIC, borderMode=cv.BORDER_REPLICATE)
    else:
        x = cv.resize(x, size, interpolation=cv.INTER_LINEAR)
    coef = np.asarray(spec['coeff'], 'f')
    # Evaluate the spatial color transform in bands to bound memory use.
    for j in range(0, h, 64):
        v, u = np.mgrid[j:min(j+64,h), :w].astype('f')
        v, u = v*2/h-1, u*2/w-1
        z = x[j:j+64].astype('f')/255
        terms = [z, np.ones_like(z[..., :1]), z*z, z*z*z]
        for degree in range(1, spec['degree']+1):
            for power in range(degree+1):
                f = (u**power * v**(degree-power))[..., None]
                terms.extend([f, z*f])
        x[j:j+64] = np.rint((np.concatenate(terms, -1) @ coef).clip(0,1)*255)
    out = Image.fromarray(x)
    out.putalpha(im.getchannel('A').resize(size, Image.Resampling.BILINEAR))
    return out


def cutout(im, size, spec):
    planes = list(im.split())
    result = []
    for channel, c in enumerate(planes):
        linear = c.resize(size, Image.Resampling.BILINEAR)
        if channel == 3:
            result.append(linear)
            continue
        a = np.asarray(linear, 'f')
        high = np.asarray(linear.filter(ImageFilter.MaxFilter(3)), 'f')
        low = np.asarray(linear.filter(ImageFilter.MinFilter(3)), 'f')
        s = np.asarray(c.resize(size, Image.Resampling[spec['mode']]), 'f')
        s = 127.5 + (s-127.5)*spec['sharp']
        s = np.where(a>127, np.maximum(128,s), np.minimum(127,s))
        z = np.where(high-low>64, s.round().clip(0,255), a)
        result.append(Image.fromarray(z.astype('B')))
    return Image.merge('RGBA', result)


def atlas(im, size, spec):
    out = Image.new('RGBA', size)
    for cell in spec['cells']:
        col, row = cell['cell']%7, cell['cell']//7
        _, mode, gain = cell['trial']
        tile = im.crop((32*col,32*row,32*col+32,32*row+32))
        tile = tile.resize((64,64), Image.Resampling[mode])
        if gain != 1:
            p = np.asarray(tile.convert('RGBa'),'f')
            alpha = p[:,:,3:]
            coverage = np.clip(127.5+(alpha-127.5)*gain,0,255)
            tile = rec.from_premultiplied(p*(coverage/np.maximum(alpha,1)))
        out.paste(tile,(64*col,64*row))
    return out


def validate_inputs(rom, row):
    """Check all additional Switch 1 inputs, even on a resumed build."""
    from hashlib import sha256
    from source import decode
    for alias in row.get('aliases', []):
        key, image = decode(rom, alias)
        if key != row['key'] or sha256(image.tobytes()).hexdigest() != row['sha']:
            raise ValueError('Shared source changed in '+alias[0])
    spec = row.get('finish', {})
    if spec.get('type') == 'shadow_stride':
        return decode(rom, row['item'], padded_bc7=True)[1]
    if 'companion' in spec:
        image = decode(rom, spec['companion'])[1]
        if sha256(image.tobytes()).hexdigest() != spec['sha']:
            raise ValueError('Unexpected companion for '+row['item'][0])
        return image


def fabric(im, size, mask, cfg):
    cv = vision()
    mode, sigma, strength, curve = cfg
    inside = np.asarray(mask.getchannel(0)) >= 128
    if mask.size != im.size or not inside.any():
        raise ValueError('Invalid fabric cutout')
    _, labels = cv.distanceTransformWithLabels(
        np.uint8(~inside), cv.DIST_L2, 5, labelType=cv.DIST_LABEL_PIXEL)
    palette = np.zeros((labels.max()+1,3), 'f')
    palette[labels[inside]] = np.asarray(im.convert('RGB'))[inside]
    up = cv.resize(palette[labels], size, interpolation=mode)
    rgb = up + strength*(up-cv.GaussianBlur(up, (0,0), sigma))
    if curve:
        intensity = rgb.mean(-1)
        bins = np.linspace(120,255,len(curve))-2.5
        adjust = np.stack([np.interp(intensity, bins, v) for v in np.asarray(curve).T], -1)
        rgb = rgb+adjust.clip(-10,10)
    out = Image.fromarray(rgb.round().clip(0,255).astype('B'))
    out.putalpha(im.getchannel('A').resize(size, Image.Resampling.BILINEAR))
    return out


def bounded_material(im, size, recipes):
    if size != (im.width*2, im.height*2):
        raise ValueError('Expected 2x material')
    v,u = np.indices(size[::-1])
    dx,dy = 2*(u%2)-1, 2*(v%2)-1
    planes = []
    for j,ch in enumerate(im.split()):
        base = ch.resize(size,Image.Resampling.BILINEAR)
        if j < len(recipes):
            radius,cap,gain,coeff = recipes[j]
            x,low = np.asarray(base,'f'),np.asarray(ch,'f')
            offsets = range(-radius,radius+1)
            features = np.stack([low[(v//2+dy*k).clip(0,im.height-1),
                                     (u//2+dx*l).clip(0,im.width-1)]-x
                                 for k in offsets for l in offsets],-1)
            delta = features @ np.array(coeff,'f')
            z = np.rint(x+gain*delta.clip(-cap,cap)).clip(*ch.getextrema())
            base = Image.fromarray(z.astype('B'))
        planes.append(base)
    return Image.merge('RGBA',planes)


def render(im, row, companion=None):
    spec = row['finish']
    size = tuple(row['size'])
    if spec['type'] == 'donor':
        if companion.size != size:
            raise ValueError('Invalid arm donor dimensions')
        return companion
    if spec['type'] == 'shadow_stride':
        cv = vision()
        v,u = np.indices((size[1],companion.width*2),dtype='f')
        alpha = cv.remap(np.array(companion.getchannel('A'),'f'), (u+.5)/2-.5, (v+.5)/2-.5,
                         cv.INTER_LINEAR,borderMode=cv.BORDER_REPLICATE)
        out = Image.new('RGBA',size)
        out.putalpha(Image.fromarray(np.pad(alpha.round().astype('B'), ((0,0),(0,size[0]-alpha.shape[1])),mode='edge')))
        return out
    if spec['type'] == 'burst':
        pixels = np.array(im)
        pixels[-2:] = pixels[-3]
        return Image.fromarray(pixels).resize(size,Image.Resampling.LANCZOS)
    if spec['type'] == 'fabric':
        return fabric(im,size,companion,spec['cfg'])
    if spec['type'] == 'bounded_material':
        return bounded_material(im,size,spec['recipes'])
    if spec['type'] == 'glow':
        cv = vision()
        x, y = spec['sigma']
        pixels = np.array(im.resize(size, Image.Resampling.BICUBIC).convert('RGBa'), 'f')
        filtered = cv.GaussianBlur(pixels, (0, 0), sigmaX=x, sigmaY=y)
        return rec.from_premultiplied(filtered * spec['gain'])
    if spec['type'] == 'belt':
        rgb = im.convert('RGB').resize(size, Image.Resampling.BILINEAR)
        lut = np.interp(np.arange(256), np.linspace(0,255,17), spec['curve']).round().astype('B')
        out = rgb.point(lut.tolist()*3)
        out.putalpha(im.getchannel(3).resize(size, Image.Resampling.BILINEAR))
        return out
    if spec['type'] == 'bar':
        out = Image.new('RGBA', size, tuple(spec['rgb']))
        out.putalpha(Image.fromarray(np.repeat(np.array(spec['alpha'], 'B')[:,None],size[0],1)))
        return out
    return {'scene':scene,'mask':cutout,'sprite':sprite,'atlas':atlas}[spec['type']](im,size,spec)
