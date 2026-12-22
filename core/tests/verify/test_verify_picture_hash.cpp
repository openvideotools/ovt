// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.596 part a: picture-hash verification (chapter 14 §14.5.4) over real H.265 streams and a real analysis
// plugin. Every picture of the streams in tests/golden/h265/corrupt/ is decoded through the public analysis API
// (ovt_analysis_frame), its decoded_picture_hash SEI is checked against the plugin's reconstruction with the
// comparator of `ovt verify --hash-sei` (verify::check_picture_hash, WI-4.106), and the VerifyReport is built the way
// the CLI will build it. The three hash types of D.3.19 (MD5, CRC, checksum) each have a clean stream (every picture
// must match) and two corrupted ones: the SEI of picture 17 damaged (only picture 17 may mismatch) and slice data of
// picture 17 damaged (picture 17 and every later picture mismatch, because each references its predecessor).
//
// Parameters (environment, because the plugin registry scans $OVT_PLUGIN_PATH once per process):
//   OVT_VERIFY_PLUGIN_DIR  directory of the plugin library, becomes $OVT_PLUGIN_PATH (required)
//   OVT_VERIFY_PLUGIN      plugin id passed to ovt_analysis_open (required: "de265" or "hm")
//   OVT_VERIFY_CORRUPT_DIR the directory of the streams (default: the compiled-in tests/golden/h265/corrupt)
//
// CTest registers one run per plugin that was built (the HM run leaves out the [de265-only] case); a plugin that was
// not built has no test, so no lane that lacks it reports a skip as a pass (core/tests/verify/CMakeLists.txt).

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "analysis/verify_mode.hpp"
#include "api/analysis_internal.hpp"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/syntax/h265/sei.hpp"
#include "ovt/index.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace verify = ovt::analysis::verify;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using ovt::syntax::h265::DecodedPictureHash;

namespace {

constexpr int kPictures = 24;
constexpr int kBadPicture = 17;

std::string env(const char* name, const char* fallback = "") {
  const char* v = std::getenv(name);  // NOLINT(concurrency-mt-unsafe): read-only, single-threaded setup
  return v != nullptr ? v : fallback;
}

// The process registry scans $OVT_PLUGIN_PATH on first use.
const bool g_plugin_path_set = [] {
  const std::string dir = env("OVT_VERIFY_PLUGIN_DIR");
  return !dir.empty() && ::setenv("OVT_PLUGIN_PATH", dir.c_str(), 1) == 0;  // NOLINT(concurrency-mt-unsafe)
}();

fs::path stream_path(std::string_view name) {
  const std::string dir = env("OVT_VERIFY_CORRUPT_DIR", OVT_VERIFY_CORRUPT_DIR);
  return fs::path(dir) / name;
}

Bytes read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return Bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The module objects are linked without ovt_buffer_free(): a caller-owned buffer is a new[] array (api/buffer.cpp).
Bytes take(ovt_Buffer& buf) {
  const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
  Bytes out;
  if (buf.data != nullptr) {
    out.assign(buf.data, buf.data + buf.size);
  }
  buf = ovt_Buffer{nullptr, 0};
  return out;
}

// ---- the stream's decoded_picture_hash SEIs, by decode index
// ---------------------------------------------------------

struct Nal {
  std::size_t begin = 0;  // first byte of the NAL unit header
  std::size_t end = 0;
};

std::vector<Nal> split_annexb(const Bytes& b) {
  std::vector<std::size_t> starts;  // index of the first byte after each 00 00 01
  for (std::size_t i = 0; i + 3 <= b.size(); ++i) {
    if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
      starts.push_back(i + 3);
      i += 2;
    }
  }
  std::vector<Nal> out;
  for (std::size_t k = 0; k < starts.size(); ++k) {
    std::size_t end = k + 1 < starts.size() ? starts[k + 1] - 3 : b.size();
    while (end > starts[k] && b[end - 1] == 0) {  // trailing_zero_8bits and the zero of a 4-byte start code
      --end;
    }
    out.push_back({starts[k], end});
  }
  return out;
}

