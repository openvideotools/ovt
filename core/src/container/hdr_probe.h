// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The container-independent part of the chapter 08 §8.4.6 sync-sample probe (WI-4.217, #1312): the bounded loop over
// the sync samples of a track, the units of a codec configuration record and a collector for what color/bitstream_probe
// finds. The ISOBMFF, Matroska and MPEG-TS front ends supply the sample bytes and what they know about the codec;
// the SPS VUI, SEI and OBU parsers are those of color/bitstream_probe. Internal to libovt-core.

#ifndef OVT_CONTAINER_HDR_PROBE_H
#define OVT_CONTAINER_HDR_PROBE_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "color/bitstream_probe.hpp"
#include "demux/unit_split.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace ovt::container {

// §8.4.6. `max_bytes` bounds the sample bytes the bitstream probe reads: the probe stops before the sync sample that
// would take the total over it. `allow_slow_scan` lifts that bound (`max_sync_samples` still applies).
// SPEC-ASSUMPTION(#790): §8.4.6 declares allow_slow_scan without saying what it does.
struct HdrProbeOptions {
  uint32_t max_sync_samples = 8;
  uint32_t max_bytes = 16U << 20U;
  bool allow_slow_scan = false;
};

// What a front end knows about the stream it hands to probe_sync_samples().
struct ProbeStream {
  color::bitstream::Codec codec = color::bitstream::Codec::H265;
  demux::Framing framing = demux::Framing::LengthPrefixed;
  uint8_t nal_length_size = 4;  // LengthPrefixed only
  bool nal28_is_rpu = false;    // H.264 NAL 28 is the Dolby Vision RPU (dvav / dva1 sample entries)
};

// Fills `out` with the bytes of sample `index` (the front end reads them from wherever its container keeps them).
// `size` is the size the sample table gives; the reader may return fewer bytes (a truncated file).
using SampleReader = std::function<void(uint64_t index, uint64_t size, std::vector<uint8_t>& out)>;

// Probes the sync samples of `samples` (decode order; only count, size and is_sync are used, an empty is_sync means
// every sample is sync): up to options.max_sync_samples of them, stopping before the one that would take the bytes
// read over options.max_bytes. Each unit goes to color::bitstream::probe_unit() with the sample index as its position.
// A malformed unit ends its own probe. Throws ovt::Cancelled when `cancel` is requested between samples and whatever
// `read` throws. Returns the number of samples probed.
uint32_t probe_sync_samples(const fb::SampleTableT& samples, const ProbeStream& stream, const HdrProbeOptions& options,
                            const jobs::Cancel& cancel, const SampleReader& read, color::bitstream::Sink& sink);

// The units of an avcC / hvcC / av1C configuration record (the bytes of the record, also Matroska CodecPrivate): its
// NAL length size and its parameter-set NAL units (AV1: the configOBUs). Never throws; a truncated record gives the
// units before the cut.
struct ConfigUnits {
  uint8_t nal_length_size = 4;
  std::vector<std::vector<uint8_t>> units;
};
[[nodiscard]] ConfigUnits config_units(color::bitstream::Codec codec, std::span<const uint8_t> record);

// Collects what probe_unit() reports: the first of each source, the SEI statics, the HDR10+ and Dolby findings and the
// first parameter set's colour.
class FindingsSink final : public color::bitstream::Sink {
 public:
  struct Signal {
    std::string source;
    color::bitstream::UnitPos at;
    std::string summary;
  };

  [[nodiscard]] bool wants_colour() const override { return !colour_.has_value(); }
  void colour(color::bitstream::StreamColour s, color::bitstream::UnitPos at) override;
  void mdcv(std::string_view source, color::bitstream::UnitPos at, const color::bitstream::Mdcv& m) override;
  void cll(std::string_view source, color::bitstream::UnitPos at, const color::bitstream::Cll& c) override;
  void hdr10plus(std::string_view source, color::bitstream::UnitPos at, uint8_t application_version,
                 uint8_t num_windows, std::string summary) override;
  void dolby_rpu(std::string_view source, color::bitstream::UnitPos at, std::string summary) override;
  void dolby_el(std::string_view source, color::bitstream::UnitPos at, std::string summary) override;
  void note(std::string_view source, color::bitstream::UnitPos at, std::string summary) override;

  [[nodiscard]] const std::optional<color::bitstream::StreamColour>& stream_colour() const { return colour_; }
  [[nodiscard]] const std::optional<color::bitstream::Mdcv>& sei_mdcv() const { return mdcv_; }
  [[nodiscard]] const std::optional<color::bitstream::Cll>& sei_cll() const { return cll_; }
  [[nodiscard]] bool has_hdr10plus() const { return hdr10plus_; }
  [[nodiscard]] bool has_rpu() const { return rpu_; }
  [[nodiscard]] bool has_el() const { return el_; }
  [[nodiscard]] const std::vector<Signal>& signals() const { return signals_; }

  // Adds the HdrSignal rows to `out` (a row of the same source that says "absent" is replaced in place) and the HDR10+
  // application fields. Rows carry box_offset -1.
  void add_signals_to(fb::HdrMetadataT& out) const;

 private:
  bool first(std::string_view source, color::bitstream::UnitPos at, std::string summary);

  std::vector<Signal> signals_;
  std::optional<color::bitstream::StreamColour> colour_;
  std::optional<color::bitstream::Mdcv> mdcv_;
  std::optional<color::bitstream::Cll> cll_;
  bool hdr10plus_ = false;
  bool rpu_ = false;
  bool el_ = false;
  uint8_t hdr10plus_version_ = 0;
  uint8_t hdr10plus_windows_ = 0;
};

}  // namespace ovt::container

#endif  // OVT_CONTAINER_HDR_PROBE_H
