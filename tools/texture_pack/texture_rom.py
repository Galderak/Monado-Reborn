"""Read the same RomFS paths from an extracted copy or an uncompressed NUP."""
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path, PurePosixPath


@lru_cache(maxsize=1)
def package(path):
    try:
        from nup import NupPackage
    except ImportError:
        import sys

        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "extract"))
        from nup import NupPackage
    return NupPackage(path)


class Slice:
    """Bound map reads to one member, even for multi-gigabyte packages."""

    def __init__(self, archive, node):
        self.base = archive.offsets[node]
        self.size = archive.sizes[node]
        self.stream = open(archive.path, "rb")
        self.seek(0)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.stream.close()

    def seek(self, offset):
        if not 0 <= offset <= self.size:
            raise ValueError("Invalid RomFS offset")
        self.stream.seek(self.base + offset)

    def read(self, size=-1):
        left = self.base + self.size - self.stream.tell()
        return self.stream.read(left if size < 0 else min(left, size))


@dataclass(frozen=True, order=True)
class Member:
    path: Path
    rel: PurePosixPath = PurePosixPath("romfs")

    def __truediv__(self, part):
        return Member(self.path, self.rel / part)

    def with_suffix(self, suffix):
        return Member(self.path, self.rel.with_suffix(suffix))

    def relative_to(self, root):
        return self.rel.relative_to(root.rel)

    def glob(self, pattern):
        for name, _, _ in package(self.path).walk("romfs"):
            rel = PurePosixPath("romfs", name)
            if rel.parent == self.rel and rel.match(pattern):
                yield Member(self.path, rel)

    def is_file(self):
        return package(self.path).find(self.rel.as_posix()) is not None

    def read_bytes(self):
        return package(self.path).read(self.rel.as_posix())

    def open(self, mode):
        archive = package(self.path)
        node = archive.find(self.rel.as_posix())
        if mode != "rb" or node is None:
            raise FileNotFoundError(self.rel)
        return Slice(archive, node)


def romfs(dump):
    path = Path(dump).resolve()
    if path.is_file():
        if package(path).find("exefs/main") is None:
            raise ValueError("Missing exefs/main in package")
        return Member(path)
    if not (path / "romfs").is_dir():
        raise ValueError("Select an extracted game or uncompressed .nup")
    return path / "romfs"
