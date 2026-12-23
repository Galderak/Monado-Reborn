"""Switch 1 inference for fitted menu sprites and independently sampled material channels."""
import numpy as np
from PIL import Image


def fit_plane(plane, weights):
    """Apply a bounded 3x3 residual. The final coefficient multiplies a constant of 64."""
    if not weights:
        return plane
    h, w = plane.shape
    p = np.pad(plane, 1, mode="edge")
    d = sum(weights[3*j+k] * p[j:j+h, k:k+w] for j in range(3) for k in range(3))
    return plane + (d + 64 * weights[9]).clip(-40, 40)


def menu(im, size, recipe):
    w, h = size
    shape, params = recipe["shape"], recipe["params"]
    method = recipe["method"].split()
    if shape == "initial":
        extent, (x, y), kernel = params
        z = im.resize(tuple(extent), Image.Resampling[kernel]).crop((x, y, x+w, y+h))
    else:
        if shape == "reflect":
            pair = Image.new("RGBA", (2*im.width, im.height))
            pair.paste(im)
            pair.paste(im.transpose(Image.Transpose.FLIP_LEFT_RIGHT), (im.width, 0))
            im = pair
        elif shape != "normal":
            raise ValueError(f"Unknown UI shape {shape}")
        sx, tx, sy, ty = params
        z = im.transform(size, Image.Transform.AFFINE, (sx, 0, tx, 0, sy, ty),
                         Image.Resampling[method[0]])
    if not recipe["coeff"]:
        return z
    # The regression uses premultiplied samples, including for the transparent border.
    rgba = np.array(z.convert("RGBa"), dtype=np.float32)
    for c, weights in enumerate(recipe["coeff"]):
        if (c == 3 and method[-1] == "rgb") or (c < 3 and method[-1] == "a"):
            continue
        rgba[:, :, c] = fit_plane(rgba[:, :, c], weights)
    out = np.rint(rgba).clip(0, 255).astype(np.uint8)
    out[:, :, :3] = np.minimum(out[:, :, :3], out[:, :, 3:])
    return Image.frombytes("RGBa", size, out.tobytes()).convert("RGBA")


def plane(channel, size, recipe):
    if "phase" in recipe:
        return material_phase(channel, size, recipe)
    # A packed channel may have a lower native resolution than the other planes.
    native = tuple(recipe.get("size", size))
    data = channel.resize(native, Image.Resampling[recipe["kernel"]])
    if "bounded" in recipe:
        # Keep the source encoding when the reference uses a different value range.
        kernel, gain = recipe["bounded"]
        base = np.asarray(data, dtype="f")
        sharp = np.asarray(channel.resize(native, Image.Resampling[kernel]), dtype="f")
        result = np.rint(base + gain * np.clip(sharp - base, -12, 12))
        data = Image.fromarray(result.clip(*channel.getextrema()).astype("B"))
    if recipe.get("weights"):
        values = fit_plane(np.asarray(data, dtype=np.float32), recipe["weights"])
        data = Image.fromarray(np.rint(values).clip(0, 255).astype(np.uint8))
    if native != size:
        # Keep the coarser mip faithful to its fit while interpolating the finer level.
        fine = data.resize(size, Image.Resampling.BICUBIC)
        low = fine.resize(native, Image.Resampling.BOX)
        delta = np.asarray(data, dtype="f") - np.asarray(low, dtype="f")
        correction = Image.fromarray(delta).resize(size, Image.Resampling.NEAREST)
        data = Image.fromarray((np.asarray(fine, dtype="f") + np.asarray(correction))
                               .clip(0, 255).astype(np.uint8))
    return data


def render(im, row):
    size = tuple(row["size"])
    if "interface" in row:
        return interface(im, size, row["interface"])
    if "menu_fit" in row:
        return menu(im, size, row["menu_fit"])
    # Correspondence with the other edition is resolved at fit time only.
    # Preserve all four Switch 1 slots, even for partial matches.
    return Image.merge("RGBA", [plane(c, size, spec)
                                for c, spec in zip(im.split(), row["planes"], strict=True)])


def material_phase(channel, size, recipe):
    """Add a learned correction for each position in a 2x or 4x output tile."""
    w, h = channel.size
    scale = size[0] // w
    if scale not in (2, 4) or size != (w * scale, h * scale):
        raise ValueError("Invalid scale for material filter")
    padded = np.pad(np.asarray(channel, dtype="f"), 1, mode="edge")
    windows = np.lib.stride_tricks.sliding_window_view(padded, (3, 3))
    features = windows.reshape(w*h, 9)
    features = features - features[:, 4:5]
    delta = features @ np.asarray(recipe["phase"], dtype="f")
    delta = delta.reshape(h, w, scale, scale).transpose(0, 2, 1, 3).reshape(size[::-1])
    base = np.asarray(channel.resize(size, Image.Resampling.BILINEAR), dtype="f")
    result = np.rint(base + recipe["gain"] * delta.clip(-20, 20))
    return Image.fromarray(result.clip(0, 255).astype("B"))


def from_premultiplied(samples):
    data = np.rint(samples).clip(0, 255).astype("B")
    data[:, :, :3] = np.minimum(data[:, :, :3], data[:, :, 3:])
    return Image.frombytes("RGBa", data.shape[1::-1], data.tobytes()).convert("RGBA")


