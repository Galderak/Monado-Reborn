#!/usr/bin/env bash
# Prepare the Linux worker on the packaging host, using a relocatable CPython.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=build/native-ultra
mkdir -p "$work" build/linux
uv python install 3.13.18
py=$(uv python find --managed-python 3.13.18)
"$py" -I -c 'import sys;print(sys.base_prefix)' >"$work/python-root"
if [[ ! -d "$work/linux-wheels" ]]; then
    tmp=$(mktemp -d "$work/wheels.XXXXXXXX")
    trap 'rm -rf "$tmp"' EXIT
    python3 -m pip install --target "$tmp" --only-binary=:all: --python-version 3.13 \
        --implementation cp --platform manylinux_2_28_x86_64 --platform manylinux_2_27_x86_64 \
        --platform manylinux_2_17_x86_64 --platform manylinux2014_x86_64 \
        ispc_texcomp==1.0.1 opencv-python-headless==5.1.0.95 numpy==2.5.5 zstandard==0.26.0 pillow==13.0.0
    mv "$tmp" "$work/linux-wheels"
fi
gcc -O3 -fPIC -shared tools/texture_pack/codec.c runtime/nvn/{tegra,formats}.c -lz -o build/linux/texture_codec.so
