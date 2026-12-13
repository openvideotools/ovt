// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.171 (part a): the ovt_playback_decoder_v1 table of ovt-plugin-ffmpeg (chapter 07 §7.6.3), driven as the host's
// decode module drives it: packets in, frames in output order out, pts and the packet ordinal (opaque) carried
// through, frames outliving the decoder. Acceptance test 1 (software path, per-frame MD5 equal to `ffmpeg -f
// framemd5`) runs on the fast JVT H.264 and JCT-VC H.265 streams against the in-tree oracle
// ovt_plugin_ffmpeg_framemd5; the packets are the access units of libavcodec's parser, as the oracle's are.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/md5.h>
#include <libavutil/opt.h>
#include <unistd.h>
}

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ovt/abi/playback_decoder_v1.h"
#include "plugin_test_util.inc"
#include "test_support/corpus.h"

namespace {

using ovt_ffmpeg_test::pcm_idr;
using ovt_ffmpeg_test::pcm_plane;
using ovt_ffmpeg_test::pcm_pps;
using ovt_ffmpeg_test::pcm_sps;
using ovt_ffmpeg_test::read_file;

constexpr uint8_t kH264 = 1;  // ovt.fb.Codec
constexpr uint8_t kH265 = 2;
constexpr int64_t kNone = std::numeric_limits<int64_t>::min();

const ovt_PlaybackDecoderApi& playback_api() {
  const ovt::analysis::LoadedPlugin& p = ovt_ffmpeg_test::plugin();
  REQUIRE(p.playback != nullptr);
  return *p.playback;
}

ovt_PlaybackOpen open_params(uint8_t codec, uint8_t prefer_hw = OVT_PLAYBACK_SOFTWARE) {
  ovt_PlaybackOpen o{};
  o.struct_size = sizeof(ovt_PlaybackOpen);
  o.codec = codec;
  o.prefer_hw = prefer_hw;
  o.hw_mask = OVT_PLAYBACK_HW_ALL;
  o.timebase_num = 1;
  o.timebase_den = 25;
  o.threads = 1;
  return o;
}

// One decoder, closed at scope exit; the log lines the decoder emitted.
struct Decoder {
  explicit Decoder(const ovt_PlaybackDecoderApi& a, ovt_PlaybackOpen o) : api(a) {
    o.log = &Decoder::log_cb;
    o.log_user = this;
    status = api.open(&o, &dec);
  }
  ~Decoder() { close(); }
  void close() {
    if (dec != nullptr) {
      api.close(dec);
      dec = nullptr;
    }
  }
  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;
  Decoder(Decoder&&) = delete;
  Decoder& operator=(Decoder&&) = delete;
  static void log_cb(int level, const char* msg, void* user) {
    static_cast<Decoder*>(user)->lines.emplace_back(level, msg);
  }
  const ovt_PlaybackDecoderApi& api;
  ovt_PlaybackDecoder* dec = nullptr;
  ovt_status status = OVT_E_INTERNAL;
  std::vector<std::pair<int, std::string>> lines;
};

// A frame handed out by next(), with its samples copied (so that `ref` can be released at any time) and the raw ref.
struct Frame {
  ovt_PlaybackFrame f{};
  std::array<std::vector<uint8_t>, 3> planes;  // tightly packed rows
  std::string cropped_md5;                     // MD5 of the cropped Y, U, V planes packed back to back (framemd5)
};

std::vector<uint8_t> pack_plane(const ovt_PlaybackFrame& f, int plane, uint32_t x0, uint32_t y0, uint32_t w,
                                uint32_t h) {
  std::vector<uint8_t> out;
  const size_t row = static_cast<size_t>(w) * f.sample_bytes;
  out.reserve(row * h);
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t* src = f.data[plane] + (static_cast<size_t>(y0 + y) * f.stride[plane]) +  // NOLINT(*-arithmetic)
                         (static_cast<size_t>(x0) * f.sample_bytes);
    out.insert(out.end(), src, src + row);  // NOLINT(*-pointer-arithmetic)
  }
  return out;
}

