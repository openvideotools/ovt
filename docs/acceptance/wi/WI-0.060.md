# WI-0.060 acceptance record

Spec version: 1.0-rc17. Written 2026-11-09 in a Linux cloud container (no macOS, no `otool`, no Qt), so the
macOS-only steps are **pending**: they run on the Mac Mini and the output is pasted into this file before the PR is
approved. Runs 1 to 11 and run 13 (run 1 is the first "Mini run" below; there is no run 12 in this record) and the icon
check below were run on the Mac Mini (dates in Pacific time); the clean-macOS-13 launch (AT2) has not been run.

## Test 1: only `@rpath`, `@executable_path`, `/usr/lib`, `/System` references (`fix_rpaths.py` exit 0)

Automated part, run here against fake `otool` / `install_name_tool` (the logic of `fix_rpaths.py`, not the Apple
tools): `tools/tests/test_mac_fix_rpaths.py`, 14 tests, run by `ctest --preset pr` through the pytest registration in
`tests/CMakeLists.txt`.

```console
$ pytest tools/tests/test_mac_fix_rpaths.py -q
..............                                                           [100%]
14 passed
```

| Given / When / Then line | Test |
|---|---|
| clean bundle, verify, exit 0 | `test_clean_bundle_passes` |
| a build-tree or Homebrew path is a violation naming the file | `test_absolute_build_tree_reference_fails_and_names_the_file`, `test_homebrew_reference_fails` |
| an `@rpath` reference that resolves to nothing fails | `test_unresolvable_rpath_reference_fails` |
| an `LC_RPATH` outside the bundle fails | `test_rpath_outside_the_bundle_fails` |
| `--fix` repairs plugins, is idempotent, cannot invent a missing library | `test_fix_repairs_plugin_references_and_rpaths`, `test_fix_is_idempotent`, `test_fix_cannot_invent_a_missing_library` |

Pending, on the Mini (real `otool`, real Qt, real `macdeployqt`), as the `ovt-build` user from the repository root:

```sh
tools/bootstrap.sh --no-qt   # only if the toolchain is not there yet
export QT_ROOT_DIR=<Qt version directory from tools/install_qt.py, e.g. $HOME/Qt/ovt/6.8.3, not its macos/ subdirectory>
cmake --preset macos-arm64-release
cmake --build --preset macos-arm64-release
tools/mac/bundle.sh macos-arm64-release      # prints the .app path; exit 0 includes fix_rpaths.py verification
echo "bundle rc=$?"
python3 -I tools/mac/fix_rpaths.py "build/macos-arm64-release/bundle/OVT Studio.app"; echo "verify rc=$?"
# every Mach-O, independently of the script:
find "build/macos-arm64-release/bundle/OVT Studio.app" -type f | while read -r f; do
  file -b "$f" | grep -q Mach-O && otool -L "$f" | tail -n +2 | awk '{print $1}'
done | sort -u | grep -v -E '^(@rpath/|@executable_path/|@loader_path/|/usr/lib/|/System/)' ; echo "stray refs above (none expected)"
codesign --verify --strict "build/macos-arm64-release/bundle/OVT Studio.app"; echo "codesign rc=$?"
ls "build/macos-arm64-release/bundle/OVT Studio.app/Contents/Resources" | head -20   # THIRD_PARTY_NOTICES.md, LICENSES, PATENTS
```

Record: command output, date, machine (to fill in).

Mini run on main 9e32d98 (2026-12-25 Pacific, macOS 15.8.2 arm64, Apple M4, Qt 6.8.3; the Mini's report is
`/mnt/project-files/wi-0.060-bundle-result.md`): `tools/mac/bundle.sh macos-arm64-release` exit 1 in the `ovt_notices`
target. The licence gate passed (0 findings, 85 components); `gen_notices.py` stopped with `E-NOTICE-MISSING` for
`CURL::libcurl`, `OpenSSL::Crypto` and `OpenSSL::SSL`. Cause: vcpkg's `curl[ssl]` is the `openssl` feature on every
platform that is not Windows or UWP (the port at the pinned vcpkg commit), so the macOS bundle carries a vcpkg-built,
statically linked libcurl and OpenSSL, and their texts are in the vcpkg port's `share/curl/copyright` and
`share/openssl/copyright`. `gen_notices.py` looked for `libcurl` and `ssl`/`crypto` there. It now maps the CMake names to
the port names (`tools/tests/test_gen_notices.py`). No bundle was built; the re-run on the head of the PR that fixes this
is pending, and AT1 and AT2 stay open until then.

