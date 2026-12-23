<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: LGPL-2.1-or-later
-->

# ovt (Python)

Python bindings for Open Video Tools (chapter 12 §12.4, WI-4.540). `ovt._core` is a pybind11 extension over the
public C API (`ovt/ovt.h`) only; the `ovt` package adds the object model (`ovt.open()`, `Container`, `Stream`,
`Decoder`, `Picture`) on top of it.

```python
import ovt

with ovt.open("clip.mp4") as f:
    s = f.video()
    print(s.codec, len(s.frames), s.frames[0].type)
```

## Block-level analysis

```python
fa = s.analyze(5, planes=["recon"])          # display index 5; needs an analysis plugin
fa.grid.qp.shape                             # (cells_h, cells_w) int16 NumPy view, no copy
y = fa.plane("recon", 0)                     # (H, W) read-only view of the reconstructed luma
```

`Stream.analyze` and `analyze_range` decode with an analysis plugin (libaom, libde265, FFmpeg). The wheel bundles
none, so they raise `ovt.Unsupported` until a plugin is on `OVT_PLUGIN_PATH` or the plugin search path
(`ovt doctor`). Grid vectors are views over the FrameAnalysis buffer. A plane view is memory of the analysis
session: delete it (or take `.copy()`) before the next `analyze` call, which raises `RuntimeError` while one is alive.

## Building

From a configured checkout (see `CLAUDE.md` §5 for the dependencies):

```sh
pip wheel ./python -w dist --no-deps
```

scikit-build-core configures the repository root with `python/pyproject.toml`'s CMake defines and installs the
`python` component only. Developer builds of the test suite build `ovt_py` too when CMake finds Python 3.11+ with
its development module and the pip `pybind11` (`tools/requirements-test.txt`); `ctest -L python` runs
`python/tests`.

Release wheels come from `.github/workflows/wheels.yml` (cibuildwheel; cp311, cp312 and cp313 on manylinux_2_28
x86_64/aarch64 and macOS 13.0+ arm64/x86_64). The workflow only builds and tests: it does not publish to PyPI.

## What a wheel contains

- `ovt/_core.*.so` and `libovt_core`, next to it (RPATH `$ORIGIN` / `@loader_path`), plus the FFmpeg core libraries
  that libovt_core links.
- The pure-Python modules, the generated `ovt.fb` FlatBuffers classes and the `py.typed` marker.
- **No patent-pool codecs in core:** wheels build with `OVT_PATENT_CODECS_IN_CORE=OFF` until the owner's legal check
  of distributing H.264/H.265 decoders in a Python package.
- No plugins (de265, FFmpeg, libaom), no XPSNR, no UVQ, no GUI and no render module.
- Linux wheels decode in software only (no VA-API: a bundled libva would not match the system's VA drivers);
  macOS wheels keep VideoToolbox, which is a system framework.
- `libstdc++` and `libgcc` are linked statically on Linux, so the wheel does not depend on the build image's
  gcc-toolset runtime.

One wheel per interpreter: pybind11 has no stable-ABI (abi3) mode (chapter 12 §12.4.1).

## Licence

The `ovt` wheel is GPL-3.0-or-later as a whole (it bundles GPL-compatible third-party code). pybind11 is
BSD-3-Clause. The wheel's `*.dist-info/licenses/` holds the repository's `LICENSES/` texts (OVT and every bundled
library, including the AOM patent licence) and `third_party/VERSIONS.md`, which names each bundled library, its
version and its licence.
