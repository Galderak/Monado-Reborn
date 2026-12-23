"""Decode only the selected Switch 1 mip and compute Monado's override key."""
import ctypes as C
import os
from functools import lru_cache
import io
from pathlib import Path
import struct
import zlib
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
MODEL = ROOT / 'build/texture-model'
codec = C.CDLL(str(ROOT / ('texture_codec.dll' if os.name == 'nt' else 'build/linux/texture_codec.so')))
codec.linearize.argtypes = [C.c_uint]*3 + [C.c_char_p, C.c_size_t, C.c_void_p, C.c_size_t, C.POINTER(C.c_uint64)]
codec.linearize.restype = C.c_size_t
codec.validate.argtypes = [C.c_char_p, C.c_uint64, C.c_char_p, C.c_size_t] + [C.c_uint]*4

@lru_cache(2)
def stream(file, offsets):
    data = file.read_bytes()
    for pos in offsets:
        if data[pos:pos+4] != b'xbc1':
            raise ValueError(f'Unexpected package layout in {file}')
        size, stored = struct.unpack_from('<II', data, pos+8)
        data = zlib.decompress(memoryview(data)[pos+48:pos+48+stored])
        if len(data) != size:
            raise ValueError(f'Truncated stream in {file}')
    return data

def decode(rom, item, *, padded_bc7=False):
    relative, offsets, pos, w, h, fmt = item
    data = stream(rom / relative, tuple(offsets))
    out = C.create_string_buffer(w*h*4+32)
    key = C.c_uint64()
    raw = data[pos:pos+4*w*h+131072]
    n = codec.linearize(w,h,fmt,raw,len(raw),out,len(out),C.byref(key))
    if not n:
        raise ValueError(f'Invalid texture layout at {relative} + {pos}')
    pixels = out[:n]
    if padded_bc7:
        # img0103 stores complete 4x4 blocks with a byte stride of width * 4.
        if (w,h,fmt) != (285,350,77):
            raise ValueError("Unexpected shadow layout")
        stride = w*4
        used = stride*(h//4)
        w,h = w//4*4,h//4*4
        if any(pixels[used:]) or any(any(pixels[i+w*4:i+stride]) for i in range(0,used,stride)):
            raise ValueError("Unexpected shadow padding")
        pixels = b''.join(pixels[i:i+w*4] for i in range(0,used,stride))
        n = len(pixels)
        if n != w*h or 0 in pixels[::16]:
            raise ValueError("Invalid shadow BC7 block")
    if fmt == 80:
        from hdr import unpack
        return f"{key.value:016x}", unpack(pixels,w,h)
    if fmt in (1,37):
        im = Image.frombytes('L' if fmt==1 else 'RGBA',(w,h),pixels)
    else:
        dxgi = {66:71, 68:77, 73:80, 75:83, 77:98}[fmt]
        header = [124,0x81007,h,w,n,0,1]+[0]*11+[32,4,0x30315844,0,0,0,0,0]+[0x1000,0,0,0,0]+[dxgi,3,0,1,0]
        im = Image.open(io.BytesIO(b'DDS '+struct.pack('<36I',*header)+pixels))
    return f'{key.value:016x}', im.convert('RGBA')
