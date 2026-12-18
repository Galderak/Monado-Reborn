import sys
import unittest
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "diag"))
import gpu_ceiling


class CeilingTest(unittest.TestCase):
    def test_pass_counts_include_zero_and_exclude_truncated_frames(self):
        frame = "[gpuprof] frame 42: 32 marks, 4.60 ms"
        clear = "[gpuprof] 0.001 ms 0.0%  pass: 1 color 640x360 fmt 0x3f, depth no"
        counts = []
        gpu_ceiling.parse([frame, clear, clear + ", first fs 00, 1 draws",
                           frame.replace("32 marks", "1023 marks"), clear, frame], empty_passes=counts)
        self.assertEqual(counts, [1, 0])

    def test_submission_metrics_require_complete_windows(self):
        row = "[tl] frames 241 (lists 1 jobs 3 submits 3): frame 4.5, GPU busy 4.0, GPU idle before frame 0.5, worker to 1st submit "
        times = gpu_ceiling.timeline([row + "1.0, GPU gaps between submissions 0.04", row + "1.4"])
        self.assertAlmostEqual(times["worker to 1st submit"], 1.2)
        self.assertNotIn("GPU gaps between submissions", times)

    def test_group_cost_requires_adjacent_marks_in_same_frame(self):
        frame = "[gpuprof] frame 42: 32 marks, 4.60 ms"
        draw = "[gpuprof] 0.012 ms 0.3% feedback bounds draw"
        copy = "[gpuprof] 0.024 ms 0.5% feedback bounded copies (4), readers 16"
        costs = defaultdict(list)
        gpu_ceiling.parse([frame, draw, frame, copy, draw, "[gpuprof] unrelated", copy,
                           draw, copy, frame.replace("32 marks", "1023 marks"), draw, copy], costs)
        self.assertEqual(costs, {16: [(0.012, 0.024)]})

    def test_pairs_use_previous_control_once(self):
        rows = [
            "[ceiling] frame=1 mode=base hits=0 ms=4.5 marks=90",
            "[ceiling] frame=2 mode=light hits=1 ms=3.5 marks=90",
            "[ceiling] frame=3 mode=light hits=1 ms=2.5 marks=90",
            "[ceiling] frame=4 mode=base hits=0 ms=4.5 marks=90",
            "[ceiling] frame=5 mode=depth hits=0 ms=2.5 marks=90",
            "[ceiling] frame=6 mode=base hits=0 ms=4.5 marks=1023",
            "[ceiling] frame=7 mode=pixels hits=1 ms=2.5 marks=90",
        ]
        self.assertEqual(gpu_ceiling.paired(gpu_ceiling.parse(rows)[0]), {"light": [1.0]})

    def test_timeline_excludes_profile_overhead(self):
        rows = ["[tl] frames 241 (lists 1 jobs 3 submits 3): frame 4.500, GPU busy 4.000, GPU idle before frame 0.500, GPU gaps 0.0",
                "[gpuprof] frame 250: 250 marks, 4.55 ms",
                "[tl] frames 481 (lists 1 jobs 3 submits 3): frame 7.000, GPU busy 5.000, GPU idle before frame 2.000"]
        self.assertEqual(gpu_ceiling.timeline(rows)["frame"], 4.5)

    def test_driver_specific_fields(self):
        line = "[time] [shader-stats] vs=abc fs=def variant=main colors=2 stages=10 wave=32|VGPRs=64|Spilled SGPRs=0|Custom field=1.5"
        stats = gpu_ceiling.parse([line])[1][0]
        self.assertEqual(stats["Custom field"], "1.5")
        self.assertEqual(stats["wave"], "32")
        self.assertEqual(stats["fs"], "def")

    def test_single_draw_intervals_only(self):
        frames = gpu_ceiling.parse([
            "[gpuprof] frame 42: 32 marks, 4.60 ms first to last",
            "[gpuprof] 0.123 ms 2% pass (hash 0123456789abcdef) (count 4), 1 draws",
            "[gpuprof] 0.200 ms 4% pass (hash 0123456789abcdef) (count 4), 1 draws",
            "[gpuprof] 0.300 ms 6% pass (hash 0123456789abcdef) (count 4), 2 draws",
        ])[2]
        self.assertAlmostEqual(frames[0]["0123456789abcdef"], 0.323)
