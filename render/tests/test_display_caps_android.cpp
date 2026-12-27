// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.458 display_probe() on Android (chapter 10 §10.4.5): the rules on the reports Kotlin's DisplayCaps sends
// (acceptance tests 1 and 2 on the figures the Pixel Tablet and an HDR10/HLG panel report), the report store with its
// 5 % headroom threshold, the forced-types seam, and the re-probe hook's threading (T1: callbacks run outside the
// store's lock; T3: a watcher's destruction waits for its callback in flight, [threads] for the TSan lane). The
// devices themselves are records: docs/acceptance/wi/WI-4.458.md.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ovt/render/display_caps.h"
#include "platform/android_egl_rules.h"
#include "platform/display_caps_android_rules.h"
#include "platform/display_caps_rules.h"

namespace {

using ovt::render::DisplayCaps;
using ovt::render::detail::AndroidDisplayReport;
using ovt::render::detail::caps_from_android;
using ovt::render::detail::kHdrTypeDolbyVision;
using ovt::render::detail::kHdrTypeHdr10;
using ovt::render::detail::kHdrTypeHdr10Plus;
using ovt::render::detail::kHdrTypeHlg;

template <std::size_t N>
std::string text(const char (&field)[N]) {  // NOLINT(modernize-avoid-c-arrays): DisplayCaps fields
  return {std::begin(field), std::find(std::begin(field), std::end(field), '\0')};
}

AndroidDisplayReport report(std::vector<std::int32_t> types, float max_nits, float ratio, int api) {
  AndroidDisplayReport r;
  r.hdr_types = std::move(types);
  r.max_nits = max_nits;
  r.min_nits = max_nits > 0.0F ? 0.0005F : 0.0F;
  r.max_fall_nits = max_nits > 0.0F ? 400.0F : 0.0F;
  r.hdr_sdr_ratio = ratio;
  r.api_level = api;
  return r;
}

// The store is process-wide: every case starts from no report.
struct FreshStore {
  FreshStore() { ovt::render::detail::reset_android_display_for_test(); }
  FreshStore(const FreshStore&) = delete;
  FreshStore& operator=(const FreshStore&) = delete;
  FreshStore(FreshStore&&) = delete;
  FreshStore& operator=(FreshStore&&) = delete;
  ~FreshStore() { ovt::render::detail::reset_android_display_for_test(); }
};

DisplayCaps stored_caps() {
  const std::optional<AndroidDisplayReport> r = ovt::render::detail::android_display_report();
  return caps_from_android(r ? &*r : nullptr);
}

bool push(const std::vector<std::int32_t>& types, float max_nits, float ratio, int api = 35) {
  return ovt::render::detail::set_android_display(types, max_nits, max_nits > 0.0F ? 0.0005F : 0.0F,
                                                  max_nits > 0.0F ? 400.0F : 0.0F, ratio, api);
}

}  // namespace

TEST_CASE("WI-4.458 AT1: an SDR panel (no HDR types) is not HDR capable", "[render][display_caps][android][fast]") {
  // The Pixel Tablet (API 34+): Display.isHdr false, so Kotlin sends no types; no luminance either.
  const AndroidDisplayReport sdr = report({}, 0.0F, 1.0F, 35);
  const DisplayCaps caps = caps_from_android(&sdr);
  CHECK_FALSE(caps.hdr_capable);
  CHECK_FALSE(caps.hdr_active);
  CHECK_FALSE(caps.supports_pq);
  CHECK_FALSE(caps.supports_hlg);
  CHECK_FALSE(caps.supports_scrgb);
  CHECK(text(caps.reason) == "display has no HDR mode");
  CHECK(text(caps.source) == "Display.Mode.supportedHdrTypes");
  CHECK(caps.headroom == 1.0F);
  CHECK(caps.potential_headroom == 1.0F);
  CHECK(caps.sdr_white_nits == 203.0F);
  CHECK(caps.max_nits == 0.0F);
  CHECK(text(caps.platform_detail) == "Android 15 API 35; no HDR types");
}

