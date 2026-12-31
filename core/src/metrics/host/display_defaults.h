// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Options a metric gets from the job's display model (chapter 9 §9.5.3; WI-4.311, accepted spec-question #2143).
// Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_HOST_DISPLAY_DEFAULTS_H
#define OVT_SRC_METRICS_HOST_DISPLAY_DEFAULTS_H

#include <string>
#include <string_view>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

// The options the host hands to metric `id`: `options_json` itself, except for `cambi` without an `eotf`, where the
// key is added from the display model's named preset (`pq_1000`, `pq_4000`, `pq_10000` -> "pq"; `bt1886_100` ->
// "bt1886"; `hlg_1000`, `custom` and `auto` add nothing). An explicit `eotf` is never touched, and no other key is
// added. The result is what the kernel receives and what enters the canonical options JSON of §9.9.4 and
// `engine_options_json`; a string that gets no default is returned byte for byte, so its `job_hash` is unchanged.
[[nodiscard]] std::string with_display_model_defaults(std::string_view metric_id, const std::string& options_json,
                                                      const DisplayModelConfig& display_model);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_DISPLAY_DEFAULTS_H
