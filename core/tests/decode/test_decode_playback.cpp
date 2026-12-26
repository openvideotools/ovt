// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.171c: ovt/decode.h over the playback host (§12.3.9, §7.6.3). AT1: the cropped MD5 of every output picture equals
// `ffmpeg -f framemd5` (in-test libavcodec oracle); AT3: seeks land on the FrameId asked for; then the handle rules.
// WI-2.171d adds the hardware cases: prefer_hw = 1 (acceptance test 2 on macOS, test 4 for AV1) and the semi-planar
// de-interleave of §6.6.1 rule 1.

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}

#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

#include "decode/playback_host.hpp"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "md5_support.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/log.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

namespace dt = ovt::test::decode;
using Bytes = std::vector<uint8_t>;

Bytes read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return Bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A committed seed of the index_builder fuzz target without its selector byte.
Bytes seed(std::string_view name) {
  Bytes b = read_file(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / name);
  REQUIRE(b.size() > 1);
  return Bytes(b.begin() + 1, b.end());
}

// ---- the oracle: libavformat + libavcodec over the same bytes, one cropped-plane MD5 per output frame ------------

// What `ffmpeg -i <bytes> -f framemd5` hashes, in output order. libavformat reads a file, so the bytes go to one.
// `export_side_data` = AV_CODEC_EXPORT_DATA_FILM_GRAIN gives `ffmpeg -export_side_data film_grain`: the grain-less
// reference of chapter 14 §14.5.3 (WI-1.507d).
std::vector<std::string> oracle(const Bytes& bytes, int export_side_data = 0) {
  static int counter = 0;
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / fmt::format("ovt_decode_oracle_{}_{}.bin", ::getpid(), counter++);
  REQUIRE(std::ofstream(path, std::ios::binary)
              .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))  // NOLINT
              .good());
  std::vector<std::string> out;
  std::string why;
  const bool ok = dt::ffmpeg_decode(
      path, [&](const AVFrame& f) { out.push_back(dt::planes_md5(dt::frame_planes(f))); }, &why, export_side_data);
  std::filesystem::remove(path);
  INFO(why);
  REQUIRE(ok);
  return out;
}

// An indexed ovt_Stream over bytes in memory (`name` hints the container sniffer) or over a file on disk.
struct Stream {
  Stream(const Bytes& bytes, const std::string& name) {
    memory.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
    REQUIRE(ovt_container_open(&memory, &container) == OVT_OK);
    finish();
  }
  explicit Stream(const std::filesystem::path& path) {
    REQUIRE(ovt_file_open(path.string().c_str(), &disk) == OVT_OK);
    REQUIRE(ovt_container_open(disk, &container) == OVT_OK);
    finish();
  }
  ~Stream() {
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(disk);
  }
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  Stream(Stream&&) = delete;
  Stream& operator=(Stream&&) = delete;

  void finish() {
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
    const ovt_Buffer built = ovt_stream_index(stream);
    REQUIRE(built.data != nullptr);
    const auto* si = flatbuffers::GetRoot<ovt::fb::StreamIndex>(built.data);
    REQUIRE(si->display_order() != nullptr);
    display_order.assign(si->display_order()->begin(), si->display_order()->end());
    frames = static_cast<int>(display_order.size());
    REQUIRE(frames > 0);
  }

  ovt_File memory;
  ovt_File* disk = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  std::vector<int32_t> display_order;  // decode index per display slot
  int frames = 0;                      // shown frames
};

struct CloseDecoder {
  void operator()(ovt_Decoder* d) const { ovt_decoder_close(d); }
};
using Decoder = std::unique_ptr<ovt_Decoder, CloseDecoder>;

Decoder open_software(ovt_Stream* stream) {
  ovt_Decoder* dec = nullptr;
  REQUIRE(ovt_decoder_open(stream, OVT_PLAYBACK_SOFTWARE, &dec) == OVT_OK);
  return Decoder(dec);
}

struct ReleasePicture {
  void operator()(ovt_Picture* p) const { ovt_picture_release(p); }
};
using Picture = std::unique_ptr<ovt_Picture, ReleasePicture>;

// framemd5's hash of an ovt_Picture: the conformance window of each plane, rows tightly packed.
std::string picture_md5(const ovt_Picture& pic) {
  REQUIRE(pic.struct_size == sizeof(ovt_Picture));
  return dt::planes_md5(dt::picture_planes(pic));
}

// Acceptance test 1: next() from the start yields the oracle's frames in display order. Returns the display index of
// every picture output; a picture the index counts as shown but no decoder outputs (waiting for output when an IRAP
// with NoOutputOfPriorPicsFlag = 1 arrives, H.265 C.5.2.2: RAP_B_Bossen_2, NoOutPrior_A_Qualcomm_1) leaves a gap
// until WI-1.123b marks them not shown (#1066, rc89); the host returns what the decoder outputs.
std::vector<int> check_sequential(const Stream& stream, const std::vector<std::string>& want) {
  const Decoder d = open_software(stream.stream);
  std::vector<int> shown;
  int mismatches = 0;
  for (;;) {
    ovt_Picture* raw = nullptr;
    REQUIRE(ovt_decoder_next(d.get(), &raw) == OVT_OK);
    const Picture pic(raw);
    if (pic.get() == nullptr) {
      break;
    }
    const int display = pic->id.display_index;
    CHECK(display > (shown.empty() ? -1 : shown.back()));
    if (display >= 0 && display < stream.frames) {
      CHECK(pic->id.decode_index == stream.display_order[static_cast<size_t>(display)]);
    }
    CHECK(pic->hw_decoded == 0);
    const std::string got = picture_md5(*pic);
    if (shown.size() >= want.size() || got != want[shown.size()]) {
      ++mismatches;
      UNSCOPED_INFO("picture " << shown.size() << " (display " << display << "): md5 " << got << ", framemd5 "
                               << (shown.size() < want.size() ? want[shown.size()] : std::string("<none>")));
    }
    shown.push_back(display);
  }
  CHECK(shown.size() == want.size());
  CHECK(mismatches == 0);
  return shown;
}

