"""Native PLT stubs must preserve the guest SDK's copy semantics.

Regression (2026-12-10 crash on field entry, `FATAL: no function at 71` in
SpawnManager's erase): mm_mtl's vector erase shifts elements left with the guest
memcpy PLT (dest = src - 16). The SDK memcpy copies forward in order, so the
overlap is safe on Switch; the MinGW host memcpy used for the guest 'memcpy'
PLT stub copies a 32-byte region in the wrong order and duplicates the last
element instead of shifting. The erase loop then destroys that entry twice
(second time: list node already self-linked, vtable slot 1 = freed memory).
Guest memcpy must therefore be emitted as memmove.
"""
import os
import sys
import unittest

LIFTER = os.path.join(os.path.dirname(__file__), '..', '..', 'tools', 'lifter')
sys.path.insert(0, LIFTER)
try:
    import gen
    HAVE = True
except Exception:  # unicorn / lz4 / capstone not installed
    HAVE = False


@unittest.skipUnless(HAVE, 'generator dependencies (unicorn, lz4, capstone) not installed')
class NativePltTest(unittest.TestCase):
    def test_guest_memcpy_uses_memmove(self):
        stmt = gen.NATIVE_PLT_STUBS['memcpy'][0]
        self.assertIn('memmove(', stmt)
        self.assertNotIn('memcpy(', stmt)

    def test_guest_memmove_uses_memmove(self):
        stmt = gen.NATIVE_PLT_STUBS['memmove'][0]
        self.assertIn('memmove(', stmt)
        self.assertNotIn('memcpy(', stmt)


if __name__ == '__main__':
    unittest.main()
