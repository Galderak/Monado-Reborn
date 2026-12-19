"""Unit tests for the unified Fitted + Ultra texture worker."""

import hashlib
import json
import os
import re
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parents[1]
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import ultra_worker


class UnifiedWorkerTests(unittest.TestCase):
    def _make_env(self, base: Path):
        dump = base / "dump"
        (dump / "romfs").mkdir(parents=True)
        (dump / "exefs").mkdir()
        (dump / "exefs/main").write_bytes(b"main")
        mods = base / "mods"
        work = mods / ".ultra-work"
        work.mkdir(parents=True)
        return dump, mods, work

    def test_bootstrap_mask_regex_accepts_1_to_256(self):
        script = (ROOT / "tools/launcher/texture_bootstrap.h").read_text()
        match = re.search(
            r"\[\[ \$action =~ (\^ultra-\([^\]]+\)\$|\^ultra-.+?\$) \]\]", script
        )
        self.assertIsNotNone(match)
        pattern = match.group(1)
        for valid in (1, 9, 10, 63, 64, 99, 100, 119, 120, 127, 128, 193, 255, 256):
            self.assertRegex(f"ultra-{valid}", pattern)
        for invalid in (0, -1, 257, 300, "abc"):
            self.assertNotRegex(f"ultra-{invalid}", pattern)

    def test_fitted_bit_rejected_without_bundled_fitted_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            dump, mods, _ = self._make_env(Path(tmp))
            with (
                mock.patch.dict(os.environ, {"XCDE_ULTRA_BOOTSTRAP": "1"}),
                mock.patch.object(ultra_worker, "has_fitted", return_value=False),
                self.assertRaisesRegex(ValueError, "does not include Fitted"),
            ):
                ultra_worker.run(str(dump), str(mods), ["interface"])

    def test_fitted_only_mask_runs_generate_without_catalog(self):
        with tempfile.TemporaryDirectory() as tmp:
            dump, mods, work = self._make_env(Path(tmp))
            calls = []

            def fake_run_fitted(d, m, status, stop, only="all", dest=None):
                calls.append((only, dest))
                (dest / "textures").mkdir(parents=True)
                return True

            with (
                mock.patch.dict(os.environ, {"XCDE_ULTRA_BOOTSTRAP": "1"}),
                mock.patch.object(ultra_worker, "has_fitted", return_value=True),
                mock.patch.object(
                    ultra_worker, "run_fitted", side_effect=fake_run_fitted
                ),
            ):
                ultra_worker.run(str(dump), str(mods), ["interface"])

            self.assertEqual(calls, [("interface", mods / "zzzzzzz-ultra-interface")])
            self.assertIn("Interface verified", (work / "status").read_text())

    def test_characters_auto_builds_pc_base_and_passes_env(self):
        with tempfile.TemporaryDirectory() as tmp:
            dump, mods, work = self._make_env(Path(tmp))
            out_bytes = b"ultra-pc"
            out_sha = hashlib.sha256(out_bytes).hexdigest()
            catalog = {
                "pc1": [
                    "characters",
                    "",
                    ["pc", "", ["chr/pc/pc0001.wismt", [0], 0, 16, 16, 66]],
                    out_sha,
                ],
            }
            (work / "catalog.json").write_text(json.dumps([catalog, {}]))
            fitted_calls = []
            seen_env = {}

            def fake_run_fitted(d, m, status, stop, only="all", dest=None):
                fitted_calls.append((only, dest))
                (dest / "textures").mkdir(parents=True)
                (dest / "textures/pc1.dds.zst").write_bytes(b"fitted-pc")
                return True

            class FakeProc:
                def __init__(self, _cmd, env, **_kw):
                    seen_env.update(env)
                    scratch = Path(env["XCDE_AREA_OUTPUT"])
                    (scratch / "pc1.dds.zst").write_bytes(out_bytes)
                    self.returncode = 0
                    self.pid = 42

                def poll(self):
                    return 0

                def wait(self):
                    return 0

            with (
                mock.patch.dict(os.environ, {"XCDE_ULTRA_BOOTSTRAP": "1"}),
                mock.patch.object(ultra_worker, "has_fitted", return_value=True),
                mock.patch.object(
                    ultra_worker, "run_fitted", side_effect=fake_run_fitted
                ),
                mock.patch.object(ultra_worker.subprocess, "Popen", FakeProc),
                mock.patch.object(ultra_worker.shutil, "disk_usage") as usage,
            ):
                usage.return_value = types.SimpleNamespace(free=100 << 30)
                ultra_worker.run(str(dump), str(mods), ["characters"])

            expected_base = (work / "fitted-pc").resolve()
            self.assertEqual(fitted_calls, [("pc", expected_base)])
            self.assertEqual(Path(seen_env["ULTRA_FITTED_DIR"]), expected_base)
            self.assertFalse((mods / "upscaled-textures").exists())
            self.assertEqual(
                (mods / "zzzzzzz-ultra-characters/textures/pc1.dds.zst").read_bytes(),
                out_bytes,
            )

    def test_characters_reuses_existing_upscaled_textures(self):
        with tempfile.TemporaryDirectory() as tmp:
            dump, mods, work = self._make_env(Path(tmp))
            existing = mods / "upscaled-textures/textures"
            existing.mkdir(parents=True)
            (existing / "pc1.dds.zst").write_bytes(b"fitted-pc")
            out_bytes = b"ultra-pc"
            out_sha = hashlib.sha256(out_bytes).hexdigest()
            catalog = {
                "pc1": [
                    "characters",
                    "",
                    ["pc", "", ["chr/pc/pc0001.wismt", [0], 0, 16, 16, 66]],
                    out_sha,
                ],
            }
            (work / "catalog.json").write_text(json.dumps([catalog, {}]))
            seen_env = {}

            class FakeProc:
                def __init__(self, _cmd, env, **_kw):
                    seen_env.update(env)
                    scratch = Path(env["XCDE_AREA_OUTPUT"])
                    (scratch / "pc1.dds.zst").write_bytes(out_bytes)
                    self.returncode = 0
                    self.pid = 42

                def poll(self):
                    return 0

                def wait(self):
                    return 0

            with (
                mock.patch.dict(os.environ, {"XCDE_ULTRA_BOOTSTRAP": "1"}),
                mock.patch.object(ultra_worker, "has_fitted", return_value=False),
                mock.patch.object(ultra_worker, "run_fitted") as rf,
                mock.patch.object(ultra_worker.subprocess, "Popen", FakeProc),
                mock.patch.object(ultra_worker.shutil, "disk_usage") as usage,
            ):
                usage.return_value = types.SimpleNamespace(free=100 << 30)
                ultra_worker.run(str(dump), str(mods), ["characters"])
                rf.assert_not_called()

            self.assertEqual(
                Path(seen_env["ULTRA_FITTED_DIR"]),
                (mods / "upscaled-textures").resolve(),
            )

    def test_language_filter(self):
        def selected(file, language, entries=(1,)):
            row = {"item": ["menu/" + file], "entries": entries}
            return ultra_worker.interface_matches(row, language)

        for code in ultra_worker.LANGUAGES[:-1]:
            self.assertTrue(selected("image/tutorial_" + code + "/page.wilay", code))
            self.assertTrue(selected("image/tutorial_cn/shared.wilay", code, (1, 260)))
            self.assertTrue(selected("font/standard.wifnt", code))
            self.assertTrue(selected("image/common.wilay", code))
        self.assertFalse(selected("image/tutorial_sp/page.wilay", "gb", (5, 6)))
        self.assertTrue(selected("image/tutorial_sp/page.wilay", "all"))
        self.assertTrue(selected("image/titlelogo_aoc_en.wilay", "ge"))
        self.assertFalse(selected("image/titlelogo_aoc_cn.wilay", "ge"))
        self.assertTrue(selected("font/standard_kr.wifnt", "kr"))
        self.assertFalse(selected("font/standard_kr.wifnt", "jp"))
        self.assertTrue(selected("image/mnu046_img02_cn.wilay", "jp"))
        self.assertTrue(selected("image/mnu046_img02_eg.wilay", "kr"))
        with self.assertRaises(ValueError):
            selected("image/common.wilay", "invalid")

    def test_partition(self):
        for path, data, expected in [
            ("chr/pc/hero", True, "materials"),
            ("chr/pc/hero", False, "pc"),
            ("menu/font/test", False, "interface"),
            ("chr/obj/backdrop", False, "interface"),
        ]:
            self.assertEqual(
                ultra_worker.component({"item": [path], "data": data}), expected
            )

    def test_pause_keeps_selection(self):
        with tempfile.TemporaryDirectory() as tmp:
            dump, mods, work = self._make_env(Path(tmp))
            with mock.patch.object(ultra_worker, "run_fitted", return_value=False):
                ultra_worker.run(dump, mods, ["characters", "interface", "materials"])
            self.assertEqual((work / "resume").read_text(), "193")

    def test_monotonic_progress(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "progress"
            progress = ultra_worker.Progress(path, 2)
            for phase, value, expected in [
                (0, 900, 450),
                (0, 100, 450),
                (1, 0, 500),
                (1, 800, 900),
            ]:
                progress.step = phase
                progress.report("test", value)
                self.assertEqual(int(path.read_text().split("|")[0]), expected)

    def test_uninstall_preserves_user_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            dump, mods, _work = self._make_env(Path(tmp))
            folder = mods / "zzzzzzz-ultra-world"
            (folder / "textures").mkdir(parents=True)
            generated = folder / "textures/example.dds.zst"
            generated.touch()
            extra = folder / "personal.txt"
            extra.touch()
            ultra_worker.remember(folder, ["textures/example.dds.zst"])
            ultra_worker.run(dump, mods, [], remove=True)
            self.assertTrue(extra.exists())
            self.assertFalse(generated.exists())

    def test_uninstall_rejects_escape(self):
        with tempfile.TemporaryDirectory() as tmp:
            dump, mods, _work = self._make_env(Path(tmp))
            folder = mods / "zzzzzzz-ultra-world"
            folder.mkdir()
            extra = mods / "personal.txt"
            extra.touch()
            ultra_worker.remember(folder, ["../personal.txt"])
            with self.assertRaises(ValueError):
                ultra_worker.run(dump, mods, [], remove=True)
            self.assertTrue(extra.exists())


if __name__ == "__main__":
    unittest.main()
