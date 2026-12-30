// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: BSD-2-Clause
//
// WI-2.159b: libaom extension patch 0003 (plugins/ovt-plugin-aom/patches/0003-inspection-hidden-frame-recon.patch) and
// the plugin's Reconstruction planes of hidden frames. The plugin is loaded through the host's PluginRegistry and fed
// like the host feeds it; the oracle is libaom itself (aom_recon_oracle.inc): the reference buffer a frame was written
// to, read back with AV1_GET_REFERENCE right after the frame was decoded, and the output image of shown frames.
// Acceptance test 1's `ovt dump --order decode` half is cli/tests/test_dump_aom_hidden.cpp.

#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/flatbuffers.h>

// libaom, for the oracle decoder (tp::aom_inspection: public API plus the semi-public inspection headers).
#include <aom/aom.h>
#include <aom/aom_decoder.h>
#include <aom/aomdx.h>

#include "av1/decoder/decoder.h"
#include "av1/decoder/inspection.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "aom_recon_oracle.inc"
#include "aom_test_util.inc"
#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace fb = ovt::fb;
using ovt::aom::test::OracleFrame;
using ovt::aom::test::OraclePicture;
using ovt::aom::test::OraclePlane;

namespace {

constexpr uint32_t kReconMask = 1U << static_cast<unsigned>(fb::PlaneStage::Reconstruction);

struct PluginFrame {
  int32_t decode_index = -1;
  bool shown = false;
  OraclePicture recon;  // the Reconstruction planes the plugin handed out, stride padding dropped
  std::vector<std::string> blob_ids;
};

PluginFrame read_frame(const ovt_AnalysisDecoderApi& api, ovt_AnalysisDecoder* dec, ovt_Buffer buf) {
  flatbuffers::Verifier verifier(buf.data, buf.size);
  REQUIRE(fb::VerifyFrameAnalysisBuffer(verifier));
  const fb::FrameAnalysis* fa = fb::GetFrameAnalysis(buf.data);
  PluginFrame out;
  out.decode_index = fa->frame()->id()->decode_index();
  out.shown = fa->frame()->shown();
  for (const fb::PlaneRef* p : *fa->planes()) {
    REQUIRE(p->stage() == fb::PlaneStage::Reconstruction);
    REQUIRE(p->plane() == out.recon.size());
    OraclePlane pl;
    pl.width = p->width();
    pl.height = p->height();
    pl.sample_bytes = p->sample_bytes();
    const uint8_t* data = nullptr;
    size_t size = 0;
    REQUIRE(api.plane(dec, p->blob_id()->c_str(), &data, &size) == OVT_OK);
    const size_t row = size_t{pl.width} * pl.sample_bytes;
    REQUIRE(p->stride_bytes() >= row);
    REQUIRE(size == size_t{p->stride_bytes()} * (pl.height - 1) + row);
    const std::span<const uint8_t> bytes(data, size);
    for (uint32_t y = 0; y < pl.height; ++y) {
      const auto r = bytes.subspan(size_t{p->stride_bytes()} * y, row);
      pl.rows.insert(pl.rows.end(), r.begin(), r.end());
    }
    out.recon.push_back(std::move(pl));
    out.blob_ids.push_back(p->blob_id()->str());
  }
  return out;
}

// Pushes the stream like the host (one OBU per call, hints from the frame OBUs) and pulls Reconstruction.
std::vector<PluginFrame> analyse(const std::vector<ovt::aom::test::TemporalUnit>& tus) {
  ovt::aom::test::Instance inst;
  REQUIRE(inst.status == OVT_OK);
  std::vector<PluginFrame> out;
  int32_t next = 0;
  auto drain = [&] {
    for (;;) {
      ovt_Buffer buf{};
      REQUIRE(inst.api.pull(inst.dec, kReconMask, &buf) == OVT_OK);
      if (buf.data == nullptr) {
        return;
      }
      out.push_back(read_frame(inst.api, inst.dec, buf));
      inst.api.release(inst.dec, buf);
    }
  };
  for (const auto& tu : tus) {
    int32_t cur = -1;
    for (const auto& o : tu) {
      if (o.type == 3 || o.type == 6) {
        cur = next++;
      }
      const int32_t hint = cur >= 0 ? cur : next;
      REQUIRE(inst.api.push(inst.dec, o.bytes.data(), o.bytes.size(), hint, hint) == OVT_OK);
      drain();
    }
  }
  REQUIRE(inst.api.flush(inst.dec) == OVT_OK);
  drain();
  return out;
}

// Every frame with tile data of @p tus: the plugin's Reconstruction equals libaom's reference buffer (hidden frames)
// or output image (shown frames); patch 0003's snapshot equals both. Returns the number of hidden frames.
size_t check_stream(const std::vector<ovt::aom::test::TemporalUnit>& tus) {
  const std::vector<OracleFrame> want = ovt::aom::test::recon_oracle(tus);
  const std::vector<PluginFrame> got = analyse(tus);
  REQUIRE(got.size() == want.size());
  size_t hidden = 0;
  for (size_t i = 0; i < got.size(); ++i) {
    const PluginFrame& g = got[i];
    const OracleFrame& w = want[i];
    INFO("decode index " << w.decode_index << (w.shown ? " (shown)" : " (hidden)"));
    REQUIRE(g.decode_index == w.decode_index);
    REQUIRE(g.shown == w.shown);
    // Patch 0003 itself: the snapshot is the frame as it entered the reference buffers and, for a shown frame, the
    // output image (film grain skipped).
    REQUIRE(!w.snapshot.empty());
    if (!w.reference.empty()) {
      CHECK(w.snapshot == w.reference);
    }
    REQUIRE(g.recon.size() == w.snapshot.size());  // every frame has its Reconstruction, hidden ones included
    if (w.shown) {
      CHECK(w.snapshot == w.output);
      CHECK(g.recon == w.output);
      continue;
    }
    ++hidden;
    REQUIRE(!w.reference.empty());
    CHECK(g.recon == w.reference);
    const std::string d = std::to_string(w.decode_index);
    CHECK(g.blob_ids == std::vector<std::string>{d + "/recon/y", d + "/recon/u", d + "/recon/v"});
  }
  return hidden;
}

}  // namespace

