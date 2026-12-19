"""Unit tests for Ultra cross-driver mismatch handling without game dumps or GPUs."""

import hashlib
import json
import os
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parent
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))


def _load_ultra_stream():
    if "ultra_stream" in sys.modules:
        return sys.modules["ultra_stream"]
    # Stub heavy encoder dependencies when running under plain system Python.
    if "ultra_encode" not in sys.modules:
        ue = types.ModuleType("ultra_encode")
        ue.D = Path("build/expansion")
        ue.W = Path("build/world")
        ue.Image = types.SimpleNamespace()
        ue.np = types.SimpleNamespace()
        ue.decode = lambda item, key: (key, None)
        ue.encode = lambda key, cat, item, image: 0.0
        ue.pad = lambda cat, w, h: 0
        ue.path = lambda key, cat: Path(os.environ["XCDE_AREA_OUTPUT"]) / (
            key + ".dds.zst"
        )
        sys.modules["ultra_encode"] = ue
    import ultra_stream

    return ultra_stream


ultra_stream = _load_ultra_stream()
import ultra_worker


class _ImmediatePool:
    def __init__(self, *_args, **_kwargs):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *_args):
        return False

    def map(self, fn, iterable):
        return [fn(x) for x in iterable]

    def submit(self, fn, *args):
        fut = mock.Mock()
        try:
            value = fn(*args)
            fut.result.return_value = value
        except Exception as exc:
            fut.result.side_effect = exc
        fut.done.return_value = True
        return fut


