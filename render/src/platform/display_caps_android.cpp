// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// display_probe() on Android (chapter 10 §10.4.5; WI-1.407, WI-4.458): the caps of the last report Kotlin's DisplayCaps
// pushed through JNI (Display.Mode.supportedHdrTypes, HdrCapabilities luminance, hdrSdrRatio), by the rules of
// display_caps_android_rules.cpp. Android has one display per activity, so `where` is not consulted. Once the NATIVE
// path has disabled HDR output (RND-0050 or no 10-bit surface, WI-A.401), the caps of an HDR display say so.

#include <functional>
#include <memory>
#include <optional>

#include "ovt/render/display_caps.h"
#include "platform/android_egl_rules.h"
#include "platform/display_caps_android_rules.h"
#include "platform/display_caps_rules.h"

namespace ovt::render {

namespace detail {
std::unique_ptr<DisplayWatcher> watch_display(const DisplayTarget& /*where*/, const std::function<void()>& on_change) {
  return watch_android_display(on_change);
}
}  // namespace detail

DisplayCaps display_probe(const DisplayTarget& /*where*/) {
  const std::optional<detail::AndroidDisplayReport> report = detail::android_display_report();
  DisplayCaps caps = detail::caps_from_android(report ? &*report : nullptr);
  detail::apply_hdr_disabled_to_android_caps(caps, detail::android_hdr_disabled(),
                                             detail::android_hdr_disabled_reason());
  return caps;
}

}  // namespace ovt::render
