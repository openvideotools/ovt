// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// An in-memory Matroska file for the demux tests (WI-4.203): one 8 kHz mono 16-bit PCM track whose Cluster holds a
// SimpleBlock, a BlockGroup (Block + BlockDuration), a SimpleBlock with Xiph lacing (3 frames), and a BlockGroup whose
// Block is Xiph-laced (3 frames). Records where each block's payload starts (the position libavformat reports as
// `pkt->pos`) and where each frame starts. No corpus and no tool needed.

#ifndef OVT_TESTS_DEMUX_MKV_FIXTURE_H
#define OVT_TESTS_DEMUX_MKV_FIXTURE_H

#include <bit>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <vector>

namespace ovt::test::demux_fixture {

struct Mkv {
  std::vector<uint8_t> bytes;
  std::vector<uint64_t> block_pos;     // per block: offset of its payload (the track number vint)
  std::vector<uint64_t> frame_offset;  // per frame, in file order
  std::vector<uint32_t> frame_size;    // per frame
  std::vector<uint64_t> frame_block;   // per frame: index into block_pos
};

// A ContentEncoding with a ContentCompression on the track (WI-4.215b): ContentCompAlgo, ContentEncodingScope and the
// ContentCompSettings bytes.
struct Compression {
  uint64_t algo = 3;
  uint64_t scope = 1;
  std::vector<uint8_t> settings;
};

namespace mkv_detail {

using Bytes = std::vector<uint8_t>;

inline void id(Bytes& b, uint32_t v) {
  bool started = false;
  for (int shift = 24; shift >= 0; shift -= 8) {
    const auto byte = static_cast<uint8_t>(v >> static_cast<unsigned>(shift));
    if (byte != 0 || started || shift == 0) {
      b.push_back(byte);
      started = true;
    }
  }
}
// An element with an 8-byte size field (0x01 followed by 7 size bytes).
inline Bytes element(uint32_t element_id, const Bytes& payload) {
  Bytes b;
  id(b, element_id);
  b.push_back(0x01);
  for (int shift = 48; shift >= 0; shift -= 8) {
    b.push_back(static_cast<uint8_t>(payload.size() >> static_cast<unsigned>(shift)));
  }
  b.insert(b.end(), payload.begin(), payload.end());
  return b;
}
inline Bytes uint_el(uint32_t element_id, uint64_t v) {
  Bytes p;
  for (int shift = 56; shift >= 0; shift -= 8) {
    p.push_back(static_cast<uint8_t>(v >> static_cast<unsigned>(shift)));
  }
  return element(element_id, p);
}
inline Bytes text_el(uint32_t element_id, std::string_view s) {
  return element(element_id, Bytes(s.begin(), s.end()));
}
inline Bytes float64_el(uint32_t element_id, double d) {
  const auto bits = std::bit_cast<uint64_t>(d);
  Bytes p;
  for (int shift = 56; shift >= 0; shift -= 8) {
    p.push_back(static_cast<uint8_t>(bits >> static_cast<unsigned>(shift)));
  }
  return element(element_id, p);
}
inline void append(Bytes& out, const Bytes& more) {
  out.insert(out.end(), more.begin(), more.end());
}
inline Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& p : parts) {
    append(out, p);
  }
  return out;
}

}  // namespace mkv_detail

