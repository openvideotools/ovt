// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-A.401 (chapter 10 §10.4.3): the EGL side of the Android NATIVE target on the host, against a fake EGL. The
// encoding rule, the dataspace literals (kept only here, as the guard §10.4.3 asks for), the metadata scaling, the
// order of the dataspace and EGL calls, the 8-bit retry and the RND-0050 fallback. The real-device runs (acceptance
// tests 1 to 3) come with HdrSurfaceTest.kt in the second part of the split (#1630); the fallback case here is the
// logic of acceptance test 3.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "platform/android_egl_rules.h"

namespace {

using ovt::render::DisplayCaps;
using ovt::render::DisplayTarget;
using ovt::render::detail::android_dataspace;
using ovt::render::detail::android_dataspace_name;
using ovt::render::detail::android_encoding;
using ovt::render::detail::android_hdr_disabled;
using ovt::render::detail::android_hdr_disabled_reason;
using ovt::render::detail::android_reset_hdr_disabled_for_test;
using ovt::render::detail::egl_metadata_attribs;
using ovt::render::detail::EglAttrib;
using ovt::render::detail::EglBackend;
using ovt::render::detail::GlNativeOutput;
using ovt::render::detail::HdrStaticMetadata;
using Enc = DisplayTarget::OutputEncoding;

namespace d = ovt::render::detail;

// What the fake saw, kept outside the backend because GlNativeOutput owns the backend.
struct Record {
  std::vector<std::string> calls;  // "dataspace <value>", "context <bits>", "surface <colorspace>", "attrib <a> <v>"
  std::vector<std::string> logs;   // "<tag>: <line>"
  std::vector<int> intervals;      // every set_swap_interval() value

  [[nodiscard]] int count_log(const std::string& part) const {
    return static_cast<int>(
        std::ranges::count_if(logs, [&](const std::string& l) { return l.find(part) != std::string::npos; }));
  }
  [[nodiscard]] int count_call(const std::string& prefix) const {
    return static_cast<int>(std::ranges::count_if(calls, [&](const std::string& c) { return c.starts_with(prefix); }));
  }
  [[nodiscard]] std::vector<std::string> attribs() const {
    std::vector<std::string> out;
    std::ranges::copy_if(calls, std::back_inserter(out), [](const std::string& c) { return c.starts_with("attrib"); });
    return out;
  }
};

struct FakeOptions {
  std::vector<std::string> extensions{d::kExtColorspaceBt2020Pq, d::kExtColorspaceBt2020Hlg, d::kExtSmpte2086,
                                      d::kExtCta8613};
  bool ten_bit = true;              // a 10-bit config exists
  int fail_dataspace_from = -1;     // the n-th set_dataspace call (0-based) and later HDR ones return -22
  bool fail_colorspace = false;     // eglCreateWindowSurface refuses EGL_GL_COLORSPACE_KHR
  bool fail_surface = false;        // eglCreateWindowSurface fails always
  bool fail_surface_10 = false;     // eglCreateWindowSurface fails on a 10-bit config (the Mali case of the Notes)
  bool fail_swap_interval = false;  // eglSwapInterval refuses
  // #1986: frame timestamps. With `timestamps`, the extension is listed and EGL_TIMESTAMPS_ANDROID can be set; each
  // composition_start() call returns the next of `composition` (the last one repeats; empty = pending).
  bool timestamps = false;
  std::vector<std::int64_t> composition;
  std::vector<std::int64_t> present;  // #1968: display_present() answers, as `composition` (empty = invalid)
};

class FakeEgl final : public EglBackend {
 public:
  FakeEgl(Record& record, FakeOptions options) : r_(record), o_(std::move(options)) {}