Mini run 2 on #1632 (d2fc1fc, same machine; report `/mnt/project-files/wi-0.060-bundle-result-2.md`): the licence gate
and the notices step pass (85 components, 26 in `THIRD_PARTY_NOTICES.md`, no `E-NOTICE-MISSING`). `bundle.sh` then
stopped at `fix_rpaths.py --fix` with 17 problems after `macdeployqt`: QtGraphs (the Statistics panel's charts,
WI-2.485) needs QtQuick3D, QtQuick3DRuntimeRender and QtQuick3DUtils, which `macdeployqt` did not copy (6 problems);
eleven Qt plugins carry `@loader_path/../../Frameworks/...` references (11). `macdeployqt` also printed errors for the
SQL driver plugins (their client libraries do not exist; `bundle.sh` removes `PlugIns/sqldrivers` afterwards, as
Studio does not use QtSql) and for `@rpath/libMoltenVK.dylib` (the dylib is copied into Frameworks before it runs, and
the verification would name it if it were missing). The follow-up PR makes `fix_rpaths.py --fix --qt-lib` copy the
missing Qt frameworks from Qt's lib directory (repeatedly, for their own dependencies), reports every reference
it cannot rewrite (so a plugin's `@loader_path/../../Frameworks/...` reference that stays is named, not allowed:
spec section 13.5.2 and AT1 forbid `@loader_path` references), and `bundle.sh` runs `ovt doctor` on the finished
bundle (a Vulkan/MoltenVK probe; fatal with `OVT_BUNDLE_REQUIRE_GPU=1`). Why the eleven plugin references were not
rewritten in run 2 is not known; run 3 prints `cannot rewrite` lines if the cause is a missing library, and the kept
bundle shows it otherwise. **No Mac bundle may be handed out until the Qt-embedded notices of #1644 are in**: the
bundle gains QtQuick3D and QtShaderTools, and the notices file lacks what Qt embeds.

Mini run 3 on #1648 (2a358d1, `/mnt/project-files/wi-0.060-bundle-result-3.md`): the same 17 problems, no `copied`
and no `cannot rewrite` line, two causes. (1) `fix_file` and the check dropped the first `otool -L` line of every
`.dylib` as its install name, but Qt's plugins are MH_BUNDLE files without `LC_ID_DYLIB`, so that line is their first
real dependency (the `@loader_path/../../Frameworks/...` one in all 11 plugins): never rewritten, never reported. The
script now drops it only for a file whose `otool -D` prints an install name
(`test_a_bundle_without_an_install_name_keeps_its_first_dependency`). (2) The Mini's own Qt install has QtGraphs but no
QtQuick3D: it predates `qtquick3d` in `tools/install_qt.py` (WI-2.485b, 2026-12-03; CI installs into its own
`$RUNNER_TEMP/Qt` with the script, so it has it), so `--qt-lib` had nothing to copy. The script now names a framework
that is needed and absent from Qt's lib directory. `tools/install_qt.py --target desktop` installs it (the kit marker
lists the modules, so the old kit is installed again); that changes the Mini and waits for the owner. The `ovt doctor`
probe runs only when the bundle was ad-hoc signed (an unsigned arm64 binary is killed); when it is skipped (unsigned, or
no libMoltenVK.dylib) `bundle.sh` prints `doctor skipped (reason)` and fails if `OVT_BUNDLE_REQUIRE_GPU=1`. Run 4 is
below.

**AT1 was not met in runs 1 to 10 and is met by run 11 below (a Qt kit with qtquick3d, exit 0).** Run 4 on the Mini's
first Qt showed what was left on the way: none of the 11 `@loader_path` problems, no problem except QtGraphs'
QtQuick3D references, every remaining problem tied to a `QtQuick3D...framework is needed by the bundle and is not in
<qt lib>` line, and identical `fix_rpaths.py` output when it is run twice.