TEST_CASE("WI-4.458 AT2: an HDR10/HLG panel supports PQ with its peak luminance",
          "[render][display_caps][android][fast]") {
  // An HDR10 + HLG panel at 1000 nits, currently showing 2.5x headroom (hdrSdrRatio, API 34+).
  const AndroidDisplayReport hdr = report({kHdrTypeHdr10, kHdrTypeHlg}, 1000.0F, 2.5F, 35);
  const DisplayCaps caps = caps_from_android(&hdr);
  CHECK(caps.hdr_capable);
  CHECK(caps.hdr_active);
  CHECK(caps.supports_pq);
  CHECK(caps.supports_hlg);
  CHECK(caps.max_nits > 203.0F);
  CHECK(caps.max_nits == 1000.0F);
  CHECK(caps.min_nits == 0.0005F);
  CHECK(caps.max_fall_nits == 400.0F);
  CHECK(caps.headroom == 2.5F);  // §10.4.5 step 4: hdrSdrRatio
  CHECK(caps.potential_headroom == 1000.0F / 203.0F);
  CHECK(text(caps.reason).empty());
  CHECK(text(caps.source) == "Display.Mode.supportedHdrTypes");
  CHECK(text(caps.platform_detail) == "Android 15 API 35; HDR10,HLG");
}

TEST_CASE("WI-4.458: HDR type and API level rules", "[render][display_caps][android][fast]") {
  SECTION("HDR10+ alone means PQ") {
    const AndroidDisplayReport r = report({kHdrTypeHdr10Plus}, 800.0F, 1.0F, 34);
    const DisplayCaps caps = caps_from_android(&r);
    CHECK(caps.hdr_capable);
    CHECK(caps.supports_pq);
    CHECK_FALSE(caps.supports_hlg);
    CHECK_FALSE(caps.hdr_active);  // HDR mode not engaged right now: headroom 1
    CHECK(text(caps.platform_detail) == "Android 14 API 34; HDR10+");
  }
  SECTION("HLG alone is capable without PQ") {
    const AndroidDisplayReport r = report({kHdrTypeHlg}, 600.0F, 1.5F, 34);
    const DisplayCaps caps = caps_from_android(&r);
    CHECK(caps.hdr_capable);
    CHECK_FALSE(caps.supports_pq);
    CHECK(caps.supports_hlg);
  }
  SECTION("Dolby Vision alone is not capable") {
    const AndroidDisplayReport r = report({kHdrTypeDolbyVision}, 1000.0F, 2.0F, 35);
    const DisplayCaps caps = caps_from_android(&r);
    CHECK_FALSE(caps.hdr_capable);
    CHECK_FALSE(caps.hdr_active);
    CHECK(text(caps.reason) == "display offers only Dolby Vision");
    CHECK(caps.headroom == 1.0F);
  }
  SECTION("an unknown type alone is not capable") {
    const AndroidDisplayReport r = report({9}, 1000.0F, 2.0F, 35);
    const DisplayCaps caps = caps_from_android(&r);
    CHECK_FALSE(caps.hdr_capable);
    CHECK(text(caps.reason) == "display has no PQ or HLG mode");
    CHECK(text(caps.platform_detail) == "Android 15 API 35; type 9");
  }
  SECTION("below API 34 the types come from HdrCapabilities and headroom from the peak") {
    const AndroidDisplayReport r = report({kHdrTypeHdr10}, 609.0F, 1.0F, 30);
    const DisplayCaps caps = caps_from_android(&r);
    CHECK(caps.hdr_capable);
    CHECK(text(caps.source) == "Display.getHdrCapabilities");
    CHECK(caps.headroom == 3.0F);  // 609 / 203
    CHECK(caps.hdr_active);
    CHECK(text(caps.platform_detail) == "Android 11 API 30; HDR10");
  }
  SECTION("below API 26 nothing is capable") {
    const AndroidDisplayReport r = report({kHdrTypeHdr10}, 1000.0F, 1.0F, 25);
    const DisplayCaps caps = caps_from_android(&r);
    CHECK_FALSE(caps.hdr_capable);
    CHECK_FALSE(caps.supports_pq);
    CHECK(text(caps.reason) == "Android API 25 is below 26");
  }
  SECTION("no report yet") {
    const DisplayCaps caps = caps_from_android(nullptr);
    CHECK_FALSE(caps.hdr_capable);
    CHECK(text(caps.reason) == "no display information from the Android shell yet");
    CHECK(text(caps.source) == "none");
  }
  SECTION("unusable luminance figures read as unknown") {
    AndroidDisplayReport r = report({kHdrTypeHdr10}, -1.0F, 0.0F, 35);
    r.min_nits = std::numeric_limits<float>::quiet_NaN();
    const DisplayCaps caps = caps_from_android(&r);
    CHECK(caps.hdr_capable);
    CHECK(caps.max_nits == 0.0F);
    CHECK(caps.min_nits == 0.0F);
    CHECK(caps.headroom == 1.0F);  // no ratio, no peak
  }
}

