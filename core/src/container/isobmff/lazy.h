// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The ISOBMFF container reader (chapter 08 §8.2.4, WI-1.204): the eager box walk with header-only `moof`s, the
// `mfro`/`mfra` index location and `ovt_container_expand`.

#ifndef OVT_CONTAINER_ISOBMFF_LAZY_H
#define OVT_CONTAINER_ISOBMFF_LAZY_H

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <vector>

#include "container/container.hpp"
#include "container/isobmff/box_walk.h"
#include "container/isobmff/fragments.h"
#include "container/isobmff/validate.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace ovt::container::isobmff {

class IsobmffReader final : public Reader {
 public:
  explicit IsobmffReader(const io::RandomAccessFile& file) : file_(file) {}

  // False when the file is not ISOBMFF at all (CNT-0006). Walks the top level (§8.2.4 rules 1-5).
  [[nodiscard]] bool open();

  [[nodiscard]] std::vector<uint8_t> tree() const override;
  [[nodiscard]] int track_count() const noexcept override { return static_cast<int>(tree_.tracks.size()); }
  // TrackInfo with the fragment part of sample_count (Σ trun.sample_count, §8.1.3, #768) once the file has `moof`s.
  [[nodiscard]] std::vector<uint8_t> track_info(int track_index) const override;
  // SampleTable FlatBuffer (§8.4.1: moov part, WI-1.218, then the fragment part, WI-1.219c) of `count` samples from
  // `first` (0 = all). The track's table is built once and kept; an unknown track yields an empty vector.
  [[nodiscard]] std::vector<uint8_t> sample_table(int track_index, uint32_t first, uint32_t count) const override;
  // EncryptionInfo FlatBuffer (§8.4.4, WI-1.221) with the records of `count` samples from `first` (0 = all).
  [[nodiscard]] std::vector<uint8_t> encryption(int track_index, uint64_t first, uint64_t count,
                                                jobs::Cancel& cancel) const override;
  // FragmentTimeline FlatBuffer (§8.4.3, WI-1.219) of one track, built once and kept; a cancelled build keeps nothing.
  [[nodiscard]] std::vector<uint8_t> fragments(int track_index, jobs::Cancel& cancel) const override;
  // HdrMetadata FlatBuffer (§8.4.6, WI-1.223): the box level plus the probe of the first sync samples of the track's
  // SampleTable (default HdrProbeOptions). An unknown track yields an empty vector.
  [[nodiscard]] std::vector<uint8_t> hdr_metadata(int track_index, jobs::Cancel& cancel) const override;
  // EditList FlatBuffer (§8.4.2, WI-1.220) of one track over its SampleTable (moov part plus the fragment part):
  // steps 1-4 of build_edit_list(). An unknown track yields an empty vector (#1304).
  [[nodiscard]] std::vector<uint8_t> edit_list(int track_index, jobs::Cancel& cancel) const override;
  // The `ItemInfo` index of the file's `meta` (WI-4.213), built on first use; a ContainerRoot buffer with an empty
  // `items` vector for a file without HEIF items.
  [[nodiscard]] std::vector<uint8_t> items() const override;
  // §8.2.4 rule 6: OVT_E_INVALID_ARG when `box_offset` is no box; OK and a no-op for a box that is complete.
  ovt_status expand(uint64_t box_offset) override;
  // Bumped by each expand() that decodes a deferred box; a no-op expand leaves it, and the tree, unchanged.
  [[nodiscard]] std::optional<uint64_t> tree_revision() const noexcept override { return revision_; }

  // The `mfra` located through `mfro` (§8.2.4 rule 4) and confirmed by the walk; nullopt otherwise.
  [[nodiscard]] std::optional<uint64_t> mfra_offset() const noexcept { return mfra_offset_; }
  // Runs the validation driver (§8.5, WI-1.224) over the tree as it is now and adds its findings to the boxes. A
  // `moof` still waiting for expand() is not validated. Returns the number of diagnostics added; the tree revision
  // moves when that is not zero. Idempotent.
  size_t validate(ValidationLevel level);
  // ovt_container_validate_ex (WI-1.224h): the rules of validate() at `level` over a copy of the tree; the tree itself
  // is not changed. Three passes (driver, brands, sample layout), each reported to `sink`.
  std::optional<std::vector<uint8_t>> rules_tree(ValidationLevel level, jobs::Cancel& cancel,
                                                 const jobs::Pool::ProgressSink& sink) override;
  // Number of boxes still waiting for expand().
  [[nodiscard]] size_t unexpanded() const noexcept { return deferred_.size(); }
  // The top-level boxes as they are now (expanded `moof`s included), in file order. For in-process consumers that
  // need the walked nodes rather than the serialised tree (the EditList builder, the fuzz target): valid until the
  // next expand() or validate().
  [[nodiscard]] const BoxNodes& top_level() const noexcept { return tree_.root; }

 private:
  void index(const BoxNodes& nodes);
  // The three rule passes of validate() over `root` (the reader's tree or a copy of it), each reported to `sink`.
  size_t apply_rules(BoxNodes& root, ValidationLevel level, jobs::Cancel& cancel,
                     const jobs::Pool::ProgressSink& sink) const;
  // The fragment build of trak `ordinal`, built on first use. The caller holds tables_mutex_. `moov_table` is the
  // track's moov SampleTable when the caller has it (else it is expanded here).
  [[nodiscard]] FragmentBuild& fragment_build(size_t ordinal, const fb::SampleTableT* moov_table,
                                              jobs::Cancel& cancel) const;
  // The cached SampleTable of the trak at `ordinal` (moov part, then the fragment part when the file has `moof`s),
  // built on first use; nullptr when there is no such trak. A cancelled build keeps nothing.
  [[nodiscard]] std::shared_ptr<const fb::SampleTableT> table(size_t ordinal, jobs::Cancel& cancel) const;

  const io::RandomAccessFile& file_;
  fb::ContainerTreeT tree_;
  std::vector<DeferredBox> deferred_;
  std::unordered_set<uint64_t> offsets_;  // file offset of every box in the tree
  std::optional<uint64_t> mfra_offset_;
  uint64_t revision_ = 0;
  mutable std::mutex items_mutex_;
  mutable std::optional<std::vector<uint8_t>> items_;  // serialised ContainerRoot.items, built once
  mutable std::mutex tables_mutex_;
  mutable std::map<size_t, std::shared_ptr<const fb::SampleTableT>> tables_;  // by trak ordinal
  // By trak ordinal. `samples` is moved into tables_ once the track's SampleTable is built; the timeline stays.
  mutable std::map<size_t, std::unique_ptr<FragmentBuild>> fragments_;
  bool has_moof_ = false;  // a top-level `moof` exists
};

// nullptr with *why = OVT_E_CORRUPT when the first bytes are not a box header (CNT-0006). Throws io::IoError on an I/O
// failure. `file` must outlive the reader.
[[nodiscard]] std::unique_ptr<Reader> make_reader(const io::RandomAccessFile& file, ovt_status* why);

}  // namespace ovt::container::isobmff

#endif  // OVT_CONTAINER_ISOBMFF_LAZY_H