// Acceptance test 3: every seek lands on the FrameId asked for, with the picture the oracle shows there. A seek to a
// display index the decoder never outputs yields the next picture it does output.
void check_seeks(const Stream& stream, const std::vector<std::string>& want, const std::vector<int>& shown, int step) {
  const Decoder d = open_software(stream.stream);
  const int n = static_cast<int>(shown.size());       // == want.size() after check_sequential
  const auto expect = [&](ovt_Picture* raw, int i) {  // the i-th output picture
    const Picture pic(raw);
    REQUIRE(pic.get() != nullptr);
    CHECK(pic->id.display_index == shown[static_cast<size_t>(i)]);
    CHECK(picture_md5(*pic) == want[static_cast<size_t>(i)]);
  };
  const auto frame_at = [&](int target, int i) {
    CAPTURE(target);
    ovt_Picture* raw = nullptr;
    const ovt_status st = ovt_decoder_frame(d.get(), target, &raw);
    INFO(ovt_last_error_json());
    REQUIRE(st == OVT_OK);
    expect(raw, i);
  };
  for (int i = n - 1; i >= 0; i -= step) {
    frame_at(shown[static_cast<size_t>(i)], i);
  }
  for (int i = 0; i < n; i += step) {
    CAPTURE(i);
    ovt_Picture* raw = nullptr;
    REQUIRE(ovt_decoder_seek(d.get(), shown[static_cast<size_t>(i)]) == OVT_OK);
    REQUIRE(ovt_decoder_next(d.get(), &raw) == OVT_OK);
    expect(raw, i);
  }
  for (int i = 1; i < n; ++i) {  // the first gap, if any: a display index no picture carries
    if (shown[static_cast<size_t>(i)] != shown[static_cast<size_t>(i - 1)] + 1) {
      frame_at(shown[static_cast<size_t>(i - 1)] + 1, i);
      break;
    }
  }
}

// index_builder seeds (core/tests/fuzz/corpus/index_builder); the container sniffer's hint comes from the name.
constexpr std::array kH264Seeds = {
    "seed_s_h264_baseline.bin",       "seed_s_h264_cavlc_open_gop.bin",
    "seed_s_h264_cbr_hrd_filler.bin", "seed_s_h264_fake_interlaced.bin",
    "seed_s_h264_high422_cqm.bin",    "seed_s_h264_high444_lossless.bin",
    "seed_s_h264_high_bpyramid.bin",  "seed_s_h264_mbaff.bin",
    "seed_s_h264_pq_cropped.bin",     "seed_s_h264_slices_aud_intra_refresh.bin",
    "seed_2_h264_bframes.bin",        "seed_4_h264_pic_timing.bin",
};
constexpr std::array kH265Seeds = {
    "seed_s_h265_422_10_intra_cropped.bin", "seed_s_h265_444_tskip.bin",        "seed_s_h265_hrd_aud.bin",
    "seed_s_h265_main10_hdr10.bin",         "seed_s_h265_main_bframes.bin",     "seed_s_h265_md5_temporal_layers.bin",
    "seed_s_h265_open_gop_cra_eos.bin",     "seed_s_h265_scaling_list_amp.bin", "seed_s_h265_weighted_fade.bin",
    "seed_s_h265_wpp_slices.bin",           "seed_3_h265_open_gop.bin",
};
constexpr std::array kAv1Seeds = {"seed_s_av1_aom_10bit_screen_deltaq.bin",
                                  "seed_s_av1_aom_420.bin",
                                  "seed_s_av1_aom_444_restoration.bin",
                                  "seed_s_av1_aom_film_grain.bin",
                                  "seed_s_av1_aom_lossless.bin",
                                  "seed_s_av1_aom_mono_sb128.bin",
                                  "seed_s_av1_aom_pq_no_order_hint.bin",
                                  "seed_s_av1_aom_tiles_error_resilient.bin",
                                  "seed_s_av1_rav1e.bin",
                                  "seed_s_av1_svt.bin",
                                  "seed_0_altref_gop.bin"};

void check_seed(const std::string_view file) {
  CAPTURE(file);
  const Bytes bytes = seed(file);
  const std::vector<std::string> want = oracle(bytes);
  REQUIRE(!want.empty());
  std::string hint = "a.obu";  // the container sniffer's hint
  if (file.find("h264") != std::string_view::npos) {
    hint = "a.264";
  } else if (file.find("h265") != std::string_view::npos) {
    hint = "a.265";
  }
  Stream stream(bytes, hint);
  CHECK(stream.frames == static_cast<int>(want.size()));
  check_seeks(stream, want, check_sequential(stream, want), 1);
}

}  // namespace

TEST_CASE("ovt_decoder: AT1 + AT3 on the H.264 index_builder seeds", "[decode][fast][third_party]") {
  check_seed(GENERATE(from_range(kH264Seeds.begin(), kH264Seeds.end())));
}

TEST_CASE("ovt_decoder: AT1 + AT3 on the H.265 index_builder seeds", "[decode][fast][third_party]") {
  check_seed(GENERATE(from_range(kH265Seeds.begin(), kH265Seeds.end())));
}

TEST_CASE("ovt_decoder: AT1 + AT3 on the AV1 index_builder seeds", "[decode][fast][third_party]") {
  const char* file = GENERATE(from_range(kAv1Seeds.begin(), kAv1Seeds.end()));
  if (avcodec_find_decoder(AV_CODEC_ID_AV1) == nullptr) {
    SKIP("this libavcodec has no AV1 decoder");
  }
  check_seed(file);
}

