// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of ovt_container_open_manifest, the sidx reader and the segment provenance of a virtual-file container
// (chapter 08 §8.6.7, WI-4.210b).

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "container/container.hpp"
#include "container/virtual_file/fetcher.hpp"
#include "container/virtual_file/manifest_open.hpp"
#include "container/virtual_file/segment_cache.hpp"
#include "container/virtual_file/virtual_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/cache.h"
#include "ovt/container.h"
#include "ovt_container_generated.h"
#include "virtual_file_fixture.hpp"

namespace {

using namespace ovt::test::vfile;  // NOLINT(google-build-using-namespace): the fixtures of this directory

vf::OpenOptions options_for(const TempDir& cache_dir, std::shared_ptr<vf::Fetcher> fetcher) {
  return {std::move(fetcher), fresh_cache(cache_dir)};
}

// The ContainerTree of a container handle as a bytes copy.
Bytes tree_of(ovt_Container* c) {
  const ovt_Buffer b = ovt_container_tree(c);
  return {b.data, b.data + b.size};
}

// The tree of the plain file at `path`, as ovt_container_open builds it.
Bytes plain_tree_of(const fs::path& path) {
  ovt_File file;
  file.file = ovt::io::RandomAccessFile::open(path.string());
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open(&file, &c) == OVT_OK);
  const Bytes tree = tree_of(c);
  ovt_container_close(c);
  return tree;
}

// True when the virtual-file container's tree is the concatenated file's tree plus the " [seg N]" labels.
bool tree_matches_concatenation(ovt_Container* c, const fs::path& concatenated) {
  return tree_of(c) == vf::annotate_segments(plain_tree_of(concatenated), *c->virtual_file);
}

std::vector<std::string> top_level_descriptions(const Bytes& tree) {
  std::vector<std::string> out;
  const auto* t = flatbuffers::GetRoot<ovt::fb::ContainerTree>(tree.data());
  for (const auto* n : *t->root()) {
    out.emplace_back(n->description() != nullptr ? n->description()->str() : std::string());
  }
  return out;
}
std::vector<std::string> top_level_fourccs(const Bytes& tree) {
  std::vector<std::string> out;
  const auto* t = flatbuffers::GetRoot<ovt::fb::ContainerTree>(tree.data());
  for (const auto* n : *t->root()) {
    out.emplace_back(n->fourcc()->str());
  }
  return out;
}

}  // namespace

TEST_CASE("parse_sidx reads version 0 and 1 boxes", "[container][virtual_file][fast]") {
  Bytes p0;
  put32(p0, 0);           // version 0 + flags
  put32(p0, 1);           // reference_ID
  put32(p0, 90000);       // timescale
  put32(p0, 1000);        // earliest_presentation_time
  put32(p0, 8);           // first_offset
  put32(p0, 2);           // reserved + reference_count
  put32(p0, 0x80000100);  // type 1, size 256
  put32(p0, 90000);
  put32(p0, 0);
  put32(p0, 300);
  put32(p0, 45000);
  put32(p0, 0);
  const auto idx = vf::parse_sidx(box("sidx", p0));
  REQUIRE(idx);
  CHECK(idx->timescale == 90000);
  CHECK(idx->earliest_presentation_time == 1000);
  CHECK(idx->first_offset == 8);
  REQUIRE(idx->references.size() == 2);
  CHECK(idx->references[0].referenced_size == 256);
  CHECK(idx->references[1].subsegment_duration == 45000);

  Bytes p1;
  put32(p1, 0x01000000);
  put32(p1, 1);
  put32(p1, 1000);
  put64(p1, 0x1'0000'0000ULL);
  put64(p1, 16);
  put32(p1, 1);  // reserved 0, count 1
  put32(p1, 500);
  put32(p1, 1000);
  put32(p1, 0);
  const auto idx1 = vf::parse_sidx(box("sidx", p1));
  REQUIRE(idx1);
  CHECK(idx1->earliest_presentation_time == 0x1'0000'0000ULL);
  CHECK(idx1->first_offset == 16);
  CHECK(idx1->references.size() == 1);

  CHECK_FALSE(vf::parse_sidx(box("free", p0)));
  Bytes truncated = box("sidx", p0);
  truncated.resize(truncated.size() - 6);
  CHECK_FALSE(vf::parse_sidx(truncated));
}

