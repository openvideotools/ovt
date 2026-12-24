// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.571b: the ISOBMFF derived views (edit lists, fragment timelines, CENC) against mp4ff (chapter 14 §14.4.7).
// The edit-list and fragment rows are read from the committed `tests/golden/isobmff/<id>.mp4ff-info.json`
// box-tree goldens, for every `fast` ISOBMFF corpus entry that has one; the CENC rows from the `mp4ff_senc` oracle
// goldens under `tests/golden/cenc/` (AT1, #1376).

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/isobmff/box_walk.h"
#include "container/isobmff/edit_list.h"
#include "container/isobmff/sample_table.h"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt/io.h"
#include "ovt_container_generated.h"
#include "test_support/corpus.h"

namespace {

namespace fs = std::filesystem;
namespace iso = ovt::container::isobmff;
using nlohmann::json;

json read_json(const fs::path& path) {
  std::ifstream in(path);
  REQUIRE(in.good());
  return json::parse(in);
}

fs::path source_dir() {
  return fs::path(OVT_TEST_SOURCE_DIR);
}

// The ids of the committed mp4ff-info box-tree goldens, sorted.
std::vector<std::string> mp4ff_golden_ids() {
  std::vector<std::string> ids;
  const std::string suffix = ".mp4ff-info.json";
  for (const auto& e : fs::directory_iterator(source_dir() / "tests/golden/isobmff")) {
    const std::string name = e.path().filename().string();
    if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
      ids.push_back(name.substr(0, name.size() - suffix.size()));
    }
  }
  std::sort(ids.begin(), ids.end());
  return ids;
}

// The 0-based trak ordinal of a golden path such as `moov/trak[2]/edts/elst` (`moov/trak/...` = the only trak).
size_t trak_ordinal(const std::string& path) {
  const std::string key = "moov/trak[";
  if (path.rfind(key, 0) != 0) {
    return 0;
  }
  return std::stoul(path.substr(key.size())) - 1;
}

bool ends_with(const std::string& s, const std::string& tail) {
  return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

struct GoldenTrun {
  std::optional<int64_t> data_offset;
  size_t sample_count = 0;
};
struct GoldenTraf {
  uint32_t track_id = 0;
  std::optional<uint64_t> tfdt;
  std::vector<GoldenTrun> truns;
};

// The trafs of the golden in file order, with the track_ID of their tfhd.
std::vector<GoldenTraf> golden_trafs(const json& golden) {
  std::vector<GoldenTraf> out;
  for (const auto& box : golden) {
    const std::string path = box.at("path").get<std::string>();
    const json fields = box.value("fields", json::object());
    if (ends_with(path, "/traf")) {
      out.emplace_back();
    } else if (out.empty()) {
      continue;
    } else if (ends_with(path, "/tfhd")) {
      out.back().track_id = fields.at("track_ID").get<uint32_t>();
    } else if (ends_with(path, "/tfdt")) {
      out.back().tfdt = fields.at("baseMediaDecodeTime").get<uint64_t>();
    } else if (path.find("/trun") != std::string::npos && path.rfind('/') == path.find("/trun")) {
      GoldenTrun t;
      if (fields.contains("data_offset")) {
        t.data_offset = fields.at("data_offset").get<int64_t>();
      }
      t.sample_count = fields.at("sample_count").get<size_t>();
      out.back().truns.push_back(t);
    }
  }
  return out;
}

struct Opened {
  ovt_File* f = nullptr;
  ovt_Container* c = nullptr;
  explicit Opened(const fs::path& path) {
    REQUIRE(ovt_file_open(path.string().c_str(), &f) == OVT_OK);
    REQUIRE(ovt_container_open(f, &c) == OVT_OK);
  }
  ~Opened() {
    ovt_container_close(c);
    ovt_file_close(f);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;
};

// track_ID -> track index of ovt_container_track_info.
std::map<uint32_t, int> track_indices(ovt_Container* c) {
  std::map<uint32_t, int> out;
  for (int i = 0; i < ovt_container_track_count(c); ++i) {
    ovt_Buffer b{};
    REQUIRE(ovt_container_track_info(c, i, &b) == OVT_OK);
    out[flatbuffers::GetRoot<ovt::fb::TrackInfo>(b.data)->track_id()] = i;
    delete[] b.data;
  }
  return out;
}

std::unique_ptr<ovt::fb::FragmentTimelineT> fragments_of(ovt_Container* c, int track) {
  ovt_Buffer b{};
  REQUIRE(ovt_container_fragments(c, track, nullptr, &b) == OVT_OK);
  auto t =
      std::unique_ptr<ovt::fb::FragmentTimelineT>(flatbuffers::GetRoot<ovt::fb::FragmentTimeline>(b.data)->UnPack());
  delete[] b.data;
  return t;
}

std::string hex_of(const std::vector<uint8_t>& v) {
  static constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : v) {
    out.push_back(kDigits[b >> 4U]);
    out.push_back(kDigits[b & 15U]);
  }
  return out;
}

// The trafs of `track_id` in the timeline against the golden ones, in file order: tfdt, then per trun the sample
// count and (when mp4ff prints it) the data offset.
void compare_trafs(const ovt::fb::FragmentTimelineT& timeline, uint32_t track_id,
                   const std::vector<const GoldenTraf*>& golden_list) {
  std::vector<const ovt::fb::TrafInfoT*> ovt_trafs;
  for (const auto& f : timeline.fragments) {
    for (const auto& t : f->trafs) {
      if (t->track_id == track_id) {
        ovt_trafs.push_back(t.get());
      }
    }
  }
  REQUIRE(ovt_trafs.size() == golden_list.size());
  for (size_t i = 0; i < golden_list.size(); ++i) {
    CAPTURE(i);
    const GoldenTraf& g = *golden_list[i];
    const ovt::fb::TrafInfoT& t = *ovt_trafs[i];
    CHECK(t.has_tfdt == g.tfdt.has_value());
    if (g.tfdt) {
      CHECK(t.tfdt == *g.tfdt);
    }
    REQUIRE(t.truns.size() == g.truns.size());
    for (size_t k = 0; k < g.truns.size(); ++k) {
      CAPTURE(k);
      CHECK(t.truns[k]->sample_count == g.truns[k].sample_count);
      if (g.truns[k].data_offset) {
        CHECK(t.truns[k]->data_offset == *g.truns[k].data_offset);
      }
    }
  }
}

}  // namespace