def tutorial_panel(source, size):
    """All regional tutorial cards use the same backing plate and soft shadow."""
    if size != (1024, 608):
        raise ValueError("Unexpected tutorial frame")
    y, x = np.ogrid[:608, :1024]
    dx = np.maximum(abs(x - 511.5) - 480, 0)
    dy = np.maximum(abs(y - 291.5) - 268, 0)
    plate = np.clip(.5 - (np.hypot(dx, dy) - 4) * .55, 0, 1)
    sx = np.maximum(abs(x - 511.5) - 464, 0) / 17
    sy = np.maximum(abs(y - 308) - 256, 0) / 17
    shadow = .59 * np.exp(-.5 * (sx**2 + sy**2))
    alpha = np.rint(255 * np.maximum(plate, shadow))
    pixels = np.array(source.resize(size, Image.Resampling.LANCZOS).convert("RGBa"))
    pixels[:, :, 3] = np.maximum(alpha, pixels[:, :, 3])
    return from_premultiplied(pixels)


def extend_corner(source, size, config):
    width, offset, weights = config
    pixels = np.asarray(source.resize((width, width), Image.Resampling.BICUBIC).convert("RGBa"))

    def indices(n, reverse):
        p = (np.arange(n) - offset).clip(0, width - 1)
        return width - 1 - p[::-1] if reverse else p

    alpha = pixels[:, :, 3]
    x = indices(size[0], alpha[:, 0].mean() > alpha[:, -1].mean())
    y = indices(size[1], alpha[0].mean() > alpha[-1].mean())
    corner = from_premultiplied(pixels[y[:, None], x])
    return menu(corner, size, dict(shape="normal", method="NEAREST ridge rgba",
                                   params=[1, 0, 1, 0], coeff=weights))


def ui_phase(source, size, offset, weights):
    """One 5x5 filter per output phase and premultiplied color component."""
    pixels = np.asarray(source.convert("RGBa"), dtype="f")
    w, h = size
    result = np.empty((h, w, 4), dtype="f")
    for j in range(4):
        y, x = np.mgrid[j//2:h:2, j%2:w:2]
        row, col = (y + offset[1]) // 2, (x + offset[0]) // 2
        taps = np.stack([pixels[(row + dy).clip(0, source.height - 1),
                                (col + dx).clip(0, source.width - 1)]
                         for dy in range(-2, 3) for dx in range(-2, 3)], axis=-1)
        correction = np.sum(taps * np.asarray(weights[j]), axis=-1)
        result[y, x] = taps[:, :, :, 12] + correction.clip(-160, 160)
    return from_premultiplied(result)


def interface(source, size, spec):
    mode, cfg = spec["mode"], spec["config"]
    w, h = size
    if mode == "tutorial backing":
        return tutorial_panel(source, size)
    if mode == "alignment":
        return menu(source, size, cfg)
    if mode == "edge extension":
        return extend_corner(source, size, cfg)
    if mode == "variable border widths":
        x, y = map(np.asarray, cfg)
        pixels = np.asarray(source.convert("RGBa"))
        return from_premultiplied(pixels[y[:, None], x])
    if mode == "shared border fit":
        kernel, sx, tx = cfg
        return source.transform(size, Image.Transform.AFFINE,
                                (sx, 0, tx, 0, source.height / h, 0), Image.Resampling[kernel])
    double = (source.width * 2, source.height * 2)
    if mode == "atlas first rows":
        canvas = Image.new("RGBA", size)
        canvas.paste(source.resize(double, Image.Resampling.LANCZOS))
        return canvas
    if mode in ("mirror X", "mirror XY"):
        kernel, extent = cfg
        end = h // 2 if mode == "mirror XY" else h
        canvas = Image.new("RGBA", size)
        tile = source.resize(tuple(extent), Image.Resampling[kernel]).crop((0, 0, w//2, end))
        canvas.paste(tile)
        canvas.paste(tile.transpose(Image.Transpose.FLIP_LEFT_RIGHT), (w//2, 0))
        if end != h:
            top = canvas.crop((0, 0, w, end))
            canvas.paste(top.transpose(Image.Transpose.FLIP_TOP_BOTTOM), (0, end))
        return canvas
    if mode == "2x phase fit":
        offset, weights, _ = cfg
        return ui_phase(source, size, offset, weights)
    if mode != "2x with separate opacity":
        raise ValueError(f"Unknown interface recipe {mode}")
    kernel, offset, box = cfg[:3]
    if kernel == "alpha bilinear":
        result = ui_phase(source, size, offset, cfg[2])
        result.putalpha(source.resize(size, Image.Resampling.BILINEAR).getchannel("A"))
        return result
    if kernel == "phase":
        result = ui_phase(source, size, offset, cfg[3])
    else:
        left, top = offset
        result = source.resize(double, Image.Resampling[kernel]).crop((left, top, left+w, top+h))
    left, top, right, bottom = box
    mask = Image.new("L", size)
    mask.paste(255, tuple(box))
    mask.paste(239, (left, top, right, top+1))
    mask.paste(239, (left, bottom-1, right, bottom))
    result.putalpha(mask)
    return result
