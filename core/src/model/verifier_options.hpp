// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// FlatBuffers verifier limits of chapter 06 WI-0.094, shared by the model validator (WI-0.086) and the
// canonical builder (WI-0.085). Internal header. The cache module keeps the same values in cache/fb_verify.hpp.

#ifndef OVT_CORE_MODEL_VERIFIER_OPTIONS_HPP
#define OVT_CORE_MODEL_VERIFIER_OPTIONS_HPP

#include <cstddef>

#include "ovt/cxx/model/verifier_options.hpp"

namespace ovt::model::detail {

// SPEC-ASSUMPTION(#1605): the WI-0.094 limits, with max_tables growing with @p size above 10 000 000
// (ovt/cxx/model/verifier_options.hpp).
inline flatbuffers::Verifier::Options verifier_options(std::size_t size) noexcept {
  return ovt::model::verifier_options(size);
}

}  // namespace ovt::model::detail

#endif  // OVT_CORE_MODEL_VERIFIER_OPTIONS_HPP