TEST_CASE("ovt_decoder: AT1 on the fast JVT and JCT-VC conformance streams",
          "[decode][fast][third_party][needs-corpus]") {
  const std::string id = GENERATE(
      as<std::string>{}, "jvt_BA1_Sony_D", "jvt_BA_MW_D", "jvt_CABA1_SVA_B", "jvt_CVWP1_TOSHIBA_E", "jvt_MR1_BT_A",
      "jvt_CI1_FT_B", "jvt_NRF_MW_E", "jctvc_AMP_A_Samsung_7", "jctvc_CONFWIN_A_Sony_1", "jctvc_RAP_A_docomo_6",
      "jctvc_RAP_B_Bossen_2", "jctvc_WPP_A_ericsson_MAIN10_2", "jctvc_Main_422_10_A_RExt_Sony_2",
      "jctvc_GENERAL_444_8bit_RExt_Sony_2", "jctvc_NoOutPrior_A_Qualcomm_1");
  CAPTURE(id);
  const std::filesystem::path path = ovt::test::corpus_or_skip(id);
  const std::vector<std::string> want = oracle(read_file(path));
  REQUIRE(!want.empty());
  Stream stream(path);
  CHECK(stream.frames >= static_cast<int>(want.size()));
  check_seeks(stream, want, check_sequential(stream, want), 7);  // AT3 on a real GOP structure: every 7th picture
}

TEST_CASE("ovt_decoder: AT1 + AT3 on container fixtures: Role A, contiguous Role B, MPEG-TS (#1055)",
          "[decode][fast][third_party]") {
  // h264.mpegts / hevc.mpegts: every PES payload spans several 188-byte packets, so the units are not at their
  // file_span and the host feeds the decoder from the Role B unit walk; the others read the units at their file_span.
  // hevc_hev1.mp4 (#1190): an hev1 entry whose parameter sets are only in hvcC.
  const char* name = GENERATE("h264.mp4", "hevc.mp4", "av1.mp4", "h264_frag.mp4", "h264.mkv", "h264.mpegts",
                              "hevc.mpegts", "hevc_eos_cra.hevc", "hevc_hev1.mp4");
  CAPTURE(name);
  const std::filesystem::path path =
      std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream" / name;
  const std::vector<std::string> want = oracle(read_file(path));
  REQUIRE(!want.empty());
  Stream stream(path);
  // hevc_eos_cra.hevc: the two pictures waiting for output at its end of sequence are output by no decoder (C.5.2.2),
  // and since WI-1.123b the index does not show them either.
  CHECK(stream.frames == static_cast<int>(want.size()));
  check_seeks(stream, want, check_sequential(stream, want), 1);
}

// #1521: H.264 without a VUI bitstream_restriction (gen_h264_reorder.py). libavcodec at its default reorder depth of 0
// dropped the pictures that arrived out of order, and the host skipped B pictures shown before an IDR as if they were
// open-GOP leading pictures. Every shown picture must come out once, in display order, matching the framemd5 oracle.
TEST_CASE("ovt_decoder: H.264 pictures that arrive out of order without a bitstream_restriction (#1521)",
          "[decode][fast][third_party]") {
  const char* name = GENERATE("h264_reorder2_novui.264", "h264_paff_idr_leading.264");
  CAPTURE(name);
  const std::filesystem::path path =
      std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream" / name;
  const std::vector<std::string> want = oracle(read_file(path));
  Stream stream(path);
  REQUIRE(stream.frames == static_cast<int>(want.size()));  // 9 frames / 4 field pairs, every one shown
  const std::vector<int> shown = check_sequential(stream, want);
  std::vector<int> every(static_cast<size_t>(stream.frames));
  std::iota(every.begin(), every.end(), 0);
  CHECK(shown == every);
  check_seeks(stream, want, shown, 1);
}

// #1538 (SPEC-ASSUMPTION(#1538)): libavcodec does not decode FMO. A stream whose slice refers to a PPS with slice
// groups is refused at open with exactly one DEC-PLAY-0004, by both open calls, and no picture comes out, also when
// the parameter sets are only in avcC or Matroska CodecPrivate; a stream that only carries such a PPS, unused, still
// decodes (gen_h264_reorder.py --fmo-pps, make_container_fixtures.sh).
TEST_CASE("ovt_decoder: a stream that uses FMO is refused with DEC-PLAY-0004 (#1538)", "[decode][fast][third_party]") {
  const std::filesystem::path dir = std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream";
  const auto count = [](std::string_view text, std::string_view needle) {
    int n = 0;
    for (auto at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + 1)) {
      ++n;
    }
    return n;
  };
  SECTION("a slice refers to the FMO PPS") {
    const char* name = GENERATE("h264_fmo.264", "h264_fmo_out_of_band.mp4", "h264_fmo_out_of_band.mkv");
    CAPTURE(name);
    Stream stream(dir / name);
    REQUIRE(stream.frames == 2);
    ovt_Decoder* dec = nullptr;
    CHECK(ovt_decoder_open(stream.stream, OVT_PLAYBACK_SOFTWARE, &dec) == OVT_E_UNSUPPORTED);
    CHECK(dec == nullptr);
    const std::string err(ovt_last_error_json());
    CHECK(count(err, "DEC-PLAY-0004") == 1);
    CHECK(err.find("FMO (slice groups)") != std::string::npos);
    ovt_DecoderOptions options{};
    options.struct_size = sizeof(options);
    CHECK(ovt_decoder_open_ex(stream.stream, &options, &dec) == OVT_E_UNSUPPORTED);
    CHECK(dec == nullptr);
    CHECK(count(ovt_last_error_json(), "DEC-PLAY-0004") == 1);
  }
  SECTION("the FMO PPS is present but unused") {
    const std::filesystem::path path = dir / "h264_fmo_unused.264";
    const std::vector<std::string> want = oracle(read_file(path));
    Stream stream(path);
    REQUIRE(stream.frames == static_cast<int>(want.size()));
    const std::vector<int> shown = check_sequential(stream, want);
    CHECK(shown == std::vector<int>{0, 1});
  }
}

