// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Matroska/WebM model (chapter 08 §8.6.7, WI-4.202): TrackInfo, HdrMetadata, EncryptionInfo and the SampleTable
// built from the element tree of WI-4.201. Internal header (not installed). Sources of truth: RFC 9559 (Matroska:
// Tracks, Colour, BlockAdditionMapping, Block and lacing, Cues), RFC 8794 §11.1 (mandatory elements) and the
// Dolby Vision ISOBMFF/Matroska carriage documents for the `dvcC` / `dvvC` configuration record.
//
// Conventions of the model (all of them SPEC-ASSUMPTION(#1265), see matroska_model.cpp):
//   * Only the first Segment is modelled (as the ISOBMFF model takes the first `moov`).
//   * TrackInfo.index is the position of the TrackEntry among all TrackEntry elements, TrackInfo.track_id the
//     TrackNumber; the model vectors `hdr` and `encryption` carry the same track_id.
//   * The tree is only read; Clusters are not expanded here (SampleTable and RPU probe: WI-4.202b).
//   * Diagnostics of the model-level checks carry the absolute file bit offset of the element they are about with
//     length 0 (the convention of HdrMetadata.diagnostics, §8.4.6 point 6).

#ifndef OVT_CONTAINER_EBML_MATROSKA_MODEL_HPP
#define OVT_CONTAINER_EBML_MATROSKA_MODEL_HPP

#include <cstdint>
#include <memory>
#include <vector>

#include "container/ebml/ebml_walk.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt_container_generated.h"

namespace ovt::container::ebml {

struct MatroskaModel {
  std::vector<std::unique_ptr<fb::TrackInfoT>> tracks;           // TrackEntry order
  std::vector<std::unique_ptr<fb::HdrMetadataT>> hdr;            // one per video TrackEntry, TrackEntry order
  std::vector<std::unique_ptr<fb::EncryptionInfoT>> encryption;  // one per TrackEntry with ContentEncryption
  DiagList diagnostics;  // CNT-EBML-0006 / 0007 / 0008 and the mandatory-element check of the whole tree
};

// Builds the model of the first Segment of `walk`. Never throws for malformed bytes; an I/O failure (io::IoError)
// propagates. Deterministic.
[[nodiscard]] MatroskaModel build_matroska_model(const io::RandomAccessFile& file, const WalkResult& walk);

}  // namespace ovt::container::ebml

#endif  // OVT_CONTAINER_EBML_MATROSKA_MODEL_HPP
