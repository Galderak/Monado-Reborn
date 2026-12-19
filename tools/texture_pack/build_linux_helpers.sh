#!/usr/bin/env bash
# Recompile inference code from trusted sources, never ship host-tuned executables.
set -euo pipefail
out=$1
flags=(-O3 -march=x86-64-v2 -mtune=generic)
cc "${flags[@]}" -shared -fPIC -I"${BCDEC_INCLUDE:-build/winsrc}" tools/texture_pack/worker_hdr.c -o "$out/libhdr.so"
for name in features gate other spatial ui outline ink hybrid multi full localshade; do
    dest=$name
    args=()
    case $name in
        features) args+=(-l:libopenblaso.so.0);;
        ui) dest=uifit;;
        spatial) dest=refine;;
        full|localshade) dest=$name.so; args+=(-shared -fPIC);;
    esac
    g++ -std=gnu++20 "${flags[@]}" -fopenmp "$out/$name.cpp" "${args[@]}" -o "$out/$dest"
done
