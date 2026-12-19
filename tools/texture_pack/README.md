# upscaled-textures on Linux and Windows

Choose the extracted Switch 1 folder in the launcher, then open **Mods → Upscale textures**. Keep about 10 GiB free. The background job builds upscaled-textures, installs the completed folder in the active mod directory (including `XCDE_MODS_DIR`), and enables it for the next launch. The checkbox controls later launches. The game reads the finished mod directly without Python or Switch 2 files.

**Pause** lets in-flight textures finish, then waits without counting paused time toward the estimate. **Resume** continues generation. **Stop** ends the job and keeps completed files for a later resume. **Delete upscaled textures** asks for confirmation before removing the installed pack or unfinished build. It refuses to delete a locked folder or an unrecognized file.

Closing the launcher leaves the job running. Reopen it to check progress. If interrupted, click the same button to validate and resume. Existing installations are preserved. Move an old upscaled-textures folder aside if you want to rebuild. A packaged game cannot supply the source files.

## On-demand workers

Opening the launcher or Mods tab does not fetch the worker. **Upscale textures** downloads a versioned GitHub release asset on a cache miss, checks the exact byte count and SHA-256 compiled into the launcher, then runs the worker in a private temporary directory. The launcher retains the verified archive in its writable data folder under `build/upscaler/<sha256>.tar.gz`. Resume and subsequent builds use that archive offline. Stop download discards the partial transfer. Keep the cached archive to use the offline deletion command. Allow 10 GiB free on a fresh install, including space for the worker. An external mods directory needs 9 GiB and the launcher's data directory needs about 640 MiB.

The Linux worker targets x86-64-v2. The bootstrap uses the host's Bash, curl, tar, gzip, flock and standard GNU utilities. The asset includes a standalone CPython runtime, NumPy, Pillow, OpenCV, Zstandard, zlib-ng, the native helpers, NVTT and the fitted model. The game uses the finished pack independently.

The Windows x86-64 launcher uses the system curl.exe and tar.exe and checks the downloaded archive with Windows CryptoAPI. Its worker includes embedded Python and uses ISPC for the BC6H preview. The Windows game links Zstandard statically. Install the MSYS2 UCRT64 zstd package alongside zlib when building the game from source.

## Release maintainers

The launcher is built with `tools/launcher/texture_release.h`. The Linux tag is `xcde-upscaler-v2` (Windows stays on `xcde-upscaler-v1`) in Ivanprestef2/Monado-Reborn. Publish the exact asset from `build/release/xcde-upscaler-linux-x86_64.tar.gz` under that tag and keep older tags available for existing launchers. The adjacent SHA-256 file is for independent verification. Never add the archive, model, extracted game or generated pack to the base release. Review third-party license and source distribution obligations before public distribution.

Use the trusted model directory with the original C++ helper sources. Set `BCDEC_INCLUDE` to the directory containing bcdec.h and provide GCC with OpenMP and libopenblaso.so.0. After packaging, run `bash tools/texture_pack/test_linux_cpu.sh targets` with QEMU user mode installed to check the first 12 recipes without AVX.

To produce a new pin, on the Linux packaging host supply the trusted fitted model directory and a relocatable CPython 3.13 install with NumPy and Pillow. This build used python-build-standalone via pbs-installer, NumPy 2.5.5 and Pillow 13.0.0. The packaging script uses the host NVTT, GNU runtime, Zstandard, zlib-ng and OpenBLAS libraries and Fedora license paths. Run from the checkout root with a new tag for each changed asset.

```sh
bash tools/texture_pack/package_linux.sh build/texture-model build/runtime xcde-upscaler-v2
bash tools/launcher/build_linux.sh
python3 tools/texture_pack/test_download.py
```

The test uses a loopback HTTPS fixture, temporary directories and the local targets link. Supplying an optional prior pack directory exercises resume with a disposable copy and forces representative recipes to regenerate. The fixture never uploads files. The archive is separate from the launcher and the launcher build does not depend on the packaging host's tools.

## Windows worker packaging

