import os
import stat
import re
from pathlib import Path


def _unlinked(path):
    path = Path(os.path.abspath(path))
    volume_root = re.match(r"\\\\\?\\Volume\{[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\}(?=\\|$)",
                           str(path), re.IGNORECASE)
    for ancestor in (path, *path.parents):
        is_volume_root = volume_root and str(ancestor).rstrip("\\").casefold() == volume_root[0].casefold()
        try:
            # A GUID volume without its trailing slash names the device, not its root directory.
            attributes = (os.stat(volume_root[0] + "\\", follow_symlinks=False)
                          if is_volume_root else ancestor.lstat())
        except FileNotFoundError:
            attributes = None
        if attributes is not None and (stat.S_ISLNK(attributes.st_mode)
                or getattr(attributes, "st_file_attributes", 0) & 0x400):
            raise ValueError("Staging input/output contains a link")
        # Python 3.11 lists the invalid namespace-only \\?\ parent above a GUID volume.
        # Check the real volume root itself, then stop before that non-filesystem parent.
        if is_volume_root:
            break
    return path


def _regular(path):
    path = _unlinked(path)
    if not stat.S_ISREG(path.stat().st_mode):
        raise ValueError("Staging requires a regular file")
    return path


def _directory(path):
    path = _unlinked(path)
    if not path.is_dir():
        raise ValueError("Staging requires an existing directory")
    return path


def _identity(path):
    observed = _regular(path).stat()
    return observed.st_dev, observed.st_ino, observed.st_size, observed.st_mtime_ns