  int set_dataspace(std::int32_t dataspace) override {
    r_.calls.push_back("dataspace " + std::to_string(dataspace));
    const bool hdr = dataspace != android_dataspace(Enc::Srgb8);
    const int n = dataspace_calls_++;
    return (hdr && o_.fail_dataspace_from >= 0 && n >= o_.fail_dataspace_from) ? -22 : 0;
  }
  bool init_display(std::string& /*error*/) override { return true; }
  bool has_extension(const char* name) override {
    if (o_.timestamps && std::string_view(name) == "EGL_ANDROID_get_frame_timestamps") {
      return true;
    }
    return std::ranges::find(o_.extensions, name) != o_.extensions.end();
  }
  bool enable_frame_timestamps() override {
    r_.calls.emplace_back("timestamps on");
    return o_.timestamps;
  }
  bool next_frame_id(std::uint64_t& id) override {
    id = 100 + static_cast<std::uint64_t>(swaps_);
    r_.calls.push_back("frame id " + std::to_string(id));
    return true;
  }
  std::int64_t composition_start(std::uint64_t id) override {
    r_.calls.push_back("composition " + std::to_string(id));
    if (o_.composition.empty()) {
      return kTimestampPending;
    }
    const std::size_t i = std::min(queries_++, o_.composition.size() - 1);
    return o_.composition[i];
  }
  std::int64_t display_present(std::uint64_t id) override {
    r_.calls.push_back("present " + std::to_string(id));
    if (o_.present.empty()) {
      return kTimestampInvalid;
    }
    const std::size_t i = std::min(present_queries_++, o_.present.size() - 1);
    return o_.present[i];
  }
  bool create_context(int bits, std::string& error) override {
    r_.calls.push_back("context " + std::to_string(bits));
    bits_ = bits;
    if (bits == 10 && !o_.ten_bit) {
      error = "no RGB10A2 ES3 window config";
      return false;
    }
    return true;
  }
  bool create_surface(std::int32_t colorspace, std::string& error) override {
    r_.calls.push_back("surface " + std::to_string(colorspace));
    if (o_.fail_surface || (colorspace != 0 && o_.fail_colorspace) || (bits_ == 10 && o_.fail_surface_10)) {
      error = "eglCreateWindowSurface failed (0x3003)";
      return false;
    }
    return true;
  }
  bool surface_attrib(std::int32_t attrib, std::int32_t value) override {
    r_.calls.push_back("attrib " + std::to_string(attrib) + " " + std::to_string(value));
    return true;
  }
  void destroy() override { r_.calls.emplace_back("destroy"); }
  bool make_current() override { return true; }
  void release_current() override {}
  bool swap_buffers() override {
    ++swaps_;
    return true;
  }
  bool set_swap_interval(int interval) override {
    r_.intervals.push_back(interval);
    return !o_.fail_swap_interval;
  }
  void log(Level /*level*/, const char* tag, const std::string& line) override {
    r_.logs.push_back(std::string(tag) + ": " + line);
  }

 private:
  Record& r_;
  FakeOptions o_;
  int dataspace_calls_ = 0;
  int bits_ = 0;
  int swaps_ = 0;
  std::size_t queries_ = 0;
  std::size_t present_queries_ = 0;
};

std::unique_ptr<GlNativeOutput> make_output(Record& record, FakeOptions options = {}) {
  return std::make_unique<GlNativeOutput>(std::make_unique<FakeEgl>(record, std::move(options)));
}

std::string ds(Enc e) {
  return "dataspace " + std::to_string(android_dataspace(e));
}

HdrStaticMetadata hdr10_metadata() {
  HdrStaticMetadata m;
  m.red_x = 0.708F;
  m.red_y = 0.292F;
  m.green_x = 0.170F;
  m.green_y = 0.797F;
  m.blue_x = 0.131F;
  m.blue_y = 0.046F;
  m.white_x = 0.3127F;
  m.white_y = 0.3290F;
  m.max_luma = 1000.0F;
  m.min_luma = 0.0001F;
  m.max_cll = 1000.0F;
  m.max_fall = 400.0F;
  return m;
}

}  // namespace

TEST_CASE("render_android_dataspace: the encoding rule of §10.4.3", "[fast][render]") {
  using V = std::vector<std::int32_t>;
  CHECK(android_encoding(V{d::kHdrTypeHdr10}, false) == Enc::Pq10);
  CHECK(android_encoding(V{d::kHdrTypeHdr10Plus}, false) == Enc::Pq10);
  CHECK(android_encoding(V{d::kHdrTypeHlg, d::kHdrTypeHdr10}, false) == Enc::Pq10);
  CHECK(android_encoding(V{d::kHdrTypeHlg}, false) == Enc::Hlg10);
  CHECK(android_encoding(V{d::kHdrTypeDolbyVision}, false) == Enc::Srgb8);  // Dolby Vision alone is not HDR10
  CHECK(android_encoding(V{}, false) == Enc::Srgb8);                        // SDR panel (acceptance test 2's device)
  CHECK(android_encoding(V{d::kHdrTypeHdr10, d::kHdrTypeHlg}, true) == Enc::Srgb8);  // after RND-0050
}