TEST_CASE("isobmff views: every edit list equals the mp4ff-info golden",
          "[container][editlist][golden][needs-corpus]") {
  size_t compared = 0;
  for (const std::string& id : mp4ff_golden_ids()) {
    const json golden = read_json(source_dir() / "tests/golden/isobmff" / (id + ".mp4ff-info.json"));
    std::vector<std::pair<std::string, const json*>> elsts;
    for (const auto& box : golden) {
      if (ends_with(box.at("path").get<std::string>(), "/edts/elst")) {
        elsts.emplace_back(box.at("path").get<std::string>(), &box);
      }
    }
    if (elsts.empty()) {
      continue;
    }
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      INFO("corpus file missing: " << id);
      CHECK_FALSE(ovt::test::require_corpora());
      continue;
    }
    const auto file = ovt::io::RandomAccessFile::open(path->string());
    const iso::WalkResult w = iso::walk(*file);
    for (const auto& [box_path, box] : elsts) {
      CAPTURE(id, box_path);
      const size_t ordinal = trak_ordinal(box_path);
      const ovt::fb::BoxNodeT* trak = iso::find_trak(w.top_level, ordinal);
      REQUIRE(trak != nullptr);
      const auto table = iso::expand_sample_table(*file, *trak, ovt::jobs::Cancel::never());
      const auto b = iso::build_edit_list(*file, w.top_level, ordinal, *table, ovt::jobs::Cancel::never());
      REQUIRE(b.has_elst);
      const json& entries = box->at("fields").at("entries");
      REQUIRE(b.list->segments.size() == entries.size());
      for (size_t i = 0; i < entries.size(); ++i) {
        CAPTURE(i);
        const auto& s = *b.list->segments[i];
        const json& g = entries[i];
        CHECK(s.segment_duration == g.at("segment_duration").get<uint64_t>());
        CHECK(s.media_time == g.at("media_time").get<int64_t>());
        const double rate =
            g.at("media_rate_integer").get<double>() + g.at("media_rate_fraction").get<double>() / 65536.0;
        CHECK(s.media_rate == rate);
      }
      ++compared;
    }
  }
  if (ovt::test::require_corpora()) {
    CHECK(compared > 0);
  }
}

