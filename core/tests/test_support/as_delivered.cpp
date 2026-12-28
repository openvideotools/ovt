// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "test_support/as_delivered.h"

#include <flatbuffers/flatbuffers.h>

#include <cstdint>
#include <span>
#include <vector>

#include "ovt_model_generated.h"

namespace ovt::test {

std::vector<std::uint8_t> as_delivered(std::span<const std::uint8_t> raw) {
  fb::FrameAnalysisT native;
  fb::GetFrameAnalysis(raw.data())->UnPackTo(&native);
  flatbuffers::FlatBufferBuilder builder;
  fb::FinishFrameAnalysisBuffer(builder, fb::FrameAnalysis::Pack(builder, &native));
  return {builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize()};
}

}  // namespace ovt::test
