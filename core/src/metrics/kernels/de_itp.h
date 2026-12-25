// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `de_itp` metric (ΔE-ITP, ITU-R BT.2124; chapter 9 §9.4.10; WI-4.301): an in-tree ovt_metric_v1 implementation.

#ifndef OVT_SRC_METRICS_KERNELS_DE_ITP_H
#define OVT_SRC_METRICS_KERNELS_DE_ITP_H

#include "ovt/abi/metric_v1.h"

namespace ovt::metrics {

// The function table of the de_itp metric; static, never null. Registered by register_builtin_kernels().
[[nodiscard]] const ovt_MetricApi* de_itp_metric_api() noexcept;

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_KERNELS_DE_ITP_H