Frame take(const ovt_PlaybackFrame& f) {
  Frame out;
  out.f = f;
  REQUIRE(f.semi_planar == 0);  // the software path never produces NV12
  const uint32_t sub_x = (f.chroma_format == 1 || f.chroma_format == 2) ? 2U : 1U;
  const uint32_t sub_y = f.chroma_format == 1 ? 2U : 1U;
  const uint32_t cw = f.width - f.crop_left - f.crop_right;
  const uint32_t ch = f.height - f.crop_top - f.crop_bottom;
  std::vector<uint8_t> hashed;
  for (int p = 0; p < (f.chroma_format == 0 ? 1 : 3); ++p) {
    const uint32_t sx = p == 0 ? 1U : sub_x;
    const uint32_t sy = p == 0 ? 1U : sub_y;
    out.planes.at(static_cast<size_t>(p)) = pack_plane(f, p, 0, 0, (f.width + sx - 1) / sx, (f.height + sy - 1) / sy);
    const std::vector<uint8_t> cropped =
        pack_plane(f, p, f.crop_left / sx, f.crop_top / sy, (cw + sx - 1) / sx, (ch + sy - 1) / sy);
    hashed.insert(hashed.end(), cropped.begin(), cropped.end());
  }
  std::array<uint8_t, 16> md5{};
  av_md5_sum(md5.data(), hashed.data(), hashed.size());
  constexpr std::array<char, 17> kHex = {"0123456789abcdef"};
  for (const uint8_t b : md5) {
    out.cropped_md5.push_back(kHex.at(b >> 4U));
    out.cropped_md5.push_back(kHex.at(b & 15U));
  }
  return out;
}

// Pulls every ready frame into *out, releasing the refs unless keep_refs.
void drain(Decoder& d, std::vector<Frame>* out, bool keep_refs = false) {
  for (;;) {
    ovt_PlaybackFrame f{};
    f.struct_size = sizeof(ovt_PlaybackFrame);
    REQUIRE(d.api.next(d.dec, &f) == OVT_OK);
    if (f.ref == nullptr) {
      return;
    }
    out->push_back(take(f));
    if (!keep_refs) {
      d.api.frame_release(f.ref);
      out->back().f.ref = nullptr;
    }
  }
}

// The Annex B stream as one packet per access unit (libavcodec's parser, the oracle's packetisation).
std::vector<std::vector<uint8_t>> access_units(const std::vector<uint8_t>& bytes, AVCodecID codec) {
  std::vector<std::vector<uint8_t>> out;
  AVCodecParserContext* parser = av_parser_init(codec);
  const AVCodec* c = avcodec_find_decoder(codec);
  AVCodecContext* ctx = avcodec_alloc_context3(c);
  REQUIRE((parser != nullptr && ctx != nullptr));
  std::vector<uint8_t> padded = bytes;
  padded.resize(bytes.size() + AV_INPUT_BUFFER_PADDING_SIZE, 0);
  size_t pos = 0;
  bool eof = false;
  while (!eof) {
    uint8_t* data = nullptr;
    int size = 0;
    const size_t remaining = bytes.size() - pos;
    eof = remaining == 0;
    pos += static_cast<size_t>(av_parser_parse2(parser, ctx, &data, &size, eof ? nullptr : &padded.at(pos),
                                                static_cast<int>(remaining), AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0));
    if (size > 0) {
      out.emplace_back(data, data + size);  // NOLINT(*-pointer-arithmetic)
    }
  }
  avcodec_free_context(&ctx);
  av_parser_close(parser);
  return out;
}

