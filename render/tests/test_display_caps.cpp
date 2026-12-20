// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.407 display_probe() (chapter 10 §10.4.5): the portable rules with fake screens (acceptance tests 1 and 2), the
// surface-format check, and the "not implemented" stubs of the other platforms. A real screen is Karl's XDR record
// (docs/acceptance/wi/WI-1.407.md); the NSScreen glue itself has no automated test.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "ovt/render/display_caps.h"
#include "platform/display_caps_rules.h"
#include "platform/native_target.h"

namespace {

using ovt::render::DisplayCaps;
using ovt::render::DisplayTarget;
using ovt::render::detail::caps_from_screen;
using ovt::render::detail::ScreenInfo;

// MoltenVK's surface formats (every format x every colour space), as in test_native_target.cpp, abridged.
std::vector<VkSurfaceFormatKHR> moltenvk_formats() {
  const std::array<VkFormat, 3> formats = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT,
                                           VK_FORMAT_A2B10G10R10_UNORM_PACK32};
  const std::array<VkColorSpaceKHR, 4> spaces = {VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, VK_COLOR_SPACE_BT2020_LINEAR_EXT,
                                                 VK_COLOR_SPACE_HDR10_HLG_EXT, VK_COLOR_SPACE_HDR10_ST2084_EXT};
  std::vector<VkSurfaceFormatKHR> out;
  for (const VkFormat f : formats) {
    for (const VkColorSpaceKHR c : spaces) {
      out.push_back({f, c});
    }
  }
  return out;
}

// A DisplayCaps char field as a string (no array-to-pointer decay at the call sites).
template <std::size_t N>
std::string text(const char (&field)[N]) {  // NOLINT(modernize-avoid-c-arrays)
  return {std::begin(field), std::find(std::begin(field), std::end(field), '\0')};
}

ScreenInfo xdr_screen() {
  ScreenInfo s;
  s.have_screen = true;
  s.current_edr = 1.0F;  // no EDR content on screen yet
  s.potential_edr = 16.0F;
  s.primaries_name = "P3";
  s.os_name = "macOS 15.5";
  s.surface_check = ScreenInfo::SurfaceCheck::Done;
  s.surface_formats = moltenvk_formats();
  return s;
}

ScreenInfo sdr_screen() {
  ScreenInfo s = xdr_screen();
  s.potential_edr = 1.0F;
  s.primaries_name = "BT.709";
  s.surface_check = ScreenInfo::SurfaceCheck::NotRun;  // not needed: no headroom
  s.surface_formats.clear();
  return s;
}

}  // namespace

TEST_CASE("render_test_display_caps: SDR-only Mac is not HDR capable (acceptance test 1)", "[fast][render]") {
  const DisplayCaps caps = caps_from_screen(sdr_screen());
  CHECK_FALSE(caps.hdr_capable);
  CHECK_FALSE(caps.hdr_active);
  CHECK(text(caps.reason) == "display has no EDR headroom");
  CHECK(caps.headroom == 1.0F);
  CHECK(caps.potential_headroom == 1.0F);
  CHECK(text(caps.source) == "NSScreen");
  CHECK(text(caps.primaries_name) == "BT.709");
  CHECK_FALSE(caps.wide_gamut);
  CHECK(text(caps.platform_detail) == "macOS 15.5; SDR");
}

TEST_CASE("render_test_display_caps: XDR Mac reports potential headroom (acceptance test 2)", "[fast][render]") {
  const DisplayCaps caps = caps_from_screen(xdr_screen());
  CHECK(caps.potential_headroom >= 1.5F);
  CHECK(caps.hdr_capable);
  CHECK(text(caps.reason).empty());
  CHECK(text(caps.platform_detail) == "macOS 15.5; XDR");
  CHECK(text(caps.primaries_name) == "P3");
  CHECK(caps.wide_gamut);
  CHECK(caps.supports_pq);
  CHECK(caps.supports_hlg);
  CHECK(caps.supports_scrgb);
  CHECK(std::isnan(caps.sdr_white_nits));
  CHECK(caps.max_nits == 0.0F);
}