inline Mkv make_mkv(const std::optional<Compression>& compression = std::nullopt) {
  using namespace mkv_detail;  // NOLINT(google-build-using-namespace)
  Mkv m;
  const Bytes header = element(0x1A45DFA3, cat({text_el(0x4282, "matroska"), uint_el(0x4287, 4), uint_el(0x4285, 2)}));
  const Bytes info = element(0x1549A966, uint_el(0x2AD7B1, 1'000'000));
  const Bytes audio = element(0xE1, cat({float64_el(0xB5, 8000.0), uint_el(0x9F, 1), uint_el(0x6264, 16)}));
  Bytes encodings;
  if (compression) {
    Bytes comp = uint_el(0x4254, compression->algo);
    if (!compression->settings.empty()) {
      append(comp, element(0x4255, compression->settings));
    }
    encodings = element(
        0x6D80, element(0x6240, cat({uint_el(0x5032, compression->scope), uint_el(0x5033, 0), element(0x5034, comp)})));
  }
  const Bytes tracks = element(0x1654AE6B, element(0xAE, cat({uint_el(0xD7, 1), uint_el(0x73C5, 1), uint_el(0x83, 2),
                                                              text_el(0x86, "A_PCM/INT/LIT"), audio, encodings})));

  // Blocks: {flags, frame sizes (2 = a single 1-sample frame), in a BlockGroup?, rel timestamp}.
  struct Spec {
    uint8_t flags;
    std::vector<uint32_t> sizes;
    bool group;
    int16_t rel;
  };
  const std::vector<Spec> specs = {
      {0x80, {4}, false, 0},         // SimpleBlock, one frame
      {0x00, {6}, true, 10},         // BlockGroup, one frame
      {0x82, {4, 6, 8}, false, 20},  // SimpleBlock, Xiph lacing, 3 frames
      {0x02, {8, 6, 4}, true, 30},   // BlockGroup, Xiph lacing, 3 frames
  };

  const Bytes timestamp = uint_el(0xE7, 0);
  const uint64_t cluster_header_len = 4 + 8;  // id 0x1F43B675 + 8-byte size
  // Layout the Cluster payload: Timestamp, then the blocks. Offsets are absolute, so build the prefix first.
  const uint64_t segment_header_len = 4 + 8;
  const uint64_t cluster_payload_start =
      header.size() + segment_header_len + info.size() + tracks.size() + cluster_header_len;

  Bytes cluster_payload = timestamp;
  for (const Spec& s : specs) {
    Bytes payload;  // the block payload: track vint, timestamp, flags, lace header, frames
    payload.push_back(0x81);
    payload.push_back(static_cast<uint8_t>(static_cast<uint16_t>(s.rel) >> 8U));
    payload.push_back(static_cast<uint8_t>(s.rel));
    payload.push_back(s.flags);
    const bool laced = (s.flags & 0x06U) != 0;
    if (laced) {
      payload.push_back(static_cast<uint8_t>(s.sizes.size() - 1));  // number of frames - 1
      for (size_t i = 0; i + 1 < s.sizes.size(); ++i) {
        payload.push_back(static_cast<uint8_t>(s.sizes[i]));  // Xiph size: < 255, one byte
      }
    }
    const size_t frames_at = payload.size();
    for (const uint32_t sz : s.sizes) {
      for (uint32_t i = 0; i < sz; ++i) {
        payload.push_back(static_cast<uint8_t>(0x10 * (m.block_pos.size() + 1) + i));
      }
    }
    // Absolute offset of this block's payload: every element here has a 1-byte id and an 8-byte size (9 bytes of
    // header); a BlockGroup's Block is its first child.
    const Bytes block_el = s.group ? element(0xA1, payload) : element(0xA3, payload);
    const Bytes outer = s.group ? element(0xA0, cat({block_el, uint_el(0x9B, 10)})) : block_el;
    const uint64_t element_at = cluster_payload_start + cluster_payload.size();
    const uint64_t payload_at = element_at + (s.group ? 9 : 0) + 9;
    m.block_pos.push_back(payload_at);
    uint64_t at = payload_at + frames_at;
    for (const uint32_t sz : s.sizes) {
      m.frame_offset.push_back(at);
      m.frame_size.push_back(sz);
      m.frame_block.push_back(m.block_pos.size() - 1);
      at += sz;
    }
    append(cluster_payload, outer);
  }
  const Bytes cluster = element(0x1F43B675, cluster_payload);
  const Bytes segment = element(0x18538067, cat({info, tracks, cluster}));
  m.bytes = cat({header, segment});
  return m;
}

}  // namespace ovt::test::demux_fixture

#endif  // OVT_TESTS_DEMUX_MKV_FIXTURE_H
