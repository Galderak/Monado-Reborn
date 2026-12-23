#!/usr/bin/env bash
# Run after placing the two dependency source trees under build/winsrc.
set -euo pipefail
cd "$(dirname "$0")/../../build/winsrc"
cc=x86_64-w64-mingw32-gcc
for p in zstd zlib-ng;do
 src=$p
 if [ "$p" = zstd ];then src=zstd/build/cmake;fi
 cmake -G Ninja -B $p-out -S $src -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=$cc -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres -DCMAKE_BUILD_TYPE=Release -DZLIB_COMPAT=ON -DZLIB_ENABLE_TESTS=OFF -DZSTD_BUILD_PROGRAMS=OFF -DZSTD_BUILD_TESTS=OFF
 ninja -C $p-out -j8
done