Keep the private review list at `build/reviewed_keys.txt` for both platforms. On a Linux host with MinGW-w64, CMake and Ninja, place the following inputs in `build/winsrc/` after verifying their provenance.

- Source trees `zstd/` v1.5.7 and `zlib-ng/` 2.2.5, plus bcdec.h.
- CPython 3.13.9 embeddable amd64 zip as `py.zip`.
- Only the four Windows amd64 wheels for CPython 3.13 used here, NumPy 2.5.5, Pillow 13.0.0, opencv-python-headless 5.1.0.95 and ispc_texcomp 1.0.1.

Run these commands with the trusted model directory including its helper sources.

```sh
bash tools/texture_pack/build_windows_deps.sh
bash tools/texture_pack/package_windows.sh build/texture-model
```

Rebuild the launcher after updating `tools/launcher/texture_release_windows.h`. The Windows asset is `build/release/xcde-upscaler-windows-x86_64.tar.gz`. Keep both assets private pending the review in ADR 0015. Before shipping, test the complete download, generation, activation, restart and removal on native Windows.

## Developer build

For direct Python development, supply the fitted model in `build/texture-model` and build the codec with a C compiler and zlib. Use Python 3, Pillow with BC7 support, NumPy, nvcompress with floating-point BC6H support, libzstd.so.1 and zlib-ng. These developer steps are unnecessary for launcher users.

## Commands from the checkout root

```sh
sh tools/texture_pack/build.sh
python3 tools/texture_pack/test_pack.py
python3 tools/texture_pack/generate.py targets --jobs 8
python3 tools/texture_pack/verify.py targets
```

Generation refuses to overwrite an installed mod. Use `--mods <separate-directory>` to build a second copy, and `--mod "<separate-directory>/upscaled-textures"` to verify it. Use `--stage` on the generator to stop before installation. Resume with the same model and dump by running again without that flag. The hidden staging folder is locked during generation, and the engine ignores it. The generator validates the Switch 1 mip hash, decoded source checksum, recipe, DDS header and saved output checksum before reusing a file. It publishes the completed directory with a rename. Progress goes to `mods/.xcde-hd-status`. Launcher builds log to `build/texture-pack.log`.

The verifier rereads the source and output files and checks them against the local manifest and recorded checksums. The integration tests exercise a fitted UI profile, a resampling profile, binary layout, independent material channels, alpha-weighted UI mipmaps, interrupted staging, corruption detection and overwrite protection.

## Source-preserving corrections

The generator overrides the older fitted recipes described below when they crop the source rectangle, reflect or duplicate sprites, omit atlas rows, recolor Riki’s arms or change flashback exposure. Those textures and additional drift candidates use integer 2× to 4× bicubic scaling. Color sprites use premultiplied filtering. Material channels are resized independently. At 2× the first mip is the decoded original. A versioned recipe field invalidates earlier staging checksums for changed files.

The private review list in build/reviewed_keys.txt contains texture hashes only. Reproduce it with select_corrections.py and the original sampler audit CSV. The screening criteria flag a channel mean of at least 8/255, a local grid error of at least 70/255, displayed RGB error of at least 12/255, a collapsed channel or a priority note. A candidate is not necessarily a visible defect. Three special paths retain their dedicated handling for the HDR preview, padded BC7 shadow and light burst. Five thin UI strips, the enemy nameplate mask and both Main Menu transition masks use straight-channel linear filtering on a 3× grid. Six 50-pixel BC7 button strips keep the earlier fits because those gave lower GPU alpha error. The local pack has 1,260 corrected recipes and 6,343 unchanged ones.

The independent sampler report in build/probe compares original and corrected results on the same Switch 1 inputs. The game comparisons in build/scenes are limited to the captured routes. The copied diagnostic binaries and generated textures are local build outputs. Keep them out of source control.

## Original fitted model and coverage

The pack provides 7,602 RGBA8 textures and one BC6H preview for 10,845 entries. Mip chains reach 1×1. The original 10,866 candidates include one same-size chain mask. Of the 10,865 remaining candidates, twelve white entries and seven exact visible UI matches need no correction. The glasses material in pc028301 retains its original channels. The red trial only saved 0.013 levels and the new green mask has no reliable equivalent.

