// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// In-memory ISOBMFF builders shared by the demux tests (demuxer_test.cpp, match_tracks_test.cpp): byte writers and a
// minimal MP4 with known sample offsets. No corpus and no FFmpeg tool needed.

#ifndef OVT_TESTS_DEMUX_MP4_FIXTURE_H
#define OVT_TESTS_DEMUX_MP4_FIXTURE_H

#include <cstdint>
#include <initializer_list>
#include <set>
#include <string_view>
#include <vector>

namespace ovt::test::demux_fixture {

using Bytes = std::vector<uint8_t>;

inline void put(Bytes& b, std::string_view s) {
  b.insert(b.end(), s.begin(), s.end());
}
inline void put8(Bytes& b, uint32_t v) {
  b.push_back(static_cast<uint8_t>(v));
}
inline void put16(Bytes& b, uint32_t v) {
  put8(b, v >> 8U);
  put8(b, v);
}
inline void put32(Bytes& b, uint32_t v) {
  put16(b, v >> 16U);
  put16(b, v);
}
inline void put32s(Bytes& b, std::initializer_list<uint32_t> vs) {
  for (const uint32_t v : vs) {
    put32(b, v);
  }
}
inline void put16le(Bytes& b, uint32_t v) {
  put8(b, v);
  put8(b, v >> 8U);
}
inline void put32le(Bytes& b, uint32_t v) {
  put16le(b, v);
  put16le(b, v >> 16U);
}
inline void zeros(Bytes& b, size_t n) {
  b.insert(b.end(), n, 0);
}

inline Bytes box(std::string_view type, const Bytes& payload) {
  Bytes b;
  put32(b, static_cast<uint32_t>(payload.size() + 8));
  put(b, type);
  b.insert(b.end(), payload.begin(), payload.end());
  return b;
}
inline Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const auto& p : parts) {
    out.insert(out.end(), p.begin(), p.end());
  }
  return out;
}

// A minimal ISOBMFF file: ftyp, mdat (all samples in one chunk), moov with one avc1 track (track_ID 7, avcC with
// lengthSizeMinusOne = 3). Samples are 4-byte length-prefixed pseudo NAL units; sync samples are 1 and 6 (1-based).
struct Mp4 {
  Bytes bytes;
  Bytes avcc;
  std::vector<uint64_t> offsets;
  std::vector<uint32_t> sizes;
  std::set<size_t> sync;  // 0-based
  static constexpr uint32_t kTrackId = 7;
  static constexpr uint32_t kTimescale = 25;
};
inline Mp4 make_mp4(int samples = 10) {
  Mp4 m;
  const Bytes ftyp = [] {
    Bytes p;
    put(p, "isom");
    put32(p, 0x200);
    put(p, "isomavc1");
    return box("ftyp", p);
  }();
  Bytes mdat_payload;
  const uint64_t first = ftyp.size() + 8;
  for (int i = 0; i < samples; ++i) {
    const auto nal = static_cast<uint32_t>(5 + i);
    m.offsets.push_back(first + mdat_payload.size());
    m.sizes.push_back(nal + 4);
    put32(mdat_payload, nal);
    put8(mdat_payload, i % 5 == 0 ? 0x65 : 0x41);  // IDR / non-IDR slice NAL header
    mdat_payload.insert(mdat_payload.end(), nal - 1, static_cast<uint8_t>(0x80 + i));
    if (i % 5 == 0) {
      m.sync.insert(static_cast<size_t>(i));
    }
  }
  const auto n = static_cast<uint32_t>(samples);

  Bytes mvhd;
  put32s(mvhd, {0, 0, 0, Mp4::kTimescale, n, 0x00010000});
  put16(mvhd, 0x0100);
  zeros(mvhd, 10);
  for (const uint32_t v : {0x00010000U, 0U, 0U, 0U, 0x00010000U, 0U, 0U, 0U, 0x40000000U}) {
    put32(mvhd, v);
  }
  zeros(mvhd, 24);
  put32(mvhd, Mp4::kTrackId + 1);

  Bytes tkhd;
  put32s(tkhd, {0x00000003, 0, 0, Mp4::kTrackId, 0, n});
  zeros(tkhd, 16);  // reserved, layer, alternate_group, volume, reserved
  for (const uint32_t v : {0x00010000U, 0U, 0U, 0U, 0x00010000U, 0U, 0U, 0U, 0x40000000U}) {
    put32(tkhd, v);
  }
  put32s(tkhd, {16U << 16U, 16U << 16U});

  Bytes mdhd;
  put32s(mdhd, {0, 0, 0, Mp4::kTimescale, n});
  put16(mdhd, 0x55C4);  // "und"
  put16(mdhd, 0);

  Bytes hdlr;
  put32s(hdlr, {0, 0});
  put(hdlr, "vide");
  zeros(hdlr, 12);
  put8(hdlr, 0);

  Bytes vmhd;
  put32(vmhd, 1);
  zeros(vmhd, 8);
  Bytes url;
  put32(url, 1);
  Bytes dref;
  put32s(dref, {0, 1});
  dref = cat({dref, box("url ", url)});

  // avcC: version 1, profile 66, compat 0, level 30, lengthSizeMinusOne 3, one SPS, one PPS (pseudo bytes).
  put(m.avcc, std::string_view("\x01\x42\x00\x1e\xff\xe1\x00\x04\x67\x42\x00\x1e\x01\x00\x02\x68\xce", 17));

  Bytes avc1;
  zeros(avc1, 6);
  put16(avc1, 1);
  zeros(avc1, 16);
  put32(avc1, 0x00100010);  // width 16, height 16
  put32s(avc1, {0x00480000, 0x00480000, 0});
  put16(avc1, 1);
  zeros(avc1, 32);
  put16(avc1, 0x0018);
  put16(avc1, 0xFFFF);
  avc1 = cat({avc1, box("avcC", m.avcc)});
  Bytes stsd;
  put32s(stsd, {0, 1});
  stsd = cat({stsd, box("avc1", avc1)});

  Bytes stts;
  put32s(stts, {0, 1, n, 1});
  Bytes stss;
  put32s(stss, {0, static_cast<uint32_t>(m.sync.size())});
  for (const size_t s : m.sync) {
    put32(stss, static_cast<uint32_t>(s + 1));
  }
  Bytes stsc;
  put32s(stsc, {0, 1, 1, n, 1});
  Bytes stsz;
  put32s(stsz, {0, 0, n});
  for (const uint32_t s : m.sizes) {
    put32(stsz, s);
  }
  Bytes stco;
  put32s(stco, {0, 1, static_cast<uint32_t>(first)});

  const Bytes stbl = box("stbl", cat({box("stsd", stsd), box("stts", stts), box("stss", stss), box("stsc", stsc),
                                      box("stsz", stsz), box("stco", stco)}));
  const Bytes minf = box("minf", cat({box("vmhd", vmhd), box("dinf", box("dref", dref)), stbl}));
  const Bytes mdia = box("mdia", cat({box("mdhd", mdhd), box("hdlr", hdlr), minf}));
  const Bytes moov = box("moov", cat({box("mvhd", mvhd), box("trak", cat({box("tkhd", tkhd), mdia}))}));
  m.bytes = cat({ftyp, box("mdat", mdat_payload), moov});
  return m;
}

}  // namespace ovt::test::demux_fixture

#endif  // OVT_TESTS_DEMUX_MP4_FIXTURE_H
