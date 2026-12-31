// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.584 acceptance test 3 at library level: the YUView CSV export of each golden fixture passes
// tools/yuview_csv_lint.py (exit 0) and imports back to the grid the fixture holds. The same check on
// syn_h265_amp_sao_on.265 through `ovt analyze --format yuview` needs the CLI and the HEVC plugin; its command and
// record are in docs/acceptance/wi/WI-2.584.md.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "ovt/cxx/model/yuview_csv.hpp"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

const fs::path kGolden{OVT_GOLDEN_DIR};

Bytes read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

const fb::FrameAnalysis* verified(const Bytes& buffer) {
  flatbuffers::Verifier verifier(buffer.data(), buffer.size());
  REQUIRE(fb::VerifyFrameAnalysisBuffer(verifier));
  return fb::GetFrameAnalysis(buffer.data());
}

template <typename T>
std::vector<T> to_vector(const flatbuffers::Vector<T>* v) {
  return v == nullptr ? std::vector<T>{} : std::vector<T>(v->begin(), v->end());
}

Bytes stream_index(fb::Codec codec) {
  fb::StreamIndexT index;
  index.codec = codec;
  index.schema_version = 1;
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(fb::StreamIndex::Pack(builder, &index));
  return {builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize()};
}

// Runs tools/yuview_csv_lint.py on `csv`: 0 when it exits 0, 1 otherwise, -1 when no interpreter was configured.
int lint(const fs::path& csv) {
#ifdef OVT_PYTHON_EXECUTABLE
  const std::string command = std::string("\"") + OVT_PYTHON_EXECUTABLE + "\" -I \"" + OVT_SOURCE_DIR +
                              "/tools/yuview_csv_lint.py\" \"" + csv.string() + "\"";
  const int status =
      std::system(command.c_str());  // NOLINT(concurrency-mt-unsafe,cert-env33-c): fixed command line, single-threaded
  return status == 0 ? 0 : 1;
#else
  static_cast<void>(csv);
  return -1;
#endif
}

struct Fixture {
  const char* file;
  fb::Codec codec;
};

}  // namespace

TEST_CASE("yuview_csv round trip: the export of each golden fixture lints clean and imports back",
          "[model][yuview][golden][fast]") {
  const std::array<Fixture, 3> fixtures{
      {{"tiny16_hevc.fa", fb::Codec::H265}, {"tiny32_h264.fa", fb::Codec::H264}, {"tiny64_av1.fa", fb::Codec::AV1}}};
  const fs::path dir = fs::temp_directory_path() / "ovt_yuview_roundtrip";
  fs::create_directories(dir);

  for (const Fixture& fixture : fixtures) {
    DYNAMIC_SECTION(fixture.file) {
      const Bytes fa_bytes = read_file(kGolden / fixture.file);
      const fb::FrameAnalysis* original = verified(fa_bytes);
      const Bytes index_bytes = stream_index(fixture.codec);
      const std::vector<const fb::FrameAnalysis*> frames{original};
      ovt::model::YuviewOptions options;
      options.basename = "roundtrip";
      options.fps = 25.0;
      std::ostringstream out;
      ovt::model::write_yuview_csv(out, *flatbuffers::GetRoot<fb::StreamIndex>(index_bytes.data()), frames, options);
      const std::string csv = out.str();
      REQUIRE_FALSE(csv.empty());

      const fs::path path = dir / (std::string(fixture.file) + ".csv");
      std::ofstream(path, std::ios::binary) << csv;
      const int status = lint(path);
      if (status == -1) {
        SKIP("no Python interpreter was found when this test was configured");
      }
      CHECK(status == 0);

      std::istringstream in(csv);
      const Bytes imported_bytes = ovt::model::read_yuview_csv(in, original->frame()->id()->display_index());
      const fb::FrameAnalysis* imported = verified(imported_bytes);
      REQUIRE(imported->grid() != nullptr);
      REQUIRE(original->grid() != nullptr);
      CHECK(imported->grid()->cells_w() == original->grid()->cells_w());
      CHECK(imported->grid()->cells_h() == original->grid()->cells_h());
      CHECK(to_vector(imported->grid()->qp()) == to_vector(original->grid()->qp()));
      CHECK(to_vector(imported->grid()->intra_mode_y()) == to_vector(original->grid()->intra_mode_y()));
      CHECK(to_vector(imported->grid()->intra_mode_c()) == to_vector(original->grid()->intra_mode_c()));
      CHECK(to_vector(imported->grid()->pred()) == to_vector(original->grid()->pred()));
      CHECK(to_vector(imported->grid()->cbf()) == to_vector(original->grid()->cbf()));
    }
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}
