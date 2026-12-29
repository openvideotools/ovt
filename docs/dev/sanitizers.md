# Sanitizers and suppressions

OVT runs three sanitizer configurations (chapter 14 §14.8.1). The presets come from WI-0.004 and the CI jobs
from WI-0.031; this page covers how third-party code is built and how a suppression is added.

| Preset | Sanitizers | Runtime options |
|---|---|---|
| `linux-x64-asan-ubsan` | `-fsanitize=address,undefined` | `ASAN_OPTIONS` and `UBSAN_OPTIONS` of the `asan-env` test preset |
| `macos-arm64-asan` | `-fsanitize=address,undefined` | the `asan-env-macos` test preset: as `asan-env`, plus `detect_leaks=0` and `detect_container_overflow=0` (see below) |
| `linux-x64-tsan` | `-fsanitize=thread` | `TSAN_OPTIONS=halt_on_error=1 suppressions=tests/tsan.supp` |

Run the lane locally with `tools/ctest.sh sanitizers` (or `ctest --preset sanitizers`). Run the canary with
`ctest --preset sanitizers -L canary`; it must fail, otherwise ASan is not active.

## macOS differences

Two `ASAN_OPTIONS` differ on macOS arm64, because the default ones abort every instrumented binary there:

- `detect_leaks=0`: Apple's ASan runtime has no LeakSanitizer on arm64 and aborts at start-up with
  `AddressSanitizer: detect_leaks is not supported on this platform`. CTest's Catch2 discovery then fails too, so
  the unit tests are not even registered. Leaks are checked on Linux only.
- `detect_container_overflow=0`: libc++ annotates `std::vector` for ASan, and the vcpkg packages (Catch2 among them)
  are built without `-fsanitize`. Where instrumented and plain code share a vector, ASan reports a false
  `container-overflow` (<https://github.com/google/sanitizers/wiki/AddressSanitizerContainerOverflow>). Linux uses
  libstdc++, so the option is left on there, though it only fires with `_GLIBCXX_SANITIZE_VECTOR`. Building the
  vcpkg packages with ASan (a sanitizer triplet) would let macOS turn the check back on.

## Third-party code is sanitized too

`cmake/OvtThirdPartyCommon.cmake` copies the `-fsanitize` flags of the active `OVT_SANITIZER` set into
`OVT_TP_CMAKE_TOOLCHAIN_ARGS` as `CMAKE_C_FLAGS`, `CMAKE_CXX_FLAGS` and the three `CMAKE_*_LINKER_FLAGS`, so every
CMake-based `third_party/<dep>.cmake` script builds with the same
instrumentation as OVT. Without it ASan reports false positives where instrumented and plain code meet, and TSan
misses races inside the decoders. Optimisation and debug flags are not copied: third-party code keeps its
`RelWithDebInfo` build type.

A script that does not use CMake (Meson, `configure`) must pass `OVT_TP_SANITIZER_C_FLAGS` (compile and link) and
`OVT_TP_SANITIZER_LINK_FLAGS` on itself. A script must not put its own `CMAKE_C_FLAGS` or `CMAKE_CXX_FLAGS` in
`CMAKE_ARGS`; the later definition silently replaces the other. Both are empty when sanitizers are off.

## Suppression files

| File | Runtime | Read through | Entry kinds |
|---|---|---|---|
| `tests/asan.supp` | LeakSanitizer | `LSAN_OPTIONS=suppressions=tests/asan.supp` | `leak` only |
| `tests/ubsan.supp` | UBSan | `UBSAN_OPTIONS=suppressions=tests/ubsan.supp` | check names such as `alignment`, `shift-base`, `shift-exponent`, `signed-integer-overflow`, `vptr`, `undefined` |
| `tests/tsan.supp` | TSan | `TSAN_OPTIONS=suppressions=tests/tsan.supp` | `race`, `race_top`, `thread`, `mutex`, `signal`, `deadlock`, `called_from_lib` |

One file serves one runtime: ASan's own kinds (`interceptor_*`, `odr_violation`) belong to `ASAN_OPTIONS` and a
file that mixes them with `leak` makes both runtimes abort with `failed to parse suppressions`. UBSan takes check
names, not `-fsanitize` group names, so `shift` and `implicit-conversion` are rejected. `check_suppressions.py`
enforces both.

The `asan-env` test preset sets `LSAN_OPTIONS=suppressions=${sourceDir}/tests/asan.supp`, so `ctest --preset
sanitizers` and the `asan-ubsan` CI job read `tests/asan.supp`. The UBSan and TSan files are not wired into a preset
yet. LeakSanitizer prints `Suppressions used:` with a count per entry at exit, so a suppressed leak stays visible in
the log.

LSan matches an entry against the function, file and module of each frame of the allocation stack. ASan records
that stack with the fast frame-pointer unwinder, which stops at the first library built without frame pointers
(a distribution driver, for example), and a library that was `dlclose`d before exit shows as `<unknown module>`
and has no name to match. When the only named frame is deep in the stack, give that one test binary the slow
unwinder rather than the whole lane: `ovt_catch_discover_tests(<target> ENVIRONMENT_MODIFICATION
"LSAN_OPTIONS=string_append::fast_unwind_on_malloc=0")`, as `render/tests/CMakeLists.txt` does for the Vulkan
probe (#207).

In the clang 16 build (`linux-x64-asan-ubsan`), a test that loads Mesa (lavapipe, or the EGL driver of the GLES
tests) preloads the libLLVM that lavapipe links. Without the preload, LeakSanitizer can crash at exit ("Tracer caught
signal 11") when compiler-rt 16 misreads libLLVM's thread-local block (#1716). A new test binary that creates a Vulkan
instance or an EGL display adds `ENVIRONMENT_MODIFICATION ${lsan_dtls_preload}` (render/tests) or calls
`ovt_lsan_dtls_preload()` (other directories). `render/tests/lsan_dtls_preload.cmake` explains why, and
`render_lsan_dtls_preload_check` fails if the preloaded file goes missing. Delete both once the sanitizer build uses
clang 17 or later.

## Adding a suppression

1. Reproduce the report and make sure the code is not OVT's. Findings in OVT code are fixed, never suppressed.
2. Find or open the upstream issue. A suppression without a link to it is rejected.
3. Add the entry under a comment that carries the link, with no blank line in between, as narrowly as possible
   (one function or one file, not a whole library):

   ```text
   # libaom: leaks the film grain table on a failed read. https://aomedia.issues.chromium.org/issues/NNNN
   # Remove when the pin in third_party/VERSIONS.md reaches the fixed release.
   leak:aom_film_grain_table_read
   ```

   Consecutive entries share the comment above the first one; a blank line ends the block.
4. Run `python -I tools/check_suppressions.py`. It exits 1 with `E-NOURL`, `E-KIND` or `E-EMPTY` and the line
   number when an entry has no `https://host/path` link above it, uses an entry kind that the sanitizer does not
   know, or has no pattern.
5. Name the entry and the issue in the pull request body, under Deviations. Remove the entry when the pin moves
   past the fix.
