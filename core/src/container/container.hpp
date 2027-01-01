// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The ovt_Container handle (chapter 08 §8.1, WI-1.200). Per-format readers (WI-1.201 onwards) plug in behind
// ovt::container::Reader; until then every supported format gets the empty-tree stub reader.

#ifndef OVT_CONTAINER_CONTAINER_HPP
#define OVT_CONTAINER_CONTAINER_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "container/byte_service.h"
#include "container/diagnostics.h"
#include "container/format.hpp"
#include "ovt/container.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/result.hpp"
#include "ovt_model_generated.h"

namespace ovt::container {

// Where the bytes of one sample came from (Reader::read_sample, WI-4.215b).
struct SampleRead {
  // File offset of the first stored byte of the sample (its SampleTable offset; for MPEG-TS the first payload byte).
  uint64_t file_offset = 0;
  // Bytes at the front of `bytes` that are not in the file: Matroska header stripping (ContentCompAlgo 3) re-inserted
  // them, as libavformat does. `bytes` is prefix_length bytes of ContentCompSettings, then the stored bytes.
  uint32_t prefix_length = 0;
  // False when the stored bytes are not one run in the file (MPEG-TS: the PES payload crosses transport packet
  // headers): unit file_spans then start at file_offset and a reader takes the units from a cursor (§8.7, #953).
  bool contiguous = true;
  // The stored bytes run past the end of the file (or the PES is cut): `bytes` holds what is there.
  bool truncated = false;
};

// A format reader. The stub implements nothing beyond the defaults.
class Reader {
 public:
  Reader() = default;
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;
  Reader(Reader&&) = delete;
  Reader& operator=(Reader&&) = delete;
  virtual ~Reader() = default;
  [[nodiscard]] virtual int track_count() const noexcept { return 0; }
  // The serialised ContainerTree of the current state; empty when the reader builds none (the handle then
  // keeps its empty tree).
  [[nodiscard]] virtual std::vector<uint8_t> tree() const { return {}; }
  // Materialises lazy children of the node at `box_offset`; the handle re-reads tree() after OVT_OK when
  // tree_revision() changed (or is nullopt).
  virtual ovt_status expand(uint64_t box_offset) {
    (void)box_offset;
    return OVT_E_UNSUPPORTED;
  }
  // A counter expand() bumps whenever it changes the tree, so the handle skips re-serialising the whole tree after a
  // no-op expand (an O(tree) cost per call). nullopt: the reader does not track it and every OVT_OK re-reads tree().
  [[nodiscard]] virtual std::optional<uint64_t> tree_revision() const noexcept { return std::nullopt; }
  // ovt_container_validate_ex (WI-1.224g, WI-1.224h): runs the format's chapter 08 validation rules at `level` over a
  // copy of the tree as it is now and returns that copy, serialised, with their findings added; the reader's own tree
  // is left as it was, so a list never depends on an earlier call's level. Reports each rule pass to `sink` and polls
  // `cancel` between passes (throws ovt::Cancelled). nullopt when the reader has no rules of its own.
  virtual std::optional<std::vector<uint8_t>> rules_tree(ValidationLevel level, jobs::Cancel& cancel,
                                                         const jobs::Pool::ProgressSink& sink) {
    static_cast<void>(level);
    static_cast<void>(cancel);
    static_cast<void>(sink);
    return std::nullopt;
  }
  // RawVideoFormat FlatBuffer (Y4M and raw readers); empty otherwise.
  [[nodiscard]] virtual std::vector<uint8_t> raw_format() const { return {}; }
  // The track's sample count as the §12.3.7 slice rule reads it (Spec rc129 (#1671)): `first` past it is
  // OVT_E_INVALID_ARG. The default reads TrackInfo.sample_count; a reader that learns the count only by building
  // its table (Matroska) overrides it. nullopt when the track is unknown.
  [[nodiscard]] virtual std::optional<uint64_t> sample_count(int track_index) const;
  // SampleTable FlatBuffer of `count` samples from `first` (count 0 = all); empty when unsupported. The reader clamps
  // `first` and `count` to its table; the entry point applies the §12.3.7 range rule (#1671) before the caller sees it.
  [[nodiscard]] virtual std::vector<uint8_t> sample_table(int track_index, uint32_t first, uint32_t count) const {
    (void)track_index;
    (void)first;
    (void)count;
    return {};
  }
  // For each sample of the track's SampleTable, the file offset libavformat reports as `pkt->pos` for the packet that
  // carries it (the payload of the enclosing Matroska block; all frames of a laced block share it). Empty when the
  // container has no such notion. Used by the demuxer's sample_index mapping (§8.7.3, §8.7.3 step 3 (#1559, rc126)).
  [[nodiscard]] virtual std::vector<uint64_t> sample_positions(int track_index) const {
    (void)track_index;
    return {};
  }
  // The bytes of sample `sample_index` of the track as the unit splitter sees them (WI-4.215b, §8.1.1 rule 4): the
  // stored bytes read through the file (MPEG-TS: reassembled from the PES), with the Matroska header-stripping bytes
  // put back in front. Replaces `bytes`. nullopt when the reader does not serve samples, the track or the index does
  // not exist, or the sample cannot be reproduced (a Matroska ContentCompAlgo other than 3, unsupported). Sizes and
  // offsets come from the file and are checked against its size; throws io::IoError when the file fails.
  [[nodiscard]] virtual std::optional<SampleRead> read_sample(int track_index, uint64_t sample_index,
                                                              std::vector<uint8_t>& bytes) const {
    (void)track_index;
    (void)sample_index;
    (void)bytes;
    return std::nullopt;
  }
  // Seek for the own-reader analysis path (WI-4.215b step 4, §8.7.5): the last random-access sample at or before
  // `sample_index` of the track, read from its SampleTable `is_sync` flags (Matroska keyframe flags, which the Cues
  // list; MPEG-TS random_access_indicator). nullopt when the track or the index does not exist, or no sample before it
  // is a random-access point.
  [[nodiscard]] virtual std::optional<uint64_t> seek_sample(int track_index, uint64_t sample_index) const;
  // FragmentTimeline FlatBuffer of one track (chapter 08 §8.4.3); empty when unsupported. Throws ovt::Cancelled when
  // `cancel` is requested.
  [[nodiscard]] virtual std::vector<uint8_t> fragments(int track_index, jobs::Cancel& cancel) const {
    (void)track_index;
    (void)cancel;
    return {};
  }
  // EncryptionInfo FlatBuffer (chapter 08 §8.4.4) with the records of `count` samples from `first` (0 = all); empty
  // when unsupported or the track does not exist. Throws ovt::Cancelled when `cancel` is requested.
  [[nodiscard]] virtual std::vector<uint8_t> encryption(int track_index, uint64_t first, uint64_t count,
                                                        jobs::Cancel& cancel) const {
    (void)track_index;
    (void)first;
    (void)count;
    (void)cancel;
    return {};
  }
  // TrackInfo FlatBuffer of one track (chapter 08 §8.1.3); empty when the reader has no such track.
  [[nodiscard]] virtual std::vector<uint8_t> track_info(int track_index) const {
    (void)track_index;
    return {};
  }
  // HdrMetadata FlatBuffer of one track (chapter 08 §8.4.6); empty when unsupported. Throws ovt::Cancelled when
  // `cancel` is requested and io::IoError on an I/O failure.
  [[nodiscard]] virtual std::vector<uint8_t> hdr_metadata(int track_index, jobs::Cancel& cancel) const {
    (void)track_index;
    (void)cancel;
    return {};
  }
  // EditList FlatBuffer of one track (chapter 08 §8.4.2, WI-4.216b); empty when the format has no edit lists or the
  // track does not exist. A track without `elst` gives the one implicit normal segment of §8.4.2 step 1. Throws
  // ovt::Cancelled when `cancel` is requested and io::IoError on an I/O failure.
  [[nodiscard]] virtual std::vector<uint8_t> edit_list(int track_index, jobs::Cancel& cancel) const {
    (void)track_index;
    (void)cancel;
    return {};
  }
  // HEIF/AVIF items as a ContainerRoot FlatBuffer that carries only `items` (chapter 08 §8.3.6, WI-4.213); empty when
  // the format has no items. Throws io::IoError on an I/O failure.
  [[nodiscard]] virtual std::vector<uint8_t> items() const { return {}; }
  // TsTiming FlatBuffer (MPEG-TS reader); empty otherwise.
  [[nodiscard]] virtual std::vector<uint8_t> ts_timing() const { return {}; }
  // TsReport FlatBuffer (TR 101 290 priority 1 and 2 checks, MPEG-TS reader); empty otherwise.
  [[nodiscard]] virtual std::vector<uint8_t> ts_report() const { return {}; }
};

// True when a reader exists for `f` in this build (phase 1 formats, MPEG-TS and the MXF placeholder).
[[nodiscard]] bool has_reader(Format f) noexcept;
// nullptr when there is no reader for `f` (has_reader false) or `file` is not a valid `f` stream; then *why (if
// given) says OVT_E_UNSUPPORTED or OVT_E_CORRUPT (the libavformat-backed MXF placeholder may also report
// OVT_E_IO or OVT_E_NOMEM).
[[nodiscard]] std::unique_ptr<Reader> make_reader(Format f, const io::RandomAccessFile& file,
                                                  ovt_status* why = nullptr);

// Maps the exception being handled to the status a C entry point returns (IoError code, OVT_E_NOMEM, OVT_E_INTERNAL).
// Call from inside a catch block.
ovt_status status_of_current_exception() noexcept;

}  // namespace ovt::container