// `ovt_plugin_ffmpeg_framemd5 <file> <codec>`: "<access unit index> <md5>" per output frame, in output order.
std::vector<std::pair<int, std::string>> framemd5_oracle(const std::filesystem::path& file, const char* codec) {
  const std::string cmd = std::string("\"") + OVT_FFMPEG_FRAMEMD5 + "\" \"" + file.string() + "\" " + codec;
  FILE* p = popen(cmd.c_str(), "r");  // NOLINT(cert-env33-c): the oracle executable of this build
  REQUIRE(p != nullptr);
  std::string text;
  std::array<char, 4096> buf{};
  size_t n = 0;
  while ((n = std::fread(buf.data(), 1, buf.size(), p)) > 0) {
    text.append(buf.data(), n);
  }
  REQUIRE(pclose(p) == 0);
  std::vector<std::pair<int, std::string>> out;
  std::istringstream lines(text);
  int index = 0;
  std::string md5;
  while (lines >> index >> md5) {
    out.emplace_back(index, md5);
  }
  return out;
}

// Acceptance test 1 for one Annex B corpus stream: every output frame's cropped MD5 and originating access unit equal
// the oracle's, in output order.
void md5_vs_framemd5(const std::string& id, uint8_t codec, int threads) {
  const std::filesystem::path path = ovt::test::corpus_or_skip(id);
  const bool h265 = codec == kH265;
  const std::vector<std::pair<int, std::string>> want = framemd5_oracle(path, h265 ? "hevc" : "h264");
  REQUIRE(!want.empty());
  const ovt_PlaybackDecoderApi& api = playback_api();
  ovt_PlaybackOpen o = open_params(codec);
  o.threads = threads;
  Decoder d(api, o);
  REQUIRE(d.status == OVT_OK);
  CHECK(std::string(api.info(d.dec)) == (h265 ? "hevc / software" : "h264 / software"));
  std::vector<Frame> got;
  int64_t ordinal = 0;
  int push_errors = 0;
  for (const std::vector<uint8_t>& au : access_units(read_file(path), h265 ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264)) {
    const ovt_status st = api.push(d.dec, au.data(), au.size(), ordinal, ordinal, ordinal, 0);
    push_errors += st == OVT_OK ? 0 : 1;
    ++ordinal;
    drain(d, &got);
  }
  CHECK(push_errors == 0);
  REQUIRE(api.flush(d.dec) == OVT_OK);
  drain(d, &got);
  REQUIRE(got.size() == want.size());
  std::set<int64_t> seen;
  int mismatches = 0;
  for (size_t i = 0; i < want.size(); ++i) {
    const Frame& f = got[i];
    CHECK(seen.insert(f.f.opaque).second);
    CHECK(f.f.pts == f.f.opaque);  // the packet's pts travels with the frame
    CHECK(f.f.hw_decoded == 0);
    if (f.f.opaque != want[i].first || f.cropped_md5 != want[i].second) {
      ++mismatches;
      UNSCOPED_INFO("output frame " << i << ": access unit " << f.f.opaque << " md5 " << f.cropped_md5
                                    << ", framemd5 access unit " << want[i].first << " md5 " << want[i].second);
    }
  }
  CHECK(mismatches == 0);
}

// One Annex B packet of the I_PCM fixture: SPS + PPS + IDR for picture 0, the IDR alone afterwards.
std::vector<uint8_t> pcm_packet(int pic) {
  std::vector<uint8_t> out;
  const auto add = [&out](const std::vector<uint8_t>& nal) {
    out.insert(out.end(), {0, 0, 0, 1});
    out.insert(out.end(), nal.begin(), nal.end());
  };
  if (pic == 0) {
    add(pcm_sps());
    add(pcm_pps());
  }
  add(pcm_idr(pic));
  return out;
}

}  // namespace

