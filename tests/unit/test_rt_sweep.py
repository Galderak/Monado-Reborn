"""Offline checks for the RT replay matrix and report parser."""

import csv
import tempfile
import unittest
from pathlib import Path

from scripts import rt_sweep as sweep


class RTSweepTest(unittest.TestCase):
    def test_map_destinations(self):
        from scripts import rt_maps

        maps = rt_maps.destinations()
        valid = {line for tour in ("maps_all", "full_all", "fc_all", "full_fix")
                 for line in (sweep.ROOT / "tests/tours" / (tour + ".txt")).read_text().splitlines()
                 if line.startswith("warp ")}
        self.assertEqual(set(maps), {tuple(map(int, w.split()[1:3])) for w in valid})
        for key, warp in maps.items():
            self.assertIn(warp, valid)
            self.assertEqual(key, tuple(map(int, warp.split()[1:3])))
        for extra in (False, True):
            self.assertLessEqual(sum((a >= 50) == extra for a, _ in maps), 32)

    def test_map_material_failures(self):
        from unittest.mock import patch
        from scripts import rt_maps
        import numpy as np

        warp = "warp 1 1 0 0 0 0"
        row = dict(status={"ok": 61}, samples=2, geometry={"eligible": 1, "missed_draws": 0},
                   refl_hits=10, unresolved_hits=0, yaw_bins=1)
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / "on").mkdir()
            (folder / "on/log").write_text(
                f"[tour] frame 100: step 1 {warp}\n[rt-diag] frame 200 cam_ok=1 cam=(0,0,0)\n"
            )
            for still, turn, samples, expected in [
                (0, 0, 2, []),
                (1, 0, 2, ["missing reflection material data or counters"]),
                (0, 1, 2, ["missing reflection material data during turn"]),
                (0, 0, 0, ["incomplete reflection counters during turn"]),
            ]:
                rows = [dict(row, unresolved_hits=still), dict(row, unresolved_hits=turn, samples=samples)]
                with patch.object(sweep, "coverage", side_effect=rows), patch.object(
                    sweep, "luma", return_value=np.array([0, 255])
                ):
                    _, result = next(rt_maps.analyze(folder, [warp, warp], 100))
                    self.assertEqual(result["issues"], expected)

    def test_neutral_replay(self):
        ini = "rt_shadow_strength = 1.8\nhdr_contrast_percent = 120\nhdr_peak_nits = 1200"
        self.assertIn(ini, sweep.replay_ini(ini, False, False))
        preset = sweep.replay_ini(ini, False, True)
        self.assertEqual(preset.count("rt_shadow_strength ="), 1)
        self.assertIn("rt_shadow_strength = 1.25", preset)
        self.assertIn("hdr_contrast_percent = 100", preset)
        self.assertIn("hdr_peak_nits = 1200", preset)
        self.assertIn("rt_half_res = 1", preset)
        self.assertIn("rt_half_res = 0", sweep.replay_ini(ini, True, True))

    def test_tile_flicker_separates_local_motion(self):
        from PIL import Image

        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for mode in ("on", "off"):
                (folder / mode).mkdir()
                for frame in range(3):
                    pulse = 2 if mode == "on" and frame == 1 else 0
                    image = Image.new("L", (33, 19), pulse)
                    if frame == 1:
                        image.putpixel((0, 0), 255)
                    image.save(folder / mode / f"{frame}.png")
            row = sweep.compare(folder, [0, 1, 2], [0])[0]
            self.assertGreater(row["off_flicker"], 0)
            self.assertEqual(row["off_median_tile_flicker"], 0)
            self.assertEqual(row["on_median_tile_flicker"], 2)

            edges = row["off_edge_flicker"]
            self.assertGreater(edges["left"], row["off_flicker"])
            self.assertGreater(edges["top"], row["off_flicker"])
            self.assertEqual(edges["bottom"], 0)
            self.assertEqual(edges["right"], 0)
            self.assertEqual(row["on_edge_flicker"]["right"], 2)

    def test_stability_bursts(self):
        from PIL import Image

        _, shots, still = sweep.route(False, "stability")
        self.assertEqual(len(shots), 31)
        self.assertEqual(still, [2350, 3220])
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for mode in ("on", "off"):
                (folder / mode).mkdir()
                for frame in range(12):
                    # Only the last of ten overlapping triplets has a pulse.
                    Image.new("L", (16, 9), 20 if frame == 11 else 0).save(
                        folder / mode / f"{2350 + frame}.png"
                    )
            row = sweep.compare(folder, shots[:12], still)[2350]
            self.assertEqual(row["burst_frames"], 12)
            self.assertEqual(row["on_median_tile_flicker"], 1)
            self.assertEqual(row["off_flicker"], 1)

    def test_routes(self):
        for extra in (False, True):
            for case in ("spin", "stability", "clock", "still", *sweep.SCENARIOS):
                replay, shots, still = sweep.route(extra, case)
                frames = [int(line.split()[0]) for line in replay.splitlines()]
                self.assertEqual(frames, sorted(set(frames)), case)
                self.assertEqual(shots, sorted(set(shots)))
                self.assertLessEqual(len(shots), 32)
                for f in still:
                    self.assertTrue({f, f + 1, f + 2}.issubset(shots))

    def test_tour_ranges(self):
        for name in ("maps_all", "full_all", "battle_types", "events_all", "fc_all"):
            jobs = list(sweep.tour_jobs(name, 1, None))
            self.assertEqual(list(sweep.tour_jobs(name, 2, 1)), jobs[1:2])
            for _, steps in jobs:
                self.assertEqual(steps.count("\nwarp "), 1)
        with self.assertRaises(ValueError):
            sweep.tour_jobs("maps_all", 0, 1)

    def test_delayed_sample_and_partial_last_row(self):
        cols = [
            "world",
            "miss_layout",
            "miss_vertex",
            "miss_range",
            "miss_builder",
            "eligible",
            "captured_draws",
            "accepted",
            "frame",
            "status",
            "camera",
            "composite",
            "sample_frame",
            "yaw",
            "light",
            "gpu_ms",
            "lighting",
            "post",
            "textures",
            "blas",
            "probes",
            "instances",
            "retained",
            "inferred",
            "resets",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "frames.csv"
            with path.open("w") as stream:
                writer = csv.DictWriter(stream, fieldnames=cols + sweep.CHANNELS)
                writer.writeheader()
                for frame in range(10, 13):
                    row = dict.fromkeys(cols + sweep.CHANNELS, 1)
                    row.update(
                        world=4,
                        eligible=3,
                        miss_vertex=0,
                        miss_builder=0,
                        accepted=5,
                        frame=frame,
                        status="ok",
                        sample_frame=frame - 2,
                    )
                    writer.writerow(row)
                stream.write("13,miss")
            result = sweep.coverage(path, 10, 13)
            self.assertEqual(result["geometry"]["missed_draws"], 6)
            self.assertEqual(result["geometry"]["accepted"], 15)
            self.assertEqual(
                result["geometry"]["miss_reasons"],
                {"layout": 3, "vertex": 0, "range": 3, "builder": 0},
            )
            self.assertEqual(result["expected"], 4)
            self.assertEqual(result["frames"], 3)
            self.assertEqual(result["samples"], 1)
            self.assertEqual(result["refl_hits"], 1)

            # The last complete sample has one cache hit and three other sources.
            row.update(refl_hits=4, screen_hits=1, material_hits=1, unresolved_hits=1, pbr_hits=1,
                       water_rays=1, water_hits=1, water_tir=0, water_lit=1)
            for total, pbr in [(4, 1), (3, 1), (4, 2)]:
                row.update(refl_hits=total, pbr_hits=pbr)
                with path.open("w") as stream:
                    writer = csv.DictWriter(stream, fieldnames=list(row))
                    writer.writeheader()
                    writer.writerow(row)
                if total == 4 and pbr == 1:
                    result = sweep.coverage(path, 10, 13)
                    self.assertEqual(result["material_hits"], 1)
                    self.assertEqual(result["water_hits"], 1)
                    self.assertEqual(result["water_lit"], 1)
                else:
                    with self.assertRaisesRegex(ValueError, "material sources"):
                        sweep.coverage(path, 10, 13)

            row.update(refl_hits=4, pbr_hits=1, water_lit=2)
            with path.open("w") as stream:
                writer = csv.DictWriter(stream, fieldnames=list(row))
                writer.writeheader()
                writer.writerow(row)
            with self.assertRaisesRegex(ValueError, "lit water hits"):
                sweep.coverage(path, 10, 13)


if __name__ == "__main__":
    unittest.main()
