# WI-A.408 acceptance record

WI-A.408 was split into three pull requests: a (#1578, fill, lines and misc passes on GLES), c (#1611, the app side
and the emulator check) and b (this record's pull request: arrows, labels and the id buffer on GLES). This record
holds the real-GPU run of part b. The automated checks of every part are named in their pull request bodies.

## WI-A.408b on a Pixel Fold (Mali-G710, OpenGL ES 3.2)

- Date: 2026-12-25 (Pacific). Run by the Mac Mini session with the phone on its USB port. Only an update install
  (`adb install -r`); no setting changed. The debug property `debug.ovt.picture_selftest` was `0` before the run and
  was set back to `0` after it.
- Code tested: the WI-A.408b patch, commit `12b4b7dbf11b31b927720c7cf518ee09453b1895`, applied with `git am` onto
  `1f4044b92cc72eb65e845d50401431293e6b3099` (#1639's head). This is the code of this pull request before it
  was moved onto `main`; the pull request body names any change the move made to these files.
- APK: foss debug, arm64-v8a (`./gradlew :app:assembleFossDebug -Povt.abis=arm64-v8a`).
- Device: Pixel Fold, fingerprint `google/felix/felix:17/CP2A.260705.006/15641320:user/release-keys`. GPU:
  `ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee`.

### AT4: the in-app self-check draws every overlay pass on the device

Commands (the steps file `fold-run-408b.md` in the project's shared folder):

```sh
adb shell setprop debug.ovt.picture_selftest 1
adb shell am start -W -n $PKG/org.openvideotools.studio.MainActivity
sleep 60
adb logcat -d -v threadtime > fold-408b-logcat.txt
adb shell setprop debug.ovt.picture_selftest 0
grep -o 'OVT: picture-selftest.*' fold-408b-logcat.txt
grep -E 'RND-0002|RND-0080' fold-408b-logcat.txt
```

Output (first run):

```text
OVT: picture-selftest scheduled in 3000 ms
OVT: picture-selftest AT1 backend=OpenGL device="ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee" interop=gl-texture size=1920x1080 differ=0/2073600 error="" result=PASS
OVT: picture-selftest AT2 device="ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee" interop=gl-texture frames=300 rendered=299 bad=0 first_bad=-1 worst_differ=0 exact=0 gl_finish=0 result=PASS
OVT: picture-selftest AT4 device="ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee" interop=gl-texture fill_drawn=1 lines_drawn=1 misc_drawn=1 arrows_drawn=1 labels_drawn=1 unavailable=none error="" result=PASS
OVT: picture-selftest done
```

A second run gave the same AT4 line (`arrows_drawn=1 labels_drawn=1 unavailable=none error="" result=PASS`).

RND lines: no `RND-0002` and no `RND-0080 overlay pass …` in either run. The only `RND-0080` lines are the allowed
"measurements unavailable" ones (#1534, owed by WI-A.409), three in the first run:

```text
RND-0080 measurements unavailable: RGBA32F is not renderable, sampleable and host-readable
```

Result: **PASS**.

### AT5: the overlays on screen and in Diagnostics

- A screenshot taken about 18 s after a self-check start shows the app's Welcome page, not the synthetic frame: the
  self-check renders off screen, so it cannot be seen in a screenshot. The arrows and labels on the Mali GPU are
  shown by AT4's pixel checks (`arrows_drawn=1`, `labels_drawn=1`), which compare drawn pixels against the
  overlay-free render. Real streams could not show them in this run because the tested base predates #1627, which bundles
  the AV1 analysis plugin in the APK; without it a stream shows "n/a (plugin)" (#1623).
- The Diagnostics panel (Errors tab, filter "All"), opened from its tab after a fresh start, is empty: no `RND-0080`
  row for arrows, labels or the id buffer.

Result: **PASS** for the Diagnostics check. The by-eye view was owed by a second run, recorded below.

## WI-A.408b, second Fold run (AT4 again, Diagnostics, AT5 by eye on an AV1 clip)

- Date: 2026-12-26. Same phone, GPU and fingerprint as above, unfolded (inner display). Update install only; the
  self-check property was `0` before and after. The test clip was pushed to Download and removed afterwards.
- Code tested: the WI-A.408b patch, commit `017d7f1a203d3d5733e782928276bf902a61c821`, applied with `git am` onto
  `main` at `ee1613429a9072d68f0f1bfc6513a90e2570a200` (applied commit `c304df416dc3a54fbcba9755412eb740ac8285ce`).
  That base includes #1627, which bundles the AV1 analysis plugin in the APK
  (`git merge-base --is-ancestor 820fe5b HEAD` held). APK: foss debug, arm64-v8a.

### AT4: PASS

```text
OVT: picture-selftest AT1 backend=OpenGL device="ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee" interop=gl-texture size=1920x1080 differ=0/2073600 error="" result=PASS
OVT: picture-selftest AT2 device="ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee" interop=gl-texture frames=300 rendered=299 bad=0 first_bad=-1 worst_differ=0 exact=0 gl_finish=0 result=PASS
OVT: picture-selftest AT4 device="ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee" interop=gl-texture fill_drawn=1 lines_drawn=1 misc_drawn=1 arrows_drawn=1 labels_drawn=1 unavailable=none error="" result=PASS
```

No `RND-0002` and no `RND-0080 overlay pass …`. The only `RND-0080` lines are three allowed "measurements
unavailable" lines (#1534).

### Diagnostics: PASS

After a fresh start, Diagnostics ▸ Errors, filter "All", is empty. (With the clip open later it shows one row, the
allowed `RND-0080 measurements unavailable`.)

### AT5 by eye on `core/tests/data/container_stream/av1.mp4`

The clip (64×48 AV1, 8 frames) was opened through the system file picker. The status bar read
`ovt-av1-64x48.mp4 · Track 0 · AV1 (av01) · 64×48`, fitted at 902 %. On frame 7 with F5 (QP map) and M (motion
arrows):

| Expected | Seen |
| --- | --- |
| The mode reads "QP map", not "n/a (plugin)" or "n/a (renderer)" | yes (`F5 QP map`) |
| Block fill (QP heatmap) | yes: one tint, because every block of this clip has QP 0 |
| Block grid | yes (64×64 down to 8×8; 4×4 in frame 6) |
| QP labels | yes (`0` in each block) |
| Motion arrows | none on frames 1 to 7 |

The log of this step has no `RND-0002`, no `RND-0080 overlay pass …`, no `ANA-PLG-…` and no `DEC-PLUGIN-…` line.
Before F5, the default F1 mode showed the block-size labels (`8x8`, `4x4`, `16x16`).

**The clip has no motion.** libaom 3.12.1's own `inspect` example, built with `CONFIG_INSPECTION=1` (the
libaom version of `third_party/VERSIONS.md`, without OVT's inspection patches, which do not change motion vectors),
was run on the clip's IVF twin:

```sh
ffmpeg -i core/tests/data/container_stream/av1.mp4 -c copy av1.ivf
inspect av1.ivf -mv -r -m > mv.json
```

Frame 0 is a key frame. Frames 1 to 7 are inter frames whose 192 mode-info units (4×4) all use a reference frame,
and every motion vector is (0, 0). A vector shorter than `mv_min_px` on screen is drawn as a 2×2 px dot (× dpr) at
the block centre (§10.5.4), not an arrow. With F5's QP labels on, each such dot sits under the block's centred label,
so the screenshot can neither show nor rule out the dots, and the run could not confirm that M was on. The absent
arrows are therefore expected for this clip and are not a failure. They are also not evidence that arrows draw on a
real stream.

Result: the fill, grid and QP labels are seen by eye on a real AV1 stream on the Mali GPU: **PASS**. Arrows on the
device are evidenced only by AT4 (`arrows_drawn=1`, a pixel check of the synthetic MV frame); no arrows were seen by
eye, because the only AV1 clip with block data in the repository has none.

### Other observations of the run (not acceptance criteria)

- Android 17 showed "This app isn't 16 KB compatible. ELF alignment check failed" for several Qt libraries on the
  first start. The self-check passed behind it. Tracked in #1390.
- The steps file first said Diagnostics opens with F12. That was wrong: F12 is the HDR false colour overlay mode
  (chapter 11 §11.4.2), and the app did switch to it, as specified. Diagnostics has no shortcut.
- The screenshots and the filtered logcat stay with the run (project shared folder and the Mac Mini), not in the
  repository.
