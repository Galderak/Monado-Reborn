"""Cross-process exclusion for generation and removal."""
import os
from contextlib import contextmanager


def linked(path):
    return path.is_symlink() or (os.name == 'nt' and path.is_junction())


@contextmanager
def lock(marker):
    # Windows cannot rename or delete a directory containing an open lock.
    # Keep the existing marker for pack recognition and lock its parent instead.
    target = marker
    if os.name == 'nt':
        target = marker.parent.parent / '.xcde-hd.lock'
    if linked(marker) or linked(target):
        raise ValueError('Unsafe texture lock')
    with target.open('a+b') as handle:
        if os.name == 'nt':
            import msvcrt
            handle.seek(0)
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            marker.touch(exist_ok=True)
        else:
            import fcntl
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