TEST_CASE("ffmpeg playback: table, describe, supports and argument checks", "[fast][third_party]") {
  const ovt_PlaybackDecoderApi& api = playback_api();
  CHECK(api.struct_size == sizeof(ovt_PlaybackDecoderApi));
  CHECK(api.abi_version == OVT_PLAYBACK_ABI_VERSION);
  REQUIRE(api.describe != nullptr);
  CHECK(std::string(api.describe()).rfind("ffmpeg ", 0) == 0);
  CHECK(api.supports(kH264) == 1);
  CHECK(api.supports(kH265) == 1);
  CHECK(api.supports(0) == 0);
  CHECK(api.supports(200) == 0);

  ovt_PlaybackDecoder* dec = nullptr;
  ovt_PlaybackOpen o = open_params(kH264);
  CHECK(api.open(nullptr, &dec) == OVT_E_INVALID_ARG);
  CHECK(api.open(&o, nullptr) == OVT_E_INVALID_ARG);
  o.struct_size = 8;
  CHECK(api.open(&o, &dec) == OVT_E_INVALID_ARG);
  o = open_params(kH264);
  o.prefer_hw = 7;
  CHECK(api.open(&o, &dec) == OVT_E_INVALID_ARG);
  o = open_params(0);
  CHECK(api.open(&o, &dec) == OVT_E_UNSUPPORTED);
  CHECK(dec == nullptr);
  // REQUIRE_HW: a hardware decoder or OVT_E_UNSUPPORTED, never a silent software fallback.
  o = open_params(kH264, OVT_PLAYBACK_REQUIRE_HW);
  const ovt_status hw = api.open(&o, &dec);
  if (hw == OVT_OK) {
    CHECK(api.is_hardware(dec) == 1);
    api.close(dec);
  } else {
    CHECK(hw == OVT_E_UNSUPPORTED);
    CHECK(dec == nullptr);
  }
  // A frame struct below v1 is refused; NULL frames and decoders are no-ops.
  api.frame_release(nullptr);
  CHECK(std::string(api.info(nullptr)).empty());
  CHECK(api.is_hardware(nullptr) == 0);
  CHECK(api.next(nullptr, nullptr) == OVT_E_INVALID_ARG);
  CHECK(api.push(nullptr, nullptr, 0, 0, 0, 0, 0) == OVT_E_INVALID_ARG);
  CHECK(api.flush(nullptr) == OVT_E_INVALID_ARG);
  CHECK(api.reset(nullptr) == OVT_E_INVALID_ARG);
}

TEST_CASE("ffmpeg playback: I_PCM pictures come out with exact samples, pts, opaque and colour",
          "[fast][third_party]") {
  const int threads = GENERATE(1, 4);  // 4: frame threads must keep pts / opaque with their frame
  CAPTURE(threads);
  const ovt_PlaybackDecoderApi& api = playback_api();
  ovt_PlaybackOpen o = open_params(kH264, OVT_PLAYBACK_PREFER_HW);
  o.threads = threads;
  Decoder d(api, o);
  REQUIRE(d.status == OVT_OK);
  if (api.is_hardware(d.dec) == 0) {
    CHECK(std::string(api.info(d.dec)) == "h264 / software");
    // PREFER_HW on a machine without a path says so at level 2 (§7.6.3 "logs level 2 and falls back once").
    bool logged = false;
    for (const auto& [level, msg] : d.lines) {
      logged = logged || (level == 2 && msg.find("no hardware path") != std::string::npos);
    }
    CHECK(logged);
  }
  constexpr int kPictures = 6;
  std::vector<Frame> out;
  for (int pic = 0; pic < kPictures; ++pic) {
    const std::vector<uint8_t> pkt = pcm_packet(pic);
    REQUIRE(api.push(d.dec, pkt.data(), pkt.size(), 5000 + (pic * 40), 5000 + (pic * 40), 100 + pic,
                     OVT_PLAYBACK_PKT_KEY) == OVT_OK);
    drain(d, &out, true);
  }
  REQUIRE(api.flush(d.dec) == OVT_OK);
  drain(d, &out, true);
  // After the drain next() keeps reporting end of stream; push() is refused until reset().
  ovt_PlaybackFrame none{};
  none.struct_size = sizeof(ovt_PlaybackFrame);
  CHECK(api.next(d.dec, &none) == OVT_OK);
  CHECK(none.ref == nullptr);
  const std::vector<uint8_t> extra = pcm_packet(0);
  CHECK(api.push(d.dec, extra.data(), extra.size(), 0, 0, 0, 0) == OVT_E_INVALID_ARG);
  const bool hw = api.is_hardware(d.dec) == 1;
  d.close();  // frames outlive the decoder (§12.3.9): their refs are released below, after the close
  REQUIRE(out.size() == kPictures);
  for (int pic = 0; pic < kPictures; ++pic) {
    const Frame& f = out[static_cast<size_t>(pic)];
    CAPTURE(pic);
    CHECK(f.f.struct_size == sizeof(ovt_PlaybackFrame));
    CHECK(f.f.pts == 5000 + (pic * 40));
    CHECK(f.f.pkt_dts == 5000 + (pic * 40));
    CHECK(f.f.opaque == 100 + pic);
    CHECK(f.f.width == 32);
    CHECK(f.f.height == 16);
    CHECK(f.f.chroma_format == 1);
    CHECK(f.f.bit_depth == 8);
    CHECK(f.f.sample_bytes == 1);
    CHECK(f.f.key_frame == 1);
    CHECK(f.f.hw_decoded == (hw ? 1 : 0));
    CHECK((f.f.crop_left == 0 && f.f.crop_top == 0 && f.f.crop_right == 0 && f.f.crop_bottom == 0));
    CHECK(f.f.color.struct_size == sizeof(ovt_ColorDescription));
    CHECK(f.f.color.chroma_format == 1);
    CHECK(f.f.color.bit_depth == 8);
    CHECK(f.f.color.full_range == 0);  // the fixture has no VUI: unspecified → limited
    CHECK(f.f.color.primaries == 2);   // AVCOL_PRI_UNSPECIFIED stays the H.273 code 2
    if (!hw) {
      for (int c = 0; c < 3; ++c) {
        CHECK(f.planes[static_cast<size_t>(c)] == pcm_plane(pic, c));
      }
    }
    api.frame_release(f.f.ref);
  }
}