TEST_CASE("render_android_dataspace: the dataspace values are the NDK's ADATASPACE_* literals", "[fast][render]") {
  // The only place the literals are written (§10.4.3); android_egl.cpp checks the fields against the NDK names.
  CHECK(android_dataspace(Enc::Pq10) == 163971072);   // ADATASPACE_BT2020_PQ
  CHECK(android_dataspace(Enc::Hlg10) == 168165376);  // ADATASPACE_BT2020_HLG
  CHECK(android_dataspace(Enc::Srgb8) == 281083904);  // ADATASPACE_BT709
  CHECK(android_dataspace(Enc::ScRgbLinear16F) == 281083904);
  CHECK(std::string(android_dataspace_name(Enc::Pq10)) == "BT2020_PQ");
  CHECK(std::string(android_dataspace_name(Enc::Hlg10)) == "BT2020_HLG");
  CHECK(std::string(android_dataspace_name(Enc::Srgb8)) == "SRGB");
}

TEST_CASE("render_android_dataspace: static metadata is scaled by EGL_METADATA_SCALING_EXT", "[fast][render]") {
  const std::vector<EglAttrib> all = egl_metadata_attribs(hdr10_metadata(), true, true);
  const std::vector<EglAttrib> want{
      {d::kEglSmpte2086PrimaryRx, 35400}, {d::kEglSmpte2086PrimaryRy, 14600}, {d::kEglSmpte2086PrimaryGx, 8500},
      {d::kEglSmpte2086PrimaryGy, 39850}, {d::kEglSmpte2086PrimaryBx, 6550},  {d::kEglSmpte2086PrimaryBy, 2300},
      {d::kEglSmpte2086WhiteX, 15635},    {d::kEglSmpte2086WhiteY, 16450},    {d::kEglSmpte2086MaxLuminance, 50000000},
      {d::kEglSmpte2086MinLuminance, 5},  {d::kEglCta8613MaxCll, 50000000},   {d::kEglCta8613MaxFall, 20000000}};
  CHECK(all == want);

  SECTION("only the extensions the display has") {
    CHECK(egl_metadata_attribs(hdr10_metadata(), false, false).empty());
    CHECK(egl_metadata_attribs(hdr10_metadata(), true, false).size() == 10);
    CHECK(egl_metadata_attribs(hdr10_metadata(), false, true).size() == 2);
  }
  SECTION("values are clamped before scaling, so nothing overflows") {
    HdrStaticMetadata m = hdr10_metadata();
    m.max_cll = 65535.0F;  // the largest bitstream MaxCLL; x 50000 would not fit an EGLint
    m.max_luma = 20000.0F;
    m.min_luma = -1.0F;
    m.red_x = 1.5F;
    const std::vector<EglAttrib> c = egl_metadata_attribs(m, true, true);
    const auto value = [&](std::int32_t attrib) {
      return std::ranges::find_if(c, [&](const EglAttrib& a) { return a.attrib == attrib; })->value;
    };
    CHECK(value(d::kEglCta8613MaxCll) == 500000000);
    CHECK(value(d::kEglSmpte2086MaxLuminance) == 500000000);
    CHECK(value(d::kEglSmpte2086MinLuminance) == 0);
    CHECK(value(d::kEglSmpte2086PrimaryRx) == 50000);
  }
  SECTION("unknown values are left out") {
    HdrStaticMetadata m = hdr10_metadata();
    m.white_x = 0.0F;   // one chromaticity missing: no primaries at all
    m.max_luma = 0.0F;  // no mastering luminance
    m.max_fall = 0.0F;
    const std::vector<EglAttrib> some = egl_metadata_attribs(m, true, true);
    CHECK(some == std::vector<EglAttrib>{{d::kEglCta8613MaxCll, 50000000}});
  }
}

