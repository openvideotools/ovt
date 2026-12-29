// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Android display probe's report store, rules and re-probe hook (chapter 10 §10.4.5, WI-4.458); portable, so the
// host tests run them. See display_caps_android_rules.h.

#include "platform/display_caps_android_rules.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "ovt/render/display_caps.h"
#include "platform/android_egl_rules.h"
#include "platform/display_caps_rules.h"
#include "platform/native_target.h"

namespace ovt::render::detail {

namespace {

constexpr float kSdrWhiteNits = 203.0F;   // §10.4.5 sdr_white_nits default (BT.2408 reference white)
constexpr float kActiveHeadroom = 1.05F;  // §10.4.5 step 5
constexpr int kMinApiLevel = 26;          // §10.4.5 step 1
constexpr int kModeApiLevel = 34;         // Display.Mode.getSupportedHdrTypes(), Display.getHdrSdrRatio()

float figure(float value) {
  return std::isfinite(value) && value > 0.0F ? value : 0.0F;
}

std::string type_name(std::int32_t type) {
  switch (type) {
    case kHdrTypeDolbyVision:
      return "DolbyVision";
    case kHdrTypeHdr10:
      return "HDR10";
    case kHdrTypeHlg:
      return "HLG";
    case kHdrTypeHdr10Plus:
      return "HDR10+";
    default:
      return "type " + std::to_string(type);
  }
}

// "Android 15 API 35" (§10.4.5 platform_detail example).
std::string android_version(int api) {
  if (api == 26) {
    return "Android 8.0 API 26";
  }
  if (api == 27) {
    return "Android 8.1 API 27";
  }
  if (api == 32) {
    return "Android 12L API 32";
  }
  if (api >= 28 && api <= 31) {
    return "Android " + std::to_string(api - 19) + " API " + std::to_string(api);
  }
  if (api >= 33) {
    return "Android " + std::to_string(api - 20) + " API " + std::to_string(api);
  }
  return "Android API " + std::to_string(api);
}

bool same_caps(const DisplayCaps& a, const DisplayCaps& b) {
  const auto text = [](const auto& x, const auto& y) { return std::equal(std::begin(x), std::end(x), std::begin(y)); };
  // The headroom fields notify only past the §10.4.5 step 4 threshold (5 %), so hdrSdrRatio jitter re-probes nothing.
  return a.hdr_capable == b.hdr_capable && a.hdr_active == b.hdr_active && !headroom_changed(a.headroom, b.headroom) &&
         !headroom_changed(a.potential_headroom, b.potential_headroom) && a.max_nits == b.max_nits &&
         a.min_nits == b.min_nits && a.max_fall_nits == b.max_fall_nits && a.supports_pq == b.supports_pq &&
         a.supports_hlg == b.supports_hlg && a.supports_scrgb == b.supports_scrgb && a.wide_gamut == b.wide_gamut &&
         text(a.source, b.source) && text(a.reason, b.reason) && text(a.platform_detail, b.platform_detail);
}

// One watcher's callback with its own lock: the destructor takes it to wait for a call in flight (T3).
struct WatchEntry {
  std::mutex call_mutex;
  bool alive = true;  // guarded by call_mutex
  std::function<void()> on_change;
};

struct Store {
  std::mutex mutex;  // the report; never held while a callback runs (T1)
  std::optional<AndroidDisplayReport> report;
  std::vector<std::int32_t> forced_types;
  bool force = false;
  DisplayCaps notified{};  // the caps the watchers last saw (guarded by mutex)
  bool notified_set = false;

  std::mutex watchers_mutex;  // the list only; copied out before the calls
  std::vector<std::shared_ptr<WatchEntry>> watchers;
};

Store& store() {
  static Store s;
  return s;
}

std::optional<AndroidDisplayReport> effective_report(const Store& s) {
  if (!s.report) {
    return std::nullopt;
  }
  AndroidDisplayReport r = *s.report;
  if (s.force) {
    r.hdr_types = s.forced_types;
    r.forced_types = true;
  }
  return r;
}

// Called with s.mutex held: whether the caps differ from what the watchers last saw (and records the new ones).
bool caps_changed_locked(Store& s) {
  const std::optional<AndroidDisplayReport> r = effective_report(s);
  const DisplayCaps caps = caps_from_android(r ? &*r : nullptr);
  if (s.notified_set && same_caps(s.notified, caps)) {
    return false;
  }
  s.notified = caps;
  s.notified_set = true;
  return true;
}

void notify_watchers(Store& s) {
  std::vector<std::shared_ptr<WatchEntry>> watchers;
  {
    const std::lock_guard lock(s.watchers_mutex);
    watchers = s.watchers;
  }
  for (const std::shared_ptr<WatchEntry>& entry : watchers) {
    const std::lock_guard call(entry->call_mutex);
    if (entry->alive && entry->on_change) {
      entry->on_change();
    }
  }
}

class AndroidDisplayWatcher final : public DisplayWatcher {
 public:
  explicit AndroidDisplayWatcher(std::shared_ptr<WatchEntry> entry) : entry_(std::move(entry)) {}
  AndroidDisplayWatcher(const AndroidDisplayWatcher&) = delete;
  AndroidDisplayWatcher& operator=(const AndroidDisplayWatcher&) = delete;
  AndroidDisplayWatcher(AndroidDisplayWatcher&&) = delete;
  AndroidDisplayWatcher& operator=(AndroidDisplayWatcher&&) = delete;
  ~AndroidDisplayWatcher() override {
    Store& s = store();
    {
      const std::lock_guard lock(s.watchers_mutex);
      std::erase(s.watchers, entry_);
    }
    // A notifier may still hold a copy of entry_: wait for its call, then make sure it never calls again.
    const std::lock_guard call(entry_->call_mutex);
    entry_->alive = false;
  }

