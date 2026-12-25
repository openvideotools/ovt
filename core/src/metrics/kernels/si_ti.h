// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `si_ti` metric (chapter 9 §9.4.9; WI-4.303): ITU-T P.910 Spatial / Temporal Information, no-reference, in the
// 2008 and 2023 definitions. An in-tree ovt_metric_v1 implementation.

#ifndef OVT_SRC_METRICS_KERNELS_SI_TI_H
#define OVT_SRC_METRICS_KERNELS_SI_TI_H

#include "ovt/abi/metric_v1.h"

namespace ovt::metrics {

// The function table of the si_ti metric; static, never null.
[[nodiscard]] const ovt_MetricApi* si_ti_metric_api() noexcept;

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_KERNELS_SI_TI_H
