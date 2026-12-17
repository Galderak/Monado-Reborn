"""Run with the extracted Windows worker's python.exe -X utf8 -B and a Switch 1 folder."""
import argparse
import json
from pathlib import Path
import tempfile

import generate
import remove
import verify


def check(dump):
    plan = json.loads((generate.MODEL / 'pack.json').read_bytes())
    examples = {2848, 2930, 344, 1998, 2358, 5347, 7356, 10633, 10634, 5930, 2839, 3486, 39, 2218}
    rows = [r for r in plan if r['id'] in examples or 'hdr' in r or 'variant' in r]
    assert len({r['item'][0] for r in rows if 'variant' in r}) == 6
    with tempfile.TemporaryDirectory() as root:
        model = Path(root)
        mods = model / 'Mods test é'
        (model / 'pack.json').write_text(json.dumps(rows))
        generate.MODEL = verify.MODEL = model
        generate.run(argparse.Namespace(dump=dump, mods=mods, jobs=2, stage=False, enable=True))
        pack = mods / generate.NAME
        assert (pack / '.enable-on-install').is_file()
        verify.verify(dump, pack, 2)
        remove.remove(mods, dump, generate.NAME, model)
        assert not pack.exists()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dump', type=Path)
    check(parser.parse_args().dump.resolve())