TEST_CASE("WI-2.159b: hidden frames' Reconstruction equals libaom's reference buffer (hidden_altref_64x48)",
          "[fast][third_party]") {
  STATIC_REQUIRE(INSPECTION_HIDDEN_FRAME_RECON == 1);  // the in-tree libaom carries patch 0003
  // The in-tree stream of core/tests/data/av1: 60 decoded frames, 48 shown, 12 hidden.
  const std::filesystem::path file =
      std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/av1/hidden_altref_64x48.ivf";
  REQUIRE(std::filesystem::exists(file));
  CHECK(check_stream(ovt::aom::test::read_ivf(file)) == 12);
}

TEST_CASE("WI-2.159b: hidden frames' Reconstruction equals libaom's reference buffer (libaom vectors)",
          "[fast][third_party][needs-corpus]") {
  // ALTREF + overlay (05-mv) and film grain signalled on hidden frames (23-film_grain-50; 06-mfmv has no hidden frame).
  size_t streams = 0;
  for (const char* id : {"aom_av1_1_b8_05_mv", "aom_av1_1_b8_23_film_grain_50"}) {
    INFO(id);
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      continue;
    }
    ++streams;
    CHECK(check_stream(ovt::aom::test::read_ivf(*path)) > 0);
  }
  if (streams == 0) {
    // Outside CHECK(): a SKIP() thrown inside an assertion expression is reported as a failure.
    static_cast<void>(ovt::test::corpus_or_skip("aom_av1_1_b8_05_mv"));
  }
}