TEST_CASE("render_android_dataspace: a PQ surface sets the dataspace before and after the EGL surface",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  auto out = make_output(r);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 2880, 1800, error));
  CHECK(error.empty());
  CHECK(out->active_encoding() == Enc::Pq10);
  CHECK(out->config_bits() == 10);
  CHECK(r.calls == std::vector<std::string>{ds(Enc::Pq10), "context 10",
                                            "surface " + std::to_string(d::kEglColorspaceBt2020Pq), ds(Enc::Pq10)});
  CHECK(r.count_log("OVT_HDR: dataspace=BT2020_PQ") == 2);
  CHECK(r.count_log("RND-0050") == 0);

  SECTION("metadata goes on the HDR surface; a resize does not rebuild it") {
    out->set_content_metadata(hdr10_metadata());
    CHECK(r.attribs().size() == 12);
    const std::size_t before = r.calls.size();
    REQUIRE(out->configure(Enc::Pq10, 1440, 900, error));
    CHECK(r.calls.size() == before);
    CHECK(out->width() == 1440);
    CHECK(out->height() == 900);
  }
  SECTION("a new stream without metadata sets every earlier attribute back to 0 (FR-HDR-011)") {
    out->set_content_metadata(hdr10_metadata());
    r.calls.clear();
    out->set_content_metadata(HdrStaticMetadata{});
    const std::vector<std::string> zeros = r.attribs();
    CHECK(zeros.size() == 12);
    CHECK(std::ranges::all_of(zeros, [](const std::string& c) { return c.ends_with(" 0"); }));
    r.calls.clear();
    out->set_content_metadata(HdrStaticMetadata{});  // nothing was set, so nothing to clear
    CHECK(r.attribs().empty());
  }
  SECTION("an HLG request on the same output rebuilds with the HLG colour space and keeps the metadata") {
    out->set_content_metadata(hdr10_metadata());
    r.calls.clear();
    REQUIRE(out->configure(Enc::Hlg10, 2880, 1800, error));
    CHECK(out->active_encoding() == Enc::Hlg10);
    CHECK(std::ranges::find(r.calls, "surface " + std::to_string(d::kEglColorspaceBt2020Hlg)) != r.calls.end());
    CHECK(r.attribs().size() == 12);
  }
}

// WI-A.454 (Reviewer D, P1): the NATIVE present runs inside Qt's render-thread frame, so it must not block on vsync.
TEST_CASE("render_android_dataspace: every new window surface gets swap interval 0, a resize does not",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  auto out = make_output(r);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 2880, 1800, error));
  CHECK(r.intervals == std::vector<int>{0});
  REQUIRE(out->configure(Enc::Pq10, 1440, 900, error));  // same surface
  CHECK(r.intervals == std::vector<int>{0});
  REQUIRE(out->configure(Enc::Hlg10, 1440, 900, error));  // a new surface
  CHECK(r.intervals == std::vector<int>{0, 0});

  SECTION("a driver that refuses keeps the surface and logs one warning") {
    Record r2;
    FakeOptions o;
    o.fail_swap_interval = true;
    auto refused = make_output(r2, o);
    REQUIRE(refused->configure(Enc::Pq10, 2880, 1800, error));
    CHECK(refused->active_encoding() == Enc::Pq10);
    CHECK(r2.count_log("eglSwapInterval(0) failed") == 1);
  }
}

TEST_CASE("render_android_dataspace: without the BT.2020 colour-space extension the surface has no colour space",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  FakeOptions o;
  o.extensions = {};
  auto out = make_output(r, o);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 100, 100, error));
  CHECK(out->active_encoding() == Enc::Pq10);
  CHECK(std::ranges::find(r.calls, "surface 0") != r.calls.end());
  out->set_content_metadata(hdr10_metadata());
  CHECK(r.attribs().empty());

  SECTION("a driver that refuses the colour space gets a plain surface") {
    Record r2;
    FakeOptions o2;
    o2.fail_colorspace = true;
    auto out2 = make_output(r2, o2);
    REQUIRE(out2->configure(Enc::Pq10, 100, 100, error));
    CHECK(out2->active_encoding() == Enc::Pq10);
    CHECK(r2.calls.back() == ds(Enc::Pq10));
    CHECK(std::ranges::find(r2.calls, "surface 0") != r2.calls.end());
  }
}