 private:
  std::shared_ptr<WatchEntry> entry_;
};

}  // namespace

DisplayCaps caps_from_android(const AndroidDisplayReport* report) {
  DisplayCaps caps = unimplemented_caps("", "");
  if (report == nullptr) {
    copy_text(caps.reason, "no display information from the Android shell yet");
    copy_text(caps.platform_detail, "Android; no DisplayCaps report yet");
    return caps;
  }
  const AndroidDisplayReport& r = *report;
  copy_text(caps.source,
            r.api_level >= kModeApiLevel ? "Display.Mode.supportedHdrTypes" : "Display.getHdrCapabilities");
  caps.max_nits = figure(r.max_nits);
  caps.min_nits = figure(r.min_nits);
  caps.max_fall_nits = figure(r.max_fall_nits);
  caps.sdr_white_nits = kSdrWhiteNits;

  bool dolby_vision = false;
  std::string types;
  for (const std::int32_t type : r.hdr_types) {
    caps.supports_pq = caps.supports_pq || type == kHdrTypeHdr10 || type == kHdrTypeHdr10Plus;
    caps.supports_hlg = caps.supports_hlg || type == kHdrTypeHlg;
    dolby_vision = dolby_vision || type == kHdrTypeDolbyVision;
    types += (types.empty() ? "" : ",") + type_name(type);
  }

  std::string reason;
  if (r.api_level < kMinApiLevel) {
    reason = "Android API " + std::to_string(r.api_level) + " is below 26";
    caps.supports_pq = false;
    caps.supports_hlg = false;
  } else if (r.hdr_types.empty()) {
    reason = "display has no HDR mode";  // §10.4.5 step 2 (Pixel Tablet, WI-4.458 acceptance test 1)
  } else if (!caps.supports_pq && !caps.supports_hlg) {
    reason = dolby_vision ? "display offers only Dolby Vision" : "display has no PQ or HLG mode";
  }
  caps.hdr_capable = reason.empty();

  // §10.4.5 step 4: headroom = hdrSdrRatio on API 34+, else max_nits / 203; potential = max_nits / sdr_white.
  const float from_nits = caps.max_nits > 0.0F ? caps.max_nits / kSdrWhiteNits : 1.0F;
  if (caps.hdr_capable) {
    const float ratio = figure(r.hdr_sdr_ratio);
    caps.headroom = r.api_level >= kModeApiLevel && ratio > 0.0F ? ratio : from_nits;
    caps.potential_headroom = std::max(from_nits, caps.headroom);
  }
  caps.hdr_active = caps.hdr_capable && caps.headroom > kActiveHeadroom;
  copy_text(caps.reason, reason);
  copy_text(caps.platform_detail, android_version(r.api_level) + "; " + (types.empty() ? "no HDR types" : types) +
                                      (r.forced_types ? " (forced for test)" : ""));
  return caps;
}

void apply_hdr_disabled_to_android_caps(DisplayCaps& caps, bool hdr_disabled, const std::string& disabled_reason) {
  if (!hdr_disabled || !caps.hdr_capable) {
    return;
  }
  caps.hdr_capable = false;
  caps.hdr_active = false;
  copy_text(caps.reason, disabled_reason);
}

bool set_android_display(std::span<const std::int32_t> hdr_types, float max_nits, float min_nits, float max_fall_nits,
                         float hdr_sdr_ratio, int api_level) {
  Store& s = store();
  bool changed = false;
  {
    const std::lock_guard lock(s.mutex);
    AndroidDisplayReport r;
    r.hdr_types.assign(hdr_types.begin(), hdr_types.end());
    r.max_nits = max_nits;
    r.min_nits = min_nits;
    r.max_fall_nits = max_fall_nits;
    r.hdr_sdr_ratio = hdr_sdr_ratio;
    r.api_level = api_level;
    s.report = std::move(r);
    changed = caps_changed_locked(s);
  }
  if (changed) {
    notify_watchers(s);
  }
  return changed;
}

bool set_android_headroom(float hdr_sdr_ratio) {
  Store& s = store();
  bool changed = false;
  {
    const std::lock_guard lock(s.mutex);
    if (!s.report) {
      return false;  // nothing to attach it to before the first report
    }
    s.report->hdr_sdr_ratio = hdr_sdr_ratio;
    changed = caps_changed_locked(s);
  }
  if (changed) {
    notify_watchers(s);
  }
  return changed;
}

std::optional<AndroidDisplayReport> android_display_report() {
  Store& s = store();
  const std::lock_guard lock(s.mutex);
  return effective_report(s);
}

bool force_android_hdr_types_for_test(std::span<const std::int32_t> hdr_types, bool force) {
  Store& s = store();
  bool changed = false;
  {
    const std::lock_guard lock(s.mutex);
    s.force = force;
    s.forced_types.assign(hdr_types.begin(), force ? hdr_types.end() : hdr_types.begin());
    changed = caps_changed_locked(s);
  }
  if (changed) {
    notify_watchers(s);
  }
  return changed;
}

void reset_android_display_for_test() {
  Store& s = store();
  const std::lock_guard lock(s.mutex);
  s.report.reset();
  s.forced_types.clear();
  s.force = false;
  s.notified = {};
  s.notified_set = false;
}

std::unique_ptr<DisplayWatcher> watch_android_display(const std::function<void()>& on_change) {
  auto entry = std::make_shared<WatchEntry>();
  entry->on_change = on_change;
  Store& s = store();
  {
    const std::lock_guard lock(s.watchers_mutex);
    s.watchers.push_back(entry);
  }
  return std::make_unique<AndroidDisplayWatcher>(std::move(entry));
}

}  // namespace ovt::render::detail
