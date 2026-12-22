// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.507b step 1: ovt_fb_structural_diff (ovt/syntax.h, chapter 12 §12.3.8, #1189) through the shared library: the
// compact JSON of the §6.10 fixture tiny16_hevc.fa with grid.qp[5] edited to 26 and 27 (the `ovt dump --diff` example
// of §12.2.6), the empty result for equal buffers, the escaping of the rendered values and the status codes.

#include <flatbuffers/flatbuffers.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/status.h"
#include "ovt/syntax.h"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
using Bytes = std::vector<std::uint8_t>;

Bytes fixture() {
  std::ifstream in(std::filesystem::path(OVT_GOLDEN_DIR) / "tiny16_hevc.fa", std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// A copy of the fixture with @p edit applied through the object API, finished with the "OVTA" identifier.
Bytes edited(const Bytes& file, const std::function<void(fb::FrameAnalysisT&)>& edit) {
  fb::FrameAnalysisT fa;
  flatbuffers::GetRoot<fb::FrameAnalysis>(file.data())->UnPackTo(&fa);
  edit(fa);
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(fb::FrameAnalysis::Pack(builder, &fa), fb::FrameAnalysisIdentifier());
  return {builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize()};
}

/// A caller-owned buffer released on scope exit, as a C caller would with ovt_buffer_free.
struct Owned {
  ovt_Buffer buf{nullptr, 0};
  Owned() = default;
  ~Owned() { ovt_buffer_free(&buf); }
  Owned(const Owned&) = delete;
  Owned& operator=(const Owned&) = delete;
  Owned(Owned&&) = delete;
  Owned& operator=(Owned&&) = delete;
  [[nodiscard]] std::string_view text() const { return {reinterpret_cast<const char*>(buf.data), buf.size}; }
};

ovt_status diff(const Bytes& a, const Bytes& b, const char* root_type, Owned& out) {
  return ovt_fb_structural_diff(a.data(), a.size(), b.data(), b.size(), root_type, &out.buf);
}

}  // namespace

TEST_CASE("ovt_fb_structural_diff: grid.qp[5] 26 vs 27 and equal buffers (WI-1.507b AT1)", "[api][fast]") {
  const Bytes file = fixture();
  const Bytes a = edited(file, [](fb::FrameAnalysisT& fa) { fa.grid->qp.at(5) = 26; });
  const Bytes b = edited(file, [](fb::FrameAnalysisT& fa) { fa.grid->qp.at(5) = 27; });
  Owned out;
  REQUIRE(diff(a, b, "ovt.fb.FrameAnalysis", out) == OVT_OK);
  CHECK(out.text() ==
        R"({"root_type":"ovt.fb.FrameAnalysis","differences":[{"path":"grid.qp[5]","a":"26","b":"27"}]})");
  CHECK(out.buf.data[out.buf.size] == '\0');

  Owned same;
  REQUIRE(diff(file, file, "FrameAnalysis", same) == OVT_OK);
  CHECK(same.text() == R"({"root_type":"ovt.fb.FrameAnalysis","differences":[]})");

  // The re-packed fixture has another byte layout but the same canonical form.
  const Bytes repacked = edited(file, [](fb::FrameAnalysisT&) {});
  Owned layout;
  REQUIRE(diff(file, repacked, "FrameAnalysis", layout) == OVT_OK);
  CHECK(layout.text() == R"({"root_type":"ovt.fb.FrameAnalysis","differences":[]})");

  // Deterministic (§0.7.5).
  Owned again;
  REQUIRE(diff(a, b, "ovt.fb.FrameAnalysis", again) == OVT_OK);
  CHECK(again.text() == out.text());
}

// structural_diff() renders the string itself (quotes, \" \\ \x0a); the JSON then escapes that rendering once more.
TEST_CASE("ovt_fb_structural_diff: rendered values are JSON-escaped strings", "[api][fast]") {
  const Bytes file = fixture();
  const Bytes b = edited(file, [](fb::FrameAnalysisT& fa) {
    fa.plugin_id = "a\"b\\c\n";
    fa.frame->type = fb::FrameType::P;
  });
  Owned out;
  REQUIRE(diff(file, b, "FrameAnalysis", out) == OVT_OK);
  CHECK(out.text() == R"({"root_type":"ovt.fb.FrameAnalysis","differences":[)"
                      R"({"path":"plugin_id","a":"\"ovt-plugin-de265\"","b":"\"a\\\"b\\\\c\\x0a\""},)"
                      R"({"path":"frame.type","a":"I","b":"P"}]})");
}

TEST_CASE("ovt_fb_structural_diff: tables without a file identifier", "[api][fast]") {
  Owned a;
  Owned b;
  REQUIRE(ovt_json_to_fb(R"({"source_hash":"00"})", "StreamIndex", &a.buf) == OVT_OK);
  REQUIRE(ovt_json_to_fb(R"({"source_hash":"01"})", "StreamIndex", &b.buf) == OVT_OK);
  Owned out;
  REQUIRE(ovt_fb_structural_diff(a.buf.data, a.buf.size, b.buf.data, b.buf.size, "StreamIndex", &out.buf) == OVT_OK);
  CHECK(out.text() ==
        R"({"root_type":"ovt.fb.StreamIndex","differences":[{"path":"source_hash[0]","a":"0","b":"1"}]})");
}

TEST_CASE("ovt_fb_structural_diff: status codes", "[api][fast]") {
  const Bytes file = fixture();
  Owned out;
  SECTION("NULL pointers") {
    CHECK(ovt_fb_structural_diff(nullptr, 0, file.data(), file.size(), "FrameAnalysis", &out.buf) == OVT_E_INVALID_ARG);
    CHECK(ovt_fb_structural_diff(file.data(), file.size(), nullptr, 0, "FrameAnalysis", &out.buf) == OVT_E_INVALID_ARG);
    CHECK(ovt_fb_structural_diff(file.data(), file.size(), file.data(), file.size(), nullptr, &out.buf) ==
          OVT_E_INVALID_ARG);
    CHECK(ovt_fb_structural_diff(file.data(), file.size(), file.data(), file.size(), "FrameAnalysis", nullptr) ==
          OVT_E_INVALID_ARG);
  }
  SECTION("an unknown root type") {
    CHECK(diff(file, file, "NoSuchTable", out) == OVT_E_INVALID_ARG);
    CHECK(diff(file, file, "ovt.fb.", out) == OVT_E_INVALID_ARG);
  }
  SECTION("a file identifier that disagrees with the root type") {
    CHECK(diff(file, file, "MetricsReport", out) == OVT_E_INVALID_ARG);  // "OVTA", not "OVTR"
    Bytes plain = file;
    plain.at(4) = 'X';
    CHECK(diff(file, plain, "FrameAnalysis", out) == OVT_E_INVALID_ARG);
  }
  SECTION("a buffer that fails the verifier") {
    const Bytes truncated(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(file.size() / 2));
    CHECK(diff(file, truncated, "FrameAnalysis", out) == OVT_E_CORRUPT);
    CHECK(std::string_view{ovt_last_error_json()}.find("API-0003") != std::string_view::npos);
    const Bytes tiny{1, 2, 3};
    CHECK(diff(tiny, file, "FrameAnalysis", out) == OVT_E_CORRUPT);
  }
  CHECK(out.buf.data == nullptr);
  CHECK(out.buf.size == 0);
}
