#!/bin/bash
# Linux x86-64 or Windows via MinGW, GCC, Vulkan, glslangValidator, libwebp headers.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
mkdir -p build/native-ultra/shaders
cd build/native-ultra
rev=37026f49824c5cf84062e7c6a5dd71445dcf610f
if [[ ! -d upstream/.git ]]; then
    git clone --depth 1 --branch v0.2.0 https://github.com/xinntao/Real-ESRGAN-ncnn-vulkan.git upstream
fi
[[ $(git -C upstream rev-parse HEAD) == "$rev" ]]
git -C upstream -c submodule.src/ncnn.url=https://github.com/Tencent/ncnn.git submodule update --init --depth 1 src/ncnn
git -C upstream/src/ncnn submodule update --init --depth 1 glslang
build=pinned
binary=ultra-vulkan
compiler=g++
config=()
link=(-lvulkan -pthread)
if [[ ${1:-} == --windows ]]; then
    build=win
    binary+=.exe
    compiler=x86_64-w64-mingw32-g++
    mkdir -p wininc
    for dir in vulkan vk_video; do ln -sfn "${VULKAN_HEADERS:-/usr/include}/$dir" wininc/; done
    loader=${VULKAN_IMPORT_LIB:-/usr/lib/wine/x86_64-windows/vulkan-1.dll}
    config=(-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc
            -DCMAKE_CXX_COMPILER="$compiler" -DVulkan_INCLUDE_DIR="$PWD/wininc" -DVulkan_LIBRARY="$loader"
            -DWebP_INCLUDE_DIR=/usr/include -DWebP_LIBRARY=/usr/lib/libwebp.so)
    link=("$loader" -static)
fi
cmake -S upstream/src -B "$build" "${config[@]}" -G Ninja -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DUSE_SYSTEM_WEBP=ON -DNCNN_AVX=OFF -DNCNN_RUNTIME_CPU=OFF
ninja -C "$build" -j "${JOBS:-8}" ncnn generate-spirv

# Preserve all arithmetic and tile boundaries. Change only the mapping of independent
# work items and use direct reads instead of staging the matrix product in shared memory.
src=upstream/src/ncnn/src/layer/vulkan
sed -e '/winograd43_transform_.*->set_local_size_xyz/s/(4, 4, 1)/(8, 8, 1)/' \
    -e '/winograd43_gemm->set_local_size_xyz/s/(4, std::min(4, num_output \/ out_elempack), 4)/(16, 4, 1)/' \
    "$src/convolution_vulkan.cpp" > native_conv.cpp
# PPM uses RGB on both platforms. Use the same relative ASCII model paths.
sed 's/^#if _WIN32/#if 0/' upstream/src/realesrgan.h > "$build/realesrgan.h"
sed -e 's/^#if _WIN32/#if 0/' -e '/net.opt.use_vulkan_compute = true;/a\    net.opt.use_shader_local_memory = false;' upstream/src/realesrgan.cpp > "$build/native_engine.cpp"
grep -q 'winograd43_gemm->set_local_size_xyz(16, 4, 1)' native_conv.cpp
[[ $(grep -c 'winograd43_transform_.*set_local_size_xyz(8, 8, 1)' native_conv.cpp) == 2 ]]
x86=upstream/src/ncnn/src/layer/x86
includes=(-I"$build" -Iupstream/src -Iupstream/src/ncnn/src -I"$build/ncnn/src" -Iupstream/src/ncnn/src/layer -I"$src" -I"$x86")
if [[ $build == win ]]; then includes+=(-Iwininc); fi
opts=(-O3 -fopenmp -std=c++17 -DNDEBUG -DNCNN_STATIC_DEFINE)
cp "$x86/cast_x86.cpp" "$build/"
sed 's/float32_to_float16(/ultra_half(/g' "$x86/cast_fp16.h" > "$build/cast_fp16.h"
"$compiler" "${opts[@]}" "${includes[@]}" -fno-rtti -fno-exceptions -Ofast \
    -include "$root/tools/texture_pack/ultra_half.h" -c "$build/cast_x86.cpp" -o "$build/native_cast.o"
"$compiler" "${opts[@]}" "${includes[@]}" -fno-rtti -fno-exceptions -Ofast -c native_conv.cpp -o "$build/native_conv.o"
"$compiler" "${opts[@]}" "${includes[@]}" "$root/tools/texture_pack/ultra_native.cpp" \
    "$build/native_engine.cpp" "$build/native_conv.o" "$build/native_cast.o" "$build/ncnn/src/libncnn.a" "${link[@]}" \
    -Wl,--start-group $(find "$build/ncnn/glslang" -name '*.a') -Wl,--end-group -o "$binary.tmp"
mv "$binary.tmp" "$binary"

bc7rev=f66c2e489b07138f2673a2fb3d27c1aa1d565c48
if [[ ! -d bc7enc/.git ]]; then
    git init -q bc7enc
    git -C bc7enc fetch --depth 1 https://github.com/richgel999/bc7enc.git "$bc7rev"
    git -C bc7enc checkout -q --detach FETCH_HEAD
fi
[[ $(git -C bc7enc rev-parse HEAD) == "$bc7rev" ]]
if [[ $build == win ]]; then
    cc=x86_64-w64-mingw32-gcc
    bc7lib=ultra-bc7.dll
else
    cc=gcc
    bc7lib=ultra-bc7.so
fi
"$cc" -shared -fPIC -O3 -ffp-contract=off -DNDEBUG -Ibc7enc "$root/tools/texture_pack/ultra_bc7.c" bc7enc/bc7enc.c -lm -o "$bc7lib"