TEST_CASE("a DASH package opens as one virtual file whose tree equals the concatenated file's",
          "[container][virtual_file][fast]") {
  const TempDir t("dash");
  const Bytes all = write_dash_package(t.path);
  const TempDir cache_dir("dashcache");
  ovt_Container* c = nullptr;
  REQUIRE(vf::open_manifest_with((t.path / "manifest.mpd").string(), nullptr,
                                 options_for(cache_dir, std::shared_ptr<vf::Fetcher>(vf::make_local_fetcher())),
                                 &c) == OVT_OK);
  REQUIRE(c != nullptr);
  CHECK(std::string(ovt_container_format(c)) == "isobmff");
  CHECK(ovt_container_size(c) == all.size());

  // The plain concatenation gives the same tree apart from the segment labels.
  write_file(t.path / "concat.mp4", all);
  const auto* vfile = c->virtual_file;
  REQUIRE(vfile != nullptr);
  CHECK(tree_matches_concatenation(c, t.path / "concat.mp4"));

  // `styp` of every media segment stays a top-level node; descriptions carry " [seg N]".
  const Bytes tree = tree_of(c);
  const auto fourccs = top_level_fourccs(tree);
  CHECK(fourccs == std::vector<std::string>{"ftyp", "moov", "styp", "moof", "mdat", "styp", "moof", "mdat", "styp",
                                            "moof", "mdat", "styp", "moof", "mdat"});
  const auto descs = top_level_descriptions(tree);
  CHECK(descs[0].ends_with(" [seg 0]"));
  CHECK(descs[2].ends_with(" [seg 1]"));
  CHECK(descs[11].ends_with(" [seg 4]"));
  CHECK(descs[13].ends_with(" [seg 4]"));

  // ovt_container_segment_for_offset: an offset inside segment 3.
  const auto& map = vfile->segment_map();
  ovt_Buffer json{nullptr, 0};
  REQUIRE(ovt_container_segment_for_offset(c, map[3].logical_offset + 9, &json) == OVT_OK);
  const auto j = nlohmann::json::parse(std::string(reinterpret_cast<const char*>(json.data), json.size));
  delete[] json.data;  // NOLINT(cppcoreguidelines-owning-memory): ovt_buffer_free() is in the shared library; rule 3a
                       // buffers are new[]
  CHECK(j["segment_index"] == 3);
  CHECK(j["offset_in_segment"] == 9);
  CHECK(j["url"].get<std::string>().ends_with("seg3.m4s"));
  CHECK(ovt_container_segment_for_offset(c, all.size(), &json) == OVT_E_INVALID_ARG);

  // The segments are in the cache under sha256(url).
  CHECK(fs::exists(cache_dir.path / "cache" / "segments" / vf::sha256_hex((t.path / "seg2.m4s").string())));
  ovt_container_close(c);
}

TEST_CASE("variant selection of a DASH manifest", "[container][virtual_file][fast]") {
  const TempDir t("select");
  write_dash_package(t.path);
  const TempDir cache_dir("selectcache");
  const auto opts = options_for(cache_dir, std::shared_ptr<vf::Fetcher>(vf::make_local_fetcher()));
  const std::string mpd = (t.path / "manifest.mpd").string();
  ovt_Container* c = nullptr;
  CHECK(vf::open_manifest_with(mpd, "v1", opts, &c) == OVT_OK);
  ovt_container_close(c);
  CHECK(vf::open_manifest_with(mpd, "0", opts, &c) == OVT_OK);
  ovt_container_close(c);
  CHECK(vf::open_manifest_with(mpd, "7", opts, &c) == OVT_E_INVALID_ARG);
  CHECK(c == nullptr);
  CHECK(vf::open_manifest_with(mpd, "nope", opts, &c) == OVT_E_INVALID_ARG);
  CHECK(vf::open_manifest_with((t.path / "absent.mpd").string(), nullptr, opts, &c) == OVT_E_IO);
  write_text(t.path / "junk.txt", "hello");
  CHECK(vf::open_manifest_with((t.path / "junk.txt").string(), nullptr, opts, &c) == OVT_E_CORRUPT);
  CHECK(vf::open_manifest_with("", nullptr, opts, &c) == OVT_E_INVALID_ARG);
}

