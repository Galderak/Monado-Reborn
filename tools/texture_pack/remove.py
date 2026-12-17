"""Remove only a recognized upscaled-textures output tree while holding its build lock."""
from pack_lock import lock as exclusive, linked
import hashlib
import json
from pathlib import Path
import shutil
import sys


def remove(mods, dump, name, model):
    if name not in ('upscaled-textures', '.xcde-hd-staging'):
        raise ValueError('Unknown texture folder')
    root = mods.resolve() / name
    if linked(root) or root.is_relative_to(dump.resolve()) or dump.resolve().is_relative_to(root):
        raise ValueError('Unsafe texture folder')
    lock = root / 'build.lock'
    if linked(lock) or not lock.is_file():
        raise ValueError('Missing upscaled-textures build lock')
    with exclusive(lock):
        index = (model / 'pack.json').read_bytes()
        rows = json.loads(index)
        allowed = {'summary.json', 'build.lock', '.enable-on-install', '.pause', '.stop'}
        for row in rows:
            filename = row['key'] + '.dds'
            allowed.update(('textures/' + filename, 'textures/' + filename + '.zst', 'checks/' + filename + '.sha256'))
            if 'variant' in row:
                allowed.add('romfs/' + row['item'][0])
        dirs = {parent.as_posix() for path in allowed for parent in Path(path).parents}
        for entry in root.rglob('*'):
            rel = entry.relative_to(root).as_posix()
            if linked(entry) or not ((entry.is_file() and rel in allowed) or
                                          (entry.is_dir() and rel in dirs)):
                raise ValueError('Unrecognized file, keeping pack: ' + rel)
        if name == 'upscaled-textures':
            summary = json.loads((root / 'summary.json').read_text())
            if summary.get('index') != hashlib.sha256(index).hexdigest():
                raise ValueError('Unrecognized pack, keeping files')
        # Hide the pack before removing files. Interrupted cleanup can resume.
        stage = root.parent / '.xcde-hd-staging'
        if root != stage:
            if stage.exists() or linked(stage):
                raise ValueError('Remove the partial build first')
            root.rename(stage)
        for child in stage.iterdir():
            if child.name != lock.name:
                if child.is_dir():
                    shutil.rmtree(child)
                else:
                    child.unlink()
        (stage / lock.name).unlink()
        stage.rmdir()


if __name__ == '__main__':
    remove(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3],
           Path(__file__).resolve().parents[2] / 'build/texture-model')