Bytes rbsp_of(const Bytes& b, const Nal& n) {  // drops the 2-byte header and the emulation prevention bytes
  Bytes out;
  int zeros = 0;
  for (std::size_t i = n.begin + 2; i < n.end; ++i) {
    if (zeros >= 2 && b[i] == 3) {
      zeros = 0;
      continue;
    }
    zeros = b[i] == 0 ? zeros + 1 : 0;
    out.push_back(b[i]);
  }
  return out;
}

// SEI payloadType / payloadSize: a run of 0xFF bytes plus a final byte (D.2.1).
uint32_t read_sei_varint(const Bytes& rbsp, std::size_t& pos) {
  uint32_t v = 0;
  while (pos < rbsp.size() && rbsp[pos] == 0xFF) {
    v += 255;
    ++pos;
  }
  v += rbsp[pos++];
  return v;
}

// D.3.19 payload: hash_type, then per component an MD5 (16 bytes), a CRC (2) or a checksum (4). The streams are 4:2:0, so
// three components.
DecodedPictureHash decode_hash_payload(const uint8_t* payload, std::size_t size) {
  DecodedPictureHash h;
  h.num_components = 3;
  h.hash_type = payload[0];
  const std::size_t each = h.hash_type == 0 ? 16U : (h.hash_type == 1 ? 2U : 4U);
  REQUIRE(size == 1 + 3 * each);
  for (std::size_t c = 0; c < 3; ++c) {
    const uint8_t* p = payload + 1 + c * each;
    if (h.hash_type == 0) {
      std::copy(p, p + 16, h.picture_md5.at(c).begin());
      continue;
    }
    uint32_t v = 0;
    for (std::size_t i = 0; i < each; ++i) {
      v = (v << 8U) | p[i];
    }
    (h.hash_type == 1 ? h.picture_crc : h.picture_checksum).at(c) = v;
  }
  return h;
}

// D.2.19: payloadType 132.
std::optional<DecodedPictureHash> parse_hash_sei(const Bytes& rbsp) {
  std::size_t pos = 0;
  while (pos + 2 < rbsp.size()) {
    const uint32_t type = read_sei_varint(rbsp, pos);
    const uint32_t size = read_sei_varint(rbsp, pos);
    if (pos + size > rbsp.size()) {
      return std::nullopt;
    }
    if (type == 132) {
      return decode_hash_payload(&rbsp[pos], size);
    }
    pos += size;
  }
  return std::nullopt;
}

// Decode index -> SEI hash. A picture starts at a VCL unit with first_slice_segment_in_pic_flag = 1; a suffix SEI
// (type 40) belongs to the picture before it, a prefix SEI (type 39) to the one after it.
std::map<int, DecodedPictureHash> stream_hashes(const Bytes& b) {
  std::map<int, DecodedPictureHash> out;
  std::optional<DecodedPictureHash> pending;
  int pic = -1;
  for (const Nal& n : split_annexb(b)) {
    if (n.end - n.begin < 3) {
      continue;
    }
    const unsigned type = (b[n.begin] >> 1U) & 0x3FU;
    if (type < 32 && (b[n.begin + 2] & 0x80U) != 0) {
      ++pic;
      if (pending) {
        out[pic] = *pending;
        pending.reset();
      }
    } else if (type == 40 && pic >= 0) {
      if (auto h = parse_hash_sei(rbsp_of(b, n))) {
        out[pic] = *h;
      }
    } else if (type == 39) {
      pending = parse_hash_sei(rbsp_of(b, n));
    }
  }
  return out;
}

// ---- one stream through the analysis API and the comparator
// ----------------------------------------------------------

