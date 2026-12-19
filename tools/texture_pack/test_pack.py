"""Integration checks using the installed profile bundle and a private, temporary mod."""
import argparse
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

import generate
import verify


class PackTests(unittest.TestCase):
    def test_source_geometry_and_cache(self):
        plan = json.loads((generate.MODEL / "pack.json").read_text())
        by_id = {r["id"]: r for r in plan}
        for entry in (10050,10799,10755,10800,10592,10593,9881,10056,9729,9735,
                      9737,9730,9732,10792,10633,10634,9872,10801,10407,10165):
            row = by_id[entry]
            fix = generate.corrections.prepare(row)
            self.assertNotEqual(generate.recipe_hash(row), generate.recipe_hash(fix))
            self.assertEqual(fix, generate.corrections.prepare(fix))
            w,h = row['item'][3:5]
            self.assertEqual(fix['size'][0] * h, fix['size'][1] * w)
            self.assertGreaterEqual(fix['size'][0], 2*w)
        self.assertIs(generate.corrections.prepare(by_id[10057]), by_id[10057])

    def test_thin_strips(self):
        plan = json.loads((generate.MODEL / "pack.json").read_text())
        by_id = {r["id"]: r for r in plan}
        for entry in range(6467, 6473):
            self.assertIsNone(generate.corrections.correction(by_id[entry]))
        for entry in (5930, 6293, 6294, 6478, 6648, 6649, 6791, 10231):
            row = generate.corrections.prepare(by_id[entry])
            self.assertEqual(row["size"], [3*d for d in row["item"][3:5]])
            _, im = generate.decode(generate.ROOT / "targets/romfs", row["item"])
            out = generate.corrections.render(im, row)
            self.assertEqual(im.tobytes(), out.resize(im.size, Image.Resampling.NEAREST).tobytes())

    def test_source_resampling(self):
        # A nonempty bottom row must survive. No mirrored second copy.
        src = Image.new("RGBA", (8, 8))
        src.putpixel((1,7), (240,80,40,255))
        out = generate.corrections.render(src, dict(size=[16,16], data=False))
        self.assertGreater(out.getpixel((2,15))[3], 180)
        self.assertEqual(out.getpixel((13,15))[3], 0)
        material = Image.new("RGBA", (8,8), (17,91,177,0))
        out = generate.corrections.render(material, dict(size=[16,16], data=True))
        self.assertEqual(out.getpixel((3,4)), (17,91,177,0))

    def test_build_status(self):
        self.assertIn("Estimating", generate.build_status(1, 100, 1, 100, 1))
        halfway = generate.build_status(50, 100, 200, 400, 75)
        self.assertTrue(halfway.startswith("500|"))
        self.assertIn("1m 15s remaining", halfway)
        self.assertIn("1000|", generate.build_status(100, 100, 400, 400, 150))
        self.assertIn("Finalizing", generate.build_status(100, 100, 400, 400, 150))

    def test_lossless_storage(self):
        raw = generate.dds(Image.new("RGBA", (256, 256), (21, 33, 59, 127)), False)
        frame = generate.storage.encode(raw)
        self.assertLess(len(frame), len(raw))
        self.assertEqual(generate.storage.decode(frame), raw)
        for broken in (frame[:-1], frame + frame, b"not compressed"):
            with self.assertRaises(ValueError):
                generate.storage.decode(broken)

    def test_dds_layout_and_alpha(self):
        image = Image.new("RGBA", (2, 1))
        image.putdata([(255, 0, 0, 255), (0, 0, 255, 0)])
        row = dict(size=image.size, key="1234567890abcdef")
        filename = Path(row["key"] + ".dds.zst")
        for packed in (True, False):
            blob = generate.dds(image, packed)
            self.assertTrue(generate.validate(filename, row, blob))
            self.assertFalse(generate.validate(filename, row, blob[:-1]))
            self.assertFalse(generate.validate(Path("0000000000000000.dds"), row, blob))
            self.assertEqual(blob[148:156], image.tobytes())
            self.assertEqual(blob[-4:], bytes([128, 0, 128, 128] if packed else [255, 0, 0, 128]))

    def test_independent_planes_and_shared_mip(self):
        image = Image.new("RGBA", (2, 2), (125, 62, 18, 0))
        specs = [dict(kernel="BILINEAR") for _ in range(4)]
        specs[1].update(size=[2, 2], weights=[0] * 9 + [0.25])
        result = generate.reconstruction.render(image, dict(size=[4, 4], planes=specs))
        self.assertEqual(result.getpixel((0, 0)), (125, 78, 18, 0))
        blob = generate.dds(result, True, image)
        self.assertEqual(blob[148 + 4*4*4:], generate.dds(image, True)[148:])
        with self.assertRaises(ValueError):
            generate.dds(result, True, result)

    def test_rebuild_new_profiles(self):
        plan = json.loads((generate.MODEL / "pack.json").read_text())
        rows = [r for r in plan if "planes" in r or "menu_fit" in r or "interface" in r or "finish" in r or "hdr" in r]
        self.assertTrue(any("level_one" in r for r in rows))
        self.assertTrue(any(r.get("interface", {}).get("mode") == "mirror XY" for r in rows))
        self.assertTrue(any("shared_mip" in r for r in rows))
        self.assertTrue(any(r.get("menu_fit", {}).get("shape") == "reflect" for r in rows))
        installed = generate.ROOT / "mods" / generate.NAME
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            (root / "pack.json").write_text(json.dumps(rows))
            args = argparse.Namespace(mods=root / "mods", dump=generate.ROOT / "targets", jobs=4, stage=False)
            with patch.object(generate, "MODEL", root), patch.object(verify, "MODEL", root):
                generate.run(args)
                final = args.mods / generate.NAME
                verify.verify(args.dump, final, args.jobs)
                if installed.exists():
                    for row in rows:
                        path = Path("textures") / (row["key"] + ".dds.zst")
                        self.assertTrue((installed / path).read_bytes() == (final / path).read_bytes(), str(path))

    def test_isolated_arm_keys_and_repair(self):
        plan = json.loads((generate.MODEL / "pack.json").read_text())
        by_id = {i:r for r in plan for i in r["entries"]}
        self.assertNotIn(9949, by_id)
        self.assertNotIn(9790, by_id)
        arms = [by_id[i] for i in (9872,9881)]
        original = arms[0]["variant"]["key"]
        self.assertEqual(original, arms[1]["variant"]["key"])
        self.assertNotIn(original, {r["key"] for r in plan})
        self.assertNotEqual(arms[0]["key"], arms[1]["key"])
        rom = generate.ROOT / "targets/romfs"
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            generate.variants.create(rom, stage, arms, generate.atomic)
            for row in arms:
                path, offsets = row["item"][:2]
                before = (rom/path).read_bytes()
                after = (stage/"romfs"/path).read_bytes()
                start, = offsets
                end = start+48+int.from_bytes(before[start+12:start+16], "little")
                self.assertEqual(before[:start], after[:start])
                self.assertEqual(before[end:], after[end:])
                with self.assertRaises(ValueError):
                    generate.finish.validate_inputs(rom, dict(row, finish=dict(row["finish"],sha="bad")))
        row = by_id[10060]
        _, image = generate.decode(rom, row["item"])
        fixed = generate.finish.render(image, row)
        self.assertGreaterEqual(fixed.getchannel("A").getextrema()[0], 250)
        self.assertEqual(fixed.size, (640,380))

    def test_phase_and_mirror(self):
        rec = generate.reconstruction
        image = Image.new("L", (2, 1))
        image.putdata([10, 110])
        weights = [[0] * 4 for _ in range(9)]
        weights[5][0] = 1
        spec = dict(phase=weights, gain=1, kernel="BILINEAR")
        result = rec.plane(image, (4, 2), spec)
        self.assertEqual(result.getpixel((0, 0)), 30)
        self.assertEqual(result.getpixel((0, 1)), 10)
        with self.assertRaises(ValueError):
            rec.plane(image, (4, 4), spec)
        tile = rec.interface(image.convert("RGBA"), (4, 2),
                             dict(mode="mirror XY", config=["NEAREST", [2, 1]]))
        self.assertEqual(tile.getchannel("R").tobytes(), bytes([10, 110, 110, 10] * 2))

    def test_protect_dump_and_preflight_space(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            (root / "romfs").mkdir()
            args = argparse.Namespace(mods=root / "mods", dump=root)
            with self.assertRaisesRegex(ValueError, "outside"):
                generate.run(args)
            self.assertFalse(args.mods.exists())
            args.dump = generate.ROOT / "targets"
            with patch.object(generate.shutil, "disk_usage", return_value=argparse.Namespace(free=0)):
                with self.assertRaisesRegex(OSError, "space"):
                    generate.run(args)
            self.assertFalse((args.mods / generate.NAME).exists())
            self.assertFalse((args.mods / ".xcde-hd-staging/romfs").exists())

    def test_build_resume_and_integrity(self):
        all_rows = json.loads((generate.MODEL / "pack.json").read_text())
        rows = [next(r for r in all_rows if 5567 in r["entries"]),
                next(r for r in all_rows if "method" in r)]
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            (root / "pack.json").write_text(json.dumps(rows))
            args = argparse.Namespace(mods=root / "mods", dump=generate.ROOT / "targets", jobs=2, stage=True)
            with patch.object(generate, "MODEL", root), patch.object(verify, "MODEL", root):
                generate.run(args)
                final = args.mods / generate.NAME
                stage = args.mods / ".xcde-hd-staging"
                self.assertFalse(final.exists())
                files = sorted((stage / "textures").glob("*.dds.zst"))
                self.assertEqual(len(files), 2)
                keep = files[0].stat().st_mtime_ns
                files[1].write_bytes(b"bad")
                args.enable = True
                args.stage = False
                generate.run(args)
                self.assertFalse(stage.exists())
                self.assertTrue((final / ".enable-on-install").is_file())
                self.assertEqual((final / "textures" / files[0].name).stat().st_mtime_ns, keep)
                verify.verify(args.dump, final, 2)
                with self.assertRaises(FileExistsError):
                    generate.run(args)
                (final / "textures" / files[0].name).write_bytes(b"bad")
                with self.assertRaises(ValueError):
                    verify.verify(args.dump, final, 2)


if __name__ == "__main__":
    unittest.main()
