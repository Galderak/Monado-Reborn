"""Test an extracted release against a local dump, without modifying installed mods."""

import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

from ultra_index import references

root = Path(__file__).resolve().parents[2]
win = "--wine" in sys.argv
platform = "windows" if win else "linux"
archive = root / f"build/release/monado-ultra-{platform}-x86_64.tar.gz"
catalog, aliases = json.loads((root / "build/area/catalog.json").read_text())
with tempfile.TemporaryDirectory(prefix="Ultra test ", dir=root / "build") as tmp:
    dest = Path(tmp)
    subprocess.run(["tar", "-xzf", archive, "-C", dest], check=True)
    addon = dest
    area = addon / "build/area"
    assert not (area / "catalog.json").exists()
    assert json.loads((area / "versions.json").read_text()) == references(
        catalog, aliases
    )
    mods = dest / "external mods"
    mods.mkdir()
    (mods / "upscaled-textures").symlink_to(root / "mods/upscaled-textures")

    def native(path):
        return "Z:" + str(path).replace("/", "\\") if win else str(path)

    py = (
        ["wine", "build/ultra-python/python.exe", "-X", "utf8"]
        if win
        else ["build/ultra-python/bin/python3.13", "-E", "-s", "-B"]
    )
    cmd = py + [
        "tools/texture_pack/ultra_worker.py",
        native(root / "targets"),
        native(mods),
    ]
    if "--scan" in sys.argv:
        # Interrupt at the prerequisite check, after genuine local indexing.
        (mods / "upscaled-textures").unlink()
        result = subprocess.run(
            cmd + ["characters"], cwd=dest, check=False, capture_output=True
        )
        assert b"Generate the fitted pack" in result.stderr, result.stderr
        (mods / "upscaled-textures").symlink_to(root / "mods/upscaled-textures")
        scanned, links = json.loads((area / "catalog.json").read_text())
        assert links == aliases and scanned.keys() == catalog.keys()
        print("Full dump indexed", len(scanned), len(links), flush=True)
    picked = {}
    for k, (_, _, recipe, _) in catalog.items():
        if max(recipe[2][3:5]) <= 512:
            picked.setdefault(recipe[0], k)
    keys = set(picked.values()) | {"25da97303ebb00ae", "4a8d4f6b8794944e"}
    small = {k: catalog[k] for k in keys}
    links = {lo: hi for lo, hi in aliases.items() if hi in keys}
    (area / "catalog.json").write_text(json.dumps([small, links]))
    (area / "versions.json").write_text(json.dumps(references(small, links)))
    args = cmd + sorted({v[0] for v in small.values()})
    for i in range(2):
        subprocess.run(args, cwd=dest, check=True)
        msg = (mods / ".ultra-work/status").read_text()
        print(msg, flush=True)
        assert f"{len(keys) * i} reused" in msg
    for k, v in small.items():
        folder = mods / ("zzzzzzz-ultra-" + v[0]) / "textures"
        assert (
            hashlib.sha256((folder / (k + ".dds.zst")).read_bytes()).hexdigest() == v[3]
        )
        for lo, hi in links.items():
            if k == hi:
                assert (folder / (lo + ".dds.zst")).samefile(folder / (hi + ".dds.zst"))
    print(platform, "matched", len(keys), "outputs")
