<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: CC-BY-SA-4.0
-->

# Screenshot tests (chapter 14 §14.10.2)

`ovt_studio_screenshots.cpp` is the harness. It renders one scene of OVT Studio offscreen and writes a PNG:

```sh
build/linux-x64-debug/app/tests/screenshots/ovt_studio_screenshots --scene main_window --theme dark --out /tmp/shots
build/linux-x64-debug/app/tests/screenshots/ovt_studio_screenshots --list-scenes
```

The window is 1600×1000 at 96 DPI and scale factor 1 (the harness sets `QT_SCALE_FACTOR=1` and `QT_FONT_DPI=96`),
on the `offscreen` platform unless `QT_QPA_PLATFORM` says otherwise. The output is `<out>/<scene>_<theme>.png`, an
opaque 8-bit RGB PNG, byte-identical between runs. Settings go to a temporary directory, never the user's.

Reference images live in `<platform>/<scene>_<theme>.png` here, as ordinary committed files (no Git LFS, #1117).
Compare a render with its reference:

```sh
python -I tools/imgdiff.py --mode ui app/tests/screenshots/linux/main_window_dark.png /tmp/shots/main_window_dark.png --diff /tmp/diff.png
```

Exit 0 = match, 1 = differ (`--diff` writes `a | b | 4× difference` side by side), 2 = input error. The rule is
SSIM (grey, 7×7) ≥ 0.995 **and** no 8×8 tile with mean |Δ| above 12/255.

**Scenes with a fixture** (WI-1.576): a row of `kScenes` can carry a panel layout (a `layouts.json` the harness writes
into its config directory) and a short script of test-IPC requests (chapter 14 §14.10.3: `open`, `click`,
`select-syntax-node`, `key`, `wait-idle`, ...), run in-process through the same dispatch the test IPC uses. The phase-1
scenes are `container_tree_selected` (`h264.mp4` in the Container panel, `moov` opened and `mvhd` selected; part d),
`syntax_tree_hex_selected`, `timeline_1000_frames` (fixture made by
`app/tests/data/screenshots/make_screenshot_fixtures.sh`) and `hdr_metadata_panel`. `planes_y_u_v` (part e) is a
*picture scene*: it shows a decoded picture (`core/tests/data/hdr/sdr_bars.265`), so it needs the renderer, refuses
`OVT_RENDER_STUB=1` and turns dithering off (`HdrView.dither`, §14.10.2). The window shows the Y plane; the harness then
presses `3` and `4` and puts the picture area of the U and V planes side by side in a strip under the window image, so
one reference per theme holds all three planes (the image is wider and taller than 1600×1000 for that reason,
see #1973).

**The pointer:** before the grab the harness puts the pointer at a fixed place, never wherever the display server left
it. A picture scene hovers the centre of the picture, so the status bar shows a fixed sample; every other scene parks
the pointer on the empty right end of the menu bar, where nothing reacts to hover (part d).

**The CI comparison:** `gui_screenshot_<scene>_<theme>` (labels `gui;screenshot`, not `fast`) runs
`compare_scene.py`: it renders the scene and compares it with `linux/<scene>_<theme>.png`. It renders through Qt
Quick on OpenGL under xvfb (Mesa llvmpipe, like the OpenGL QML lane; §14.10.2, #1959), because Qt's software scene
graph draws no custom geometry (the Timeline bars), with `OVT_RENDER_STUB=1` for the picture area except in picture
scenes, which run only in builds with the renderer. Two Linux CI jobs compare: `gui` and `build-linux-x64`; macOS and
the Mac Mini do not.
A missing reference fails. The renders and any diffs go to `build/<preset>/screenshots/`, which the `gui` job uploads
as the `screenshots-linux` artifact. A new or changed reference is taken from that artifact after a person has looked
at it, never from the test itself. The references depend on the runner's Mesa llvmpipe and on the bundled font, so
a change of the runner image or of Mesa may need new ones, reviewed the same way. The harness always uses a temporary
configuration folder of its own (it ignores `OVT_CONFIG_DIR`), so a scene never touches your settings or layouts. To
render a scene locally the same way:

```sh
OVT_RENDER_STUB=1 QT_QPA_PLATFORM=xcb QT_QUICK_BACKEND=rhi QSG_RHI_BACKEND=opengl LIBGL_ALWAYS_SOFTWARE=1 \
  xvfb-run -a -s "-screen 0 1920x1080x24" \
  build/linux-x64-debug/app/tests/screenshots/ovt_studio_screenshots --scene timeline_1000_frames --theme dark --out /tmp/shots
```

**Fonts:** §14.10.2 requires the bundled `app/resources/fonts/Inter-Variable.ttf` (Inter 4.1, SIL OFL 1.1, see
`third_party/VERSIONS.md`), or the file named by `OVT_TEST_FONT`. The shipped app does not load it; only the harness
does. Without it the harness warns and uses Qt's default font, and the images are not comparable with the references.