TEST_CASE("ovt_decoder: argument checks and decoder ids", "[decode][fast][third_party]") {
  const Bytes bytes = seed("seed_s_h264_baseline.bin");
  Stream stream(bytes, "a.264");
  ovt_Decoder* dec = nullptr;
  CHECK(ovt_decoder_open(nullptr, OVT_PLAYBACK_SOFTWARE, &dec) == OVT_E_INVALID_ARG);
  CHECK(ovt_decoder_open(stream.stream, 3, &dec) == OVT_E_INVALID_ARG);
  CHECK(ovt_decoder_open(stream.stream, -1, &dec) == OVT_E_INVALID_ARG);
  CHECK(ovt_decoder_open(stream.stream, OVT_PLAYBACK_SOFTWARE, nullptr) == OVT_E_INVALID_ARG);
  CHECK(dec == nullptr);
  CHECK(std::string(ovt_decoder_id(nullptr)).empty());
  CHECK(ovt_decoder_seek(nullptr, 0) == OVT_E_INVALID_ARG);
  ovt_Picture* pic = nullptr;
  CHECK(ovt_decoder_next(nullptr, &pic) == OVT_E_INVALID_ARG);
  CHECK(ovt_decoder_frame(nullptr, 0, &pic) == OVT_E_INVALID_ARG);
  ovt_decoder_close(nullptr);
  ovt_picture_ref(nullptr);
  ovt_picture_release(nullptr);

  SECTION("an unindexed stream is refused") {
    ovt_Stream* fresh = nullptr;
    REQUIRE(ovt_stream_open(stream.container, 0, &fresh) == OVT_OK);
    CHECK(ovt_decoder_open(fresh, OVT_PLAYBACK_SOFTWARE, &dec) == OVT_E_INVALID_ARG);
    ovt_stream_close(fresh);
  }
  SECTION("ovt_decoder_open names the software path") {
    const Decoder d = open_software(stream.stream);
    CHECK(std::string(ovt_decoder_id(d.get())) == "ffmpeg:h264");
  }
  SECTION("ovt_decoder_open_with: ffmpeg, ffmpeg:<codec>, and the ids that do not fit the stream") {
    REQUIRE(ovt_decoder_open_with(stream.stream, "ffmpeg", &dec) == OVT_OK);
    CHECK(std::string(ovt_decoder_id(dec)) == "ffmpeg:h264");
    ovt_decoder_close(dec);
    REQUIRE(ovt_decoder_open_with(stream.stream, "ffmpeg:h264", &dec) == OVT_OK);
    ovt_decoder_close(dec);
    dec = nullptr;
    for (const char* bad : {"ffmpeg:hevc", "dav1d", "ffmpeg:h264_nonsense", "", "elecard"}) {
      CAPTURE(bad);
      CHECK(ovt_decoder_open_with(stream.stream, bad, &dec) == OVT_E_UNSUPPORTED);
      CHECK(dec == nullptr);
      const std::string err(ovt_last_error_json());
      CHECK(err.find("DEC-PLUGIN-0001") != std::string::npos);
    }
    CHECK(ovt_decoder_open_with(stream.stream, nullptr, &dec) == OVT_E_INVALID_ARG);
  }
  SECTION("seek outside the stream") {
    const Decoder d = open_software(stream.stream);
    CHECK(ovt_decoder_seek(d.get(), -1) == OVT_E_INVALID_ARG);
    CHECK(ovt_decoder_seek(d.get(), stream.frames) == OVT_E_INVALID_ARG);
    CHECK(ovt_decoder_frame(d.get(), stream.frames, &pic) == OVT_E_INVALID_ARG);
    CHECK(pic == nullptr);
    // The failed seeks changed nothing: the stream still plays from the start.
    REQUIRE(ovt_decoder_next(d.get(), &pic) == OVT_OK);
    const Picture first(pic);
    REQUIRE(first.get() != nullptr);
    CHECK(first->id.display_index == 0);
  }
  SECTION("the end of the stream is OVT_OK with a null picture, again and again") {
    const Decoder d = open_software(stream.stream);
    REQUIRE(ovt_decoder_seek(d.get(), stream.frames - 1) == OVT_OK);
    REQUIRE(ovt_decoder_next(d.get(), &pic) == OVT_OK);
    const Picture last(pic);
    REQUIRE(last.get() != nullptr);
    CHECK(last->id.display_index == stream.frames - 1);
    for (int i = 0; i < 3; ++i) {
      pic = nullptr;
      CHECK(ovt_decoder_next(d.get(), &pic) == OVT_OK);
      CHECK(pic == nullptr);
    }
  }
}

