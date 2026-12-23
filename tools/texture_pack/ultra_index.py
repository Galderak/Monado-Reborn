"""Discover descriptors locally. Only version-check hashes travel with the worker."""

import ctypes as C
import json
import struct
import zlib
from hashlib import sha256
from pathlib import Path

GROUPS = {
    "pc": "characters",
    "heads": "characters",
    "wp": "weapons",
    "np": "npcs",
    "en": "enemies",
    "obj": "props",
    "world": "world",
    "detail": "world",
}
TYPES = {
    "pc": ("pc", "heads", "scene"),
    "obj": ("obj", "scene"),
    "np": ("np", "scene"),
    "en": ("en",),
    "wp": ("wp",),
    "map": ("world", "detail"),
}


def version(*values):
    return sha256(json.dumps(values, separators=(",", ":")).encode()).hexdigest()


def references(catalog, aliases):
    return [
        {
            version(recipe[0], k, recipe[2]): digest
            for k, (_, _, recipe, digest) in catalog.items()
        },
        sorted(version(lo, hi) for lo, hi in aliases.items()),
    ]


def block(f, offset):
    f.seek(offset)
    header = f.read(48)
    size, stored = struct.unpack_from("<II", header, 8)
    if header[:4] != b"xbc1" or max(size, stored) > 256 << 20:
        raise ValueError(f"Unsupported stream in {f.name}")
    data = zlib.decompressobj().decompress(f.read(stored), size + 1)
    if len(data) != size:
        raise ValueError(f"Invalid stream in {f.name}")
    return data


def dimensions(data, end):
    if end < 40 or end > len(data) or data[end - 4 : end] != b"LBIM":
        raise ValueError("Missing texture footer")
    w, h, _, _, fmt = struct.unpack_from("<5I", data, end - 32)
    return w, h, fmt


def entries(f, group, file=None):
    if group == "map":
        header = (file or Path(f.name)).with_suffix(".wismhd").read_bytes()
        if header[:4] != b"DMSM":
            return
        count, start = struct.unpack_from("<II", header, 0x58)
        for i in range(count):
            off, _, high, _, kind = struct.unpack_from("<5I", header, start + 20 * i)
            if kind != 32:
                continue
            data = block(f, off)
            w, h, fmt = dimensions(data, len(data))
            yield off, 0, w, h, fmt, high, data
        count, start = struct.unpack_from("<II", header, 0x90)
        for i in range(count):
            (off,) = struct.unpack_from("<I", header, start + i * 8)
            data = block(f, off)
            n, base = struct.unpack_from("<II", data)
            for j in range(n):
                typ, length, pos = struct.unpack_from("<3I", data, base + j * 16)
                if typ & 0xFFFF0000 == 0x200000:
                    yield off, pos, *dimensions(data, pos + length), 0, data
    else:
        header = f.read(96)
        if header[:4] != b"DRSM":
            return

        def number(at):
            f.seek(at)
            return struct.unpack("<I", f.read(4))[0]

        streams = 16 + number(36)
        table = 16 + number(28) + 20 * number(60)
        count = number(64)
        if not count:
            return
        off = number(streams + 12 * number(56) + 8)
        data = block(f, off)
        for j in range(count):
            f.seek(table + 20 * j)
            pos, length, index, kind = struct.unpack("<IIHH", f.read(12))
            if kind != 3:
                continue
            high = number(streams + 12 * (index - 1) + 8) if index else 0
            yield off, pos, *dimensions(data, pos + length), high, data


def key(data, pos, w, h, fmt):
    from source import codec

    if not (0 < w <= 8192 and 0 < h <= 8192):
        raise ValueError("Invalid texture dimensions")
    out = C.create_string_buffer(w * h * 4 + 32)
    result = C.c_uint64()
    raw = data[pos : pos + len(out) + 131072]
    if not codec.linearize(w, h, fmt, raw, len(raw), out, len(out), C.byref(result)):
        return None
    return f"{result.value:016x}"


# The fitted generator distinguishes two identical arm surfaces using unused
# BC1 endpoints. Derive their local override keys without altering the dump.
def variant_keys(data, item):
    _, _, pos, w, h, fmt = item
    if (w, h, fmt) != (512, 256, 66):
        return
    for delta in (26, 50):
        offset = pos + delta
        if data[offset + 2 : offset + 6] == bytes(4):
            candidate = bytearray(data)
            candidate[offset] ^= 1
            yield key(bytes(candidate), pos, w, h, fmt)


def discover(rom, checks, progress):
    refs, links = checks
    links = set(links)
    catalog, aliases = {}, {}
    for group, types in TYPES.items():
        files = sorted(
            (rom / "map").glob("*.wismhd")
            if group == "map"
            else (rom / "chr" / group).glob("*.wismt")
        )
        for i, file in enumerate(files):
            if i % 16 == 0:
                progress(f"Checking {group} files {i + 1} / {len(files)}")
            if group == "map":
                file = file.with_suffix(".wismda")
            relative = file.relative_to(rom).as_posix()
            with file.open("rb") as f:
                for off, pos, w, h, fmt, high, data in entries(f, group, file):
                    if fmt not in (37, 66, 68, 77):
                        continue
                    if high:
                        pixels = block(f, high)
                        k = key(pixels, 0, w * 2, h * 2, fmt)
                        low = key(data, pos, w, h, fmt)
                        if version(low, k) in links:
                            aliases[low] = k
                        item = [relative, [high], 0, w * 2, h * 2, fmt]
                    else:
                        pixels = data
                        k = key(data, pos, w, h, fmt)
                        item = [relative, [off], pos, w, h, fmt]
                    if group == "pc" and not refs.get(version("pc", k, item)):
                        for candidate in variant_keys(pixels, item):
                            if version("pc", candidate, item) in refs:
                                k = candidate
                                break
                    for typ in types:
                        digest = refs.get(version(typ, k, item))
                        if digest:
                            category = GROUPS[group if typ == "scene" else typ]
                            catalog[k] = [category, "", [typ, "", item], digest]
    if len(catalog) != len(refs) or len(aliases) != len(links):
        raise ValueError(
            f"Unsupported dump. Matched {len(catalog)}/{len(refs)} textures and {len(aliases)}/{len(links)} aliases."
        )
    return [catalog, aliases]