TEST_CASE("render_test_display_caps: capability uses the potential value, headroom the current one", "[fast][render]") {
  // maximumExtendedDynamicRangeColorComponentValue is 1.0 until EDR content is on screen (spec pitfall).
  const ScreenInfo idle = xdr_screen();
  DisplayCaps caps = caps_from_screen(idle);
  CHECK(caps.hdr_capable);
  CHECK(caps.headroom == 1.0F);
  CHECK_FALSE(caps.hdr_active);

  ScreenInfo active = xdr_screen();
  active.current_edr = 4.0F;
  caps = caps_from_screen(active);
  CHECK(caps.headroom == 4.0F);
  CHECK(caps.hdr_active);

  ScreenInfo near_one = xdr_screen();
  near_one.current_edr = 1.05F;  // hdr_active needs headroom > 1.05
  CHECK_FALSE(caps_from_screen(near_one).hdr_active);

  ScreenInfo mid = xdr_screen();
  mid.potential_edr = 2.0F;
  CHECK(text(caps_from_screen(mid).platform_detail) == "macOS 15.5; EDR");
}

TEST_CASE("render_test_display_caps: the probe surface decides between formats and no format", "[fast][render]") {
  ScreenInfo none = xdr_screen();
  none.surface_formats = {{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}};  // sRGB only
  DisplayCaps caps = caps_from_screen(none);
  CHECK_FALSE(caps.hdr_capable);
  CHECK(text(caps.reason) == "no HDR surface format");
  CHECK(caps.headroom == 1.0F);
  CHECK(caps.potential_headroom == 16.0F);  // the display could, the surface cannot
  CHECK_FALSE(caps.supports_pq);

  ScreenInfo pq_only = xdr_screen();
  pq_only.surface_formats = {{VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT}};
  caps = caps_from_screen(pq_only);
  CHECK(caps.hdr_capable);
  CHECK(caps.supports_pq);
  CHECK_FALSE(caps.supports_hlg);
  CHECK_FALSE(caps.supports_scrgb);

  ScreenInfo failed = xdr_screen();
  failed.surface_check = ScreenInfo::SurfaceCheck::Failed;
  failed.surface_error = "vkCreateInstance failed";
  caps = caps_from_screen(failed);
  CHECK_FALSE(caps.hdr_capable);
  CHECK(text(caps.reason) == "HDR surface probe failed: vkCreateInstance failed");
}

TEST_CASE("render_test_display_caps: no screen, odd values and long strings", "[fast][render]") {
  ScreenInfo gone;
  gone.os_name = "macOS 15.5";
  DisplayCaps caps = caps_from_screen(gone);
  CHECK_FALSE(caps.hdr_capable);
  CHECK(text(caps.reason) == "no screen");
  CHECK(text(caps.source) == "none");

  ScreenInfo nan = xdr_screen();
  nan.potential_edr = std::nanf("");
  CHECK_FALSE(caps_from_screen(nan).hdr_capable);

  ScreenInfo longer = xdr_screen();
  longer.os_name = std::string(500, 'x');
  caps = caps_from_screen(longer);
  CHECK(text(caps.platform_detail).size() == sizeof(DisplayCaps::platform_detail) - 1);  // truncated and terminated
}

#if defined(__APPLE__)
namespace {
ScreenInfo fake_query(const DisplayTarget& /*where*/) {
  return xdr_screen();
}
}  // namespace

TEST_CASE("render_test_display_caps: display_probe() goes through the screen provider on macOS", "[fast][render]") {
  ovt::render::detail::set_screen_query_for_tests(&fake_query);
  const DisplayCaps caps = ovt::render::display_probe(DisplayTarget{});
  ovt::render::detail::set_screen_query_for_tests(nullptr);
  CHECK(caps.hdr_capable);
  CHECK(caps.potential_headroom >= 1.5F);
}
#elif defined(__ANDROID__)
TEST_CASE("render_test_display_caps: other platforms return not-implemented reasons", "[fast][render]") {
  const DisplayCaps caps = ovt::render::display_probe(DisplayTarget{});
  CHECK_FALSE(caps.hdr_capable);
  CHECK_FALSE(caps.hdr_active);
  CHECK(text(caps.reason).rfind("not implemented", 0) == 0);
  CHECK(text(caps.source) == "none");
  CHECK(caps.headroom == 1.0F);
  CHECK(ovt::render::detail::watch_display(DisplayTarget{}, [] {}) == nullptr);
}
#else
// WI-4.450 (SPEC-ASSUMPTION(#1129)): Linux runs §10.4.5 steps 1 and 3; without a Kind::VulkanSurface target no
// session is HDR capable, whichever session the test host has.
TEST_CASE("render_test_display_caps: Linux display_probe() without a Vulkan surface is not capable", "[fast][render]") {
  const DisplayCaps caps = ovt::render::display_probe(DisplayTarget{});
  CHECK_FALSE(caps.hdr_capable);
  CHECK_FALSE(caps.hdr_active);
  const std::string reason = text(caps.reason);
  CHECK((reason == "X11 session" || reason == "no display session" || reason == "no Vulkan surface to probe"));
  CHECK(text(caps.source) == "none");
  CHECK(caps.headroom == 1.0F);
  CHECK(ovt::render::detail::watch_display(DisplayTarget{}, [] {}) == nullptr);
}
#endif

