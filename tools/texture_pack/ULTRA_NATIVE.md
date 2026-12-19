# Ultra offline add-on

See [ULTRA.txt](ULTRA.txt) for installation, model attribution and troubleshooting.
The release zips are optional overlays for an existing Monado installation with
compressed DDS override support. Each adds a separately named launcher and
a private worker under `build/ultra`. They do not replace the game executable,
the existing launcher, or the fitted worker. The experimental in-game area loader
is separate from these releases.

## What travels with the worker

The packager reads the maintainer's verified `build/area/catalog.json` and
writes only SHA-256 version checks for input descriptors, output files and
alias pairs. The recipe catalog, offsets, filenames, original images, generated
mods, captures, saves and extracted game stay local. On first use the worker
reads the user's own dump, reconstructs the catalog and checks all entries.
A different revision can fail that check. Clear the add-on's local
`build/area/catalog.json` to force a new scan.

The fitted character pass needs the installed fitted pack. It regenerates
the intermediate UltraSharp BC7 mip from the player's dump using bc7enc,
then blends, sharpens and compresses the result. Other categories are independent.
The optimized network uses direct reads with 8x8 Winograd transforms and 16x4
matrix products. The pinned tile sizes are 200 for fitted character inputs,
288 for world and detail, and 256 elsewhere. Drivers can round differently.
Every compressed output must match its reference digest before publication.
The native worker accepts `--list` and `XCDE_ULTRA_GPU`. The development-only
PNG fallback requires a separate upstream executable.

## Maintainer build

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
python3 tools/texture_pack/package_ultra.py
(cd build/release && sha256sum -c monado-ultra-*.zip.sha256)
```

Use fresh runtime directories when changing dependency versions. The package
guard runs on both staging trees. The archive test checks CRCs before replacing
each candidate. Review the model's noncommercial terms, license notices and
corresponding source obligations for bundled dependencies before uploading.

## Verification

Run the following on the packaging host with a verified local dump at targets,
the fitted pack installed and a working Wine prefix. The release tests extract
the zips into temporary folders, run both bundled Python interpreters, exercise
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
