# WI-4.450 acceptance record

Spec version: 1.0-rc98, with the a/b split and design of spec question #1129 (coordinator ruling 2026-12-20).
WI-4.450a (render side, PR #1136) and WI-4.450b (app host).

## Test 1: Plasma 6.4 + Mesa 25.1 (radv), HDR enabled, NATIVE requested → `active_encoding() == Pq10`

Automated parts (every CI platform where a Vulkan device with `VK_EXT_headless_surface` exists, lavapipe on Linux):

- Encoding choice (§10.4.2: PQ preferred, the extended-range linear pair otherwise):
  `render_test_vulkan_surface: Linux prefers PQ and falls back to the linear pair (§10.4.2)`.
- The surface presents to a `Kind::VulkanSurface` target on the host's instance, own device or the host's shared
  device, and keeps the picture across retargets: `render_test_vulkan_surface: init() on the host's surface renders on
  a device of its instance`, `render_test_vulkan_surface: the host's shared device presents and keeps the picture
  (§10.2.7)` (`render/tests/test_linux_vulkan_surface.cpp`).
- Display capabilities on Wayland: `render_test_display_caps: a Wayland session is capable when its surface offers an
  HDR pair`.
- The app host: `WI-4.450b: the child window is prepared before it is created and the target carries native2`,
  `WI-4.450b: the Linux backend makes VulkanSurface windows and needs a Wayland session`
  (`app/tests/models/test_native_surface_host.cpp`).

**Deferred manual record** (needs a Linux machine with an HDR monitor, KDE Plasma ≥ 6.4 or GNOME ≥ 48 with HDR
enabled in the display settings, and Mesa ≥ 25.1 radv or anv; NVIDIA's proprietary driver has no WSI HDR path).
Steps:

1. `tools/bootstrap.sh && cmake --preset linux-x64-debug && cmake --build --preset linux-x64-debug --target
   ovt_studio`.
2. In the Wayland session, run `vulkaninfo --summary` and check the driver is Mesa ≥ 25.1. Then run
   `vulkaninfo | grep -A1 HDR10_ST2084` on a window of the session: the surface formats must list
   `HDR10_ST2084_EXT`. If they do not, HDR is off in the compositor, and OVT will report "no HDR surface format".
3. Start `ovt_studio` (Qt picks the `wayland` platform; do not set `QT_QPA_PLATFORM=xcb`). Open
   `tests/corpora/patterns/pq_patches_1000.mp4` or any PQ file. Open the Display capabilities panel. Expected: "HDR
   capable: yes", source "Vulkan surface formats", supported transfers include PQ.
4. Press `Ctrl+H`. Expected: the toolbar's "HDR output" button is lit and the Display capabilities panel's output
   encoding row reads `Pq10`, with no `RND-0002` or `RND-0040` on stderr. The 1000-nit patch should be visibly brighter
   than UI white.
5. Drag the splitter next to the Picture panel slowly across its range. Expected: the HDR picture stays aligned with
   the panel (no gap or overlap wider than 1 px). Open the View menu over the picture. Expected: the picture
   switches to the SDR texture while the menu is open.

Record the date, machine (GPU, distribution, compositor and Mesa versions, monitor) and what steps 2–5 showed.

## Test 2: an X11 session → `Srgb8` with `reason == "X11 session"`

Automated: `render_test_display_caps: an X11 session is not HDR capable (WI-4.450 acceptance test 2)` (the
`DisplayCaps` reason, and `choose_native_encoding()` giving `Srgb8` without RND-0040 for that display),
`render_test_display_caps: the Linux session comes from Qt's platform and the display variables`, and on the app side
`WI-4.450b: the Linux backend makes VulkanSurface windows and needs a Wayland session`. When run under `xvfb-run`
with `QT_QPA_PLATFORM=xcb`, that test checks the error is exactly "X11 session".
