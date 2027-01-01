// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The MPEG-TS front end of the §8.4.6 sync-sample probe (chapter 08, WI-4.217, #1312). A transport stream has no
// configuration record: the parameter sets, SEI messages and Dolby Vision RPUs are all in-band, in the Annex B NAL
// units of the PES payloads. Not exposed through Reader::hdr_metadata (#2127): WI-1.240a/b/c and §8.4.6 say that
// MPEG-TS has no HdrMetadata and the Bitstream rows of ovt_stream_color serve it. One PES is one sample; a PES whose
// first packet has random_access_indicator set is a sync sample. Internal to libovt-core.

#ifndef OVT_CONTAINER_MPEGTS_HDR_PROBE_TS_HPP
#define OVT_CONTAINER_MPEGTS_HDR_PROBE_TS_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "container/mpegts/pes.hpp"
#include "container/mpegts/ts_packets.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"

namespace ovt::container::mpegts {

// The PMT DOVI_video_stream_descriptor (WI-4.217b): the Dolby Vision configuration of a transport stream PID.
struct DoviDescriptor {
  uint8_t version_major = 0;
  uint8_t version_minor = 0;
  uint8_t profile = 0;
  uint8_t level = 0;
  bool rpu_present = false;
  bool el_present = false;
  bool bl_present = false;
  uint8_t bl_signal_compatibility_id = 0;  // 0 when no byte carries it
  uint16_t dependency_pid = 0;             // only when bl_present is false and the descriptor carries it
  bool has_dependency_pid = false;
};
inline constexpr uint8_t kDoviDescriptorTag = 0xB0;

// Decodes the body of a DOVI_video_stream_descriptor; nullopt when it is shorter than 4 bytes. Never reads outside
// `body`.
// SPEC-ASSUMPTION(#2162): the layout and the tag are not in chapter 8.
[[nodiscard]] std::optional<DoviDescriptor> decode_dovi_descriptor(std::span<const uint8_t> body) noexcept;

// The OBUs of an AV1 PES payload in transport stream form (start codes, emulation prevention) as Section 5
// low-overhead OBUs with size fields. Never reads outside `payload`. SPEC-ASSUMPTION(#2162).
[[nodiscard]] std::vector<uint8_t> av1_obus_from_ts(std::span<const uint8_t> payload);

// HdrMetadata FlatBuffer of PES stream `track_index` of `f` (WI-4.217, WI-4.217b); empty for a stream that is not AVC
// or HEVC video, or AV1 (stream_type 0x06 with an `AV01` registration descriptor). Bounded by HdrProbeOptions (8 sync
// samples, 16 MiB). Throws ovt::Cancelled when `cancel` is requested and io::IoError on an I/O failure.
[[nodiscard]] std::vector<uint8_t> build_hdr_metadata(const io::RandomAccessFile& file, const File& f,
                                                      size_t track_index, const jobs::Cancel& cancel);

}  // namespace ovt::container::mpegts

#endif  // OVT_CONTAINER_MPEGTS_HDR_PROBE_TS_HPP