// The I_PCM pictures with a conformance window written into the SPS by libavcodec's h264_metadata filter.
std::vector<std::vector<uint8_t>> cropped_pcm_packets(int pictures, const char* crop_left, const char* crop_right) {
  const AVBitStreamFilter* filter = av_bsf_get_by_name("h264_metadata");
  REQUIRE(filter != nullptr);
  AVBSFContext* bsf = nullptr;
  REQUIRE(av_bsf_alloc(filter, &bsf) >= 0);
  bsf->par_in->codec_id = AV_CODEC_ID_H264;
  REQUIRE(av_opt_set(bsf->priv_data, "crop_left", crop_left, 0) >= 0);
  REQUIRE(av_opt_set(bsf->priv_data, "crop_right", crop_right, 0) >= 0);
  REQUIRE(av_bsf_init(bsf) >= 0);
  std::vector<std::vector<uint8_t>> out;
  AVPacket* pkt = av_packet_alloc();
  for (int pic = 0; pic < pictures; ++pic) {
    const std::vector<uint8_t> in = pcm_packet(pic);
    REQUIRE(av_new_packet(pkt, static_cast<int>(in.size())) >= 0);
    std::copy(in.begin(), in.end(), pkt->data);
    REQUIRE(av_bsf_send_packet(bsf, pkt) >= 0);
    while (av_bsf_receive_packet(bsf, pkt) >= 0) {
      out.emplace_back(pkt->data, pkt->data + pkt->size);  // NOLINT(*-pointer-arithmetic)
      av_packet_unref(pkt);
    }
  }
  av_packet_free(&pkt);
  av_bsf_free(&bsf);
  REQUIRE(out.size() == static_cast<size_t>(pictures));
  return out;
}

