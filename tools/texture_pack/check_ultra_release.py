"""Verify both published worker pins before enabling Ultra in a game release."""

import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]


def pins():
    header = (root / "tools/launcher/ultra_release.h").read_text()
    if "#define MONADO_ULTRA_UNIFIED 1" not in header.splitlines():
        raise ValueError("RecompLauncher requires unified Ultra worker pins")
    values = re.findall(r'ultra_(?:url|sha|bytes)\[\] = "([^"]+)"', header)
    if len(values) != 6:
        raise ValueError("Missing Ultra worker pins")
    for i, platform in enumerate(("windows", "linux")):
        url, digest, size = values[3 * i : 3 * i + 3]
        if not re.fullmatch(
            r"https://github\.com/Ivanprestef2/Monado-Reborn/releases/download/monado-ultra-v[0-9]+/monado-ultra-"
            + platform
            + r"-x86_64\.tar\.gz",
            url,
        ):
            raise ValueError("Unexpected Ultra asset URL")
        yield url, digest, int(size)


def verify(file, digest, size):
    if file.stat().st_size != size:
        raise ValueError(f"Incorrect size for {file.name}")
    with file.open("rb") as f:
        if hashlib.file_digest(f, "sha256").hexdigest() != digest:
            raise ValueError(f"Incorrect digest for {file.name}")
    print(f"Verified {file.name}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        for url, digest, size in pins():
            name = url.rsplit("/", 1)[1]
            if "--local" in sys.argv:
                file = root / "build/release" / name
            else:
                file = Path(tmp) / name
                subprocess.run(
                    [
                        "curl",
                        "-q",
                        "--proto",
                        "=https",
                        "--proto-redir",
                        "=https",
                        "-fsSL",
                        "--retry",
                        "2",
                        "--max-filesize",
                        str(size),
                        "-o",
                        file,
                        url,
                    ],
                    check=True,
                )
            verify(file, digest, size)
