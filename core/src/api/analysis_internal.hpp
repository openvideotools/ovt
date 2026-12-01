// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Test-visible internals of the ovt_Analysis handle (core/src/api/analysis_api.cpp). Module-internal: the analysis
// tests link the module objects and read the handle's PictureStore statistics to check the plane LRU of backbone
// §0.7 rule 3 directly (WI-2.523 AT1), instead of through allocator-dependent RSS alone. Not installed, not exported.

#ifndef OVT_SRC_API_ANALYSIS_INTERNAL_HPP
#define OVT_SRC_API_ANALYSIS_INTERNAL_HPP

#include "ovt/analysis.h"
#include "ovt/cxx/model/picture_store.hpp"

namespace ovt::api {

// The statistics of the PictureStore behind `analysis` (resident plane frames and bytes, evictions, …).
[[nodiscard]] ovt::model::PictureStore::Stats analysis_store_stats(const ovt_Analysis& analysis);

}  // namespace ovt::api

#endif  // OVT_SRC_API_ANALYSIS_INTERNAL_HPP