TEST_CASE("ffmpeg playback: an unaligned conformance window hashes like ffmpeg -f framemd5", "[fast][third_party]") {
  // CONFWIN-style streams: the plugin reports the crop rectangle and the reader crops exactly; the oracle must too
  // (libavcodec's default cropping rounds crop_left down to the plane alignment and keeps the columns).
  const std::vector<std::vector<uint8_t>> packets = cropped_pcm_packets(3, "8", "4");
  const std::filesystem::path file =
      std::filesystem::temp_directory_path() / ("ovt_playback_confwin_" + std::to_string(::getpid()) + ".264");
  {
    std::ofstream out(file, std::ios::binary);
    for (const std::vector<uint8_t>& p : packets) {
      out.write(reinterpret_cast<const char*>(p.data()), static_cast<std::streamsize>(p.size()));  // NOLINT
    }
  }
  const std::vector<std::pair<int, std::string>> want = framemd5_oracle(file, "h264");
  std::filesystem::remove(file);
  REQUIRE(want.size() == packets.size());
  const ovt_PlaybackDecoderApi& api = playback_api();
  Decoder d(api, open_params(kH264));
  REQUIRE(d.status == OVT_OK);
  std::vector<Frame> got;
  int64_t ordinal = 0;
  for (const std::vector<uint8_t>& p : packets) {
    REQUIRE(api.push(d.dec, p.data(), p.size(), ordinal, ordinal, ordinal, OVT_PLAYBACK_PKT_KEY) == OVT_OK);
    ++ordinal;
    drain(d, &got);
  }
  REQUIRE(api.flush(d.dec) == OVT_OK);
  drain(d, &got);
  REQUIRE(got.size() == want.size());
  for (size_t i = 0; i < got.size(); ++i) {
    CAPTURE(i);
    CHECK(got[i].f.crop_left == 8);
    CHECK(got[i].f.crop_right == 4);
    CHECK(got[i].f.width == 32);
    CHECK(got[i].f.opaque == want[i].first);
    CHECK(got[i].cropped_md5 == want[i].second);
  }
}

TEST_CASE("ffmpeg playback: reset after a seek drops the queued frames and decodes again", "[fast][third_party]") {
  const ovt_PlaybackDecoderApi& api = playback_api();
  Decoder d(api, open_params(kH264));
  REQUIRE(d.status == OVT_OK);
  std::vector<Frame> out;
  for (int pic = 0; pic < 3; ++pic) {
    const std::vector<uint8_t> pkt = pcm_packet(pic);
    REQUIRE(api.push(d.dec, pkt.data(), pkt.size(), pic, pic, pic, 0) == OVT_OK);
  }
  // Frames are queued (not pulled): a reset throws them away, like avcodec_flush_buffers.
  REQUIRE(api.reset(d.dec) == OVT_OK);
  drain(d, &out);
  CHECK(out.empty());
  // The stream restarts at a random access point with new timing; the old frames never appear.
  for (int pic = 0; pic < 2; ++pic) {
    const std::vector<uint8_t> pkt = pcm_packet(pic);
    REQUIRE(api.push(d.dec, pkt.data(), pkt.size(), 900 + pic, 900 + pic, 70 + pic, 0) == OVT_OK);
  }
  REQUIRE(api.flush(d.dec) == OVT_OK);
  drain(d, &out);
  REQUIRE(out.size() == 2);
  CHECK(out[0].f.opaque == 70);
  CHECK(out[1].f.opaque == 71);
  CHECK(out[0].f.pts == 900);
  // reset() after a flush re-arms the decoder: a second flush is a no-op, push() works again.
  REQUIRE(api.flush(d.dec) == OVT_OK);
  REQUIRE(api.reset(d.dec) == OVT_OK);
  const std::vector<uint8_t> pkt = pcm_packet(0);
  REQUIRE(api.push(d.dec, pkt.data(), pkt.size(), 1, 1, 1, 0) == OVT_OK);
  REQUIRE(api.flush(d.dec) == OVT_OK);
  out.clear();
  drain(d, &out);
  CHECK(out.size() == 1);
}