**Run 4** (2026-12-25 Pacific, Mac Mini Mac16,10 M4, PR #1648 at 4d1f1be, `OVT_BUNDLE_REQUIRE_GPU=1`, Qt without QtQuick3D;
the Mini's log is summarised here, not committed). `bundle.sh` stopped at step 6 with rc=1, twice:
`fix_rpaths.py` reported 122 Mach-O files and 6 problems, all QtGraphs and `libgraphsplugin.dylib` references to
QtQuick3D, QtQuick3DRuntimeRender and QtQuick3DUtils, each with an `is needed by the bundle and is not in <qt lib>`
line. None of the 11 `@loader_path` plugin problems is left (17 before), no `cannot rewrite` line, and the
`fix_rpaths.py` lines of the repeat run are identical. AT1 was not met on that Qt (it has no qtquick3d).

**Run 5** (2026-12-25 Pacific, Mini, 4d1f1be) used a Qt kit with qtquick3d at `~/Qt/ovt-quick3d`, installed by
`tools/install_qt.py` with Karl's OK ("Yes, you can install a new copy of Qt.", 2026-12-25 18:04 Pacific).
`fix_rpaths.py` copied the 11 QtQuick3D frameworks from the new kit, and run 4's 6 QtGraphs problems were gone. One
problem was left (141 Mach-O files): `QtQuick3DAssetUtils` links `QtQuickTimeline`, an add-on module the kit does not
have. Cause: macdeployqt copies the whole QtQuick3D QML directory, including the `QtQuick3D.AssetUtils` module
(RuntimeLoader). Nothing in `app/` imports it (Studio imports QtQuick, Controls, Layouts, Window, Shapes, Dialogs, and
QtGraphs for `StatisticsCharts.qml`). Fix: `bundle.sh` removes `Resources/qml/QtQuick3D/AssetUtils` and
`QtQuick3DAssetUtils.framework` after macdeployqt, so the bundle needs no QtQuickTimeline. Run 6 on the same kit must
give exit 0 for `bundle.sh` and `fix_rpaths.py`, no AssetUtils in the QML folder, and a Statistics panel that opens
cleanly in the bundled Studio.

**Run 6** (2026-12-25 Pacific, Mini, 72727c2, same kit) failed with the same one problem. macdeployqt also puts the
module's QML plugin at `Contents/PlugIns/quick/libqtquick3dassetutilsplugin.dylib`, which the first fix did not remove;
it links the framework, so `fix_rpaths.py` copied the framework back. Fix: `bundle.sh` removes everything named
`*assetutils*` (any letter case) under the bundle, and fails if anything named AssetUtils or QuickTimeline is left after
`fix_rpaths.py`. The Statistics panel's QtGraphs QML is checked without a click by `tools/mac/check_bundle_qml.sh`: Qt's
own `qml` tool, copied to a scratch folder and pointed at the bundle's Frameworks, loads
`tools/mac/bundle_qml_check.qml` (GraphsView with bar, pie and scatter series) with `QML_IMPORT_TRACE=1`,
`QT_PLUGIN_PATH` and `QML_IMPORT_PATH` set to the bundle's folders; it fails if a plugin cannot load or a file outside
the bundle is used. Run 7 passed the bundle (0 problems twice, no AssetUtils or Timeline, signed, doctor OK) and failed
only in `check_bundle_qml.sh`: Qt's `qml` is a universal binary, so its rpath was listed once per architecture and the
second `-delete_rpath` failed. The script now thins the copy to the host architecture, lists each rpath once, keeps
spaces in paths (the app is named "OVT Studio.app"), re-signs after the edits, and creates its charts under a
window-less QtObject root. Run 8 part 1 then stopped in `qml`: the bundle ships only the cocoa platform plugin, which is
not usable on a runner without a screen. The script now copies the Qt kit's `libqoffscreen.dylib` next to its copy of
`qml` (thinned, retargeted to the bundle's Frameworks and signed the same way; never into the bundle), and it proves
what loaded: `DYLD_PRINT_LIBRARIES` (set inside perl, as dyld strips it for system programs) must list only images from
the bundle, the scratch folder and the system, with QtCore, QtGui, QtQml, QtGraphs and QtQuick3D from the bundle, and
the pass line is printed only after that. Run 9 part 1: the QML file ran to its end and printed its pass line
(GraphsView works without a window), but on macOS 15.8.2 `DYLD_PRINT_LIBRARIES` gave only bare `move delayed to loaded:
<name>` lines, no paths, so the image check failed. The proof now samples the live process (`lsof -p <pid> -Fn`, which
keeps paths with spaces, plus `vmmap -w` when it works), requires the same bundle images, fails when no image is listed,
prints qml's output and keeps the scratch folder on any failure, and has a `--probe` mode that only prints what each
source gives. Run 10: the probe listed 444 images, all 20 Qt images from the bundle, and the QML check passed; the proof
failed only because `vmmap` and `lsof` write the scratch folder differently (`/var/...` against `/private/var/...`). All
paths are now compared without a leading `/private` before `/var`, `/tmp` or `/etc`, the bundle's and the Qt install's
paths included. Run 11 repeats the check and then one full run.

**Run 11** (2026-12-25 Pacific, Mini, #1648 head 2151099 plus patches 0001 to 0005, kit `~/Qt/ovt-quick3d/6.8.3`) passed
both parts. The five patches it applied are the pushed commits `7e243cc`, `24b4e1e`, `69e0ebd`, `5a9a6e0` and `45d5b24`,
byte for byte (`git format-patch` of each equals the patch file that was run). `check_bundle_qml.sh` on run 7's bundle:
rc=0 and its pass line. One full `bundle.sh macos-arm64-release` with `OVT_BUNDLE_REQUIRE_GPU=1`: rc=0; `fix_rpaths.py`
reported 139 Mach-O files and 0 problems twice (after `--fix` and at the final check) with 10 `copied` frameworks
(QtQuick3D and its dependencies); nothing named AssetUtils or Timeline in the bundle; `ovt --version` printed OVT Studio
0.1.0, Qt 6.8.3 and all plugins; `ovt doctor --strict` found Apple M4, Vulkan 1.2.296 through MoltenVK; the QtGraphs QML
check passed; `codesign --verify --deep --strict` rc=0; size 255 MB. The output of `fix_rpaths.py` was identical on the
repeat in runs 4 to 7. AT1 is met on this machine and Qt kit. Still open: AT2 (a clean macOS 13 VM), and no Mac bundle
may be handed out until the Qt-embedded notices of #1644 are in.

Second run for determinism of the script outputs: repeat `bundle.sh` and compare `fix_rpaths.py` stdout; the file
list and the `otool -L` set must be identical (Mach-O bytes carry build timestamps and are not compared).

### Run 13: the bundle from main be9e41f, with the Qt notices (Mac Mini, 2026-12-27, Pacific)

Main be9e41f21 (#1733 merged, so #1648, #1672, #1715 and #1733 are in). `cmake --preset macos-arm64-release`,
`cmake --build --preset macos-arm64-release` (2082 steps), then `tools/mac/bundle.sh macos-arm64-release` twice, with
the Mini's Quick3D-enabled Qt 6.8.3 copy and the default ad-hoc signature. Nothing was uploaded. Full result:
`/mnt/project-files/wi-0.060-bundle-main-result.md`.

- `bundle.sh` rc=0; `fix_rpaths.py`: 139 Mach-O files, 0 problems, twice; the QtGraphs QML check passed;
  `codesign --verify --deep --strict` rc=0; 256 MB.
- `ovt doctor` from inside the bundle: rc=0; aom, de265, ffmpeg and ffmpeg_hevc load from `Contents/PlugIns/ovt/`; GPU
  Apple M4, Vulkan 1.2.296 (MoltenVK); h264 and h265 hardware decoders ok at 1080p and 2160p, av1 has none.
- `THIRD_PARTY_NOTICES.md` (697 552 bytes): one `| Qt | 6.8.3 | LGPL-3.0-only |` row; 44 `### Qt: ...` sections; dav1d
  1.5.1 with its BSD-2-Clause text; 0 matches for `/Users/`, `/home/`, `/private/` or the user name.
- The app opened `core/tests/data/container_stream/h264.mp4` (64x48): status bar, Picture panel, Container tree and
  Units list filled; log `picture decoder opened: ffmpeg:h264_videotoolbox`, **and** FFmpeg's
  `Failed setup for format videotoolbox_vld: hwaccel initialisation returned error`. So for this file it is not a
  confirmed hardware decode. The Mini's guess, unverified, is that VideoToolbox refuses a frame as small as 64x48; the
  picture is shown regardless. On the icon2-7525b79-1 bundle (the run-2 icon bundle below), a 1920x1080 H.264 file
  (`syn_h264_gop60_1080p.mp4`) logged `picture decoder opened: ffmpeg:h264_videotoolbox` and no
  `Failed setup for format videotoolbox_vld`, so the failure was specific to the 64x48 file. Source: `/mnt/project-files/wi-0.060-notices-check.md`
  (Mini, 2026-12-28 00:35 PST = 08:35 UTC): 1080p, 0 `Failed setup` lines; 64x48, 1.
- `PATENT_NOTICE.md` is **not** in the icon2-7525b79-1 bundle's
  `Contents/Resources`; the AOM `PATENTS` text and its `LICENSES` copy
  are. Source: the same file, section 1 (`find` over the bundle: no `PATENT_NOTICE.md` anywhere;
  `Contents/Resources/PATENTS` begins
  "Alliance for Open Media Patent License 1.0"). The notices build writes `PATENT_NOTICE.md` only with
  `OVT_NOTICES_PATENT=ON`; see #1805.
- Determinism: two `bundle.sh` runs from the same build tree gave identical app folders (`diff -rq` empty; 2378 files,
  217 symlinks; the same SHA-256 over all file hashes, ad-hoc signatures included). This compares the script's output,
  not two compiles.
- Icon: **none** in this run, because `rsvg-convert` is not installed on the Mini (`iconutil` is). A first try with
  Quick Look and `sips` was wrong: opaque white corners, the artwork shifted to the top left at about 75 % size, and a
  yellow strip in the 16 and 32 px sizes. The bundle now takes a committed PNG set (`app/resources/mac/icon/`, drawn
  from the SVG by `tools/mac/make_icon.py`) and builds the `.icns` with `iconutil` alone. Checked on the Mini on
  2026-12-27 (Pacific; the result file is stamped 2026-12-28 01:38 UTC) with main be9e41f plus this change, two
  `bundle.sh` runs (`wi-0.060-icon-result-20261228T013855-c671.md` in the project files, run 2):
  - `bundle.sh` rc=0 both times; `fix_rpaths.py` 139 files, 0 problems; `codesign --verify --deep --strict` rc=0;
    256 MB; the app launches, shows as "OVT Studio" and opens the H.264 test MP4.
  - `ovt-studio.icns` (193 539 bytes) is in `Contents/Resources`, and Info.plist has `CFBundleIconFile` =
    `ovt-studio`. All ten slots are present. The corners were checked in four slots (512@2x = 1024 px, 16@2x = 32 px,
    32 px and 16 px) and are (0,0,0,0) in each.
  - The 1024 px slot is pixel-identical to the committed PNG; the rounded square spans 64 to 959 of 1024; no yellow
    at the sizes checked (1024, 32 and 16 px). macOS shows this icon for the app (NSWorkspace). The 16 and 32 px
    slots come back from the `.icns` with the same alpha and the same opaque pixels, but edge colours that differ by
    up to 38 on partly transparent pixels (iconutil seems to store the two small sizes with a mask).
  - Two bundles from the same build tree are identical (`diff -rq` empty).

The condition "no Mac bundle may be handed out until the Qt notices are in" (runs 1 to 11 and 13 above) is met. Handing a
bundle out still waits for signing and notarisation (WI-0.061), the patent-notice decision (Karl's, issue #1805) and
AT2 below.

### FR-MAC-008: Open With and `open -a` (found 2026-12-28, fixed by the PR for #1866)

FR-MAC-008 (claimed by this WI and WI-1.454) says Studio supports Finder "Open With" and drag to the dock icon; its
acceptance line is `open -a ovt-studio corpus/syn_h264_gop60_1080p` opens the file. **That line failed until the PR
for #1866:** on the bundle from main bc2b2c965 the Mini saw `open -a "OVT Studio.app" file.mp4` start the app at the
welcome screen and never load the file (File ▸ Open worked). The app handled no `QFileOpenEvent`. The fix (a relay
that queues such events until the window is ready) is in that PR; the cases to run on the Mini are in
`/mnt/project-files/patches/issue-1866/mini-run.md`, and the result is recorded here when they have run.

## Test 2: a clean macOS 13 VM launches the bundle (manual)

Pending; needs a macOS 13 VM, which the Mini does not have. Steps for whoever has one: copy
`OVT Studio.app` (from `build/macos-arm64-release/bundle/`, or the x86_64 one on an Intel VM) to the VM with
`ditto`, `xattr -cr "OVT Studio.app"` (it is ad-hoc signed, not notarised: WI-0.061), open it, and record that the
window appears, `OVT Studio.app/Contents/MacOS/ovt --version` prints, and `ovt plugins` lists `aom`. Record date
and VM image. Until then this line stays open.

## Deviations / assumptions

- The bundle is built from the built `OVT Studio.app` skeleton plus `cmake --install` into `Contents/`, then moved to
  the bundle layout (spec §13.5.2 amended, rc17), because `GNUInstallDirs` names are fixed at configure time.
- `fix_rpaths.py` rewrites an `@loader_path/` reference to `@rpath/` and rejects it if it cannot (the spec sentence
  lists only `@rpath`/`@executable_path`); an `@loader_path` entry in `LC_RPATH` is allowed.
- `bundle.sh` ad-hoc signs at the end because an arm64 binary will not run unsigned after `install_name_tool`/`strip`.
  Real signing, entitlements and notarisation stay with WI-0.061.
- The bundle icon is built from the committed PNG set with `iconutil`; without `iconutil` the bundle has no icon.
