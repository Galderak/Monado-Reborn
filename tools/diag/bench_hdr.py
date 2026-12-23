"""Compare two XC1 dual-LUT fragment shaders using EGL timer queries.

Requires numpy, moderngl and OpenGL 4.5. Run from the repository root.
Use --noise to stress texture locality. This measures a synthetic grade pass,
excluding the game's Vulkan pipeline, HUD, temporal processing and presentation.
"""

import argparse
from pathlib import Path

import moderngl as gl
import numpy as np


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "baseline", type=Path, nargs="?", default=Path("tools/hdr/72c28b6200_fs.glsl")
    )
    parser.add_argument("--height", type=int, choices=(1440, 2160), default=1440)
    parser.add_argument(
        "--grading",
        action="store_true",
        help="Time the original, compatible, fresh and adjusted scene grades",
    )
    parser.add_argument("--noise", action="store_true")
    parser.add_argument(
        "--defaults",
        action="store_true",
        help="Compare 50/50 directly against a shader with both controls",
    )
    parser.add_argument("--lut", choices=("mixed", "first", "second"), default="mixed")
    args = parser.parse_args()
    if args.grading:
        args.defaults = True
    c = gl.create_standalone_context(backend="egl", require=450)
    print(c.info["GL_RENDERER"])
    w, h = args.height * 16 // 9, args.height
    rng = np.random.default_rng(42)
    block = 1 if args.noise else 16
    data = (
        np.repeat(
            np.repeat(rng.random((h // block, w // block, 3), dtype="f4"), block, 0),
            block,
            1,
        )
        * np.exp2(np.linspace(-10, 6, w, dtype="f4"))[:, None]
    )
    data[:64] = np.exp2(np.linspace(-16, 14, w, dtype="f4"))[:, None]
    data[0, 0] = 0
    # Compare hue alone with desaturation fixed. Keep these out of the gray ramp.
    data[8, :4] = [[0.5, 0.2, 0.05], [4, 0.35, 0.05], [0.03, 0.7, 3], [4, 4, 4]]
    tex = [
        c.texture((1, 1), 1, np.ones(1, "f"), dtype="f4"),
        c.texture((w, h), 3, data, dtype="f4"),
        c.texture((w, h), 3, np.full((h, w, 3), 0.25, dtype="f"), dtype="f4"),
    ]
    lut = np.mgrid[0:32, 0:32, 0:32][::-1].transpose(1, 2, 3, 0).copy().astype("f") / 31
    # Different tables make a swapped or skipped lookup detectable.
    second = (
        np.ascontiguousarray(lut * 0.8 + lut[..., [1, 2, 0]] * 0.2)
        if args.defaults
        else lut
    )
    tex.extend(
        [
            c.texture3d((32,) * 3, 3, lut, dtype="f4"),
            c.texture3d((32,) * 3, 3, second, dtype="f4"),
        ]
    )
    for i, t in enumerate(tex):
        t.use(i)
    fb = c.framebuffer([c.texture((w, h), 4, dtype="f4")])
    fb.use()
    vs = """#version 450
 out vec2 v0;
 void main(){v0=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(2*v0-1,0,1);}"""
    prefix = """#version 450
 in vec2 v0;out vec4 c0;
 uniform sampler2D t0,t1,t2;
 uniform sampler3D t3,t4;
 uniform uvec4 cb1[1],cb3[4];
 void monado_sdr_main(){c0=vec4(0);}
 """
    jobs = []
    blend_scale = {"mixed": 0.05, "first": 0, "second": 1}[args.lut]
    for path in [args.baseline, "tools/hdr/72c28b6200_fs.glsl"]:
        s = Path(path).read_text()
        p = c.program(
            vertex_shader=vs,
            fragment_shader=prefix
            + s[s.index("// MONADO_HDR_COMBINED") :].replace("set = 1, ", ""),
        )
        for i in range(5):
            p["t" + str(i)] = i
        p["cb1"].write(np.array([1, 0, 0, 0], "f").tobytes())
        p["cb3"].write(
            np.array(
                [0] * 4
                + [0, blend_scale, 1, 1, 1 / 2.2, 0, 0.1, 1, 0, 0, 31 / 32, 0.5 / 32],
                "f",
            ).tobytes()
        )
        jobs.append(c.vertex_array(p, []))
    ubo = c.buffer(reserve=96)
    ubo.bind_to_uniform_block(21)

    def draw(i):
        jobs[i].render(vertices=3)

    def read_rgb():
        return np.frombuffer(fb.read(components=3, dtype="f4"), dtype="f").reshape(
            h, w, 3
        )

    for mode in [1, 0]:
        print("PsychoV35" if mode else "Neutwo")
        cases = [
            (0, 0, 0),
            (1, 0, 0),
            (0, 0.5, 0),
            (1, 0.5, 0),
            (1, 0, 0.5),
            (1, 0.5, 0.5),
            (1, 0.5, 1),
        ]

        if args.defaults:
            cases = [(0, 0.5, 0.5), (1, 0.5, 0.5)]

        if args.grading:
            cases += [(1, 0.5, 0.5), (1, 0.5, 0.5)]

        def set_grade(
            hue,
            blowout,
            case=0,
            mode=mode,
            white=300,
            peak=1200,
            gamma=1.2,
            display=None,
        ):
            # LUT, display gamma, perceptual, exposure, highlights, shadows,
            # contrast, highlight saturation, glare, padding.
            extra = [1, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0]
            saturation = 1.15
            if args.grading and case == 2:
                extra[1:3] = [2, 1]
                extra[7] = 0.9  # Highlight saturation
                saturation = 1
            if args.grading and case == 3:
                extra = [0.85, 2, 1, 1.1, 1.1, 1.1, 1.05, 0.8, 0.1 * 0.85**10, 0, 0]
            if display is not None:
                extra[1] = display
                saturation = 2
            ubo.write(
                np.array(
                    [white, peak, 300, mode, hue, saturation, gamma, 0]
                    + [0] * 4
                    + [blowout]
                    + extra,
                    "f",
                )
            )

        for index, (job, hue, blowout) in enumerate(cases):
            set_grade(hue, blowout, index)
            draw(job)
            a = read_rgb()
            assert np.isfinite(a).all()
            assert a[0, 0].max() < 1e-5
            assert np.min(np.diff(a[1], axis=0)) > -0.05 / 1023
            if index == 0:
                baseline = a
            elif args.grading and index >= 2:
                assert abs(a - baseline).max() > 0.001
            elif index == 2:
                baseline_hue = a
            elif index == 1:
                off = a
                error = abs(off - baseline).max() * 1023
                print("Baseline to current max PQ codes", error)
                if args.defaults:
                    assert error < 0.05
            else:
                if index == 3:
                    print(
                        "Baseline to hue max PQ codes",
                        abs(a - baseline_hue).max() * 1023,
                    )
                gray = abs(a[1] - off[1]).max() * 1023
                delta = abs(a - off) * 1023
                print(
                    "Hue",
                    hue,
                    "blowout",
                    blowout,
                    "PQ code difference p90/p99/max",
                    np.percentile(delta, [90, 99, 100]),
                    "gray",
                    gray,
                )
                assert gray < 0.05 and delta.max() > 1
        if not args.defaults:
            probes = []
            for hue in (0, 1):
                set_grade(hue, 0.5)
                draw(1)
                probes.append(read_rgb()[8, :4].copy())
            shift = np.max(abs(probes[1] - probes[0]), axis=1) * 1023
            print(
                "Hue 0 to 100 max channel shift (midtone, orange, blue, white)", shift
            )
            assert shift[0] < 1 and min(shift[1:3]) > 5 and shift[3] < 0.05

        if args.grading:
            # Exercise each new scene control in isolation at a fixed white/peak.
            set_grade(0.5, 0.5)
            original = np.frombuffer(ubo.read(), dtype="f").copy()
            draw(1)
            ref = read_rgb()
            for field, value in [
                (13, 0.5),
                (14, 1),
                (14, 2),
                (14, 3),
                (15, 1),
                (16, 1.2),
                (17, 1.2),
                (18, 1.2),
                (19, 1.2),
                (20, 0.5),
                (21, 0.1),
            ]:
                profile = original.copy()
                profile[field] = value
                ubo.write(profile)
                draw(1)
                result = read_rgb()
                assert np.isfinite(result).all()
                if field != 13 or args.lut != "first":
                    assert abs(result - ref).max() > 0.001, (field, value)
            for extremes in ([2, 1.75, 0.25, 1.5, 2, 0.1], [2, 0.25, 1.75, 0.5, 0, 0]):
                profile = original.copy()
                profile[14:16] = [3, 1]
                profile[16:22] = extremes
                ubo.write(profile)
                draw(1)
                result = read_rgb()
                assert np.isfinite(result).all() and result[0, 0].max() < 1e-5
                assert np.min(np.diff(result[1], axis=0)) > -0.05 / 1023, extremes

        times = [[] for _ in cases]
        for j in range(32):
            for k in range(len(cases)):
                i = (j + k) % len(cases)
                job, hue, blowout = cases[i]
                set_grade(hue, blowout, i)
                q = c.query(time=True)
                with q:
                    for _ in range(8):
                        draw(job)
                times[i].append(q.elapsed / 8e6)
        print(
            "Median GPU ms (previous, compatible, fresh, adjusted)"
            if args.grading
            else "Median GPU ms (baseline 50/50, current 50/50)"
            if args.defaults
            else "Median GPU ms (baseline, off, baseline hue, hue, blowout, both 50%, hue 50% + blowout 100%)",
            np.median(np.array(times)[:, 4:], axis=1),
        )
        for white, peak in [(400, 400), (300, 1200), (80, 4000)]:
            x = (peak / 10000) ** (2610 / 16384)
            ceiling = ((3424 / 4096 + 2413 / 128 * x) / (1 + 2392 / 128 * x)) ** (
                2523 / 32
            )
            for gamma, display in [
                (0.5, 0),
                (1, 0),
                (1.2, 0),
                (2, 0),
                (1, 1),
                (1, 2),
                (1, 3),
            ]:
                set_grade(1, 1, 3, mode, white, peak, gamma, display)
                draw(1)
                rgb = read_rgb()
                assert (
                    np.isfinite(rgb).all()
                    and rgb.min() >= 0
                    and rgb.max() <= ceiling + 0.05 / 1023
                ), (white, peak, gamma, rgb.max())


if __name__ == "__main__":
    main()
