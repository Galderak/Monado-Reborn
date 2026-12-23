# Ultra offline add-on

See [ULTRA.txt](ULTRA.txt) for installation, model attribution and troubleshooting.
The launcher downloads one verified worker archive on first use and caches it
under `build/ultra-cache`. Unified releases share one Python runtime across
the fitted and Vulkan passes. The models stay out of the game release.

## What travels with the worker

The packager reads the maintainer's verified `build/area/catalog.json` and
writes only SHA-256 version checks for input descriptors, output files and
alias pairs. The Ultra recipe catalog, original images, generated
mods, captures, saves and extracted game stay local. On first use the worker
reads the user's own dump, reconstructs the catalog and checks all entries.
A different revision can fail that check. Clear the bootstrap cache's
`mods/.ultra-work/catalog.json` to force a new scan.

The unified worker includes the fitted manifest and helpers. It prepares 808
character color bases in `mods/.ultra-work/fitted-pc`, reusing validated
files from a legacy installation when possible. It regenerates
the intermediate UltraSharp BC7 mip from the player's dump using bc7enc,
then blends, sharpens and compresses the result. Other categories are independent.
The optimized network uses direct reads with 8x8 Winograd transforms and 16x4
matrix products. The pinned tile sizes are 200 for fitted character inputs,
288 for world and detail, and 256 elsewhere. Drivers can round differently.
Every compressed output must match its reference digest before publication.
The native worker accepts `--list` and `XCDE_ULTRA_GPU`. The development-only
PNG fallback requires a separate upstream executable.

## Unified packaging

Place both pinned Ultra and both pinned fitted archives in a directory under
their SHA-256 names (`<digest>.tar.gz`). Use the URLs and digests from
`ultra_release.h`, `texture_release.h` and `texture_release_windows.h`.
Run this from the repository root with Python 3.13 or newer.

```sh
python3 tools/texture_pack/package_ultra.py --with-fitted --reuse-ultra \
  --inputs build/worker-inputs --header build/ultra_release.h monado-ultra-v2
(cd build/release && sha256sum -c monado-ultra-*.tar.gz.sha256)
```

This reuses the pinned native binaries and version checks, updates the Python
scripts, and copies platform-specific fitted helpers and notices. Only the
generated header enables the unified launcher. Publish and verify the assets
before replacing `tools/launcher/ultra_release.h` with that header. Leave out
`--reuse-ultra` to rebuild from the native inputs described below.

For a local preview, configure CMake with `-DMONADO_ULTRA=ON` and
`-DMONADO_ULTRA_HEADER="$PWD/build/ultra_release.h"` and place the platform
archive in the data root as `build/ultra-cache/<digest>.tar.gz`. The launcher
verifies the cache against those pins without contacting GitHub.

Bits 0 through 5 select characters, world, NPCs, enemies, props and weapons.
Bits 6 and 7 select interface and materials. Essential uses 193, Complete uses
255 and 256 is reserved for confirmed removal of inventoried files.
Component repair rechecks installed files. The retry mask tracks categories
with rejected textures, so verified files are reused.

## Native maintainer build

Use a clean Linux x86-64 packaging host with Git, CMake, Ninja, GCC, clang,
glslangValidator, Vulkan development files, libwebp headers, SDL3, zlib, unzip,
curl, Python, pip and uv. Cross-compiling requires MinGW x64 with OpenMP and
a prefix containing the static zlib archive and Vulkan import library.
The packaging host also needs the license texts named in package_ultra.py.

The maintainer must supply the validated local reference catalog, plus
`ultrasharp-4x.bin` and `ultrasharp-4x.param` under `build/expansion/models`.
The packager pins both model digests. Do not commit the reference catalog
or the model. Build the Windows launcher using tools/launcher/build.sh on
its Windows build host and place the result at build/xcde_launcher.exe.

```sh
bash tools/texture_pack/setup_ultra_linux.sh
bash tools/texture_pack/setup_ultra_windows.sh "$SDK"
bash tools/texture_pack/build_ultra_native.sh
VULKAN_IMPORT_LIB="$SDK/lib/libvulkan-1.dll.a" bash tools/texture_pack/build_ultra_native.sh --windows
bash tools/launcher/build_linux.sh
python3 tools/texture_pack/package_ultra.py --with-fitted --inputs build/worker-inputs monado-ultra-v2
(cd build/release && sha256sum -c monado-ultra-*.tar.gz.sha256)
```

Use fresh runtime directories when changing dependency versions. The package
guard runs on both staging trees. The archive test checks CRCs before replacing
each candidate. Review the model's noncommercial terms, license notices and
corresponding source obligations for bundled dependencies before uploading.

## Verification

Run the following on the packaging host with a verified local dump at targets,
a working Wine prefix and, for legacy workers, the fitted pack installed.
The release tests extract the archives into temporary folders, run both bundled Python interpreters, exercise
all nine recipes plus two fitted variants, compare output digests and check
cache reuse and aliases. The full scan option also tests a first run without
the fitted pack. The local test forces a bad reference to check rejection.

```sh
python3 tools/texture_pack/test_ultra_release.py --scan
python3 tools/texture_pack/test_ultra_release.py --scan --wine
XCDE_ULTRA_NATIVE=strict PYTHONPATH="$PWD/build/native-ultra/linux-wheels" python3.13 tools/texture_pack/test_ultra_local.py
```

Wine uses the host Vulkan driver. Test native Windows and additional GPU drivers
before expanding the compatibility claims. No dedicated CPU backend is supplied.
