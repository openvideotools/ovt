// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `psnr` metric (chapter 9 §9.4.2, §9.4.7; WI-3.306): an in-tree ovt_metric_v1 implementation.

#ifndef OVT_SRC_METRICS_KERNELS_PSNR_METRIC_H
#define OVT_SRC_METRICS_KERNELS_PSNR_METRIC_H

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ovt/abi/metric_v1.h"

namespace ovt::metrics {

class PluginRegistry;

// The function table of the psnr metric; static, never null.
[[nodiscard]] const ovt_MetricApi* psnr_metric_api() noexcept;

// The sequence values psnr_finish() returns ([apsnr_y, apsnr_u, apsnr_v, apsnr_jvet]) for the per-frame `values` of
// a run, in pair order, at working bit depth `bit_depth` with `planes` planes: what the job combines across chunks
// (§9.2.3 Parallelism, §9.4.2). std::nullopt for no frame, bad options or a short values vector.
[[nodiscard]] std::optional<std::vector<double>> psnr_sequence(
    const std::string& options_json, uint8_t bit_depth, uint8_t planes,
    std::span<const std::vector<double>* const> frame_values);

// Registers the in-tree kernel metrics (psnr, ssim, ssim_x264, identity, si_ti, pu21_psnr, pu21_ssim,
// de_itp) in `registry`.
void register_builtin_kernels(PluginRegistry& registry);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_KERNELS_PSNR_METRIC_H