TEST_CASE("render_android_dataspace: no 10-bit config means SDR output, never 8-bit PQ (FR-HDR-008)",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  FakeOptions o;
  o.ten_bit = false;
  auto out = make_output(r, o);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 100, 100, error));
  CHECK(error.empty());
  CHECK(out->active_encoding() == Enc::Srgb8);
  CHECK(out->config_bits() == 8);
  CHECK(android_hdr_disabled());
  CHECK(android_hdr_disabled_reason() == d::kHdrReason10Bit);
  CHECK(r.count_log(d::kRnd0051Message) == 1);
  CHECK(r.calls.back() == ds(Enc::Srgb8));
  CHECK(r.count_log("RND-0050") == 0);
  out->set_content_metadata(hdr10_metadata());
  CHECK(r.attribs().empty());

  SECTION("later configure calls keep the SDR surface and do not try HDR again") {
    const int contexts = r.count_call("context");
    const int surfaces = r.count_call("surface");
    REQUIRE(out->configure(Enc::Pq10, 200, 100, error));
    REQUIRE(out->configure(Enc::Hlg10, 200, 200, error));
    CHECK(r.count_call("context") == contexts);
    CHECK(r.count_call("surface") == surfaces);
    CHECK(r.count_log(d::kRnd0051Message) == 1);
    CHECK(out->active_encoding() == Enc::Srgb8);
  }
  android_reset_hdr_disabled_for_test();
}

TEST_CASE("render_android_dataspace: a refused 10-bit window surface means SDR output (the Mali case)",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  FakeOptions o;
  o.fail_surface_10 = true;
  auto out = make_output(r, o);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 100, 100, error));
  CHECK(out->active_encoding() == Enc::Srgb8);
  CHECK(out->config_bits() == 8);
  CHECK(android_hdr_disabled_reason() == d::kHdrReason10Bit);
  // 10-bit with the colour space, 10-bit without, then the SDR build.
  CHECK(r.count_call("surface") == 3);
  CHECK(r.count_call("context 10") == 1);
  CHECK(r.count_call("context 8") == 1);
  android_reset_hdr_disabled_for_test();
}

TEST_CASE(
    "render_android_dataspace: a refused HDR dataspace is RND-0050 once and the surface is SRGB "
    "(acceptance test 3 logic)",
    "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  FakeOptions o;
  o.fail_dataspace_from = 0;
  auto out = make_output(r, o);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 100, 100, error));
  CHECK(out->active_encoding() == Enc::Srgb8);
  CHECK(out->config_bits() == 8);
  CHECK(android_hdr_disabled());
  CHECK(android_hdr_disabled_reason() == d::kHdrReasonDataspace);
  CHECK(r.count_log("RND-0050") == 1);
  CHECK(r.count_log("OVT_HDR: dataspace=SRGB") >= 1);
  CHECK(r.count_log("OVT_HDR: dataspace=BT2020_PQ") == 0);
  CHECK(std::ranges::find(r.calls, "surface 0") != r.calls.end());

  SECTION("a second output in the same process is SDR without asking again or logging RND-0050 again") {
    Record r2;
    auto out2 = make_output(r2);
    REQUIRE(out2->configure(Enc::Pq10, 100, 100, error));
    CHECK(out2->active_encoding() == Enc::Srgb8);
    CHECK(r2.count_log("RND-0050") == 0);
    CHECK(std::ranges::find(r2.calls, ds(Enc::Pq10)) == r2.calls.end());
  }
  android_reset_hdr_disabled_for_test();
}

TEST_CASE("render_android_dataspace: a dataspace refused after the EGL surface rebuilds the surface as SRGB",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  FakeOptions o;
  o.fail_dataspace_from = 1;  // the first (before the surface) succeeds, the second fails
  auto out = make_output(r, o);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 100, 100, error));
  CHECK(out->active_encoding() == Enc::Srgb8);
  CHECK(r.count_log("RND-0050") == 1);
  CHECK(std::ranges::find(r.calls, "destroy") != r.calls.end());
  CHECK(r.calls.back() == ds(Enc::Srgb8));
  android_reset_hdr_disabled_for_test();
}

TEST_CASE("render_android_dataspace: an SDR display gets SRGB with no RND-0050 (acceptance test 2 logic)",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  auto out = make_output(r);
  std::string error;
  REQUIRE(out->configure(android_encoding(std::vector<std::int32_t>{}, false), 100, 100, error));
  CHECK(out->active_encoding() == Enc::Srgb8);
  CHECK(r.calls == std::vector<std::string>{ds(Enc::Srgb8), "context 8", "surface 0", ds(Enc::Srgb8)});
  CHECK(r.count_log("RND-0050") == 0);
  CHECK(r.count_log("OVT_HDR: dataspace=SRGB") == 2);
  out->set_content_metadata(hdr10_metadata());
  CHECK(r.attribs().empty());
}