TEST_CASE("ffmpeg playback: an hvcC extradata and length-prefixed packets are accepted", "[fast][third_party]") {
  // No H.265 fixture is hand-made here; the path is exercised by the host tests of part b on the container corpora.
  // This checks that extradata is copied (a bogus record is not a crash: libavcodec reports it per packet).
  const ovt_PlaybackDecoderApi& api = playback_api();
  const std::array<uint8_t, 8> bogus = {1, 2, 3, 4, 5, 6, 7, 8};
  ovt_PlaybackOpen o = open_params(kH265);
  o.codec_private = bogus.data();
  o.codec_private_size = bogus.size();
  Decoder d(api, o);
  if (d.status == OVT_OK) {
    const ovt_status st = api.push(d.dec, bogus.data(), bogus.size(), 0, 0, 0, 0);
    CHECK((st == OVT_OK || st == OVT_E_CORRUPT));
    std::vector<Frame> out;
    REQUIRE(api.flush(d.dec) == OVT_OK);
    drain(d, &out);
    CHECK(out.empty());
  } else {
    CHECK(d.status == OVT_E_CORRUPT);  // avcodec_open2 rejected the record outright: also fine
  }
}

TEST_CASE("ffmpeg playback: garbage packets never crash the decoder", "[fast][third_party]") {
  const ovt_PlaybackDecoderApi& api = playback_api();
  const uint8_t codec = GENERATE(kH264, kH265);
  CAPTURE(codec);
  Decoder d(api, open_params(codec));
  REQUIRE(d.status == OVT_OK);
  uint32_t x = 0x9E3779B9U;
  std::vector<Frame> out;
  for (int i = 0; i < 64; ++i) {
    std::vector<uint8_t> pkt(static_cast<size_t>(1 + (i * 37) % 700));
    for (uint8_t& b : pkt) {
      x = (x * 1664525U) + 1013904223U;
      b = static_cast<uint8_t>(x >> 24U);
    }
    if (i % 5 == 0) {
      pkt.insert(pkt.begin(), {0, 0, 1});  // a start code now and then, so the parser-less decoder sees NAL headers
    }
    const ovt_status st = api.push(d.dec, pkt.data(), pkt.size(), i, i, i, 0);
    CHECK((st == OVT_OK || st == OVT_E_CORRUPT));
    drain(d, &out);
  }
  const ovt_status st = api.flush(d.dec);
  CHECK((st == OVT_OK || st == OVT_E_CORRUPT));
  drain(d, &out);
  // Whatever came out is well-formed.
  for (const Frame& f : out) {
    CHECK(f.f.width > 0);
    CHECK(f.f.height > 0);
  }
}

TEST_CASE("ffmpeg playback: playback_md5_vs_framemd5 on the fast JVT streams", "[fast][third_party][needs-corpus]") {
  const std::string id = GENERATE(as<std::string>{}, "jvt_BA1_Sony_D", "jvt_BA_MW_D", "jvt_CABA1_SVA_B",
                                  "jvt_CVWP1_TOSHIBA_E", "jvt_MR1_BT_A", "jvt_CI1_FT_B", "jvt_NRF_MW_E");
  md5_vs_framemd5(id, kH264, GENERATE(1, 0));  // 0 = libavcodec's automatic frame-thread count
}

TEST_CASE("ffmpeg playback: playback_md5_vs_framemd5 on the fast JCT-VC streams", "[fast][third_party][needs-corpus]") {
  const std::string id =
      GENERATE(as<std::string>{}, "jctvc_AMP_A_Samsung_7", "jctvc_CONFWIN_A_Sony_1", "jctvc_RAP_A_docomo_6",
               "jctvc_RAP_B_Bossen_2", "jctvc_WPP_A_ericsson_MAIN10_2", "jctvc_Main_422_10_A_RExt_Sony_2",
               "jctvc_GENERAL_444_8bit_RExt_Sony_2", "jctvc_NoOutPrior_A_Qualcomm_1");
  md5_vs_framemd5(id, kH265, GENERATE(1, 0));
}

TEST_CASE("ffmpeg playback: playback_md5_vs_framemd5 on the slow JVT streams", "[slow][third_party][needs-corpus]") {
  const std::string id = GENERATE(as<std::string>{}, "jvt_CABA3_TOSHIBA_E", "jvt_CAMA1_Sony_C", "jvt_CAPM3_Sony_D");
  md5_vs_framemd5(id, kH264, 0);
}
