// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Matroska/WebM model (chapter 08 §8.6.7, WI-4.202): TrackInfo, HdrMetadata, EncryptionInfo and the SampleTable
// built from the element tree of WI-4.201. Internal header (not installed). Sources of truth: RFC 9559 (Matroska:
// Tracks, Colour, BlockAdditionMapping, Block and lacing, Cues), RFC 8794 §11.1 (mandatory elements) and the
// Dolby Vision ISOBMFF/Matroska carriage documents for the `dvcC` / `dvvC` configuration record.
//
// Conventions of the model (see matroska_model.cpp):
//   * Only the first Segment is modelled (as the ISOBMFF model takes the first `moov`).
//   * TrackInfo.index is the position of the TrackEntry among all TrackEntry elements, TrackInfo.track_id the
//     TrackNumber; the model vectors `hdr` and `encryption` carry the same track_id.
//   * The tree is only read. Clusters are expanded into temporary nodes (lazy, one Cluster at a time).
//   * Diagnostics of the model-level checks carry the absolute file bit offset of the element they are about with
//     length 0 (the convention of HdrMetadata.diagnostics, §8.4.6 point 6).

#ifndef OVT_CONTAINER_EBML_MATROSKA_MODEL_HPP
#define OVT_CONTAINER_EBML_MATROSKA_MODEL_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "container/ebml/ebml_walk.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace ovt::container::ebml {

// A SampleTable longer than this is truncated (CNT-2031, the ISOBMFF limit); the fuzz build lowers it to 1 M so that
// one input stays fast under ASan (the same rule as isobmff::kMaxSamples).
#ifdef OVT_ENABLE_FUZZ
inline constexpr uint64_t kMaxSamples = 1'000'000;
#else
inline constexpr uint64_t kMaxSamples = 50'000'000;
#endif
// The DV RPU probe (§8.6.7: BlockAdditions with BlockAddID 4) looks at this many blocks of the track, in file order.
inline constexpr uint32_t kMaxProbeBlocks = 64;
// Bytes of a Block that are read to decode its header and lace sizes.
inline constexpr size_t kMaxBlockHeaderBytes = 256U << 10U;

// The configuration record of one track entry, decoded by the ISOBMFF group C decoder of its fourcc (WI-4.202c): `avcC`
// / `hvcC` / `av1C` of CodecPrivate, `dvcC` / `dvvC` of a Dolby Vision BlockAdditionMapping. See codec_private.hpp.
struct CodecPrivateTree {
  uint32_t track_id = 0;
  std::string fourcc;
  std::unique_ptr<fb::BoxNodeT> node;
};

// The ContentCompression of a track entry (RFC 9559 §5.1.4.1.31.5, WI-4.215b); `present` false = none.
struct ContentCompression {
  bool present = false;
  uint64_t algo = 0;              // ContentCompAlgo (default 0 = zlib); 3 = header stripping
  std::vector<uint8_t> settings;  // ContentCompSettings: the bytes algo 3 removed from the front of every frame
};

struct MatroskaModel {
  std::vector<std::unique_ptr<fb::TrackInfoT>> tracks;           // TrackEntry order
  std::vector<std::unique_ptr<fb::HdrMetadataT>> hdr;            // one per video TrackEntry, TrackEntry order
  std::vector<std::unique_ptr<fb::EncryptionInfoT>> encryption;  // one per TrackEntry with ContentEncryption
  std::vector<CodecPrivateTree> codec_private;                   // decoded records, TrackEntry order
  std::vector<ContentCompression> compression;                   // one per TrackEntry, TrackEntry order
  DiagList diagnostics;  // CNT-EBML-0006 / 0007 / 0008 and the mandatory-element check of the whole tree
};

// Builds the model of the first Segment of `walk`. Never throws for malformed bytes; an I/O failure (io::IoError)
// propagates, and ovt::Cancelled when `cancel` is requested between Clusters of the Dolby Vision probe.
// Deterministic.
[[nodiscard]] MatroskaModel build_matroska_model(const io::RandomAccessFile& file, const WalkResult& walk,
                                                 const jobs::Cancel& cancel);

// The SampleTable of the track with TrackNumber `track_number` (§8.6.7): one entry per frame of its SimpleBlocks and
// BlockGroups in file order, lacing expanded. `offset`/`size` address the frame bytes (not the block), `dts` is
// ClusterTimestamp + the block's relative timestamp (+ i x DefaultDuration for frame i of a laced block) in
// TimestampScale ticks, `timescale = 1e9 / TimestampScale`. An unknown track yields an empty table. Throws
// ovt::Cancelled when `cancel` is requested (checked per Cluster and every 64 Ki frames).
// `block_pos`, when given, receives for each sample the file offset of the payload of the SimpleBlock / Block that
// holds it (the position libavformat reports as `pkt->pos`; all frames of a laced block share it;
// §8.7.3 step 3 (#1559, rc126)).
[[nodiscard]] std::unique_ptr<fb::SampleTableT> build_sample_table(const io::RandomAccessFile& file,
                                                                   const WalkResult& walk, uint64_t track_number,
                                                                   const jobs::Cancel& cancel,
                                                                   std::vector<uint64_t>* block_pos = nullptr);

// Moves each decoded record of `model.codec_private` under its element in the walked tree of `walk`: the CodecPrivate
// node for avcC / hvcC / av1C, the BlockAddIDExtraData node for dvcC / dvvC. `walk` must be the walk `model` was built
// from. The moved `CodecPrivateTree::node` is null afterwards; a record whose element cannot be found stays in the
// model. Under its element a node is the record itself: it starts at the record's first byte (`header_length` 0) and
// the spans of its fields are relative to that start. A tree that went through this is no longer the plain WI-4.201
// walk (its goldens compare the walk alone).
// WI-4.202d (#1347, rc121): the attach point (the model merge, not the walker), the rebasing into the element and
// "truncated records are not decoded" are the accepted answers of the issue.
// `visited`, when given, receives the number of nodes of the Segment looked at (one pass: it does not grow with the
// number of records).
void attach_codec_private(WalkResult& walk, MatroskaModel& model, size_t* visited = nullptr);

}  // namespace ovt::container::ebml

#endif  // OVT_CONTAINER_EBML_MATROSKA_MODEL_HPP