TEST_CASE("WI-4.458: HDR output disabled by the NATIVE path overrides only an HDR display's caps",
          "[render][display_caps][android][fast]") {
  const std::string ten_bit = "10-bit EGL window surface unavailable on this GPU; SDR output";
  SECTION("an HDR display gets the NATIVE path's reason") {
    const AndroidDisplayReport hdr = report({kHdrTypeHdr10}, 1000.0F, 2.0F, 35);
    DisplayCaps caps = caps_from_android(&hdr);
    ovt::render::detail::apply_hdr_disabled_to_android_caps(caps, true, ten_bit);
    CHECK_FALSE(caps.hdr_capable);
    CHECK_FALSE(caps.hdr_active);
    CHECK(text(caps.reason) == ten_bit);
    CHECK(caps.supports_pq);  // what the display offers is unchanged
  }
  SECTION("an SDR display keeps its own reason (emulator: a forced HDR attempt failed, then released)") {
    const AndroidDisplayReport sdr = report({}, 500.0F, 1.0F, 36);
    DisplayCaps caps = caps_from_android(&sdr);
    ovt::render::detail::apply_hdr_disabled_to_android_caps(caps, true, ten_bit);
    CHECK_FALSE(caps.hdr_capable);
    CHECK(text(caps.reason) == "display has no HDR mode");
  }
  SECTION("not disabled: nothing changes") {
    const AndroidDisplayReport hdr = report({kHdrTypeHlg}, 600.0F, 1.5F, 35);
    DisplayCaps caps = caps_from_android(&hdr);
    ovt::render::detail::apply_hdr_disabled_to_android_caps(caps, false, ten_bit);
    CHECK(caps.hdr_capable);
    CHECK(text(caps.reason).empty());
  }
}

TEST_CASE("WI-4.458: the report store notifies only on a change of the caps", "[render][display_caps][android][fast]") {
  const FreshStore fresh;
  CHECK(text(stored_caps().reason) == "no display information from the Android shell yet");

  CHECK(push({}, 0.0F, 1.0F));  // the first report always counts
  CHECK(text(stored_caps().reason) == "display has no HDR mode");
  CHECK_FALSE(push({}, 0.0F, 1.0F));  // the same again (onDisplayChanged with nothing new)

  CHECK(push({kHdrTypeHdr10, kHdrTypeHlg}, 1000.0F, 1.0F));  // HDR mode appears
  CHECK(stored_caps().hdr_capable);
  CHECK_FALSE(stored_caps().hdr_active);

  // hdrSdrRatio: under 5 % is jitter, past it the headroom (and hdr_active) changed.
  CHECK_FALSE(ovt::render::detail::set_android_headroom(1.04F));
  CHECK(ovt::render::detail::set_android_headroom(2.0F));
  CHECK(stored_caps().hdr_active);
  CHECK(stored_caps().headroom == 2.0F);
  CHECK_FALSE(ovt::render::detail::set_android_headroom(2.06F));
  CHECK(stored_caps().headroom == 2.06F);  // stored, just not notified

  CHECK(push({kHdrTypeHdr10, kHdrTypeHlg}, 900.0F, 2.06F));  // a peak change is a change
  CHECK(stored_caps().max_nits == 900.0F);
}

TEST_CASE("WI-4.458: headroom before the first report is ignored", "[render][display_caps][android][fast]") {
  const FreshStore fresh;
  CHECK_FALSE(ovt::render::detail::set_android_headroom(3.0F));
  CHECK_FALSE(ovt::render::detail::android_display_report().has_value());
}