// ---- WI-4.450: the Linux rules (§10.4.5 steps 1 and 3, SPEC-ASSUMPTION(#1129)) --------------------------------------

TEST_CASE("render_test_display_caps: the Linux session comes from Qt's platform and the display variables",
          "[fast][render]") {
  using ovt::render::detail::linux_session;
  using ovt::render::detail::LinuxSession;
  CHECK(linux_session(nullptr, "wayland-0", ":0") == LinuxSession::Wayland);
  CHECK(linux_session("xcb", "wayland-0", ":0") == LinuxSession::X11);  // Qt on Xwayland is an X11 client
  CHECK(linux_session("xcb;wayland", "wayland-0", nullptr) == LinuxSession::X11);
  CHECK(linux_session("wayland", "wayland-0", ":0") == LinuxSession::Wayland);
  CHECK(linux_session(nullptr, nullptr, ":0") == LinuxSession::X11);
  CHECK(linux_session(nullptr, "", ":1") == LinuxSession::X11);
  CHECK(linux_session(nullptr, nullptr, nullptr) == LinuxSession::None);
}

TEST_CASE("render_test_display_caps: an X11 session is not HDR capable (WI-4.450 acceptance test 2)",
          "[fast][render]") {
  using ovt::render::detail::caps_from_linux;
  using ovt::render::detail::LinuxScreenInfo;
  using ovt::render::detail::LinuxSession;
  LinuxScreenInfo x11;
  x11.session = LinuxSession::X11;
  x11.surface_check = ScreenInfo::SurfaceCheck::Done;  // even a surface offering every pair: step 1 decides first
  x11.surface_formats = moltenvk_formats();
  const DisplayCaps caps = caps_from_linux(x11);
  CHECK_FALSE(caps.hdr_capable);
  CHECK_FALSE(caps.hdr_active);
  CHECK(text(caps.reason) == "X11 session");
  CHECK(text(caps.source) == "none");
  // The NATIVE request of such a display gets Srgb8 without RND-0040 (choose_native_encoding, test_native_target.cpp).
  DisplayTarget t;
  t.kind = DisplayTarget::Kind::VulkanSurface;
  t.encoding = DisplayTarget::OutputEncoding::Pq10;
  t.hdr_capable = caps.hdr_capable;
  const auto choice = ovt::render::detail::choose_native_encoding(t, moltenvk_formats());
  CHECK(choice.encoding == DisplayTarget::OutputEncoding::Srgb8);
  CHECK_FALSE(choice.no_hdr_format);
}

TEST_CASE("render_test_display_caps: a Wayland session is capable when its surface offers an HDR pair",
          "[fast][render]") {
  using ovt::render::detail::caps_from_linux;
  using ovt::render::detail::LinuxScreenInfo;
  using ovt::render::detail::LinuxSession;
  LinuxScreenInfo w;
  w.session = LinuxSession::Wayland;
  CHECK(text(caps_from_linux(w).reason) == "no Vulkan surface to probe");
  w.surface_check = ScreenInfo::SurfaceCheck::Failed;
  w.surface_error = "no Vulkan device";
  CHECK(text(caps_from_linux(w).reason) == "HDR surface probe failed: no Vulkan device");
  w.surface_check = ScreenInfo::SurfaceCheck::Done;
  w.surface_formats = {
      {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}};  // Mesa without colour management
  DisplayCaps caps = caps_from_linux(w);
  CHECK_FALSE(caps.hdr_capable);
  CHECK(text(caps.reason) == "no HDR surface format");
  w.surface_formats.push_back({VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT});
  caps = caps_from_linux(w);
  CHECK(caps.hdr_capable);
  CHECK(caps.supports_pq);
  CHECK_FALSE(caps.supports_scrgb);
  CHECK(text(caps.reason).empty());
  CHECK(text(caps.source) == "Vulkan surface formats");
  CHECK(caps.max_nits == 0.0F);  // luminance unknown until WI-4.451
  CHECK(caps.headroom == 1.0F);
  CHECK_FALSE(caps.hdr_active);
}
