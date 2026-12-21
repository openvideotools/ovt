# WI-A.403 acceptance record

Machine: cloud container, Ubuntu 24.04 x86_64, GCC 13.3.0, clang 18.1.3, Mesa (llvmpipe, EGL surfaceless).
Date: 2026-11-17. Spec version: 1.0-rc41. Commit: the head of the WI-A.403 pull request.

Both acceptance tests need the Android emulator (or a device) with the APK built by the `android-build` CI job, which
the cloud container that implemented the WI does not have (no Android SDK, NDK or emulator can be downloaded there).
The CI job `android-emulator-smoke` (WI-0.035) runs them on every Android-touching pull request: step 5 of
`tools/android/smoke.sh` starts the in-app self-check below and requires `result=PASS` for both. That emulator
renders through SwiftShader (`-gpu swiftshader_indirect`). If it cannot create the `Interop::None` reference surface
(libplacebo's Vulkan backend), the step only prints a warning that AT1/AT2 are not evidenced; such a run is not
acceptance evidence, and the real-GPU run on the Mac Mini (`-gpu host`) below stays required.

The SwiftShader GLES of that emulator has no `EXT_texture_norm16`, so PictureHost rejects the 10-bit picture of
test 1 there (`RND-0001 ... no sampleable r16 format`) and the step reports test 1 as not evidenced. Test 2 uses
8-bit pictures, which every GLES 3.0 GPU samples; the fence path does not depend on the bit depth. On the
SwiftShader GLES libplacebo's GL passes report `GL_INVALID_ENUM` and the presented pixels differ from the reference,
so the step reports a failed test there (the log names the GL renderer) as not evidenced as well; a crash, a missing
result line or an interop other than `gl-texture` still fails the job. In short: on the CI emulator neither test is
evidenced, and both are owed by a real-GPU run.

The CI runs did find one bug of the GLES path, fixed in this PR: the plane textures were created host-readable,
which libplacebo's OpenGL backend cannot offer on GLES, so every picture was rejected (`cannot allocate the texture
of plane 0`).

## Automated checks that do run

CTest `ovt_tests_android_gl_share` (label `fast`, built on non-Android configurations whose host has EGL and GLES;
its cases skip without an EGL display) runs `android/app/src/main/cpp/gl_share.cpp` on the host's EGL. A plain
GLES 3 context stands in for Qt's:

- `GlShareContext::create()` fails without a current context, and succeeds from the current one with Qt's config
  or with the config looked up from the context; `Scope` makes the shared context current and restores the host's
  context and surfaces.
- Acceptance test 2, host half: 300 frames, each drawn on the shared context as 16 scissored stripes and fenced
  (`glFenceSync` + `glFlush`, as `OffscreenGpu::end_frame()` does), then waited on from the host context
  (`GlShareContext::wait_on_current`, as `PictureHost` does) and read back through the host context's own
  framebuffer. Every frame's checksum equals the frame drawn (no partially drawn texture).

```console
$ ./ovt_tests_android_gl_share
All tests passed (328 assertions in 3 test cases)
```

The same binary is clean under `-fsanitize=address,undefined` with `detect_leaks=1` and `tests/asan.supp`.

`app/src/picture_host.cpp` and `app/src/picture_host_android.cpp` passed `-fsyntax-only` with the project's
warning flags and `-Werror` under GCC 13 and clang 18, against the Qt 6.8.3 headers, both as the desktop build and
with the Android branches enabled; clang-tidy reports nothing on the changed files. The real NDK build is the
`android-build` CI job, which builds the renderer into the APK from this WI on.

## Emulator half: the in-app self-check

The app cannot show a picture on Android through its UI yet. No decoder feeds PictureHost (WI-2.171), and an opened
file does not reach `Project` (see the WI-A.451 record). So debuggable APKs carry `app/src/picture_selftest.cpp`,
which runs both tests inside the app when the system property `debug.ovt.picture_selftest` is `1`. It renders a
PictureHost through `QQuickRenderControl` on Qt's OpenGL ES backend (so through `Interop::GlTexture` and the fence),
reads the Qt Quick window back, and compares it with an `Interop::None` VideoSurface of the same picture (the image
`SdrPng8` encodes, as in WI-1.405's desktop test). Release APKs never run it (`ApplicationInfo.FLAG_DEBUGGABLE`).

From `android/`, with the API 36 emulator running (`-gpu host`):

```console
./gradlew :app:assembleFossDebug :app:installFossDebug
adb shell setprop debug.ovt.picture_selftest 1
adb logcat -c
adb shell am start -W -n org.openvideotools.studio.debug/org.openvideotools.studio.MainActivity
sleep 60
adb logcat -d | grep -E "OVT|ovt_render|UnsatisfiedLink|FATAL|dlopen"
adb shell setprop debug.ovt.picture_selftest 0
```

## Test 1: EMBEDDED frame on the emulator equals `SdrPng8` within 0.1 %

Self-check line: `OVT: picture-selftest AT1 backend=OpenGL interop=gl-texture size=1920x1080 differ=<n>/2073600
... result=PASS` (frame 0 of sdr709_ramp, built from its pattern definition; pass when at most 0.1 % of the pixels
differ by more than 1 per channel, the interop is `gl-texture` and PictureHost reports no error).

Result: **PASS** on a physical device (2026-12-21, record below): `interop=gl-texture`, `differ=0/2073600`.

## Test 2: 300 frames with the fence path show no partially rendered texture

Host half above. Self-check line: `OVT: picture-selftest AT2 interop=gl-texture frames=300 ... bad=0 ...
result=PASS`. It presents 300 different 8-bit 320x180 pictures (moving diagonal stripes) one after another, with
dithering off in both renders, and a frame is bad when any pixel differs from its `Interop::None` render by more
than 1 per channel. A frame sampled before the surface finished it would show the previous picture there. The ±1
tolerance replaces "checksum equal" because the GL and Vulkan backends of libplacebo may round differently; `exact`
counts the frames whose bytes are identical as well.

Result: **PASS** on a physical device (2026-12-21, record below): `bad=0`, `worst_differ=0`.

## Device record (real GPU)

Machine: Pixel Fold (felix), opened, Android 17 (SDK 37), user build, Tensor G2 with ARM Mali-G710
(`google/felix/felix:17/CP2A.260705.006/15641320:user/release-keys`), on USB to the Mac Mini runner.
Date: 2026-12-21. APK: `app-foss-arm64-v8a-debug.apk` built at 3346561, with libplacebo patch 0003 of #1166
(upstream a0759744 and 692e84be: no GLES timer queries, and the FBO read-format check on the bound framebuffer)
applied. Without that patch the Mali driver crashes in libplacebo's timer query (`glGetQueryObject*`).

```console
D=35021FDHS001B9   # the Fold's serial; the emulator was attached as well
./gradlew :app:assembleFossDebug -Povt.abis=arm64-v8a
adb -s $D install -r -t app/build/outputs/apk/foss/debug/app-foss-arm64-v8a-debug.apk
adb -s $D shell setprop debug.ovt.picture_selftest 1
adb -s $D shell am force-stop org.openvideotools.studio.debug
adb -s $D logcat -c
adb -s $D shell am start -W -n org.openvideotools.studio.debug/org.openvideotools.studio.MainActivity
sleep 60
adb -s $D logcat -d | grep -E "OVT: picture-selftest|OVT-stderr|FATAL|Fatal signal"
OVT: picture-selftest AT1 backend=OpenGL device="ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee" interop=gl-texture size=1920x1080 differ=0/2073600 error="" result=PASS
OVT: picture-selftest AT2 device="ARM Mali-G710 OpenGL ES 3.2 v1.r54p3-00eac0.1848e3b066182d5bb5a345ab256f13ee" interop=gl-texture frames=300 rendered=299 bad=0 first_bad=-1 worst_differ=0 exact=0 gl_finish=0 result=PASS
OVT: picture-selftest done
```

No crash. The other lines were the measurer's `RGBA32F is not renderable, sampleable and host-readable` (no float
render target on this driver; it disables the measurement passes only) and system DRM-modifier warnings.

- `rendered=299` of 300: PictureHost's frame counter reaches the item one frame late, so the last frame is not yet
  counted when the line is printed; all 300 frames were compared (`bad=0`).
- `exact=0` with `bad=0`: no frame is byte-identical to its Vulkan `Interop::None` reference, and every pixel of every
  frame is within the ±1 per channel tolerance of #832 (the GL and Vulkan backends of libplacebo round differently).

Device runs before this record found and fixed, in this PR: the host-readable GLES plane and output textures
(every picture rejected, then a fallback to the CPU copy), the self-check item's colour buffer following the screen
density, and the bottom-up OpenGL readback that compared AT2 upside down.