struct Opened {
  explicit Opened(Bytes bytes) {
    REQUIRE(g_plugin_path_set);
    file.file = std::make_unique<ovt::io::MemoryFile>(std::move(bytes), "stream.265");
    REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    (void)take(index);
    const std::string plugin = env("OVT_VERIFY_PLUGIN");
    REQUIRE_FALSE(plugin.empty());
    REQUIRE(ovt_analysis_open(stream, plugin.c_str(), &analysis) == OVT_OK);
  }
  ~Opened() {
    ovt_analysis_close(analysis);
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;

  ovt_File file;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Analysis* analysis = nullptr;
};

struct Outcome {
  std::map<int, verify::FrameResult> frames;  // decode index -> result of the hash check
  std::vector<uint8_t> report;                // the VerifyReport buffer
  std::string json;
};

// What `ovt verify --hash-sei` does per picture (chapter 12 §12.2.12): frame analysis with the reconstruction planes,
// then check_picture_hash against the picture's SEI.
Outcome verify_stream(std::string_view name) {
  const Bytes bytes = read_file(stream_path(name));
  const std::map<int, DecodedPictureHash> hashes = stream_hashes(bytes);
  REQUIRE(hashes.size() == kPictures);  // every picture carries a hash: no `absent` in this set

  Opened o(bytes);
  const std::string plugin = ovt_analysis_plugin_id(o.analysis);
  constexpr uint32_t kReconstruction = 1U << static_cast<unsigned>(ovt::fb::PlaneStage::Reconstruction);
  Outcome out;
  verify::ReportBuilder report("hash_sei", plugin, "", 0);
  for (const auto& [d, sei] : hashes) {
    CAPTURE(d);
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_analysis_frame(o.analysis, d, kReconstruction, nullptr, &buf) == OVT_OK);
    const Bytes fa = take(buf);
    verify::FrameInput input;
    input.frame_analysis = fa;
    input.plugin_id = plugin;
    input.plane = [&o](std::string_view blob_id) -> std::optional<ovt::model::PlaneView> {
      ovt_PlaneView v{};
      const std::string id(blob_id);
      if (ovt_analysis_plane(o.analysis, id.c_str(), &v) != OVT_OK || v.data == nullptr) {
        return std::nullopt;
      }
      ovt::model::PlaneView p;
      p.data = v.data;
      p.width = v.width;
      p.height = v.height;
      p.stride_bytes = v.stride_bytes;
      p.bit_depth = v.bit_depth;
      p.sample_bytes = v.sample_bytes;
      p.format = v.sample_bytes == 1 ? ovt::model::SampleFormat::U8 : ovt::model::SampleFormat::U16LE;
      p.plane = v.plane;
      p.stage = v.stage;
      return p;
    };
    verify::FrameResult r;
    verify::check_picture_hash(input, sei, r);
    report.add_frame(r);
    out.frames.emplace(d, std::move(r));
  }
  out.report = report.finish();
  out.json = verify::report_json(out.report);
  return out;
}

// The pictures whose hash check failed.
std::vector<int> failed(const Outcome& o) {
  std::vector<int> bad;
  for (const auto& [d, r] : o.frames) {
    if (r.hash == verify::CheckStatus::Fail) {
      bad.push_back(d);
    }
  }
  return bad;
}

// The planes whose hash differs between "<kind>:<p0>/<p1>/<p2>" strings (FR-SYN-019: the report shows the plane).
std::vector<std::size_t> differing_planes(const std::string& declared, const std::string& computed) {
  const auto fields = [](const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = s.find(':') + 1;
    while (start <= s.size()) {
      const std::size_t end = std::min(s.find('/', start), s.size());
      out.push_back(s.substr(start, end - start));
      start = end + 1;
    }
    return out;
  };
  const std::vector<std::string> a = fields(declared);
  const std::vector<std::string> b = fields(computed);
  REQUIRE(a.size() == b.size());
  std::vector<std::size_t> planes;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i] != b[i]) {
      planes.push_back(i);
    }
  }
  return planes;
}

constexpr std::string_view kKinds[] = {"md5", "crc", "checksum"};  // NOLINT(*-avoid-c-arrays)

}  // namespace

