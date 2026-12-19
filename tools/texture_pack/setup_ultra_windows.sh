#!/usr/bin/env bash
# Prepare the local Windows test worker from a Linux packaging host.
# Requires a MinGW x64 prefix containing zlib headers and lib/libz.a.
set -euo pipefail
cd "$(dirname "$0")/../.."
sdk=$(realpath "${1:?Pass the path to the MinGW x64 SDK prefix}")
mkdir -p build/native-ultra
tmp=$(mktemp -d build/native-ultra/python.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT
if [[ ! -e build/ultra-python ]]; then
    curl -fsSL https://www.python.org/ftp/python/3.13.5/python-3.13.5-embed-amd64.zip -o "$tmp/python.zip"
    echo "7d2650fd9d1b9d002d4a315d5f354247fd6a44f30517c7ef577b08f57a0fb6d9  $tmp/python.zip" | sha256sum -c -
    unzip -q "$tmp/python.zip" -d "$tmp/runtime"
    printf 'python313.zip\n.\n../../tools/texture_pack\nimport site\n' >"$tmp/runtime/python313._pth"
    python3 -m pip install --target "$tmp/runtime" --platform win_amd64 --only-binary=:all: \
        --python-version 3.13 --implementation cp ispc_texcomp==1.0.1 opencv-python-headless==5.1.0.95 \
        numpy==2.5.5 zstandard==0.26.0 pillow==13.0.0
    mv "$tmp/runtime" build/ultra-python
fi
x86_64-w64-mingw32-gcc -O3 -shared -static -s -I"$sdk/include" tools/texture_pack/codec.c \
    runtime/nvn/{tegra,formats}.c "$sdk/lib/libz.a" -o "$tmp/texture_codec.dll"
mv "$tmp/texture_codec.dll" texture_codec.dll
