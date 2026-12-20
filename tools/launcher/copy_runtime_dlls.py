#!/usr/bin/env python3
"""Copy every non-system DLL a launcher exe imports beside the exe itself (build/).

Launched directly (double-click build/xcde_launcher.exe, no wrapper putting MSYS2 on PATH), the Windows
loader searches the exe's own folder first: every DLL in the exe's import closure (SDL3 and the Vulkan
loader today, plus whatever they import, e.g. libiconv-2.dll) must be there or the exe fails to start,
silently. Reuses make_portable's PE import reader so the closure is found, not listed by hand.

Usage: copy_runtime_dlls.py <exe> <MSYS2 UCRT64 bin folder> <output folder>
Exits 1 when a needed DLL is in neither folder (the exe would not start standalone).
"""
import os
import shutil
import sys

PKG_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'package')
sys.path.insert(0, PKG_DIR)
from make_portable import collect_dlls  # noqa: E402


def main():
    if len(sys.argv) != 4:
        sys.exit('usage: copy_runtime_dlls.py <exe> <msys ucrt64 bin> <output folder>')
    exe, msys_bin, out = (os.path.abspath(p) for p in sys.argv[1:])
    found, missing = collect_dlls([exe], [msys_bin], set())
    for low, src in sorted(found.items()):
        dst = os.path.join(out, os.path.basename(src))
        if os.path.abspath(src) != dst:
            shutil.copy2(src, dst)
    if missing:
        sys.exit(f'{exe} needs DLLs found in neither {out} nor {msys_bin}: {", ".join(sorted(missing))}')
    print(f'launcher runtime DLLs beside the exe: {", ".join(sorted(found)) or "(none)"}')


if __name__ == '__main__':
    main()