// #1190: an H.265 elementary stream with its VPS / SPS / PPS cut out. libavcodec takes every access unit without an
// error ("PPS id out of range") and outputs nothing; next() reports that as OVT_E_CORRUPT, not as an empty stream.
TEST_CASE("ovt_decoder: a stream that decodes no picture is corrupt, not empty", "[decode][fast][third_party]") {
  const Bytes whole =
      read_file(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream/hevc.265");
  // Annex B: every NAL unit follows a 00 00 01 start code (some with a leading zero byte, kept with the unit before).
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 < whole.size(); ++i) {
    if (whole[i] == 0 && whole[i + 1] == 0 && whole[i + 2] == 1) {
      starts.push_back(i);
    }
  }
  REQUIRE(starts.size() > 3);
  Bytes cut;
  int dropped = 0;
  for (size_t k = 0; k < starts.size(); ++k) {
    const size_t end = k + 1 < starts.size() ? starts[k + 1] : whole.size();
    const unsigned type = (static_cast<unsigned>(whole[starts[k] + 3]) >> 1U) & 0x3FU;
    if (type >= 32 && type <= 34) {  // VPS, SPS, PPS
      ++dropped;
      continue;
    }
    cut.insert(cut.end(), whole.begin() + static_cast<std::ptrdiff_t>(starts[k]),
               whole.begin() + static_cast<std::ptrdiff_t>(end));
  }
  REQUIRE(dropped >= 3);
  Stream stream(cut, "a.265");
  const Decoder d = open_software(stream.stream);
  ovt_Picture* pic = nullptr;
  CHECK(ovt_decoder_next(d.get(), &pic) == OVT_E_CORRUPT);
  CHECK(pic == nullptr);
  const std::string err(ovt_last_error_json());
  CHECK(err.find("DEC-PLAY-0001") != std::string::npos);
  CHECK(err.find("no picture decoded") != std::string::npos);
}

TEST_CASE("ovt_decoder: pictures outlive the decoder and the stream (D4 b)", "[decode][fast][third_party]") {
  const Bytes bytes = seed("seed_s_h265_main_bframes.bin");
  const std::vector<std::string> want = oracle(bytes);
  REQUIRE(want.size() >= 2);
  ovt_Picture* first = nullptr;
  ovt_Picture* second = nullptr;
  {
    Stream stream(bytes, "a.265");
    const Decoder d = open_software(stream.stream);
    REQUIRE(ovt_decoder_next(d.get(), &first) == OVT_OK);
    REQUIRE(ovt_decoder_next(d.get(), &second) == OVT_OK);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    ovt_picture_ref(first);  // two references: one release below must leave it valid
    CHECK(first->pts == 0);
    CHECK(first->timebase_den > 0);
    CHECK(first->crop_w > 0);
    CHECK(first->crop_h > 0);
  }
  CHECK(picture_md5(*first) == want[0]);  // decoder, stream, container and file are gone
  CHECK(picture_md5(*second) == want[1]);
  ovt_picture_release(first);
  CHECK(picture_md5(*first) == want[0]);
  ovt_picture_release(first);
  ovt_picture_release(second);
}

// ---- WI-2.171d: the hardware paths ---------------------------------------------------------------------------------

namespace {

// Collects the library's log lines (every level) while alive.
struct LogCapture {
  LogCapture() {
    ovt_set_logger(&receive, this);
    ovt_set_log_level(OVT_LOG_TRACE);
  }
  ~LogCapture() {
    ovt_set_log_level(OVT_LOG_WARN);
    ovt_set_logger(nullptr, nullptr);
  }
  LogCapture(const LogCapture&) = delete;
  LogCapture& operator=(const LogCapture&) = delete;
  LogCapture(LogCapture&&) = delete;
  LogCapture& operator=(LogCapture&&) = delete;
  static void receive(int /*level*/, const char* /*module*/, const char* msg, void* user) {
    static_cast<LogCapture*>(user)->lines.emplace_back(msg != nullptr ? msg : "");
  }
  [[nodiscard]] bool contains(std::string_view needle) const {
    return std::ranges::any_of(lines, [&](const std::string& line) { return line.find(needle) != std::string::npos; });
  }
  [[nodiscard]] std::string text() const { return fmt::format("log:\n{}", fmt::join(lines, "\n")); }
  std::vector<std::string> lines;
};

// prefer_hw = 1 over `bytes`: the decoder opens; on a hardware path every picture is hw_decoded with the oracle's
// count and consecutive FrameIds, on the software fallback the pictures equal the oracle's. Returns the decoder id.
std::string check_prefer_hw(const Bytes& bytes, const char* hint, const std::vector<std::string>& want,
                            const LogCapture& log, std::chrono::milliseconds* first_picture_after) {
  Stream stream(bytes, hint);
  ovt_Decoder* raw_dec = nullptr;
  const auto opened = std::chrono::steady_clock::now();
  REQUIRE(ovt_decoder_open(stream.stream, OVT_PLAYBACK_PREFER_HW, &raw_dec) == OVT_OK);
  const std::string id = ovt_decoder_id(raw_dec);
  const bool hardware = id.find('_') != std::string::npos;  // "ffmpeg:<codec>_<path>"
  int display = 0;
  for (;;) {
    ovt_Picture* raw = nullptr;
    REQUIRE(ovt_decoder_next(raw_dec, &raw) == OVT_OK);
    const Picture pic(raw);
    if (pic.get() == nullptr) {
      break;
    }
    if (display == 0) {
      *first_picture_after =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - opened);
    }
    CHECK(pic->id.display_index == display);
    CHECK(pic->hw_decoded == (hardware ? 1 : 0));
    if (!hardware && display < static_cast<int>(want.size())) {
      CHECK(picture_md5(*pic) == want[static_cast<size_t>(display)]);
    }
    ++display;
  }
  const std::string lines = log.text();  // what the plugin and the host said, for a machine that misbehaves
  INFO(lines);
  CHECK(display == static_cast<int>(want.size()));
  ovt_decoder_close(raw_dec);
  return id;
}

}  // namespace

