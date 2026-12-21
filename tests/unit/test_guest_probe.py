"""tools/diag/guest_probe.py: probe files and where their code lands in the generated C."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/diag'))
import guest_probe  # noqa: E402

SOURCE = ('void f_70000010(Cpu *restrict c) {\n'
          'L_70000010:;\n'
          '    x9 = 1;\n'
          'L_70000020:;\n'
          '    x9 = 2;\n'
          '}\n'
          'void f_70000030(Cpu *restrict c) {\n'
          'L_70000030:;\n'
          '    x9 = 3;\n'
          '}\n')


class GuestProbe(unittest.TestCase):
    def test_parse(self):
        probes = guest_probe.parse_probes('# note\n@ 0x7000001F\na;\nb;\n@replace 70000020 x9 = 2;\nx9 = 5;\n')
        self.assertEqual(probes, [('7000001f', None, 'a;\nb;'), ('70000020', 'x9 = 2;', 'x9 = 5;')])

    def test_parse_rejects(self):
        for text in ('code;\n', '@ zz\n', '@replace 70000020\n', '@ 70000020 extra\n'):
            with self.subTest(text), self.assertRaises(SystemExit):
                guest_probe.parse_probes(text)

    def test_insert_after_label(self):
        out = guest_probe.inject(SOURCE, [('70000020', None, 'log();')])
        self.assertIn('L_70000020:;\nlog();\n    x9 = 2;\n', out)

    def test_replace_after_label(self):
        out = guest_probe.inject(SOURCE, [('70000020', 'x9 = 2;', 'x9 = 5;')])
        self.assertEqual(out, guest_probe.HEADER + SOURCE.replace('x9 = 2;', 'x9 = 5;'))

    def test_replace_stays_in_the_function(self):
        with self.assertRaises(SystemExit):
            guest_probe.inject(SOURCE, [('70000010', 'x9 = 3;', 'x9 = 5;')])

    def test_unknown_label(self):
        with self.assertRaises(SystemExit):
            guest_probe.inject(SOURCE, [('70000040', None, 'log();')])


if __name__ == '__main__':
    unittest.main()