The last 11 cases add nine entries through seven files. The light burst uses a Switch 1 edge repair because its reference slot is black. Three menu shadows share one corrected BC7 layout. The fabric uses its companion mask to guide color extension. Two packed materials keep their original units and channel order. The mapped material score uses reserved tiles. The [archive bindings](../../docs/reference/render-inventory.md#texture-resources-verified-from-the-archives) describe the chain correction.

Two local RomFS overrides distinguish pc062700.wismt and pc068700.wismt from pc069700.wismt. The builder flips one bit of an unused BC1 endpoint within each selected stream, repacks that stream with its checksum, and confirms the decoded pixels are unchanged. Both corrected arm overrides use their own original Switch 1 color stream. Other mods replacing these two packages can interfere with the lookup.

The final pass covers 68 of the 79 flagged entries. It adds 47 DDS files for 63 entries and confirms five additional uses of existing overrides. The 15 priority entries cover ten sprites, three belts and two corrected matches. The 16 cutouts preserve the bilinear silhouette at a threshold of 128. Their primary metric compares only the red edges present in both editions. The nine scenes use color and exposure fits with optional alignment. Different poses and framing can remain. The 28 other results include partial channel fits, separate menu variants, layout comparisons, a glow and a linear BC6H preview. Header and body previews assemble three separate menu pieces. The game uses their original layout. The icon sheet preserves 28 original cells.

Six local RomFS overrides distinguish shared hashes in four menu packages and the character packages pc062700.wismt and pc068700.wismt. These are copies made from the installed Switch 1 dump. The generator changes only unused block padding inside each selected surface and repacks one compressed archive with an updated checksum. Generation and verification compare the decoded source pixels and new lookup keys. Avoid stacking other menu mods that replace common_6.wilay, common_red_kizna.wilay, mnu055_img03.wilay or mnu069_cont01.wilay. Whichever mod wins determines the texture keys for those packages.

The previous 153 entries share 75 distinct overrides. These cover 58 UI images with fitted layouts, 73 character entries with shared filters and 22 material entries with 45 individually matched channels. When one source corresponds to two sizes, the shared filter can fit the first mip separately. The comparison uses the exported mip at the reference size. For materials, the mapped preview shows the verified subset in source order. Four entries have ambiguous repeated channel matches and seven have different usage flags. Inspect them in game before drawing conclusions about material appearance.

The earlier 267 entries use 173 distinct recipes. They cover 119 aligned menu or font images, 45 corrected matches, 19 references with green and blue exchanged, and 84 partial matches with 197 matched channels. The alignment, target matches and channel coefficients were selected against local Switch 2 references. Error reductions describe these fitted references. They do not measure performance on unseen images.

The generator aligns UI sprites and applies optional local corrections with premultiplied alpha. It filters packed material channels independently in Switch 1 order. When there is no match for a channel, it uses bilinear interpolation and excludes the channel from scoring. The shared override for entries 9742 and 9751 retains the original fitted 512×512 first mip and smaller mips for entries 142 and 465. Its higher-resolution base interpolates the preserved G, B and A channels and reconstructs R at 1024×1024.

The runtime identifies an override from the original swizzled mip bytes. In addition to the selected entries, 579 source uses can receive the same result. This includes 189 cases where the encoded source was unchanged across editions. The startup check indexed all 7,603 DDS files and mounted four menu packages and two character packages. It did not exercise each menu, scene or material.

## Lossless storage

The worker writes one Zstandard level 3 frame per `.dds.zst` file. The game
loads only requested textures and restores every mip before DDS validation
and upload. This saves disk space. GPU memory requirements are unchanged.
The Linux launcher checks the host libzstd.so.1 before generation. Plain DDS and
PNG mods still work independently. Existing raw installs stay untouched.
Resuming a raw staging directory converts validated DDS files individually.

Run the loader tests from the checkout with
`cc tools/texture_pack/test_zstd.c -ldl -pthread -o build/test_zstd && build/test_zstd`.