TEST_CASE("isobmff views: every fragment timeline equals the mp4ff-info golden",
          "[container][fragments][golden][needs-corpus]") {
  size_t compared = 0;
  for (const std::string& id : mp4ff_golden_ids()) {
    const json golden = read_json(source_dir() / "tests/golden/isobmff" / (id + ".mp4ff-info.json"));
    const std::vector<GoldenTraf> trafs = golden_trafs(golden);
    if (trafs.empty()) {
      continue;
    }
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      INFO("corpus file missing: " << id);
      CHECK_FALSE(ovt::test::require_corpora());
      continue;
    }
    const Opened o(*path);
    const auto tracks = track_indices(o.c);
    std::map<uint32_t, std::vector<const GoldenTraf*>> by_track;
    for (const auto& t : trafs) {
      by_track[t.track_id].push_back(&t);
    }
    for (const auto& [track_id, golden_list] : by_track) {
      CAPTURE(id, track_id);
      const auto it = tracks.find(track_id);
      if (it == tracks.end()) {
        // A fragment-only segment (no moov) has no TrackInfo to address the timeline by.
        INFO("no TrackInfo for the track of these fragments");
        CHECK(tracks.empty());
        continue;
      }
      compare_trafs(*fragments_of(o.c, it->second), track_id, golden_list);
      ++compared;
    }
  }
  if (ovt::test::require_corpora()) {
    CHECK(compared > 0);
  }
}

TEST_CASE("isobmff views: syn_mp4_cenc_cbcs senc IVs and subsamples equal the mp4ff golden (WI-1.571b AT1)",
          "[container][cenc][golden][needs-corpus]") {
  // The entry's files sit side by side; the primary one is syn_mp4_elst.mp4 (recipe 20 (a)).
  const auto primary = ovt::test::corpus_or_skip("syn_mp4_edit_list_frag_cenc");
  const fs::path path = primary.parent_path() / "syn_mp4_cenc_cbcs.mp4";
  if (!fs::is_regular_file(path)) {
    INFO("corpus file missing: syn_mp4_cenc_cbcs.mp4");
    CHECK_FALSE(ovt::test::require_corpora());
    SKIP("syn_mp4_cenc_cbcs.mp4 is not in the corpus cache");
  }
  const json golden = read_json(source_dir() / "tests/golden/cenc/syn_mp4_cenc_cbcs.mp4ff-senc.json");
  const json& track = golden.at("tracks").at(0);
  const json& samples = track.at("samples");

  const Opened o(path);
  ovt_Buffer b{};
  REQUIRE(ovt_container_encryption(o.c, 0, 0, 0, &b) == OVT_OK);
  const auto info =
      std::unique_ptr<ovt::fb::EncryptionInfoT>(flatbuffers::GetRoot<ovt::fb::EncryptionInfo>(b.data)->UnPack());
  delete[] b.data;
  CHECK(info->scheme_type == "cbcs");
  CHECK(info->default_iv_size == track.at("per_sample_iv_size").get<int>());
  CHECK(hex_of(info->default_kid) == track.at("default_kid").get<std::string>());
  CHECK(hex_of(info->default_constant_iv) == track.at("default_constant_iv").get<std::string>());
  REQUIRE(info->samples.size() == samples.size());
  for (size_t i = 0; i < samples.size(); ++i) {
    CAPTURE(i);
    const auto& s = *info->samples[i];
    const json& g = samples[i];
    // A per-sample IV size of 0 means the senc carries no IV: every sample uses the tenc constant IV.
    const std::string iv = g.at("iv").get<std::string>();
    CHECK(hex_of(s.iv) == (iv.empty() ? track.at("default_constant_iv").get<std::string>() : iv));
    REQUIRE(s.subsamples.size() == g.at("subsamples").size());
    for (size_t k = 0; k < s.subsamples.size(); ++k) {
      CAPTURE(k);
      CHECK(s.subsamples[k]->clear_bytes == g.at("subsamples")[k].at("clear").get<uint32_t>());
      CHECK(s.subsamples[k]->protected_bytes == g.at("subsamples")[k].at("protected").get<uint32_t>());
    }
  }
}
