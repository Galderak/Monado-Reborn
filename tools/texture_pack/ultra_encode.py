"""UltraSharp fusion, mip generation and BC7 encoding for the offline worker."""

import ctypes
import io
import os
import struct
import zlib
from pathlib import Path

import cv2
import ispc_texcomp as bc
import numpy as np
import source
import zstandard
from PIL import Image

cv2.setNumThreads(1)
gain = 1.4
D = Path("build/expansion")
W = Path("build/world")


def decode(item, expected):
    from texture_rom import romfs
    rom = romfs(os.environ["ULTRA_DUMP"]) if "ULTRA_DUMP" in os.environ else Path(os.getenv("ULTRA_ROMFS", "targets/romfs"))
    key, im = source.decode(rom, item)
    if key != expected and item[0].startswith("chr/pc/"):
        from ultra_index import variant_keys

        if expected in variant_keys(read_stream(rom / item[0], item[1]), item):
            return expected, im
    return key, im


def read_stream(file, offsets):
    if len(offsets) != 1:
        raise ValueError("Expected a single texture stream")
    with file.open("rb") as f:
        f.seek(offsets[0])
        header = f.read(48)
        if header[:4] != b"xbc1":
            raise ValueError(f"Unsupported game layout in {file}")
        size, stored = struct.unpack_from("<II", header, 8)
        data = zlib.decompress(f.read(stored))
        if len(data) != size:
            raise ValueError(f"Truncated stream in {file}")
        return data


# Avoid reading multi-gigabyte area archives for each texture.
source.stream = read_stream


def character(key, im, scaled):
    fitted_root = Path(
        os.getenv(
            "ULTRA_FITTED_DIR",
            str(Path(os.environ["ULTRA_MODS"]) / "upscaled-textures"),
        )
    )
    fitted = fitted_root / "textures" / (key + ".dds.zst")
    raw = zstandard.ZstdDecompressor().decompress(fitted.read_bytes())
    base = Image.open(io.BytesIO(raw)).convert("RGBA")
    size = (512, 512) if key in {"25da97303ebb00ae", "4a8d4f6b8794944e"} else base.size
    w, h = size
    if w % 4 or h % 4 or max(size) > 8192:
        raise ValueError("Invalid fitted texture size")
    rgb = cv2.resize(np.asarray(scaled), size, interpolation=cv2.INTER_AREA)
    alpha = cv2.resize(
        np.asarray(im.getchannel("A")), size, interpolation=cv2.INTER_LINEAR
    )
    rgba = np.dstack((rgb, alpha))
    suffix = ".dll" if os.name == "nt" else ".so"
    encoder = ctypes.CDLL(str(Path("build/native-ultra/ultra-bc7" + suffix).resolve()))
    encoder.ultra_blocks.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_void_p,
    ]
    encoder.ultra_blocks.restype = None
    blocks = ctypes.create_string_buffer(w * h)
    encoder.ultra_blocks(rgba.ctypes.data, w, h, blocks)
    detail = Image.frombytes("RGBA", size, blocks.raw, "bcn", (7, "BC7"))
    if detail.size != base.size:
        detail = detail.resize(base.size, Image.Resampling.LANCZOS)
    return fuse(base, detail)


def fuse(b, u):
    f = np.asarray(b, dtype="f")[:, :, :3]
    t = np.asarray(u, dtype="f")[:, :, :3]
    blur = lambda a, s: cv2.GaussianBlur(a, (0, 0), s)
    gray = lambda x: cv2.cvtColor(x, cv2.COLOR_RGB2GRAY)
    y = gray(t)
    z = gray(f)

    def grad(x):
        return cv2.Sobel(x, cv2.CV_32F, 1, 0, scale=0.125), cv2.Sobel(
            x, cv2.CV_32F, 0, 1, scale=0.125
        )

    x1, y1 = grad(y)
    x2, y2 = grad(z)
    strength = blur(cv2.magnitude(x1, y1), 1.25)
    shared = blur(x1 * x2 + y1 * y2, 1.25) / np.sqrt(
        (blur(x1 * x1 + y1 * y1, 1.25) + 3) * (blur(x2 * x2 + y2 * y2, 1.25) + 3)
    )
    edge = np.clip((strength - 1) / 10, 0, 1)
    agree = np.clip(shared, 0, 1)
    # Prefer UltraSharp edges, keep fitted gradients and suppress unsupported detail.
    low = blur(t - f, 3)
    trust = 1 / (1 + (blur(abs(y - z), 1.5) / 32) ** 2)
    detail = (0.35 + 0.64 * agree) * (0.48 + 0.52 * trust)
    broad = 0.15 + 0.73 * edge * agree
    detail += gain * 0.46 * agree * (1 - detail)
    broad += gain * 0.35 * edge * agree * (1 - broad)
    out = f + detail[:, :, None] * (t - f - low) + broad[:, :, None] * low
    out = np.clip(out, np.minimum(f, t) - 1, np.maximum(f, t) + 1)
    result = Image.fromarray(np.uint8(np.clip(out.round(), 0, 255)))
    result.putalpha(b.getchannel("A"))
    return result


