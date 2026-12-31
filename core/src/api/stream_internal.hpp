// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The ovt_Stream handle behind ovt/index.h (WI-1.121, WI-1.125, WI-1.131). Module-internal: tests that link the module
// objects include it to read the handle's state or to lower the lazy-tree threshold (chapter 7 §7.4.5) on a short
// stream.

#ifndef OVT_SRC_API_STREAM_INTERNAL_HPP
#define OVT_SRC_API_STREAM_INTERNAL_HPP

#include <cstdint>
#include <memory>
#include <vector>

#include "index/rap_map.h"
#include "index/unit_source.h"
#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/index.h"
#include "ovt_model_generated.h"

namespace ovt::api {

// Container: the units come from a container unit source (ISOBMFF samples or libavformat packets, WI-1.131).
// Raw: a y4m or raw YUV container, codec Unknown and no unit map; only the decoder's raw path reads it (chapter 07
// §7.6.3 step 0, WI-1.132) and ovt_stream_build_index() is OVT_E_UNSUPPORTED.
enum class Framing : uint8_t { AnnexB, ObuSection5, ObuAnnexB, Ivf, Container, Raw };

/// §7.4.5 default: VCL units of frames from this decode index on get no header tree.
inline constexpr uint32_t kDefaultLazyAfterFrames = 10000;

/// The builder of a partial index (OVT_INDEX_ALLOW_PARTIAL, §7.4.6), kept so that the next build resumes: the
/// first `units_fed` units of the scan are skipped and the rest go into the same builder.
struct ResumeState {
  std::unique_ptr<index::StreamIndexBuilder> builder;
  uint32_t units_fed = 0;
  bool scan_complete = false;  // the cancelled pass fed every unit (Driver::end() threw): nothing is left to scan
};

}  // namespace ovt::api

struct ovt_Stream {
  ovt_Container* container = nullptr;  // not owned; outlives the stream
  ovt::fb::Codec codec = ovt::fb::Codec::Unknown;
  ovt::api::Framing framing = ovt::api::Framing::AnnexB;
  flatbuffers::DetachedBuffer index;  // the last built StreamIndex (ovt_stream_index()), the builder's own buffer
  ovt::index::RapMap raps;            // §7.4.2 S11
  std::vector<int32_t> display_of;    // decode index -> display index, -1 for a frame without a display slot (#1361)
  bool built = false;
  uint32_t index_flags = 0;                                        // ovt_IndexFlags
  uint32_t lazy_after_frames = ovt::api::kDefaultLazyAfterFrames;  // BuilderOptions.lazy_after_frames
  std::unique_ptr<ovt::api::ResumeState> resume;                   // set after a partial index
  std::unique_ptr<ovt::index::UnitSource> source;                  // Framing::Container only
  bool color_conflict_logged = false;                              // ovt_stream_color logs a conflict once (WI-1.240a)
};

#endif  // OVT_SRC_API_STREAM_INTERNAL_HPP