TEST_CASE("ovt_decoder: prefer_hw = 1 opens on every platform (hardware path or software fallback)",
          "[decode][fast][third_party]") {
  const Bytes bytes = seed("seed_s_h264_high_bpyramid.bin");
  const std::vector<std::string> want = oracle(bytes);
  LogCapture log;
  std::chrono::milliseconds first{0};
  const std::string id = check_prefer_hw(bytes, "a.264", want, log, &first);
  CAPTURE(id, first.count());
  if (id == "ffmpeg:h264") {
    CHECK(log.contains("no hardware path for h264, using h264"));  // §7.6.3: the fallback is logged once
  } else {
    CHECK(id.starts_with("ffmpeg:h264_"));
  }
#if defined(__APPLE__)
  // WI-2.171 acceptance test 2: on macOS the path is VideoToolbox and the first picture arrives within 500 ms.
  if (id != "ffmpeg:h264_videotoolbox") {
    SKIP("VideoToolbox did not open on this macOS machine: " << id);
  }
  CHECK(first.count() <= 500);
#endif
}

TEST_CASE("ovt_decoder: AT4 AV1 with prefer_hw = 1 falls back to libdav1d and decodes", "[decode][fast][third_party]") {
  if (avcodec_find_decoder_by_name("libdav1d") == nullptr) {
    SKIP("this libavcodec has no libdav1d");
  }
  const Bytes bytes = seed("seed_s_av1_aom_420.bin");
  const std::vector<std::string> want = oracle(bytes);
  LogCapture log;
  std::chrono::milliseconds first{0};
  const std::string id = check_prefer_hw(bytes, "a.obu", want, log, &first);
  CAPTURE(id);
  if (id == "dav1d") {  // no hardware AV1 on this machine: the fallback line names libdav1d
    CHECK(log.contains("using libdav1d"));
  } else {
    CHECK(id.starts_with("ffmpeg:av1_"));
  }
}

TEST_CASE("ovt_decoder_open_with: a hardware path by name is required, not preferred", "[decode][fast][third_party]") {
  const Bytes bytes = seed("seed_s_h264_baseline.bin");
  Stream stream(bytes, "a.264");
  LogCapture log;
  for (const char* id : {"ffmpeg:h264_videotoolbox", "ffmpeg:h264_mediacodec", "ffmpeg:h264_vaapi"}) {
    CAPTURE(id);
    ovt_Decoder* dec = nullptr;
    const ovt_status st = ovt_decoder_open_with(stream.stream, id, &dec);
    if (st == OVT_OK) {  // this machine has that path: the id is reported back and the pictures are hardware ones
      CHECK(std::string(ovt_decoder_id(dec)) == id);
      ovt_Picture* pic = nullptr;
      REQUIRE(ovt_decoder_next(dec, &pic) == OVT_OK);
      const Picture first(pic);
      const std::string lines = log.text();
      INFO(lines);
      REQUIRE(first.get() != nullptr);
      CHECK(first->hw_decoded == 1);
    } else {
      CHECK(st == OVT_E_UNSUPPORTED);
      CHECK(dec == nullptr);
    }
    ovt_decoder_close(dec);
  }
}

// ---- WI-1.507d (#1207): ovt_decoder_open_ex, OVT_FILM_GRAIN_SKIP and the playback ABI capability ------------------

// libovt-core's own table (core/src/decode/playback_host.cpp reaches it the same way).
extern "C" const ovt_PlaybackDecoderApi* ovt_playback_decoder_v1_builtin(void);

ovt_DecoderOptions software_options(uint8_t film_grain) {
  ovt_DecoderOptions o{};
  o.struct_size = sizeof(o);
  o.prefer_hw = OVT_PLAYBACK_SOFTWARE;
  o.film_grain = film_grain;
  return o;
}

// Every picture of `d` from the start, as framemd5 hashes in display order.
std::vector<std::string> all_md5(ovt_Decoder* d) {
  std::vector<std::string> out;
  for (;;) {
    ovt_Picture* raw = nullptr;
    REQUIRE(ovt_decoder_next(d, &raw) == OVT_OK);
    const Picture pic(raw);
    if (pic.get() == nullptr) {
      return out;
    }
    out.push_back(picture_md5(*pic));
  }
}

TEST_CASE("ovt_decoder_open_ex: argument checks, and the two open functions are its special cases",
          "[decode][fast][third_party]") {
  const Bytes bytes = seed("seed_s_h264_baseline.bin");
  Stream stream(bytes, "a.264");
  ovt_Decoder* dec = nullptr;
  ovt_DecoderOptions o = software_options(OVT_FILM_GRAIN_APPLY);
  CHECK(ovt_decoder_open_ex(nullptr, &o, &dec) == OVT_E_INVALID_ARG);
  CHECK(ovt_decoder_open_ex(stream.stream, nullptr, &dec) == OVT_E_INVALID_ARG);
  CHECK(ovt_decoder_open_ex(stream.stream, &o, nullptr) == OVT_E_INVALID_ARG);
  o.struct_size = sizeof(o) - 1;  // below the v1 size
  CHECK(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_E_INVALID_ARG);
  o = software_options(OVT_FILM_GRAIN_APPLY);
  o.prefer_hw = 3;
  CHECK(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_E_INVALID_ARG);
  o = software_options(2);  // film_grain out of range
  CHECK(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_E_INVALID_ARG);
  for (const int i : {0, 1}) {
    o = software_options(OVT_FILM_GRAIN_APPLY);
    o.reserved[i] = 1;
    CHECK(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_E_INVALID_ARG);
  }
  CHECK(dec == nullptr);
  SECTION("a larger struct_size is a caller compiled against a later header: accepted, known members read") {
    o = software_options(OVT_FILM_GRAIN_APPLY);
    o.struct_size = sizeof(o) + 64;
    REQUIRE(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_OK);
    CHECK(std::string(ovt_decoder_id(dec)) == "ffmpeg:h264");
    ovt_decoder_close(dec);
  }
  SECTION("decoder_id routes through parse_decoder_id, prefer_hw ignored; an unknown id is DEC-PLUGIN-0001") {
    o = software_options(OVT_FILM_GRAIN_APPLY);
    o.prefer_hw = OVT_PLAYBACK_REQUIRE_HW;
    o.decoder_id = "ffmpeg:h264";
    REQUIRE(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_OK);
    CHECK(std::string(ovt_decoder_id(dec)) == "ffmpeg:h264");
    ovt_decoder_close(dec);
    dec = nullptr;
    o.decoder_id = "dav1d";
    CHECK(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_E_UNSUPPORTED);
    CHECK(dec == nullptr);
    CHECK(std::string(ovt_last_error_json()).find("DEC-PLUGIN-0001") != std::string::npos);
  }
  SECTION("OVT_FILM_GRAIN_SKIP on an H.264 stream is a no-op: the same pictures as ovt_decoder_open") {
    const std::vector<std::string> want = oracle(bytes);
    o = software_options(OVT_FILM_GRAIN_SKIP);
    REQUIRE(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_OK);
    const Decoder d(dec);
    CHECK(all_md5(d.get()) == want);
    CHECK(all_md5(open_software(stream.stream).get()) == want);
  }
}

