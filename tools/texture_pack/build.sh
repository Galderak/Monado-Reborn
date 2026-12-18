#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
mkdir -p build/linux
cc -std=c11 -O3 -march=x86-64-v2 -shared -fPIC tools/texture_pack/codec.c runtime/nvn/tegra.c runtime/nvn/formats.c -pthread -lz -o build/linux/texture_codec.so
