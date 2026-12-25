# WI-4.540 acceptance record (parts a–c; chapter 12 §12.4)

Automated: acceptance test 1 (`python/tests/test_open.py::test_version_and_api`, the FR-API-008 import check per spec
question #1132), acceptance test 2 (`test_frames_type_is_frametype_name`, part b) and acceptance test 3
(`test_picture_planes_zero_copy_and_lifetime`, part a) run in every CI build tree as CTest `python_api_pytest`.

Acceptance test 1 says "run against the wheel". Pull requests build only the Linux x86_64 wheels, so this file records
the first `wheels.yml` runs that built every §13.7.1 platform. Each repaired wheel was installed and ran
`pytest python/tests/test_open.py` (cibuildwheel `CIBW_TEST_COMMAND`), which covers all three acceptance tests.

## Test 1: the import check passes against every wheel

Workflow: `.github/workflows/wheels.yml` (cibuildwheel v3.4.1; cp311, cp312, cp313; `auditwheel`/`delocate` repair).

- Run 1: <https://github.com/openvideotools/ovt/actions/runs/50932092248>, push to `main`, commit `a90b3c0` (the
  WI-4.540c merge), 2026-12-22. Linux x86_64, Linux aarch64 and macOS arm64 passed. macOS x86_64 failed in
  `CIBW_BEFORE_ALL`: Homebrew's `meson` built `python@3.15` from source on the Tier 3 Intel image and could not link
  it. That is fixed by the PR that adds this file.
- Run 2: <https://github.com/openvideotools/ovt/actions/runs/50944683846>, `workflow_dispatch` on
  `claude/project-thread-pftnsm`, commit `b3c9866` (main `a90b3c0` + the meson fix), 2026-12-22 01:27–01:59Z.
  All four platforms passed.

Run 2, per platform (GitHub-hosted runners; spec version 1.0-rc102):

| Platform (runner) | Wheels (one per cp311 / cp312 / cp313) | Size each | `test_open.py` |
|---|---|---|---|
| Linux x86_64 (`ubuntu-22.04`, manylinux_2_28) | `ovt-0.1.0-cp31{1,2,3}-cp31{1,2,3}-manylinux_2_28_x86_64.whl` | 20.8 MB | 18 passed, ×3 |
| Linux aarch64 (`ubuntu-22.04-arm`, manylinux_2_28) | `ovt-0.1.0-cp31{1,2,3}-cp31{1,2,3}-manylinux_2_28_aarch64.whl` | 19.6 MB | 18 passed, ×3 |
| macOS arm64 (`macos-15`, deployment target 13.0) | `ovt-0.1.0-cp31{1,2,3}-cp31{1,2,3}-macosx_13_0_arm64.whl` | 17.6 MB | 18 passed, ×3 |
| macOS x86_64 (`macos-15-intel`, deployment target 13.0) | `ovt-0.1.0-cp31{1,2,3}-cp31{1,2,3}-macosx_13_0_x86_64.whl` | 19.8 MB | 18 passed, ×3 |

Twelve wheels; every `pytest` run ended `18 passed`. The wheels were kept as run artefacts (14 days) and not published.

Result: PASS.

What a wheel contains (patent-pool-free core, no plugins, no VA-API on Linux, static libstdc++) is in
`python/README.md`. Publishing to PyPI and shipping H.264/H.265 decoding in a wheel wait for the owner.