TEST_CASE("verify picture hash: the parameters are set", "[verify][hash][fast]") {
  REQUIRE(g_plugin_path_set);
  REQUIRE_FALSE(env("OVT_VERIFY_PLUGIN").empty());
  REQUIRE(fs::exists(stream_path("md5_clean.bit")));
}

TEST_CASE("verify picture hash: a clean stream matches on every picture, for MD5, CRC and checksum",
          "[verify][hash][fast]") {
  const std::string_view kind = GENERATE(kKinds[0], kKinds[1], kKinds[2]);
  CAPTURE(kind, env("OVT_VERIFY_PLUGIN"));
  const Outcome o = verify_stream(std::string(kind) + "_clean.bit");
  REQUIRE(o.frames.size() == kPictures);
  for (const auto& [d, r] : o.frames) {
    INFO("picture " << d << " declared " << r.declared_hash << " computed " << r.computed_hash);
    CHECK(r.hash == verify::CheckStatus::Pass);
    CHECK(r.diagnostics.empty());
    CHECK(r.declared_hash == r.computed_hash);
  }
  CHECK(failed(o).empty());
  CHECK(o.json.find("\"VER-0004\"") == std::string::npos);
}

TEST_CASE("verify picture hash: a damaged hash SEI makes exactly that picture mismatch", "[verify][hash][fast]") {
  const std::string_view kind = GENERATE(kKinds[0], kKinds[1], kKinds[2]);
  CAPTURE(kind, env("OVT_VERIFY_PLUGIN"));
  const Outcome o = verify_stream(std::string(kind) + "_sei_f17.bit");
  CHECK(failed(o) == std::vector<int>{kBadPicture});
  const verify::FrameResult& bad = o.frames.at(kBadPicture);
  CHECK_FALSE(bad.ok);
  REQUIRE(bad.diagnostics.size() == 1);
  // SPEC-ASSUMPTION(#1240): the mismatch code is the comparator's VER-0004; chapter 14 names DEC-H265-0001.
  CHECK(bad.diagnostics[0].code == "VER-0004");
  CHECK(bad.declared_hash != bad.computed_hash);
  // corrupt.py flips the first hash byte, which is component 0: the report names plane 0 and no other.
  CHECK(differing_planes(bad.declared_hash, bad.computed_hash) == std::vector<std::size_t>{0});
  CHECK(o.json.find("VER-0004") != std::string::npos);
  CHECK(o.json.find("DEC-H265-0001") == std::string::npos);
}

// Damaged-slice stream: de265 only (tag [de265-only]; core/tests/verify/CMakeLists.txt registers no HM row for it).
// HM asserts on malformed slice data (TDecSlice.cpp:255) and takes the process down; untrusted streams belong to
// de265 (plugins/ovt-plugin-hm/README.md, #442). Reviewer D's ruling on PR #1244 scopes the case this way.
TEST_CASE("verify picture hash: damaged slice data mismatches the picture and every picture that references it",
          "[verify][hash][fast][de265-only]") {
  const std::string_view kind = GENERATE(kKinds[0], kKinds[1], kKinds[2]);
  CAPTURE(kind, env("OVT_VERIFY_PLUGIN"));
  const Outcome o = verify_stream(std::string(kind) + "_slice_f17.bit");
  std::vector<int> want;
  for (int d = kBadPicture; d < kPictures; ++d) {
    want.push_back(d);
  }
  CHECK(failed(o) == want);
  for (int d = 0; d < kBadPicture; ++d) {
    CHECK(o.frames.at(d).hash == verify::CheckStatus::Pass);
  }
}

TEST_CASE("verify picture hash: the report says which check failed", "[verify][hash][fast]") {
  const Outcome clean = verify_stream("md5_clean.bit");
  CHECK(clean.json.find("\"fail\"") == std::string::npos);
  const Outcome bad = verify_stream("md5_sei_f17.bit");
  CHECK(bad.json.find("\"fail\"") != std::string::npos);
  CHECK(bad.json.find("hash_sei") != std::string::npos);
}