def sharpen(im, level):
    if min(im.size) < 16 or level > 3:
        return im
    a = np.asarray(im, dtype="f")
    y = cv2.cvtColor(a[:, :, :3], cv2.COLOR_RGB2GRAY)
    fine = cv2.GaussianBlur(y, (0, 0), 0.85)
    mid = cv2.GaussianBlur(y, (0, 0), 2.1)
    high = cv2.dilate(y, np.ones((3, 3), np.uint8))
    low = cv2.erode(y, np.ones((3, 3), np.uint8))
    span = high - low
    mask = np.clip((span - 2) / 10, 0, 1) * np.clip((a[:, :, 3] - 128) / 127, 0, 1)
    delta = (
        ((y - fine) * 0.93 + (fine - mid) * 0.38)
        * gain
        * mask
        * [1, 0.72, 0.44, 0.2][level]
    )
    delta = np.clip(
        delta, np.maximum(low - y, -18 * gain), np.minimum(high - y, 18 * gain)
    )
    a[:, :, :3] += delta[:, :, None]
    return Image.fromarray(a.round().clip(0, 255).astype("uint8"))


def compress_bc7(im):
    w, h = im.size
    l = max(w, h).bit_length()
    header = (
        [124, 0xA1007, h, w, w * h, 0, l]
        + [0] * 11
        + [32, 4, 0x30315844, 0, 0, 0, 0, 0]
        + [0x401008, 0, 0, 0, 0]
        + [98, 3, 0, 1, 0]
    )
    blob = b"DDS " + struct.pack("<36I", *header)
    for i in range(l):
        a = np.asarray(sharpen(im, i))
        a = np.pad(a, ((0, -h % 4), (0, -w % 4), (0, 0)), mode="edge")
        profile = "fast" if a[:, :, 3].min() >= 254 else "alpha_basic"
        raw = bc.compress_blocks_bc7(
            bc.RGBASurface(a.tobytes(), a.shape[1], a.shape[0]),
            bc.BC7EncSettings.from_profile(profile),
        )
        assert len(raw) == a.shape[0] * a.shape[1]
        blob += raw
        w, h = max(1, w // 2), max(1, h // 2)
        im = im.resize((w, h), Image.Resampling.BOX)
    return blob


def path(k, c):
    if os.getenv("XCDE_AREA_OUTPUT"):
        return Path(os.environ["XCDE_AREA_OUTPUT"]) / (k + ".dds.zst")
    return W / "mods" / ("zzzzzz-" + c + "-ultra") / "textures" / (k + ".dds.zst")


def pad(c, w, h):
    return min(12, w // 4, h // 4) if c == "world" else 0


def encode(k, c, item, file):
    try:
        key, im = decode(item, k)
        assert key == k
        w, h = im.size
        r = pad(c, w, h)
        a = Image.open(file).convert("RGB")
        assert a.size == ((w + 2 * r) * 4, (h + 2 * r) * 4)
        if r:
            a = a.crop((4 * r, 4 * r, 4 * (w + r), 4 * (h + r)))
        diff = np.abs(
            np.asarray(a.resize(im.size), dtype="f")
            - np.asarray(im.convert("RGB"), dtype="f")
        ).mean()
        if diff > 19 and k in ("bb9f0ab392c0ef26", "e333429785dd090e"):
            delta = np.asarray(im.convert("RGB"), dtype="f") - np.asarray(
                a.resize(im.size), dtype="f"
            )
            a = Image.fromarray(
                (
                    np.asarray(a, dtype="f")
                    + cv2.resize(delta, a.size, interpolation=cv2.INTER_CUBIC)
                )
                .round()
                .clip(0, 255)
                .astype("uint8")
            )
            diff = np.abs(
                np.asarray(a.resize(im.size), dtype="f")
                - np.asarray(im.convert("RGB"), dtype="f")
            ).mean()
        if c != "pc" and (
            diff > 19
            or (
                max(v[1] for v in a.getextrema()) == 0
                and np.asarray(im)[:, :, :3].max() > 10
            )
        ):
            raise ValueError((k, diff))
        size = (2 * w, 2 * h)
        if c == "pc":
            q = character(k, im, a)
        else:
            if r:
                b = (
                    Image.fromarray(
                        np.pad(np.asarray(im), ((4, 4), (4, 4), (0, 0)), mode="wrap")
                    )
                    .resize((2 * w + 16, 2 * h + 16), Image.Resampling.BICUBIC)
                    .crop((8, 8, 2 * w + 8, 2 * h + 8))
                )
            else:
                b = im.resize(size, Image.Resampling.BICUBIC)
            u = a.resize(size, Image.Resampling.LANCZOS)
            if r:

                def wrap(img):
                    return Image.fromarray(
                        np.pad(
                            np.asarray(img), ((16, 16), (16, 16), (0, 0)), mode="wrap"
                        )
                    )

                q = fuse(wrap(b), wrap(u)).crop((16, 16, 2 * w + 16, 2 * h + 16))
            else:
                q = fuse(b, u)

        raw = compress_bc7(q)
        data = zstandard.ZstdCompressor(level=5).compress(raw)
        dest = path(k, c)
        tmp = dest.with_suffix(".tmp")
        tmp.write_bytes(data)
        tmp.replace(dest)
        return round(float(diff), 3)
    finally:
        file.unlink(missing_ok=True)