TEST_CASE("render_android_dataspace: when the SDR build fails too, configure fails and HDR stays available",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  FakeOptions o;
  o.fail_surface = true;
  auto out = make_output(r, o);
  std::string error;
  CHECK_FALSE(out->configure(Enc::Pq10, 100, 100, error));
  CHECK_FALSE(error.empty());
  CHECK_FALSE(out->has_surface());
  CHECK(out->active_encoding() == Enc::Srgb8);
  CHECK_FALSE(android_hdr_disabled());  // SDR failed too: not an HDR limit
  CHECK(r.count_call("context 8") == 1);
  CHECK_FALSE(out->make_current());
  CHECK_FALSE(out->swap_buffers());
}

TEST_CASE("render_android_dataspace: the HDR-unavailable reason reaches DisplayCaps", "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  DisplayCaps caps = {};
  caps.hdr_capable = true;
  caps.hdr_active = true;
  caps.supports_pq = true;
  caps.reason[0] = '\0';
  d::apply_android_hdr_disabled(caps);
  CHECK(caps.hdr_capable);  // HDR still available: the caps are left alone
  CHECK(caps.reason[0] == '\0');

  Record r;
  FakeOptions o;
  o.ten_bit = false;
  auto out = make_output(r, o);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 100, 100, error));
  d::apply_android_hdr_disabled(caps);
  CHECK_FALSE(caps.hdr_capable);
  CHECK_FALSE(caps.hdr_active);
  CHECK(caps.supports_pq);  // the display's own report stays
  CHECK(std::string(&caps.reason[0]) == d::kHdrReason10Bit);
  android_reset_hdr_disabled_for_test();
}

// #1986: the hole over the sibling waits until the compositor has shown frame 1 (Reviewer D): its
// EGL_FIRST_COMPOSITION_START_TIME_ANDROID, else a second present. A returned swap alone is not enough.
TEST_CASE("render_android_dataspace: frame 1 counts as shown once it was composed, not when its swap returned (#1986)",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  FakeOptions o;
  o.timestamps = true;
  o.composition = {EglBackend::kTimestampPending, EglBackend::kTimestampPending, 16'000'000};
  o.present = {EglBackend::kTimestampPending, 24'000'000};
  auto out = make_output(r, o);
  int key = 0;
  out->set_window_key(&key);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 64, 36, error));
  CHECK(r.count_call("timestamps on") == 1);
  CHECK(out->first_frame() == d::FirstFrame::None);
  CHECK(d::native_first_composition_ns_for_test() == 0);  // a new start: no time yet
  CHECK(d::native_first_frame(&key) == d::FirstFrame::None);

  REQUIRE(out->swap_buffers());  // queued: not shown yet
  CHECK(out->first_frame() == d::FirstFrame::Pending);
  CHECK(d::native_first_frame(&key) == d::FirstFrame::Pending);
  REQUIRE(out->swap_buffers());  // frame 1 still pending: a second present is not enough with timestamps
  CHECK(out->first_frame() == d::FirstFrame::Pending);
  REQUIRE(out->swap_buffers());
  CHECK(out->first_frame() == d::FirstFrame::Shown);
  CHECK(d::native_first_frame(&key) == d::FirstFrame::Shown);
  CHECK(r.count_call("frame id") == 1);         // only frame 1's id is asked, before its swap
  CHECK(r.count_call("composition 100") == 3);  // and only frame 1's time
  CHECK(r.count_log("NATIVE first frame shown: composed after 3 present(s)") == 1);
  CHECK(d::native_first_composition_ns_for_test() == 16'000'000);  // #1968: frame 1's time for the order check
  CHECK(d::native_first_present_ns_for_test() == 0);               // #1968: its display present comes a frame later
  REQUIRE(out->swap_buffers());
  CHECK(r.count_call("composition") == 3);  // shown stays shown, no more queries
  CHECK(out->presents() == 4);
  CHECK(d::native_first_present_ns_for_test() == 24'000'000);
  CHECK(r.count_log("NATIVE first frame display present: at 24000000") == 1);
  REQUIRE(out->swap_buffers());
  CHECK(r.count_call("present 100") == 2);  // asked until known, then no more

  out.reset();
  CHECK(d::native_first_frame(&key) == d::FirstFrame::None);
}

