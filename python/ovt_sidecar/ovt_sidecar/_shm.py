# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Maps the host's POSIX shared-memory objects (chapter 9 §9.7.3). The only module of ovt-sidecar that maps memory.

FR-CNT-104 keeps the Python packages from mapping media files. These objects are not files: the host creates them
with shm_open() and fills them with decoded, normalised frames. On macOS they support neither read() nor pread(), so
a mapping is the only way in. tools/lint_no_direct_file_access.py exempts this one file (#1518), and only names
of the form "/ovt-…" are accepted, so it cannot be used on a path.
"""

from __future__ import annotations

import _posixshmem  # CPython 3.8+: shm_open() without multiprocessing's resource tracker
import mmap
import os

SharedMap = mmap.mmap


def map_shm(name: str, writable: bool, create_size: int | None = None) -> SharedMap:
    """Maps the shared-memory object ``name``; with ``create_size`` creates it first (O_EXCL, 0600; fake hosts)."""
    if not name.startswith("/ovt-") or "/" in name[1:]:
        raise ValueError(f"not an OVT shared-memory name: {name!r}")
    flags = os.O_RDWR if writable or create_size is not None else os.O_RDONLY
    if create_size is not None:
        flags |= os.O_CREAT | os.O_EXCL
    fd = _posixshmem.shm_open(name, flags, 0o600)
    try:
        if create_size is not None:
            os.ftruncate(fd, create_size)
        # An explicit size: mmap(fd, 0) needs S_ISREG, which a macOS shm object is not. macOS also rounds the size
        # fstat() reports up to a page, so a creator maps exactly what it asked for.
        size = create_size if create_size is not None else os.fstat(fd).st_size
        prot = mmap.PROT_READ | (mmap.PROT_WRITE if writable or create_size is not None else 0)
        return mmap.mmap(fd, size, prot=prot)
    finally:
        os.close(fd)
