// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/ovt.h
 * @brief Umbrella header of the OVT C API: includes every public header and nothing else
 *        (chapter 12 §12.3.1). ovt/validate.h joins the list with the work item that creates it.
 */
#ifndef OVT_OVT_H
#define OVT_OVT_H

#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/analysis.h"   // IWYU pragma: export
#include "ovt/cache.h"      // IWYU pragma: export
#include "ovt/color.h"      // IWYU pragma: export
#include "ovt/container.h"  // IWYU pragma: export
#include "ovt/decode.h"     // IWYU pragma: export
#include "ovt/hrd.h"        // IWYU pragma: export
#include "ovt/index.h"      // IWYU pragma: export
#include "ovt/io.h"         // IWYU pragma: export
#include "ovt/jobs.h"
#include "ovt/log.h"
#include "ovt/metrics.h"
#include "ovt/plugins.h"  // IWYU pragma: export
#include "ovt/status.h"
#include "ovt/syntax.h"    // IWYU pragma: export
#include "ovt/validate.h"  // IWYU pragma: export
#include "ovt/version.h"

#endif /* OVT_OVT_H */