TEST_CASE("an HLS fMP4 variant opens through its master playlist", "[container][virtual_file][fast]") {
  const TempDir t("hls");
  Bytes all = init_segment();
  write_file(t.path / "v0" / "init.mp4", all);
  std::string media =
      "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-MAP:URI=\"init.mp4\"\n";
  for (uint32_t n = 1; n <= kSegments; ++n) {
    const Bytes seg = media_segment(n, size_t{64} * n);
    write_file(t.path / "v0" / ("s" + std::to_string(n) + ".m4s"), seg);
    all.insert(all.end(), seg.begin(), seg.end());
    media += "#EXTINF:1.0,\ns" + std::to_string(n) + ".m4s\n";
  }
  media += "#EXT-X-ENDLIST\n";
  write_text(t.path / "v0" / "index.m3u8", media);
  write_text(t.path / "master.m3u8", "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=500000,RESOLUTION=320x180\nv0/index.m3u8\n");

  const TempDir cache_dir("hlscache");
  const auto opts = options_for(cache_dir, std::shared_ptr<vf::Fetcher>(vf::make_local_fetcher()));
  for (const char* playlist : {"master.m3u8", "v0/index.m3u8"}) {
    ovt_Container* c = nullptr;
    REQUIRE(vf::open_manifest_with((t.path / playlist).string(), nullptr, opts, &c) == OVT_OK);
    CHECK(ovt_container_size(c) == all.size());
    const auto* vfile = c->virtual_file;
    REQUIRE(vfile != nullptr);
    REQUIRE(vfile->segment_map().size() == 5);
    CHECK(read_all(*vfile) == all);

    // The fragment structure is intact across segments: every tfdt follows the one before it (continuity).
    write_file(t.path / "concat.mp4", all);
    CHECK(tree_matches_concatenation(c, t.path / "concat.mp4"));
    uint64_t expect = 0;
    int seen = 0;
    for (const auto& e : vfile->segment_map()) {
      if (e.is_init) {
        continue;
      }
      Bytes seg(e.length);
      REQUIRE(vfile->read(e.logical_offset, seg.size(), seg.data()) == seg.size());
      const std::string tfdt = "tfdt";
      const auto it = std::search(seg.begin(), seg.end(), tfdt.begin(), tfdt.end());
      REQUIRE(it != seg.end());
      uint64_t bmdt = 0;
      for (int i = 0; i < 8; ++i) {
        bmdt = (bmdt << 8) | *(it + 8 + i);  // after "tfdt" and version/flags
      }
      CHECK(bmdt == expect);
      expect += 1000;
      ++seen;
    }
    CHECK(seen == static_cast<int>(kSegments));
    ovt_container_close(c);
  }
  ovt_Container* c = nullptr;
  CHECK(vf::open_manifest_with((t.path / "master.m3u8").string(), "3", opts, &c) == OVT_E_INVALID_ARG);
}

TEST_CASE("a DASH package served over HTTP opens like the local one", "[container][virtual_file][fast][http]") {
  unsetenv("OVT_OFFLINE");  // NOLINT(concurrency-mt-unsafe): single-threaded test
  const TempDir t("http");
  const Bytes all = write_dash_package(t.path);
  const HttpServer server(t.path);
  if (!server.up()) {
    SKIP("python3 http.server did not start");
  }
  const TempDir cache_dir("httpcache");
  ovt_Container* c = nullptr;
  REQUIRE(vf::open_manifest_with(server.base() + "manifest.mpd", nullptr,
                                 options_for(cache_dir, std::shared_ptr<vf::Fetcher>(vf::make_default_fetcher())),
                                 &c) == OVT_OK);
  CHECK(ovt_container_size(c) == all.size());
  const auto* vfile = c->virtual_file;
  REQUIRE(vfile != nullptr);
  CHECK(read_all(*vfile) == all);

  write_file(t.path / "concat.mp4", all);
  CHECK(tree_matches_concatenation(c, t.path / "concat.mp4"));

  ovt_Buffer json{nullptr, 0};
  REQUIRE(ovt_container_segment_for_offset(c, vfile->segment_map()[3].logical_offset + 1, &json) == OVT_OK);
  const auto j = nlohmann::json::parse(std::string(reinterpret_cast<const char*>(json.data), json.size));
  delete[] json.data;  // NOLINT(cppcoreguidelines-owning-memory): ovt_buffer_free() is in the shared library; rule 3a
                       // buffers are new[]
  CHECK(j["segment_index"] == 3);
  CHECK(j["url"] == server.base() + "seg3.m4s");

  // A byte-range segment (the server may answer 206 or 200) and a missing segment.
  const auto fetcher = vf::make_default_fetcher();
  const auto ranged = fetcher->fetch(server.base() + "seg1.m4s", {8, 20});
  CHECK(ranged.size() == 20);
  CHECK(*fetcher->size(server.base() + "seg1.m4s") == fs::file_size(t.path / "seg1.m4s"));
  CHECK_THROWS_AS(fetcher->fetch(server.base() + "absent.m4s", {}), ovt::io::IoError);
  ovt_container_close(c);
}

TEST_CASE("the C entry point opens a manifest and honours OVT_OFFLINE", "[container][virtual_file][fast][http]") {
  const TempDir t("capi");
  const Bytes all = write_dash_package(t.path);
  const TempDir cache_dir("capicache");
  REQUIRE(ovt_cache_set_dir(cache_dir.path.string().c_str()) == OVT_OK);
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open_manifest((t.path / "manifest.mpd").string().c_str(), nullptr, &c) == OVT_OK);
  CHECK(ovt_container_size(c) == all.size());
  ovt_container_close(c);
  CHECK(ovt_container_open_manifest(nullptr, nullptr, &c) == OVT_E_INVALID_ARG);

  setenv("OVT_OFFLINE", "1", 1);  // NOLINT(concurrency-mt-unsafe): single-threaded test
  CHECK(ovt_container_open_manifest("http://127.0.0.1:9/manifest.mpd", nullptr, &c) == OVT_E_IO);
  CHECK(c == nullptr);
  unsetenv("OVT_OFFLINE");     // NOLINT(concurrency-mt-unsafe): single-threaded test
  ovt_cache_set_dir(nullptr);  // back to the §6.7.1 rule
}
