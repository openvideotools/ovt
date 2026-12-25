// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `pu21_psnr` and `pu21_ssim` metrics (chapter 9 §9.4.10; WI-4.301): in-tree ovt_metric_v1 implementations.

#ifndef OVT_SRC_METRICS_KERNELS_PU21_METRICS_H
#define OVT_SRC_METRICS_KERNELS_PU21_METRICS_H

#include "ovt/abi/metric_v1.h"

namespace ovt::metrics {

// The function tables of the two metrics; static, never null. Registered by register_builtin_kernels().
[[nodiscard]] const ovt_MetricApi* pu21_psnr_metric_api() noexcept;
[[nodiscard]] const ovt_MetricApi* pu21_ssim_metric_api() noexcept;

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_KERNELS_PU21_METRICS_H
