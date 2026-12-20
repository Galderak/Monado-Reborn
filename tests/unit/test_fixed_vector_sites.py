"""T-FV96: the fixed_vector<T, 96> overflow patches (games/xcde/fixed_vector_sites.py, games/xcde/patches.py)."""
import importlib.util
import os
import sys
import unittest

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')
sys.path.insert(0, os.path.join(ROOT, 'tools', 'lifter'))
import patchfmt  # noqa: E402

NSO = os.path.join(ROOT, 'targets', 'exefs', 'main')
GENERATED = os.path.join(ROOT, 'generated', 'main')
CRASH_SITE = 0x70003eba6c   # f_70003eb990's `mov w2, #0xe3` (crash 2026-12-20)


def load(name, rel):
    spec = importlib.util.spec_from_file_location(name, os.path.join(ROOT, rel))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class TestPatchTable(unittest.TestCase):
    """Runs without the dump: the table in patches.py and the code each patch emits."""

    @classmethod
    def setUpClass(cls):
        cls.patches = load('xcde_patches_fv96', 'games/xcde/patches.py')

    def test_crash_site_is_patched_past_its_size_store(self):
        rows = {row[0]: row for row in self.patches._FV96_SITES}
        self.assertIn(CRASH_SITE, rows)
        self.assertEqual(rows[CRASH_SITE][2], 0x70003eba90)   # after `str x8, [x20, #0x180]`

    def test_patches_are_synced_ops_jumping_inside_their_function(self):
        for site, word, target, check, function in self.patches._FV96_SITES:
            patch = self.patches.PATCHES[site]
            self.assertIsInstance(patch, patchfmt.SyncedOpPatch)
            self.assertEqual(patch.req, 'T-FV96')
            self.assertEqual(patch.expected, word)
            self.assertEqual(patch.target, target)
            self.assertLess(function, site)
            self.assertLess(check, site)
            self.assertLess(site, target)

    def test_emit_passes_the_site_to_the_helper(self):
        patch = self.patches.PATCHES[CRASH_SITE]

        class Gen:
            @staticmethod
            def word(a):
                return 0x52801c62

        code = patch.apply(Gen(), CRASH_SITE)
        self.assertIn('xcde_fixed_vector_full(c, 0x70003eba6cull)', code)
        self.assertIn('_Bool take_patch_branch =', code)


@unittest.skipUnless(os.path.isfile(NSO) and os.path.isdir(GENERATED), 'needs the dump and generated sources')
class TestFinder(unittest.TestCase):
    """With the dump: the finder still proves exactly the sites patches.py lists."""

    @classmethod
    def setUpClass(cls):
        try:
            cls.finder = load('xcde_fixed_vector_sites', 'games/xcde/fixed_vector_sites.py')
        except ImportError as error:   # capstone
            raise unittest.SkipTest(str(error))
        cls.sites, cls.rejected = cls.finder.scan(NSO, GENERATED)
        cls.patches = load('xcde_patches_fv96b', 'games/xcde/patches.py')

    def test_table_matches_the_finder(self):
        self.assertEqual(self.finder.as_tuples(self.sites), self.patches._FV96_SITES)

    def test_only_the_known_96_site_is_rejected(self):
        # f_70001023c0 (8-byte entries) reads the new size right after storing it, and masks w27 inside the push:
        # a skip there cannot be proven, so it keeps the original behaviour.
        rejected_96 = [bl for bl, reason in self.rejected if reason == 'size store is not size + 1']
        self.assertEqual(rejected_96, [0x700010255c])

    def test_every_site_is_a_96_entry_check_and_its_assert_line(self):
        img = self.finder.Image(NSO)
        for site, _word, _target, check, _function in self.finder.as_tuples(self.sites):
            self.assertEqual(img.insn(site).op_str, 'w2, #0xe3')
            cmp = img.insn(check - 4)
            self.assertEqual(cmp.mnemonic, 'cmp')
            self.assertTrue(cmp.op_str.endswith('#0x60'), cmp.op_str)


if __name__ == '__main__':
    unittest.main()
