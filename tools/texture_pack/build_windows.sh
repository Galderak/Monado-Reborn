#!/usr/bin/env bash
# Cross-compile the private worker helpers on the Linux packaging host.
set -euo pipefail
cd "$(dirname "$0")/../.."
m=$(realpath "$1")
mkdir -p build/winsrc/model
cp "$m"/*.cpp build/winsrc/model/
cp "$m"/*.hpp build/winsrc/model/
m=build/winsrc/model
sed -i '/^void train(/,$d' "$m/wide.cpp"
work=$2
out=$work/build/texture-model
mkdir -p "$out"
cc=x86_64-w64-mingw32-gcc
cxx=x86_64-w64-mingw32-g++
$cc -O3 -shared -static -s tools/texture_pack/codec.c runtime/nvn/{tegra,formats}.c build/winsrc/zlib-ng-out/libz.a -o "$work/texture_codec.dll"
$cc -O3 -shared -static -s -Ibuild/winsrc tools/texture_pack/worker_hdr.c -o "$out/libhdr.so"
for name in features gate other spatial ui outline ink hybrid multi full localshade;do
    args=()
    dest=$name.exe
    case $name in
        features) args+=(tools/texture_pack/worker_blas.cpp);;
        ui) dest=uifit.exe;;
        spatial) dest=refine.exe;;
        full|localshade) dest=$name.so; args+=(-shared);;
    esac
    "$cxx" -std=gnu++20 -D_USE_MATH_DEFINES -O3 -ffunction-sections -fdata-sections -Wl,--gc-sections -static -s "$m/$name.cpp" "${args[@]}" -o "$out/$dest"
done