TEST_CASE("WI-4.458: forced HDR types replace the reported ones until released",
          "[render][display_caps][android][fast]") {
  const FreshStore fresh;
  CHECK(push({}, 0.0F, 1.0F, 36));  // the emulator: SDR
  const std::array<std::int32_t, 1> pq{kHdrTypeHdr10};
  CHECK(ovt::render::detail::force_android_hdr_types_for_test(pq, true));
  const DisplayCaps forced = stored_caps();
  CHECK(forced.hdr_capable);
  CHECK(forced.supports_pq);
  CHECK(text(forced.platform_detail) == "Android 16 API 36; HDR10 (forced for test)");

  CHECK_FALSE(push({}, 0.0F, 1.0F, 36));  // a real report meanwhile keeps the forced types
  CHECK(stored_caps().hdr_capable);

  CHECK(ovt::render::detail::force_android_hdr_types_for_test({}, false));
  CHECK_FALSE(stored_caps().hdr_capable);
  CHECK(text(stored_caps().reason) == "display has no HDR mode");
}

TEST_CASE("WI-4.458: watch_display on Android fires per change, outside the store's lock",
          "[render][display_caps][android][fast]") {
  const FreshStore fresh;
  int calls = 0;
  bool capable_seen = false;
  {
    // T1: the callback may probe (it takes the store's lock) without deadlocking the notifier.
    const std::unique_ptr<ovt::render::detail::DisplayWatcher> watcher =
        ovt::render::detail::watch_android_display([&] {
          ++calls;
          capable_seen = stored_caps().hdr_capable;
        });
    REQUIRE(watcher != nullptr);
    push({}, 0.0F, 1.0F);
    CHECK(calls == 1);
    CHECK_FALSE(capable_seen);
    push({}, 0.0F, 1.0F);
    CHECK(calls == 1);
    push({kHdrTypeHdr10}, 1000.0F, 1.0F);
    CHECK(calls == 2);
    CHECK(capable_seen);  // the callback already sees the new report
    ovt::render::detail::set_android_headroom(1.03F);
    CHECK(calls == 2);
  }
  push({}, 0.0F, 1.0F);
  CHECK(calls == 2);  // never after the watcher is gone
}

TEST_CASE("WI-4.458: a watcher may be created or destroyed while another one is notified",
          "[render][display_caps][android][fast]") {
  const FreshStore fresh;
  std::unique_ptr<ovt::render::detail::DisplayWatcher> second;
  int second_calls = 0;
  const std::unique_ptr<ovt::render::detail::DisplayWatcher> first = ovt::render::detail::watch_android_display([&] {
    if (!second) {
      second = ovt::render::detail::watch_android_display([&] { ++second_calls; });
    } else {
      second.reset();
    }
  });
  push({}, 0.0F, 1.0F);  // creates the second (it was not in this round's copy of the list)
  CHECK(second != nullptr);
  CHECK(second_calls == 0);
  push({kHdrTypeHlg}, 500.0F, 1.0F);  // the first destroys the second before its turn: it is skipped
  CHECK(second == nullptr);
  CHECK(second_calls == 0);
}

TEST_CASE("WI-4.458 T3: destroying a watcher waits for its callback in flight on another thread",
          "[render][display_caps][android][threads][fast]") {
  const FreshStore fresh;
  // The notifier thread plays the Android main thread pushing reports that alternate the caps; this thread plays the
  // Qt thread creating and destroying the model. The callback writes into state freed right after the watcher; TSan
  // (and ASan) see a race or a use after free if the destructor returned while the callback still ran.
  std::atomic<bool> stop{false};
  std::atomic<int> rounds{0};
  std::thread notifier([&] {
    bool hdr = false;
    while (!stop.load()) {
      hdr = !hdr;
      push(hdr ? std::vector<std::int32_t>{kHdrTypeHdr10} : std::vector<std::int32_t>{}, hdr ? 1000.0F : 0.0F, 1.0F);
      rounds.fetch_add(1);
    }
  });
  int fired = 0;
  for (int i = 0; i < 300; ++i) {
    auto model = std::make_unique<int>(0);  // stands in for DisplayCapsModel
    int* state = model.get();
    auto watcher = ovt::render::detail::watch_android_display([state] {
      *state += 1;  // non-atomic on purpose: only the watcher's lock orders it against the destruction
      std::this_thread::yield();
    });
    const int start = rounds.load();
    while (rounds.load() < start + 2) {
      std::this_thread::yield();
    }
    watcher.reset();
    fired += *model > 0 ? 1 : 0;
    model.reset();
  }
  stop.store(true);
  notifier.join();
  CHECK(fired > 0);
}