TEST_CASE("table_can_skip_film_grain: a v1 table (short struct_size) has no caps; the builtin table's bit",
          "[decode][fast]") {
  ovt_PlaybackDecoderApi t{};
  t.struct_size = sizeof(t);
  t.abi_version = OVT_PLAYBACK_ABI_VERSION;
  CHECK_FALSE(ovt::decode::table_can_skip_film_grain(t));
  t.caps = OVT_PLAYBACK_CAP_NO_FILM_GRAIN;
  CHECK(ovt::decode::table_can_skip_film_grain(t));
  // A table compiled against the v1 header ends before `caps`: whatever the memory after it holds is not read.
  t.struct_size = static_cast<uint32_t>(offsetof(ovt_PlaybackDecoderApi, caps));
  CHECK_FALSE(ovt::decode::table_can_skip_film_grain(t));
  t.struct_size = static_cast<uint32_t>(offsetof(ovt_PlaybackDecoderApi, caps)) + 3;  // a torn member: not covered
  CHECK_FALSE(ovt::decode::table_can_skip_film_grain(t));
  // The builtin table declares the cap exactly when its AV1 software decoder honours export_side_data FILM_GRAIN
  // (libdav1d or FFmpeg's native decoder; the libaom-av1 wrapper always applies grain).
  const ovt_PlaybackDecoderApi* builtin = ovt_playback_decoder_v1_builtin();
  REQUIRE(builtin != nullptr);
  CHECK(builtin->struct_size == sizeof(ovt_PlaybackDecoderApi));
  const AVCodec* dav1d = avcodec_find_decoder_by_name("libdav1d");
  CHECK(ovt::decode::table_can_skip_film_grain(*builtin) == (dav1d != nullptr));
}

// WI-1.507d acceptance tests 1 and 2 at the C API: the film-grain seed (recipe of tools/fuzz_seed.py, libaom with
// --denoise-noise-level) decodes without grain to `ffmpeg -export_side_data film_grain` (the grain-less reference,
// §14.5.3) and with grain to plain ffmpeg; a table without the cap, hardware required, fails at open with
// DEC-PLAY-0003.
TEST_CASE("ovt_decoder_open_ex: OVT_FILM_GRAIN_SKIP on AV1 film grain (WI-1.507d AT1, AT2)",
          "[decode][fast][third_party]") {
  const Bytes bytes = seed("seed_s_av1_aom_film_grain.bin");
  Stream stream(bytes, "a.obu");
  const std::vector<std::string> with_grain = oracle(bytes);
  const std::vector<std::string> without_grain = oracle(bytes, AV_CODEC_EXPORT_DATA_FILM_GRAIN);
  REQUIRE(with_grain.size() == without_grain.size());
  REQUIRE(with_grain != without_grain);  // the seed carries grain: the two references differ on at least one frame
  const bool can_skip = ovt::decode::table_can_skip_film_grain(*ovt_playback_decoder_v1_builtin());
  CAPTURE(can_skip);
  ovt_Decoder* dec = nullptr;
  SECTION("default: grain applied, as the libaom test-vector hashes") {
    CHECK(all_md5(open_software(stream.stream).get()) == with_grain);
  }
  SECTION("SKIP: the grain-less reference, or DEC-PLAY-0003 when the table cannot disable grain") {
    ovt_DecoderOptions o = software_options(OVT_FILM_GRAIN_SKIP);
    const ovt_status st = ovt_decoder_open_ex(stream.stream, &o, &dec);
    if (can_skip) {
      REQUIRE(st == OVT_OK);
      const Decoder d(dec);
      CHECK(all_md5(d.get()) == without_grain);
    } else {
      CHECK(st == OVT_E_UNSUPPORTED);
      CHECK(dec == nullptr);
      const std::string err(ovt_last_error_json());
      CHECK(err.find("DEC-PLAY-0003") != std::string::npos);
      CHECK(err.find("cannot disable film grain") != std::string::npos);
    }
  }
  SECTION("SKIP with prefer_hw = 1: the software path only, logged at level 2, no hardware id") {
    LogCapture log;
    ovt_DecoderOptions o = software_options(OVT_FILM_GRAIN_SKIP);
    o.prefer_hw = OVT_PLAYBACK_PREFER_HW;
    const ovt_status st = ovt_decoder_open_ex(stream.stream, &o, &dec);
    INFO(log.text());
    if (can_skip) {
      REQUIRE(st == OVT_OK);
      const Decoder d(dec);
      const std::string id = ovt_decoder_id(d.get());
      CHECK(id.find('_') == std::string::npos);  // "dav1d" or "ffmpeg:av1", never "ffmpeg:av1_<path>"
      CHECK(log.contains("film grain off"));
      CHECK(all_md5(d.get()) == without_grain);
    } else {
      CHECK(st == OVT_E_UNSUPPORTED);
      CHECK(std::string(ovt_last_error_json()).find("DEC-PLAY-0003") != std::string::npos);
    }
  }
  SECTION("SKIP with prefer_hw = 2 is refused at open: hardware AV1 paths apply grain (AT2)") {
    ovt_DecoderOptions o = software_options(OVT_FILM_GRAIN_SKIP);
    o.prefer_hw = OVT_PLAYBACK_REQUIRE_HW;
    CHECK(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_E_UNSUPPORTED);
    CHECK(dec == nullptr);
    const std::string err(ovt_last_error_json());
    CHECK(err.find("DEC-PLAY-0003") != std::string::npos);
    CHECK(err.find("decoder ffmpeg:av1 (hardware) cannot disable film grain") != std::string::npos);
    o.decoder_id = "ffmpeg:av1_vaapi";  // a named hardware path is "required" (prefer_hw 2) and refused the same way
    CHECK(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_E_UNSUPPORTED);
    CHECK(std::string(ovt_last_error_json()).find("decoder ffmpeg:av1_vaapi cannot disable film grain") !=
          std::string::npos);
  }
  SECTION("SKIP with decoder_id = dav1d") {
    if (avcodec_find_decoder_by_name("libdav1d") == nullptr) {
      SKIP("this libavcodec has no libdav1d");
    }
    ovt_DecoderOptions o = software_options(OVT_FILM_GRAIN_SKIP);
    o.decoder_id = "dav1d";
    REQUIRE(ovt_decoder_open_ex(stream.stream, &o, &dec) == OVT_OK);
    const Decoder d(dec);
    CHECK(std::string(ovt_decoder_id(d.get())) == "dav1d");
    CHECK(all_md5(d.get()) == without_grain);
  }
}

