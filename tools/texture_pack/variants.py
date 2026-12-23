"""Give identical surfaces used in different packages separate local override keys."""
from collections import defaultdict
import hashlib
import struct
import ctypes as C
import os
from source import MODEL, decode, stream


def compress_stream(data):
    # The arm streams have fixed byte budgets. Use the same zlib-ng encoder
    # as the fitted recipes even when Python embeds its own zlib.
    lib = C.CDLL("libzlib1.dll" if os.name == "nt" else "libz.so.1")
    lib.compressBound.argtypes = [C.c_ulong]
    lib.compressBound.restype = C.c_ulong
    lib.compress2.argtypes = [C.c_void_p, C.POINTER(C.c_ulong), C.c_char_p,
                              C.c_ulong, C.c_int]
    n = C.c_ulong(lib.compressBound(len(data)))
    buf = C.create_string_buffer(n.value)
    if lib.compress2(buf, C.byref(n), bytes(data), len(data), 9):
        raise ValueError("Could not compress texture stream")
    return buf[:n.value]


def checksum(data):
    table=struct.unpack('<256I',(MODEL/'xbc-table.bin').read_bytes())
    value=len(data)
    for byte in data:
        value=table[(value^byte)&255]^(value>>8)
    return value


def create(rom, stage, jobs, write=None):
    files=defaultdict(list)
    for row in jobs:
        if 'variant' in row:
            files[row['item'][0]].append(row)
    for path,rows in files.items():
        src=(rom/path).read_bytes()
        offsets=tuple(rows[0]['item'][1])
        data=bytearray(stream(rom/path,offsets))
        for row in rows:
            spec=row['variant']
            if hashlib.sha256(src).hexdigest()!=spec['sha']:
                raise ValueError('Wrong source package '+path)
            if tuple(row['item'][1]) != offsets:
                raise ValueError('Mixed streams for '+path)
            pos = row['item'][2]
            if 'endpoint' in spec:
                # A BC1 block with all selectors zero never samples endpoint 1.
                delta = spec['endpoint']
                if (row['item'][5] != 66 or delta % 8 != 2 or
                        data[pos+delta+2:pos+delta+6] != bytes(4)):
                    raise ValueError('Expected an unused BC1 endpoint')
            else:
                delta = spec['padding']
            data[pos+delta] ^= 1
        if offsets:
            start = offsets[0]
            if len(offsets) != 1 or checksum(stream(rom/path,offsets)) != struct.unpack_from('<I',src,start+16)[0]:
                raise ValueError('Unsupported archive '+path)
            compressed = compress_stream(data)
            # Preserve the surrounding MSRD streams and their absolute offsets.
            stored = struct.unpack_from('<I', src, start+12)[0]
            end = start+48+stored if start else len(src)
            if start+48+len(compressed)>end or end>len(src):
                raise ValueError('Oversized archive '+path)
            header = bytearray(src[start:start+48])
            struct.pack_into('<II',header,12,len(compressed),checksum(data))
            data = src[:start]+header+compressed+bytes(end-start-48-len(compressed))+src[end:]
        dest=stage/'romfs'/path
        if stage.resolve() not in dest.resolve().parents or dest.is_symlink():
            raise ValueError('Unexpected output path')
        if write:
            dest.parent.mkdir(parents=True,exist_ok=True)
            write(dest,data)
            stream.cache_clear()
        if dest.read_bytes()!=data:
            raise ValueError('Unexpected package override '+path)
        for row in rows:
            key,image=decode(stage/'romfs',row['item'])
            if key!=row['key'] or hashlib.sha256(image.tobytes()).hexdigest()!=row['sha']:
                raise ValueError('Package variant altered source pixels or has wrong key '+path)
    directory=stage/'romfs'
    if directory.exists() and {p.relative_to(directory).as_posix() for p in directory.rglob('*') if p.is_file()}!=set(files):
        raise ValueError('Unexpected package files')
