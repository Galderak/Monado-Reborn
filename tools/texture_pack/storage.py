"""A single bounded Zstandard frame containing an unmodified DDS and all its mips."""
import ctypes as C
import os

_lib = C.CDLL("libzstd.dll" if os.name == "nt" else "libzstd.so.1")
_ptr, _size = C.c_void_p, C.c_size_t
LIMIT = 256 << 20


def _function(name, result, *args):
    func = getattr(_lib, 'ZSTD_' + name)
    func.argtypes = args
    func.restype = result
    return func


_bound = _function('compressBound', _size, _size)
_compress = _function('compress', _size, _ptr, _size, _ptr, _size, C.c_int)
_content = _function('getFrameContentSize', C.c_ulonglong, _ptr, _size)
_frame = _function('findFrameCompressedSize', _size, _ptr, _size)
_decompress = _function('decompress', _size, _ptr, _size, _ptr, _size)


def encode(data):
    if not 128 <= len(data) <= LIMIT:
        raise ValueError('Invalid DDS size')
    dest = C.create_string_buffer(_bound(len(data)))
    n = _compress(dest, len(dest), data, len(data), 3)
    if n > min(len(dest), LIMIT):
        raise ValueError('Zstandard compression failed or exceeded the loader limit')
    return dest[:n]


def decode(data):
    n = _content(data, len(data))
    if not 128 <= n <= LIMIT or _frame(data, len(data)) != len(data):
        raise ValueError('Invalid or oversized Zstandard frame')
    dest = C.create_string_buffer(n)
    if _decompress(dest, n, data, len(data)) != n:
        raise ValueError('Invalid Zstandard payload')
    return dest.raw
