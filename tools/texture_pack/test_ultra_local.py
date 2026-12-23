"""Small cold-run integration test using the local development catalog, never the active mods."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[2]
catalog, aliases = json.loads((root / "build/area/catalog.json").read_text())
sample = {}
for k, entry in catalog.items():
    recipe = entry[2]
    if max(recipe[2][3:5]) <= 512:
        sample.setdefault(recipe[0], k)
keys = set(sample.values())
small = {k: catalog[k] for k in keys}
links = {k: v for k, v in aliases.items() if v in keys}
with tempfile.TemporaryDirectory(dir=root / "build/area") as tmp:
    d = Path(tmp)
    (d / "build/area").mkdir(parents=True)
    (d / "build/world").mkdir()
    for name in ["tools", "build/native-ultra", "build/expansion", "build/linux"]:
        (d / name).symlink_to(root / name)
    (d / "game dump").symlink_to(root / "targets")
    (d / "test-mods").mkdir()
    (d / "test-mods/upscaled-textures").symlink_to(root / "mods/upscaled-textures")
    (d / "build/area/catalog.json").write_text(json.dumps([small, links]))
    worker = [
        sys.executable,
        "tools/texture_pack/ultra_worker.py",
        "game dump",
        "test-mods",
    ]
    if "--wine" in sys.argv:
        (d / "texture_codec.dll").symlink_to(root / "texture_codec.dll")
        worker[:1] = ["wine", str(root / "build/ultra-python/python.exe"), "-X", "utf8"]
    categories = sorted({entry[0] for entry in small.values()})
    assert len(categories) == 6 and len(small) == 9
    for args in [["characters"], categories, categories]:
        subprocess.run(worker + args, cwd=d, check=True)
        print((d / "test-mods/.ultra-work/status").read_text(), flush=True)
        assert sorted(f.name for f in (d / "test-mods").glob("zzzzzzz-ultra-*")) == [
            "zzzzzzz-ultra-" + c for c in args
        ]
    for k, (cat, pack, recipe, _) in small.items():
        name = k + ".dds.zst"
        out = d / "test-mods" / ("zzzzzzz-ultra-" + cat) / "textures"
        assert (out / name).read_bytes() == (
            root / "build/world/mods" / pack / "textures" / name
        ).read_bytes()
        for low, src in links.items():
            if k == src:
                assert (out / name).samefile(out / (low + ".dds.zst"))
    print("All nine recipes matched.")

    # Force a cold batch with a bad reference. Neither the staged mod nor the
    # published mod may receive the mismatching file, even after fallback.
    bad = {k: v for k, v in small.items() if v[0] == "world"}
    for entry in bad.values():
        entry[3] = "0" * 64
    (d / "build/area/catalog.json").write_text(json.dumps([bad, {}]))
    result = subprocess.run(
        worker[:-1] + ["bad-mods", "world"], cwd=d, check=False, capture_output=True
    )
    assert result.returncode and b"Ultra output mismatch" in result.stderr, (
        result.stderr
    )
    assert not list((d / "bad-mods").rglob("*.dds.zst"))
    print("Bad reference rejected before publication.")
