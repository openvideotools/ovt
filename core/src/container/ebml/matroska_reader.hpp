// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Matroska/WebM container reader (chapter 08 §8.6.7, WI-4.202e): the `ovt::container::Reader` of format `ebml`,
// built from the EBML walk (WI-4.201) and the Matroska model (WI-4.202a to c). It serves the container tree with lazy
// Clusters (`ovt_container_expand`), TrackInfo, HdrMetadata, EncryptionInfo and the SampleTable. Internal header (not
// installed).

#ifndef OVT_CONTAINER_EBML_MATROSKA_READER_HPP
#define OVT_CONTAINER_EBML_MATROSKA_READER_HPP

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

#include "container/container.hpp"
#include "container/ebml/ebml_walk.hpp"
#include "container/ebml/matroska_model.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"

namespace ovt::container::ebml {

class MatroskaReader final : public Reader {
 public:
  explicit MatroskaReader(const io::RandomAccessFile& file) : file_(file) {}

  // False when the file does not start with an EBML header element (CNT-EBML-0001 at offset 0 and no EBML element).
  [[nodiscard]] bool open();

  [[nodiscard]] std::vector<uint8_t> tree() const override;
  [[nodiscard]] int track_count() const noexcept override { return static_cast<int>(model_.tracks.size()); }
  // TrackInfo; `sample_count` is the track's SampleTable count once sample_table() has built it, else 0 (no scan here).
  [[nodiscard]] std::vector<uint8_t> track_info(int track_index) const override;
  // SampleTable FlatBuffer of `count` samples from `first` (0 = all); an unknown track yields an empty vector.
  // The table's count, building the table on first use (the §12.3.7 slice rule needs it before sample_table()
  // has run, e.g. from ovt_container_encryption; #1671).
  [[nodiscard]] std::optional<uint64_t> sample_count(int track_index) const override;
  [[nodiscard]] std::vector<uint8_t> sample_table(int track_index, uint32_t first, uint32_t count) const override;
  [[nodiscard]] std::vector<uint64_t> sample_positions(int track_index) const override;
  // The frame's stored bytes with the ContentCompSettings of header stripping (ContentCompAlgo 3) put in front, as
  // libavformat does; nullopt for another ContentCompAlgo (zlib, bzlib, lzo) and for an unknown track or sample.
  [[nodiscard]] std::optional<SampleRead> read_sample(int track_index, uint64_t sample_index,
                                                      std::vector<uint8_t>& bytes) const override;
  // HdrMetadata FlatBuffer of a video track (the model built at open); empty for other tracks.
  [[nodiscard]] std::vector<uint8_t> hdr_metadata(int track_index, jobs::Cancel& cancel) const override;
  // EncryptionInfo FlatBuffer of a track with ContentEncryption; empty otherwise. Matroska keeps no per-sample records
  // in the container, so `first` and `count` select nothing.
  [[nodiscard]] std::vector<uint8_t> encryption(int track_index, uint64_t first, uint64_t count,
                                                jobs::Cancel& cancel) const override;
  // Reads the children of the Cluster at `box_offset`. OVT_E_INVALID_ARG when no element of the tree starts there; OK
  // and a no-op for any other element, or a Cluster that is already read.
  ovt_status expand(uint64_t box_offset) override;
  [[nodiscard]] std::optional<uint64_t> tree_revision() const noexcept override { return revision_; }

 private:
  void index(const BoxNodes& nodes);
  [[nodiscard]] std::shared_ptr<const fb::SampleTableT> table(size_t ordinal, jobs::Cancel& cancel) const;

  const io::RandomAccessFile& file_;
  WalkResult walk_;
  MatroskaModel model_;
  std::set<uint64_t> offsets_;   // file offset of every element in the tree
  std::set<uint64_t> expanded_;  // Clusters already read
  uint64_t revision_ = 0;
  mutable std::mutex tables_mutex_;
  mutable std::map<size_t, std::shared_ptr<const fb::SampleTableT>> tables_;
  mutable std::map<size_t, std::vector<uint64_t>> positions_;  // block payload start per sample, as tables_
};

// nullptr (and *why = OVT_E_CORRUPT) when `file` is not Matroska/WebM.
[[nodiscard]] std::unique_ptr<Reader> make_reader(const io::RandomAccessFile& file, ovt_status* why);

}  // namespace ovt::container::ebml

#endif  // OVT_CONTAINER_EBML_MATROSKA_READER_HPP