// #1550: a hardware table whose path libavcodec rejects at the first packet decodes in software from then on (the real
// VideoToolbox fails like that on a stream it cannot set up) and says so through is_hardware(). The host's id must
// follow: "ffmpeg:h264_videotoolbox" before, "ffmpeg:h264" after, and a pointer ovt_decoder_id returned stays valid.
namespace fallback_table {
const ovt_PlaybackDecoderApi* real = nullptr;
int pictures = 0;  // the fake hardware path "works" until it has produced a picture, then drops to software

const char* info(const ovt_PlaybackDecoder* /*dec*/) {
  return "h264 / videotoolbox";
}
int is_hardware(const ovt_PlaybackDecoder* /*dec*/) {
  return pictures == 0 ? 1 : 0;
}
ovt_status next(ovt_PlaybackDecoder* dec, ovt_PlaybackFrame* out) {
  const ovt_status st = real->next(dec, out);
  if (st == OVT_OK && out->ref != nullptr) {
    ++pictures;
  }
  return st;
}
}  // namespace fallback_table

TEST_CASE("ovt_decoder_id follows a hardware path that fell back to software (#1550)", "[decode][fast][third_party]") {
  const ovt_PlaybackDecoderApi* builtin = ovt_playback_decoder_v1_builtin();
  REQUIRE(builtin != nullptr);
  fallback_table::real = builtin;
  fallback_table::pictures = 0;
  ovt_PlaybackDecoderApi fake = *builtin;
  fake.info = &fallback_table::info;
  fake.is_hardware = &fallback_table::is_hardware;
  fake.next = &fallback_table::next;

  Stream stream(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream/h264.mp4");
  ovt::decode::HostOptions options;
  options.prefer_hw = OVT_PLAYBACK_PREFER_HW;
  options.table = &fake;
  std::unique_ptr<ovt::decode::PlaybackHost> host;
  ovt::decode::HostError err;
  REQUIRE(ovt::decode::PlaybackHost::open(*stream.stream, options, &host, &err) == OVT_OK);
  CHECK(host->id() == "ffmpeg:h264_videotoolbox");
  const char* before = host->id().c_str();
  const std::string before_text = before;

  ovt_Picture* picture = nullptr;
  REQUIRE(host->seek(0, &err) == OVT_OK);
  REQUIRE(host->next(&picture, &err) == OVT_OK);
  REQUIRE(picture != nullptr);
  ovt_picture_release(picture);
  CHECK(host->id() == "ffmpeg:h264");
  CHECK(before_text == "ffmpeg:h264_videotoolbox");  // the earlier pointer's text was not overwritten (it is a member)
  CHECK(std::string(before) == "ffmpeg:h264_videotoolbox");
}

TEST_CASE("deinterleave_semi_planar: NV12 and P010 rows become Cb and Cr planes", "[decode][fast]") {
  // 3 pairs per row, 2 rows, a 4-byte padding at the end of each interleaved row.
  const Bytes nv12 = {1, 2, 3, 4, 5, 6, 0, 0, 0, 0, 7, 8, 9, 10, 11, 12, 0, 0, 0, 0};
  Bytes out;
  ovt::decode::deinterleave_semi_planar(nv12.data(), 10, 3, 2, 1, &out);
  CHECK(out == Bytes{1, 3, 5, 7, 9, 11, 2, 4, 6, 8, 10, 12});
  // P010: 16-bit little-endian samples, 2 pairs per row, 2 rows, no padding.
  const Bytes p010 = {0x01, 0x10, 0x02, 0x20, 0x03, 0x30, 0x04, 0x40, 0x05, 0x50, 0x06, 0x60, 0x07, 0x70, 0x08, 0x80};
  ovt::decode::deinterleave_semi_planar(p010.data(), 8, 2, 2, 2, &out);
  CHECK(out == Bytes{0x01, 0x10, 0x03, 0x30, 0x05, 0x50, 0x07, 0x70, 0x02, 0x20, 0x04, 0x40, 0x06, 0x60, 0x08, 0x80});
}
