#!/usr/bin/env bash
# Run the pinned archive's first recipes with helper CPUs restricted to Nehalem.
# Python and its dependencies run natively. Only the 9 subprocesses use QEMU.
set -euo pipefail
cd "$(dirname "$0")/../.."
QEMU=$(command -v "${QEMU:-qemu-x86_64}")
export QEMU
test -x "$QEMU"
dump=$(realpath "${1:-targets}")
asset=build/release/xcde-upscaler-linux-x86_64.tar.gz
sha=$(awk -F'"' '/texture_sha/{print $2}' tools/launcher/texture_release.h)
echo "$sha  $asset" | sha256sum -c -
tmp=$(mktemp -d "$PWD/build/test-cpu.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
tar -xzf "$asset" -C "$tmp"
cd "$tmp"
for file in build/texture-model/*.{elf,so} build/linux/texture_codec.so; do
    objdump -d "$file" > disassembly
    if grep -Eq '%(ymm|zmm)[0-9]' disassembly; then
        echo "Unexpected wide vectors in $file" >&2
        exit 1
    fi
done
for file in build/texture-model/*.elf; do
    sed -i 's/^exec /exec "$QEMU" -cpu Nehalem /' "${file%.elf}"
    grep -q 'Nehalem' "${file%.elf}"
done
python3 - <<'PY'
import json
from pathlib import Path
index = Path("build/texture-model/pack.json")
rows = json.loads(index.read_bytes())[:12]
assert [r['id'] for r in rows] == list(range(12))
index.write_text(json.dumps(rows))
PY
export PATH="$PWD/bin:$PATH" OPENBLAS_NUM_THREADS=1 OMP_NUM_THREADS=1 OMP_THREAD_LIMIT=1
python_bin="$PWD/runtime"/bin/python3.13
"$python_bin" -EsB tools/texture_pack/generate.py "$dump" --jobs 2
"$python_bin" -EsB tools/texture_pack/verify.py "$dump" --jobs 2
