"""Linear float BC6H preview. The high-dynamic-range path never uses RGBA8."""
import ctypes as C
from pathlib import Path
import struct
import subprocess
import os
from tempfile import TemporaryDirectory
import numpy as np
from source import MODEL
from finish import vision

decode = C.CDLL(str(MODEL/'libhdr.so')).bc6_decode
decode.argtypes = [C.c_char_p, C.c_size_t, C.c_size_t, C.c_void_p]
decode.restype = None


def unpack(raw,w,h):
    if len(raw) != w*h or w%4 or h%4:
        raise ValueError('Expected complete BC6H blocks')
    result = np.empty((h,w,3),'<f2')
    decode(raw,w,h,result.ctypes.data)
    return result.astype('f')


def compress(x):
    h,w = x.shape[:2]
    with TemporaryDirectory() as d:
        head=[124,0x100f,h,w,w*8,0,1]+[0]*11+[32,4,113,0,0,0,0,0]+[0x1000,0,0,0,0]
        buf=np.ones((h,w,4),'<f2')
        buf[:,:,:3]=x
        if os.name == 'nt':
            import ispc_texcomp as tex
            surface = tex.RGBASurface(buf.tobytes(), w, h, w * 8)
            encoded = tex.compress_blocks_bc6h(surface, tex.BC6HEncSettings.from_profile('slow'))
            if len(encoded) != h * w:
                raise ValueError('Invalid BC6H block count')
            return np.frombuffer(encoded, dtype='V16').copy()
        (Path(d)/'data.dds').write_bytes(b'DDS '+struct.pack('<31I',*head)+buf.tobytes())
        subprocess.run(['nvcompress','-silent','-float','-nocuda','-nomips','-bc6','-dds10',
                        'data.dds','test.dds'],cwd=d,check=True)
        raw=(Path(d)/'test.dds').read_bytes()
        if len(raw)!=148+h*w or struct.unpack_from('<I',raw,128)[0]!=95:
            raise ValueError('Invalid BC6H compressor output')
        return np.frombuffer(raw[148:],dtype='V16').copy()


def encode(x):
    height,width=x.shape[:2]
    x=np.pad(x,((0,-height%4),(0,-width%4),(0,0)),mode='edge')
    h,w=x.shape[:2]
    data=compress(x)
    for step in range(10):
        pixels=unpack(data.tobytes(),w,h)
        bad=((pixels>1.7421875)|~np.isfinite(pixels)).reshape(h//4,4,w//4,4,3).any((1,3,4)).ravel()
        if not bad.any():
            return data.tobytes()
        # Re-encode only blocks whose compressed endpoints created bright spikes.
        blocks=x.reshape(h//4,4,w//4,4,3).transpose(0,2,1,3,4).reshape(-1,4,4,3)[bad]
        blocks=np.pad(blocks,((0,-len(blocks)%32),(0,0),(0,0),(0,0)),mode='edge')
        strip=blocks.reshape(-1,32,4,4,3).transpose(0,2,1,3,4).reshape(-1,128,3)
        data[bad]=compress(strip*(.95-.08*step))[:bad.sum()]
    raise ValueError('BC6H highlight check failed')


def render(im,row):
    cv=vision()
    w,h=row['size']
    levels=max(w,h).bit_length()
    header=[124,0xa1007,h,w,w*h,0,levels]+[0]*11+[32,4,0x30315844,0,0,0,0,0]+[0x401008,0,0,0,0]+[95,3,0,1,0]
    parts=[b'DDS '+struct.pack('<36I',*header)]
    x=im.clip(0,1.2)
    result=np.empty((h,w,3),'f')
    for phase,weights in enumerate(row['hdr']):
        result[phase//2::2,phase%2::2]=cv.filter2D(x,-1,np.array(weights).reshape(5,5),
                                                  borderType=cv.BORDER_REPLICATE)
    result=result.clip(0,1.2)
    for m in range(levels):
        if m:
            result=cv.resize(result,(max(1,w>>m),max(1,h>>m)),interpolation=cv.INTER_AREA)
        parts.append(encode(result))
    return b''.join(parts)
