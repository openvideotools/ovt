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
#include <vector>

#include "container/mpegts/pes.hpp"
#include "container/mpegts/ts_packets.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"

namespace ovt::container::mpegts {

// HdrMetadata FlatBuffer of PES stream `track_index` of `f` (WI-4.217); empty for a stream that is not AVC or HEVC
// video. Bounded by HdrProbeOptions (8 sync samples, 16 MiB). Throws ovt::Cancelled when `cancel` is requested and
// io::IoError on an I/O failure.
[[nodiscard]] std::vector<uint8_t> build_hdr_metadata(const io::RandomAccessFile& file, const File& f,
                                                      size_t track_index, const jobs::Cancel& cancel);

}  // namespace ovt::container::mpegts

#endif  // OVT_CONTAINER_MPEGTS_HDR_PROBE_TS_HPP