TEST_CASE("render_android_dataspace: without frame timestamps, frame 1 counts as shown after kFallbackPresents (#1986)",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  auto out = make_output(r);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 64, 36, error));
  CHECK(r.count_call("timestamps on") == 0);  // the extension is not listed
  // Reviewer D: with three buffers, swaps 2 and 3 can return before frame 1 is latched.
  for (int i = 1; i < d::kFallbackPresents; ++i) {
    REQUIRE(out->swap_buffers());
    CHECK(out->first_frame() == d::FirstFrame::Pending);
  }
  REQUIRE(out->swap_buffers());
  CHECK(out->first_frame() == d::FirstFrame::AssumedNoTimestamps);
  CHECK(d::first_frame_shown(out->first_frame()));
  CHECK(r.count_call("frame id") == 0);
  CHECK(r.count_log("NATIVE first frame assumed shown after 4 presents (first=assumed-no-timestamps)") == 1);
}

TEST_CASE("render_android_dataspace: an invalid or never-arriving composition time is assumed, and says so (#1986)",
          "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  SECTION("invalid: after kFallbackPresents") {
    Record r;
    FakeOptions o;
    o.timestamps = true;
    o.composition = {EglBackend::kTimestampInvalid};
    auto out = make_output(r, o);
    std::string error;
    REQUIRE(out->configure(Enc::Pq10, 64, 36, error));
    for (int i = 1; i < d::kFallbackPresents; ++i) {
      REQUIRE(out->swap_buffers());
    }
    CHECK(out->first_frame() == d::FirstFrame::Pending);
    REQUIRE(out->swap_buffers());
    CHECK(out->first_frame() == d::FirstFrame::AssumedInvalid);
    CHECK(r.count_log("(first=assumed-invalid)") == 1);
  }
  SECTION("pending for kFirstFramePresents presents") {
    Record r;
    FakeOptions o;
    o.timestamps = true;  // composition stays pending
    auto out = make_output(r, o);
    std::string error;
    REQUIRE(out->configure(Enc::Pq10, 64, 36, error));
    for (int i = 1; i < d::kFirstFramePresents; ++i) {
      REQUIRE(out->swap_buffers());
    }
    CHECK(out->first_frame() == d::FirstFrame::Pending);
    REQUIRE(out->swap_buffers());
    CHECK(out->first_frame() == d::FirstFrame::AssumedTimeout);
    CHECK(r.count_log("no composition time in " + std::to_string(d::kFirstFramePresents) +
                      " presents (first=assumed-timeout)") == 1);
  }
  CHECK(std::string(d::first_frame_name(d::FirstFrame::AssumedNoFrameId)) == "assumed-no-frame-id");
  CHECK_FALSE(d::first_frame_shown(d::FirstFrame::Pending));
  CHECK_FALSE(d::first_frame_shown(d::FirstFrame::None));
}

TEST_CASE(
    "render_android_dataspace: a rebuilt surface starts frame 1 again, and the newest output on a window counts "
    "(#1986)",
    "[fast][render]") {
  android_reset_hdr_disabled_for_test();
  Record r;
  auto out = make_output(r);
  int key = 0;
  out->set_window_key(&key);
  std::string error;
  REQUIRE(out->configure(Enc::Pq10, 64, 36, error));
  for (int i = 0; i < d::kFallbackPresents; ++i) {
    REQUIRE(out->swap_buffers());
  }
  REQUIRE(d::native_first_frame(&key) == d::FirstFrame::AssumedNoTimestamps);
  REQUIRE(out->configure(Enc::Pq10, 128, 72, error));  // a size change keeps the surface
  CHECK(d::native_first_frame(&key) == d::FirstFrame::AssumedNoTimestamps);
  REQUIRE(out->configure(Enc::Hlg10, 128, 72, error));  // an encoding change rebuilds it
  CHECK(out->first_frame() == d::FirstFrame::None);
  CHECK(d::native_first_frame(&key) == d::FirstFrame::None);

  // open_gl_native() makes the new output before the old one goes: the new one's state counts, and the old one's
  // destruction does not take it away.
  REQUIRE(out->swap_buffers());
  REQUIRE(out->swap_buffers());
  Record r2;
  auto next = make_output(r2);
  next->set_window_key(&key);
  CHECK(d::native_first_frame(&key) == d::FirstFrame::None);
  out.reset();
  REQUIRE(next->configure(Enc::Pq10, 64, 36, error));
  REQUIRE(next->swap_buffers());
  CHECK(d::native_first_frame(&key) == d::FirstFrame::Pending);
  int other = 0;
  CHECK(d::native_first_frame(&other) == d::FirstFrame::None);
}