struct ovt_Container;
struct ovt_File;
namespace ovt::container::vfile {
class VirtualFile;
}
namespace ovt::container {
// Re-serialises the handle's tree when an expand marked it stale; a no-op otherwise. The caller holds
// bytes.tree_mutex(). Throws what Reader::tree() throws (std::bad_alloc).
void refresh_tree(ovt_Container& c);
// ovt_container_expand without the C boundary: expands the box at `box_offset` under the tree lock and marks the tree
// stale when the reader changed it. OVT_E_UNSUPPORTED without a reader. May throw (std::bad_alloc).
ovt_status expand_box(ovt_Container& c, uint64_t box_offset);
// Body of ovt_container_expand_all (WI-1.235): expands every box except `mdat` payloads, checking `cancel` before each
// box (throws ovt::Cancelled) and reporting progress to `sink`. OVT_OK once no unexpanded box is left.
ovt_status expand_all(ovt_Container& c, jobs::Cancel& cancel, const jobs::Pool::ProgressSink& sink);
// Body of ovt_container_demux_check (WI-1.232b, c_api.cpp): opens the libavformat Demuxer over the handle's file for
// the duration of the call, runs match_tracks() (chapter 08 §8.1.4), hands every matched stream its sample map and
// reads the packets, and returns the CNT-0901..0904 findings. OVT_E_UNSUPPORTED without a reader or a libavformat
// demuxer for the format; the Demuxer's open status otherwise (OVT_E_CORRUPT, OVT_E_IO, OVT_E_NOMEM). May throw
// (std::bad_alloc).
ovt::Result<std::vector<fb::DiagnosticT>> demux_check(ovt_Container& c);
// The most findings one returned diagnostics list holds (§8.5, #1485): past it the list keeps kMaxListFindings - 1 and
// ends with the CNT-0112 marker, which carries the exact counts.
inline constexpr size_t kMaxListFindings = 10000;
// Body of ovt_container_validate_ex (WI-1.224g, WI-1.224h, validate_list.cpp): ISOBMFF expands the whole tree, runs
// the reader's rules at `level` and lists every finding on it (at Quick, the group 0 and 1 codes only); OBU adds the
// §8.6.4 walk to the detection's finding; MPEG-TS lists the reader's open-time findings (both the same at every level).
// File order (offset, then code), capped. OVT_E_UNSUPPORTED for any other format. Polls `cancel` between boxes and
// between OBUs (throws ovt::Cancelled) and reports to `sink`. May throw (std::bad_alloc).
ovt::Result<std::vector<fb::DiagnosticT>> validate_list(ovt_Container& c, ValidationLevel level, jobs::Cancel& cancel,
                                                        const jobs::Pool::ProgressSink& sink);
// A DiagnosticList FlatBuffer (ovt_model.fbs; root identifier "OVTD", not size-prefixed) holding `diagnostics`.
std::vector<uint8_t> pack_diagnostic_list(const std::vector<fb::DiagnosticT>& diagnostics);
// The root identifier of the DiagnosticList table (chapter 06 §6.1.1).
inline constexpr const char* kDiagnosticListIdentifier = "OVTD";
}  // namespace ovt::container

struct ovt_Container {
  ovt_File* file = nullptr;  // not owned; outlives the container
  ovt::container::Format format = ovt::container::Format::Unknown;
  std::unique_ptr<ovt::container::Reader> reader;
  std::vector<uint8_t> tree;          // serialised ContainerTree; rebuilt on the next read after an expand changed it
  ovt::container::ByteService bytes;  // page cache and tree lock of the thread-safe byte service (§8.8)
  // An expand changed the reader's tree since `tree` was serialised. Guarded by bytes.tree_mutex(), like `tree`.
  // Serialising lazily keeps a run of expands linear: each one used to re-serialise the whole tree.
  bool tree_stale = false;
  // Set by ovt_container_open_manifest (WI-4.210b): the handle owns the ovt_File that wraps the virtual file, and
  // `virtual_file` points into it (null for every other container).
  std::shared_ptr<ovt_File> owned_file;
  const ovt::container::vfile::VirtualFile* virtual_file = nullptr;

  ~ovt_Container() { reader.reset(); }  // the reader may hold a reference into owned_file, which is destroyed after it
};

#endif  // OVT_CONTAINER_CONTAINER_HPP