class UltraVerifyTests(unittest.TestCase):
    def test_verify_strict_modes(self):
        cases = [
            ({}, False),
            ({"XCDE_ULTRA_VERIFY": "strict"}, True),
            ({"XCDE_ULTRA_VERIFY": "skip", "XCDE_ULTRA_NATIVE": "strict"}, False),
            ({"XCDE_ULTRA_NATIVE": "strict"}, True),
            ({"XCDE_ULTRA_VERIFY": "auto", "XCDE_ULTRA_NATIVE": "auto"}, False),
        ]
        for env, expected in cases:
            with self.subTest(env=env):
                with mock.patch.dict(os.environ, env, clear=True):
                    self.assertEqual(ultra_stream.verify_strict(), expected)

    def test_checked_encode_match_and_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            payload = b"valid-dds-zst"
            good_sha = hashlib.sha256(payload).hexdigest()

            def fake_encode(key, _cat, _item, _image):
                target = Path(os.environ["XCDE_AREA_OUTPUT"]) / (key + ".dds.zst")
                target.write_bytes(payload)
                return 2.5

            with (
                mock.patch.dict(os.environ, {"XCDE_AREA_OUTPUT": str(out)}),
                mock.patch.object(ultra_stream, "encode", side_effect=fake_encode),
            ):
                # Matching digest publishes file and returns diff.
                self.assertEqual(
                    ultra_stream.checked_encode("k1", "world", [], None, good_sha), 2.5
                )
                self.assertEqual((out / "k1.dds.zst").read_bytes(), payload)

                # Strict mismatch raises and never publishes candidate.
                with self.assertRaisesRegex(ValueError, "Ultra output mismatch for k2"):
                    ultra_stream.checked_encode(
                        "k2", "world", [], None, "0" * 64, strict=True
                    )
                self.assertFalse((out / "k2.dds.zst").exists())

                # Non-strict mismatch returns tuple and never publishes candidate.
                res = ultra_stream.checked_encode(
                    "k3", "world", [], None, "0" * 64, strict=False
                )
                self.assertEqual(res, ("mismatch", good_sha, 2.5))
                self.assertFalse((out / "k3.dds.zst").exists())

    def _run_batch(self, jobs, outcomes, env, sizes=None):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            skipped_file = base / "batch-skipped.json"
            area_out = base / "outputs"
            area_out.mkdir()
            sizes = sizes or {}
            manifest = {
                k: ["world", "", [k, [0], 0, *sizes.get(k, (16, 16)), 66]]
                for k in jobs
            }
            records = {k: ["world", "", manifest[k], jobs[k]] for k in jobs}

            # Emit "<src> -> <dst> done" for every staged file.
            fake_gpu = (
                "import pathlib, sys; "
                "src, dst = pathlib.Path(sys.argv[3]), pathlib.Path(sys.argv[4]); "
                "[print(f'{p} -> {dst / p.name} done', flush=True) for p in sorted(src.iterdir())]"
            )

            def fake_checked(key, _cat, _item, _image, digest, strict=True):
                kind, data = outcomes[key]
                if kind == "ok":
                    (area_out / (key + ".dds.zst")).write_bytes(b"ok")
                    return data
                if strict:
                    raise ValueError(f"Ultra output mismatch for {key}")
                return ("mismatch", data, 13.435)

            real_popen = subprocess.Popen
            full_env = {
                "XCDE_AREA_OUTPUT": str(area_out),
                "XCDE_ULTRA_SKIPPED": str(skipped_file),
                **env,
            }
            with (
                mock.patch.dict(os.environ, full_env, clear=True),
                mock.patch.object(ultra_stream, "W", base / "world"),
                mock.patch.object(ultra_stream, "staging_base", return_value=base),
                mock.patch.object(ultra_stream, "stage", lambda job: job[3].write_bytes(b"in")),
                mock.patch.object(ultra_stream, "checked_encode", side_effect=fake_checked),
                mock.patch.object(ultra_stream.cf, "ProcessPoolExecutor", _ImmediatePool),
                mock.patch.object(ultra_stream, "ORIGINAL", Path(sys.executable)),
                mock.patch.object(
                    ultra_stream.subprocess,
                    "Popen",
                    side_effect=lambda cmd, **kw: real_popen(
                        [sys.executable, "-c", fake_gpu, "m", "288", str(cmd[3]), str(cmd[4])],
                        **kw,
                    ),
                ),
            ):
                ultra_stream.batch(set(jobs), manifest, 288, records, "fake-native")
            published = sorted(p.stem.split(".")[0] for p in area_out.glob("*.dds.zst"))
            skipped = (
                json.loads(skipped_file.read_text()) if skipped_file.exists() else {}
            )
            return published, skipped

    def test_single_mismatch_still_fails(self):
        with self.assertRaisesRegex(ValueError, "Ultra output mismatch for bad1"):
            self._run_batch(
                {"bad1": "0" * 64},
                {"bad1": ("mismatch", "a" * 64)},
                {"XCDE_ULTRA_VERIFY": "auto"},
            )

    def test_all_mismatches_abort_fast(self):
        with self.assertRaisesRegex(ValueError, "Ultra output mismatch for bad"):
            self._run_batch(
                {"bad1": "0" * 64, "bad2": "1" * 64, "bad3": "2" * 64},
                {
                    "bad1": ("mismatch", "a" * 64),
                    "bad2": ("mismatch", "b" * 64),
                    "bad3": ("mismatch", "c" * 64),
                },
                {"XCDE_ULTRA_VERIFY": "auto"},
            )

    def test_isolated_first_mismatch_skips_and_finishes_batch(self):
        # Smaller size forces bb9f0ab392c0ef26 into slot 0 via jobs.insert(0, jobs.pop()).
        published, skipped = self._run_batch(
            {"bb9f0ab392c0ef26": "d" * 64, "good1": "e" * 64, "good2": "f" * 64},
            {
                "bb9f0ab392c0ef26": ("mismatch", "1" * 64),
                "good1": ("ok", 1.2),
                "good2": ("ok", 2.3),
            },
            {"XCDE_ULTRA_VERIFY": "auto"},
            sizes={"bb9f0ab392c0ef26": (8, 8)},
        )
        self.assertEqual(published, ["good1", "good2"])
        self.assertEqual(
            skipped,
            {
                "bb9f0ab392c0ef26": {
                    "expected": "d" * 64,
                    "actual": "1" * 64,
                    "diff": 13.435,
                }
            },
        )

    def test_strict_mode_aborts_on_first_mismatch(self):
        with self.assertRaisesRegex(ValueError, "Ultra output mismatch for bb9f0ab392c0ef26"):
            self._run_batch(
                {"bb9f0ab392c0ef26": "d" * 64, "good1": "e" * 64},
                {
                    "bb9f0ab392c0ef26": ("mismatch", "1" * 64),
                    "good1": ("ok", 1.2),
                },
                {"XCDE_ULTRA_VERIFY": "strict"},
                sizes={"bb9f0ab392c0ef26": (8, 8)},
            )

    def test_worker_handles_skipped_texture_and_aliases(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            dump = base / "dump"
            (dump / "romfs").mkdir(parents=True)
            (dump / "exefs").mkdir()
            (dump / "exefs/main").write_bytes(b"main")
            mods = base / "mods"
            work = mods / ".ultra-work"
            work.mkdir(parents=True)
            good_bytes = b"good-texture"
            good_sha = hashlib.sha256(good_bytes).hexdigest()
            bad_sha = "d" * 64
            catalog = {
                "good": ["world", "", ["world", "", ["map/a.wismda", [0], 0, 16, 16, 66]], good_sha],
                "bad": ["world", "", ["world", "", ["map/b.wismda", [0], 0, 16, 16, 66]], bad_sha],
            }
            aliases = {"good_lo": "good", "bad_lo": "bad"}
            (work / "catalog.json").write_text(json.dumps([catalog, aliases]))

            # Simulate --infer writing only the verified texture and reporting the skipped key.
            class FakeProc:
                def __init__(self, _cmd, env, **_kw):
                    scratch = Path(env["XCDE_AREA_OUTPUT"])
                    (scratch / "good.dds.zst").write_bytes(good_bytes)
                    Path(env["XCDE_ULTRA_SKIPPED"]).write_text(
                        json.dumps(
                            {
                                "bad": {
                                    "expected": bad_sha,
                                    "actual": "1" * 64,
                                    "diff": 13.435,
                                }
                            }
                        )
                    )
                    self.returncode = 0
                    self.pid = 1234

                def poll(self):
                    return 0

                def wait(self):
                    return 0

            with (
                mock.patch.dict(os.environ, {"XCDE_ULTRA_BOOTSTRAP": "1"}),
                mock.patch.object(ultra_worker.subprocess, "Popen", FakeProc),
                mock.patch.object(ultra_worker.shutil, "disk_usage") as usage,
            ):
                usage.return_value = types.SimpleNamespace(free=100 << 30)
                ultra_worker.run(str(dump), str(mods), ["world"])

            textures = mods / "zzzzzzz-ultra-world/textures"
            self.assertEqual((textures / "good.dds.zst").read_bytes(), good_bytes)
            self.assertTrue((textures / "good.dds.zst").samefile(textures / "good_lo.dds.zst"))
            self.assertFalse((textures / "bad.dds.zst").exists())
            self.assertFalse((textures / "bad_lo.dds.zst").exists())
            skipped = json.loads((work / "skipped.json").read_text())
            self.assertIn("bad", skipped)
            self.assertEqual(skipped["bad"]["category"], "world")
            self.assertIn("1 skipped", (work / "status").read_text())


if __name__ == "__main__":
    unittest.main()
