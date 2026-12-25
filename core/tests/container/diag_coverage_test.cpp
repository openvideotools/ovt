// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The broken-corpus coverage test (chapter 08 §8.5, §8.9.3; FR-CNT-009, FR-CNT-101; WI-1.224). Every manifest entry
// tagged `isobmff-broken` whose files are committed under tests/corpora/synthetic/isobmff-broken/ must make the walk
// plus the validation driver and the brand checks emit the codes of its `expected.diagnostics`, and every code the
// reader emits must be in the registry. WI-1.224a covers the box-level codes; WI-1.224b adds the sample-table and
// sample-layout codes (CNT-2xxx) and the registry-wide ledger: every code of diag_codes.inc is either emitted by a
// committed file or listed, with its owner, in diag_coverage_pending.txt (a shrinking list: a listed code that a file
// now covers fails the test, so the entry is removed in the PR that adds the file). WI-1.224c adds one file per
// remaining ISOBMFF code, and each file raises no Error besides its expected codes. WI-1.224e adds the emitters of the
// rows that had none, empties the ledger's "no emitter yet" section, and keeps their Warnings off valid corpus files
// unless a file's manifest entry declares them.

#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/flatbuffers.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/diagnostics.h"
#include "container/isobmff/box_walk.h"
#include "container/isobmff/brands.h"
#include "container/isobmff/cenc.h"
#include "container/isobmff/edit_list.h"
#include "container/isobmff/fragments.h"
#include "container/isobmff/hdr_summary.h"
#include "container/isobmff/lazy.h"
#include "container/isobmff/sample_table.h"
#include "container/isobmff/tracks.h"
#include "container/isobmff/validate.h"
#include "io/memory_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"
#include "test_support/corpus.h"

namespace {

namespace iso = ovt::container::isobmff;
using ovt::fb::BoxNodeT;

void collect_codes(const BoxNodeT& n, std::set<std::string>& out) {
  for (const auto& d : n.diagnostics) {
    out.insert(d->code);
  }
  for (const auto& c : n.children) {
    collect_codes(*c, out);
  }
}

// Codes of `bytes` after the walk and the Standard-level validation driver (`walk` plus `validate`; the per-box
// findings of the decoders and the tree-level findings of the walk are included).
// How a file is checked: as an HLS segment (BrandOptions::hls_context), and with the §8.4.6 HDR summary.
struct Context {
  bool hls = false;
  bool hdr = false;
};

std::set<std::string> emitted_codes(const std::vector<uint8_t>& bytes, Context ctx = {}) {
  const ovt::io::MemoryFile file(bytes);
  auto r = iso::walk(file);
  iso::validate(r.top_level, iso::ValidationLevel::Standard);
  iso::check_brands(file, r.top_level, iso::ValidationLevel::Standard, {.hls_context = ctx.hls});
  ovt::jobs::Cancel cancel;
  iso::check_sample_layout(file, r.top_level, iso::ValidationLevel::Standard, cancel);
  std::set<std::string> codes;
  const auto add = [&codes](const auto& diagnostics) {
    for (const auto& d : diagnostics) {
      codes.insert(d->code);
    }
  };
  // Per track: the moov sample table, the fragment timeline (§8.4.3) and the edit list with its elst/tfdt check
  // (§8.4.2), as the reader builds them for ovt_container_sample_table / _fragments / _edit_list.
  const auto tracks = iso::build_tracks(file, r.top_level);
  for (size_t i = 0; iso::find_trak(r.top_level, i) != nullptr; ++i) {
    const auto* trak = iso::find_trak(r.top_level, i);
    const auto table = iso::expand_sample_table(file, *trak, cancel);
    add(table->diagnostics);
    if (ctx.hdr) {
      // §8.4.6: the boxes and the probe of the first sync samples, as ovt_container_hdr_metadata runs them.
      add(iso::summarize_hdr(*trak, static_cast<uint32_t>(i + 1), *table, file, {}, cancel).diagnostics);
    }
    if (i >= tracks.size()) {
      continue;
    }
    auto fragments = iso::build_fragments(file, r.top_level,
                                          iso::fragment_track_input(file, r.top_level, *tracks[i], *table), cancel);
    add(fragments.timeline.diagnostics);
    auto edits = iso::build_edit_list(file, r.top_level, i, *table, cancel);
    iso::check_elst_tfdt(edits, fragments);
    add(edits.list->diagnostics);
    // §8.4.4: the encryption map over the moov and fragment samples, as ovt_container_encryption builds it.
    const bool fragmented = !fragments.timeline.fragments.empty();
    auto full_table = std::make_unique<ovt::fb::SampleTableT>(*table);
    iso::append_fragment_samples(*full_table, fragments.timeline, std::move(fragments.samples));
    add(iso::build_encryption_map(file, r.top_level, i, *full_table, fragmented ? &fragments.timeline : nullptr, 0, 0,
                                  cancel)
            ->diagnostics);
  }
  for (const auto& d : r.diagnostics) {
    codes.insert(d->code);
  }
  for (const auto& n : r.top_level) {
    collect_codes(*n, codes);
  }
  return codes;
}

std::vector<uint8_t> read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Two file-name conventions under isobmff-broken/: hls_*.mp4 is checked as an HLS segment (BrandOptions::hls_context,
// CNT-7040/7041) and hdr_*.mp4 also gets the HDR summary (CNT-50xx), which the other files, having no colr, would
// fail with CNT-5007.
std::set<std::string> emitted_codes(const std::filesystem::path& path) {
  const bool broken = path.parent_path().filename() == "isobmff-broken";
  const std::string name = path.filename().string();
  return emitted_codes(read_file(path),
                       {.hls = broken && name.starts_with("hls_"), .hdr = broken && name.starts_with("hdr_")});
}

// Fixtures the coverage test generates instead of committing, each because a committed file would exceed 2 MB raw
// (#1318). They count towards the ledger like the committed files.
std::vector<std::vector<uint8_t>> generated_fixtures() {
  // CNT-0111: an `ftyp` and 1 000 000 empty `free` boxes (8 MB), one box past the walk's node bound.
  std::vector<uint8_t> many{0, 0, 0, 16, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 0, 0};
  many.reserve(many.size() + (8 * iso::kMaxBoxNodes));
  for (uint64_t i = 0; i < iso::kMaxBoxNodes; ++i) {
    many.insert(many.end(), {0, 0, 0, 8, 'f', 'r', 'e', 'e'});
  }
  return {std::move(many)};
}

// True when the text of `file` names `code`, as "CNT-xxxx" or as the DiagCode spelling "CNT_xxxx".
bool names_code(const std::filesystem::path& file, const std::string& code) {
  const std::vector<uint8_t> bytes = read_file(file);
  const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  std::string spelled = code;
  std::ranges::replace(spelled, '-', '_');
  return text.find(code) != std::string_view::npos || text.find(spelled) != std::string_view::npos;
}

// A ledger section named after a test file: exactly one such file exists under core/tests, and it names every code.
void check_test_section(const std::filesystem::path& root, const std::string& file,
                        const std::vector<std::string>& codes) {
  std::vector<std::filesystem::path> hits;
  for (const auto& f : std::filesystem::recursive_directory_iterator(root / "core/tests")) {
    if (f.path().filename() == file) {
      hits.push_back(f.path());
    }
  }
  REQUIRE(hits.size() == 1);  // the section names an existing test file
  for (const auto& code : codes) {
    CAPTURE(code);
    CHECK(names_code(hits[0], code));
  }
}

// True when a source file raises `code`: the DiagCode::CNT_xxxx enumerator or the quoted "CNT-xxxx" string. A
// comment that only mentions the code does not count.
bool raises_code(const std::filesystem::path& file, const std::string& code) {
  const std::vector<uint8_t> bytes = read_file(file);
  const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  std::string spelled = code;
  std::ranges::replace(spelled, '-', '_');
  return text.find("DiagCode::" + spelled) != std::string_view::npos ||
         text.find('"' + code + '"') != std::string_view::npos;
}

// The "no emitter yet" section: no file under core/src but the registry raises its codes.
void check_no_emitter_section(const std::filesystem::path& root, const std::vector<std::string>& codes) {
  for (const auto& f : std::filesystem::recursive_directory_iterator(root / "core/src")) {
    if (!f.is_regular_file() || f.path().filename() == "diag_codes.inc") {
      continue;
    }
    for (const auto& code : codes) {
      CAPTURE(f.path(), code);
      CHECK_FALSE(raises_code(f.path(), code));  // emitted now: move the line to its test's section, or delete it
    }
  }
}

}  // namespace

TEST_CASE("diag_coverage: every committed isobmff-broken file emits the codes its manifest entry expects",
          "[container][isobmff][diag_coverage][fast]") {
  const std::filesystem::path root(OVT_TEST_SOURCE_DIR);
  std::ifstream in(root / "tests/corpora/manifest.json");
  REQUIRE(in.good());
  const auto manifest = nlohmann::json::parse(in);
  size_t checked = 0;
  std::set<std::string> covered;
  for (const auto& entry : manifest.at("entries")) {
    const auto& tags = entry.value("tags", nlohmann::json::array());
    if (std::ranges::find(tags, "isobmff-broken") == tags.end()) {
      continue;
    }
    for (const auto& [name, sha] : entry.at("files").items()) {
      const auto path = root / "tests/corpora/synthetic/isobmff-broken" / name;
      if (!std::filesystem::exists(path)) {
        continue;  // generated by a recipe of a later work item (CMAF, HEVC checks): not committed
      }
      CAPTURE(entry.at("id"), name);
      const auto codes = emitted_codes(path);
      for (const auto& code : entry.at("expected").at("diagnostics")) {
        CAPTURE(code);
        CHECK(codes.contains(code.get<std::string>()));
        covered.insert(code.get<std::string>());
      }
      const auto& expected = entry.at("expected").at("diagnostics");
      for (const auto& code : codes) {
        CAPTURE(code);
        // Nothing is emitted that the registry does not list (SYN-* are syntax-module findings on a box).
        const auto* info = code.starts_with("CNT-") ? ovt::container::diag(code) : nullptr;
        CHECK((!code.starts_with("CNT-") || info != nullptr));
        // Nothing beyond the expected codes, at any severity and SYN-* included (WI-1.224c AT2, reviewer D on #1399):
        // each file has one defect, and its base file raises nothing. Second codes the defect itself implies are in
        // the manifest entry too (make_broken.py ALSO_EXPECTED, the README's "also raises" column).
        CHECK(std::find(expected.begin(), expected.end(), code) != expected.end());
      }
      ++checked;
    }
  }
  CHECK(checked >= 20);  // the entries of recipe 72, committed under isobmff-broken/
  for (const char* code :
       {"CNT-0106", "CNT-1011", "CNT-1012", "CNT-1013", "CNT-1014", "CNT-1015", "CNT-2003", "CNT-2005", "CNT-2006",
        "CNT-2009", "CNT-2010", "CNT-2011", "CNT-2013", "CNT-2016", "CNT-2017", "CNT-7005", "CNT-7010", "CNT-7031"}) {
    CHECK(covered.contains(code));
  }
}

TEST_CASE("diag_coverage: every registry code is emitted by a committed file or is on the pending ledger",
          "[container][isobmff][diag_coverage][fast]") {
  const std::filesystem::path root(OVT_TEST_SOURCE_DIR);
  std::set<std::string> emitted;  // every committed file counts, listed in the manifest or not
  for (const auto& f : std::filesystem::directory_iterator(root / "tests/corpora/synthetic/isobmff-broken")) {
    if (f.path().extension() == ".mp4") {
      emitted.merge(emitted_codes(f.path()));
    }
  }
  for (const auto& bytes : generated_fixtures()) {
    emitted.merge(emitted_codes(bytes));
  }
  // The ledger: one code per line, `#` starts a comment that names the owner of the missing file. A comment line
  // opens a section; a section named after a test file lists codes that test emits (#1318), and the "no emitter yet"
  // section codes nothing in core/src raises yet (the first emitter forces its line out).
  std::ifstream pending_in(root / "core/tests/container/diag_coverage_pending.txt");
  REQUIRE(pending_in.good());
  std::set<std::string> pending;
  std::map<std::string, std::vector<std::string>> sections;
  std::string section;
  for (std::string line; std::getline(pending_in, line);) {
    if (line.starts_with("# ")) {
      section = line.substr(2);
      continue;
    }
    line = line.substr(0, line.find('#'));
    line.erase(std::ranges::remove_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r'; }).begin(),
               line.end());
    if (!line.empty()) {
      CAPTURE(line);
      CHECK(ovt::container::diag(line) != nullptr);  // a typo or a retired code
      CHECK(pending.insert(line).second);            // listed twice
      sections[section].push_back(line);
    }
  }
  for (const auto& [name, codes] : sections) {
    CAPTURE(name);
    if (const auto end = name.find("_test.cpp"); end != std::string::npos && name.find(' ') > end) {
      check_test_section(root, name.substr(0, end + 9), codes);
    } else if (name.starts_with("no emitter yet")) {
      check_no_emitter_section(root, codes);
    }
  }
  size_t covered = 0;
  for (const auto& d : ovt::container::all_diagnostics()) {
    const std::string code(d.code);
    CAPTURE(code);
    if (emitted.contains(code)) {
      ++covered;
      CHECK_FALSE(pending.contains(code));  // covered now: delete the ledger line
    } else {
      CHECK(pending.contains(code));  // add a file under isobmff-broken/ (tools/make_broken.py), or list the owner
    }
  }
  CHECK(covered >= 36);
}

TEST_CASE("diag_coverage: the uncorrupted base file raises no error at the Standard level",
          "[container][isobmff][diag_coverage][fast]") {
  // moov_after_mdat.mp4 is the base file with its boxes in a legal, if not fast-start, order (expected: CNT-0003,
  // Info).
  const auto codes = emitted_codes(std::filesystem::path(OVT_TEST_SOURCE_DIR) /
                                   "tests/corpora/synthetic/isobmff-broken/moov_after_mdat.mp4");
  CHECK(codes.contains("CNT-0003"));
  for (const auto& code : codes) {
    CAPTURE(code);
    const auto* info = ovt::container::diag(code);
    REQUIRE(info != nullptr);
    CHECK(info->severity != ovt::container::Severity::Error);
    CHECK(info->severity != ovt::container::Severity::Fatal);
  }
}

// Calls `check(entry, codes)` for every fetched non-synthetic ISOBMFF/HEIF corpus file of the fast and container-smoke
// lanes (the files a valid-file rule is checked against); returns how many were checked.
template <typename Check>
size_t for_each_clean_isobmff(Check check) {
  const std::filesystem::path root(OVT_TEST_SOURCE_DIR);
  std::ifstream in(root / "tests/corpora/manifest.json");
  REQUIRE(in.good());
  const auto manifest = nlohmann::json::parse(in);
  size_t checked = 0;
  for (const auto& entry : manifest.at("entries")) {
    const auto& containers = entry.value("containers", nlohmann::json::array());
    const auto& tags = entry.value("tags", nlohmann::json::array());
    const bool isobmff = std::ranges::find(containers, "isobmff") != containers.end() ||
                         std::ranges::find(containers, "heif") != containers.end();
    const bool lane =
        std::ranges::find(tags, "fast") != tags.end() || std::ranges::find(tags, "container-smoke") != tags.end();
    if (!isobmff || !lane || entry.value("source", "") == "syn") {
      continue;
    }
    const auto id = entry.at("id").get<std::string>();
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      INFO("corpus file missing: " << id);
      CHECK_FALSE(ovt::test::require_corpora());
      continue;
    }
    CAPTURE(id);
    check(entry, emitted_codes(*path));
    ++checked;
  }
  return checked;
}

TEST_CASE("diag_coverage: no clean ISOBMFF corpus file raises an Error at the Standard level",
          "[container][isobmff][diag_coverage][needs-corpus][fast]") {
  const size_t checked =
      for_each_clean_isobmff([](const nlohmann::json& /*entry*/, const std::set<std::string>& codes) {
        for (const auto& code : codes) {
          if (!code.starts_with("CNT-")) {
            continue;  // syntax-module findings copied onto a box (SYN-*) are chapter 7's, not the container's
          }
          CAPTURE(code);
          const auto* info = ovt::container::diag(code);
          REQUIRE(info != nullptr);
          CHECK(info->severity != ovt::container::Severity::Error);
          CHECK(info->severity != ovt::container::Severity::Fatal);
        }
      });
  if (checked == 0) {
    SKIP("no ISOBMFF corpus file fetched (tools/fetch_corpora.py --tags container-smoke)");
  }
}

TEST_CASE("diag_coverage: chunk offsets near 2^64 neither wrap nor look like an overlap",
          "[container][isobmff][diag_coverage][fast]") {
  const auto codes = emitted_codes(std::filesystem::path(OVT_TEST_SOURCE_DIR) /
                                   "tests/corpora/synthetic/isobmff-broken/co64_near_max.mp4");
  CHECK(codes.contains("CNT-2017"));
  CHECK_FALSE(codes.contains("CNT-2016"));
}

TEST_CASE("diag_coverage: samples without a chunk are no layout spans, but overlapping chunked samples still are",
          "[container][isobmff][diag_coverage][fast]") {
  const std::filesystem::path path(OVT_TEST_SOURCE_DIR "/tests/corpora/synthetic/isobmff-broken/stco_two_chunks.mp4");
  CHECK_FALSE(emitted_codes(path).contains("CNT-2016"));  // 10 chunkless samples, two disjoint chunks
  // The same file with the second chunk moved to start inside the first: the chunked samples overlap (CNT-2016).
  std::ifstream in(path, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const std::array<uint8_t, 4> stco{'s', 't', 'c', 'o'};
  const auto at = std::ranges::search(bytes, stco).begin();
  REQUIRE(at != bytes.end());
  const auto entry = [&](size_t k) {
    return at + 8 + static_cast<std::ptrdiff_t>(4 * k);
  };  // after version/flags, count
  for (size_t b = 0; b < 4; ++b) {
    *(entry(2) + static_cast<std::ptrdiff_t>(b)) = *(entry(1) + static_cast<std::ptrdiff_t>(b));  // chunk 2 := chunk 1
  }
  const ovt::io::MemoryFile file(bytes);
  auto r = iso::walk(file);
  ovt::jobs::Cancel cancel;
  iso::check_sample_layout(file, r.top_level, iso::ValidationLevel::Standard, cancel);
  std::set<std::string> codes;
  for (const auto& n : r.top_level) {
    collect_codes(*n, codes);
  }
  CHECK(codes.contains("CNT-2016"));
}

// WI-1.224d: the layout findings check_sample_layout alone adds to the walked tree (code -> count), with the tables
// built inside the check (no SampleTableSource).
std::map<std::string, int> layout_findings(const std::vector<uint8_t>& bytes) {
  const ovt::io::MemoryFile file(bytes);
  auto r = iso::walk(file);
  ovt::jobs::Cancel cancel;
  iso::check_sample_layout(file, r.top_level, iso::ValidationLevel::Standard, cancel);
  std::map<std::string, int> found;
  for (size_t i = 0; iso::find_trak(r.top_level, i) != nullptr; ++i) {
    for (const auto& d : iso::find_trak(r.top_level, i)->diagnostics) {
      ++found[d->code];
    }
  }
  return found;
}

TEST_CASE("diag_coverage: WI-1.224d AT1 two truns whose data overlap raise CNT-2016 once",
          "[container][isobmff][diag_coverage][fast]") {
  const auto bytes = read_file(
      std::filesystem::path(OVT_TEST_SOURCE_DIR "/tests/corpora/synthetic/isobmff-broken/frag_samples_overlap.mp4"));
  CHECK(layout_findings(bytes) == std::map<std::string, int>{{"CNT-2016", 1}});
  // Through the reader, which hands the check its cached fragment-extended tables: the same single finding.
  const ovt::io::MemoryFile file(bytes);
  iso::IsobmffReader reader(file);
  REQUIRE(reader.open());
  CHECK(reader.validate(iso::ValidationLevel::Standard) == 1);
  // No other Error at the Standard level (the manifest entry expects CNT-2016 alone; the strict check above).
  for (const auto& code : emitted_codes(bytes)) {
    CAPTURE(code);
    CHECK((code == "CNT-2016" || ovt::container::diag(code)->severity != ovt::container::Severity::Error));
  }
}

TEST_CASE("diag_coverage: WI-1.224d AT2 a fragment sample outside every mdat is CNT-4021, not CNT-2017",
          "[container][isobmff][diag_coverage][fast]") {
  // Without data_offset the trun samples start at the moof, outside every mdat payload.
  const auto bytes = read_file(
      std::filesystem::path(OVT_TEST_SOURCE_DIR "/tests/corpora/synthetic/isobmff-broken/trun_no_data_offset.mp4"));
  const auto codes = emitted_codes(bytes);
  CHECK(codes.contains("CNT-4021"));
  CHECK_FALSE(codes.contains("CNT-2017"));
  CHECK_FALSE(layout_findings(bytes).contains("CNT-2017"));
}

// ---- WI-1.224e: the edges of the new emitters, on committed files with one field patched -------------------------

std::vector<uint8_t> broken_bytes(std::string_view name) {
  return read_file(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/corpora/synthetic/isobmff-broken" / name);
}

// The offset of the type field of the first box `fourcc` in `bytes` (the base files hold one of each).
size_t type_at(const std::vector<uint8_t>& bytes, std::string_view fourcc) {
  const auto it = std::search(bytes.begin(), bytes.end(), fourcc.begin(), fourcc.end());
  REQUIRE(it != bytes.end());
  return static_cast<size_t>(it - bytes.begin());
}

void put(std::vector<uint8_t>& bytes, size_t at, std::string_view value) {
  REQUIRE(at + value.size() <= bytes.size());
  std::ranges::copy(value, bytes.begin() + static_cast<std::ptrdiff_t>(at));
}

void put32(std::vector<uint8_t>& bytes, size_t at, uint32_t v) {
  const std::array<char, 4> be = {static_cast<char>(v >> 24U), static_cast<char>(v >> 16U), static_cast<char>(v >> 8U),
                                  static_cast<char>(v)};
  put(bytes, at, std::string_view(be.data(), be.size()));
}

TEST_CASE("diag_coverage: WI-1.224e CNT-1033 allows tkhd and mdhd to differ by one sample duration",
          "[container][isobmff][diag_coverage][fast]") {
  // mdhd: 30 000 ticks at 30 000 Hz (1 s); one sample lasts 1000 ticks (33.3 ms); tkhd is in milliseconds.
  auto bytes = broken_bytes("tkhd_mdhd_duration.mp4");
  CHECK(emitted_codes(bytes).contains("CNT-1033"));
  const size_t duration = type_at(bytes, "tkhd") + 4 + 4 + 16;  // after version/flags and four 32-bit fields
  put32(bytes, duration, 1033);
  CHECK_FALSE(emitted_codes(bytes).contains("CNT-1033"));
  put32(bytes, duration, 1034);
  CHECK(emitted_codes(bytes).contains("CNT-1033"));
  put32(bytes, duration, 0xFFFFFFFFU);  // all ones: duration unknown
  CHECK_FALSE(emitted_codes(bytes).contains("CNT-1033"));
}

TEST_CASE("diag_coverage: WI-1.224e CNT-1035 is a rule for video and audio tracks only",
          "[container][isobmff][diag_coverage][fast]") {
  auto bytes = broken_bytes("tkhd_not_in_movie.mp4");
  CHECK(emitted_codes(bytes).contains("CNT-1035"));
  const size_t handler = type_at(bytes, "hdlr") + 4 + 4 + 4;  // after version/flags and pre_defined
  put(bytes, handler, "soun");
  CHECK(emitted_codes(bytes).contains("CNT-1035"));
  put(bytes, handler, "meta");
  CHECK_FALSE(emitted_codes(bytes).contains("CNT-1035"));
}

// CNT-2032 findings of the first track: in its fragment timeline and in its fragment-extended sample table.
std::pair<size_t, size_t> zero_duration_findings(const std::vector<uint8_t>& bytes) {
  const ovt::io::MemoryFile file(bytes);
  const auto r = iso::walk(file);
  ovt::jobs::Cancel cancel;
  const auto tracks = iso::build_tracks(file, r.top_level);
  REQUIRE(!tracks.empty());
  auto table = iso::expand_sample_table(file, *iso::find_trak(r.top_level, 0), cancel);
  auto built =
      iso::build_fragments(file, r.top_level, iso::fragment_track_input(file, r.top_level, *tracks[0], *table), cancel);
  const auto count = [](const auto& diagnostics) {
    return static_cast<size_t>(std::ranges::count_if(diagnostics, [](const auto& d) { return d->code == "CNT-2032"; }));
  };
  const size_t timeline = count(built.timeline.diagnostics);
  iso::append_fragment_samples(*table, built.timeline, std::move(built.samples));
  return {timeline, count(table->diagnostics)};
}

constexpr std::string_view kTrun = "trun";

TEST_CASE("diag_coverage: WI-1.224e CNT-2032 is one finding per video track and spares a zero last sample",
          "[container][isobmff][diag_coverage][fast]") {
  auto bytes = broken_bytes("frag_zero_duration.mp4");
  CHECK(zero_duration_findings(bytes) == std::pair<size_t, size_t>{1, 1});
  // Each traf's trun: count and data_offset, then 15 (duration, size) rows; the second sample lasts 0, the third 2000.
  std::vector<size_t> truns;
  for (size_t at = type_at(bytes, "trun"); at != std::string_view::npos;) {
    truns.push_back(at + 4 + 4 + 8);
    const auto next =
        std::search(bytes.begin() + static_cast<std::ptrdiff_t>(at + 4), bytes.end(), kTrun.begin(), kTrun.end());
    at = next == bytes.end() ? std::string_view::npos : static_cast<size_t>(next - bytes.begin());
  }
  REQUIRE(truns.size() == 2);
  for (const size_t rows : truns) {
    put32(bytes, rows + 8, 1000);
    put32(bytes, rows + 16, 1000);
  }
  CHECK(zero_duration_findings(bytes) == std::pair<size_t, size_t>{0, 0});
  // The last sample of the first traf lasts 0, but the second traf's tfdt (written for 1000) still moves the DTS on.
  REQUIRE(bytes.size() > type_at(bytes, "tfdt"));
  put32(bytes, truns.front() + size_t{14} * 8, 0);
  CHECK(zero_duration_findings(bytes) == std::pair<size_t, size_t>{0, 0});
  put32(bytes, truns.front() + size_t{14} * 8, 1000);
  // The last sample of the track may last 0: no sample follows it.
  put32(bytes, truns.back() + size_t{14} * 8, 0);
  CHECK(zero_duration_findings(bytes) == std::pair<size_t, size_t>{0, 0});
  // A non-video track is not checked.
  auto audio = broken_bytes("frag_zero_duration.mp4");
  put(audio, type_at(audio, "hdlr") + 4 + 4 + 4, "soun");
  CHECK(zero_duration_findings(audio).first == 0);
}

TEST_CASE("diag_coverage: WI-1.224e a zero stts delta of a moov sample is CNT-2001 and not CNT-2032",
          "[container][isobmff][diag_coverage][fast]") {
  const auto codes = emitted_codes(broken_bytes("stts_zero_delta.mp4"));
  CHECK(codes.contains("CNT-2001"));
  CHECK_FALSE(codes.contains("CNT-2032"));
}

TEST_CASE("diag_coverage: WI-1.224e CNT-2033 needs a first presented CTS other than 0",
          "[container][isobmff][diag_coverage][fast]") {
  auto bytes = broken_bytes("ctts_late_start.mp4");
  CHECK(emitted_codes(bytes).contains("CNT-2033"));
  put32(bytes, type_at(bytes, "ctts") + 4 + 4 + 4 + 4, 0);  // the offset of the single (30, 1000) run
  CHECK_FALSE(emitted_codes(bytes).contains("CNT-2033"));
}

TEST_CASE("diag_coverage: WI-1.224e CNT-6013 needs an all-zero KID of a protected track",
          "[container][isobmff][diag_coverage][fast]") {
  const auto bytes = broken_bytes("tenc_zero_kid.mp4");
  CHECK(emitted_codes(bytes).contains("CNT-6013"));
  const size_t tenc = type_at(bytes, "tenc");
  auto kid = bytes;
  put(kid, tenc + 4 + 4 + 2 + 2 + 15, "\x01");  // the last KID byte
  CHECK_FALSE(emitted_codes(kid).contains("CNT-6013"));
  auto unprotected = bytes;
  put(unprotected, tenc + 4 + 4 + 2, std::string_view("\0", 1));  // default_isProtected 0
  CHECK_FALSE(emitted_codes(unprotected).contains("CNT-6013"));
}

TEST_CASE("diag_coverage: WI-1.224e PIFF signalling alone is not CNT-6011",
          "[container][isobmff][diag_coverage][fast]") {
  const auto codes = emitted_codes(broken_bytes("piff_tenc.mp4"));
  CHECK(codes.contains("CNT-6010"));
  CHECK_FALSE(codes.contains("CNT-6011"));
}

TEST_CASE("diag_coverage: WI-1.224e CNT-1004 marks only flag bits outside a real registry mask",
          "[container][isobmff][diag_coverage][fast]") {
  auto bytes = broken_bytes("tkhd_flags_reserved.mp4");  // tkhd.flags 0x13: 0x10 is outside the mask 0x0F
  CHECK(emitted_codes(bytes).contains("CNT-1004"));
  const size_t tkhd_flags = type_at(bytes, "tkhd") + 4 + 1;  // the 24 bits after the version byte
  put(bytes, tkhd_flags, std::string_view("\0\0\x0f", 3));   // every defined bit (enabled, in movie, preview, aspect)
  CHECK_FALSE(emitted_codes(bytes).contains("CNT-1004"));
  put(bytes, tkhd_flags, std::string_view("\x80\0\x03", 3));  // the top bit only
  CHECK(emitted_codes(bytes).contains("CNT-1004"));
  // mvhd lists no flags in the registry (mask 0xFFFFFF, "do not check", §8.2.10 step 4): any flags pass.
  auto mvhd = broken_bytes("tkhd_mdhd_duration.mp4");
  put(mvhd, type_at(mvhd, "mvhd") + 4 + 1, std::string_view("\0\0\x01", 3));
  CHECK_FALSE(emitted_codes(mvhd).contains("CNT-1004"));
  // The Quick level runs no flag check.
  const ovt::io::MemoryFile file(broken_bytes("tkhd_flags_reserved.mp4"));
  auto r = iso::walk(file);
  iso::validate(r.top_level, iso::ValidationLevel::Quick);
  std::set<std::string> quick;
  for (const auto& n : r.top_level) {
    collect_codes(*n, quick);
  }
  CHECK_FALSE(quick.contains("CNT-1004"));
}

size_t count_code(const ovt::fb::BoxNode& n, std::string_view code) {
  size_t found = 0;
  if (n.diagnostics() != nullptr) {
    for (const auto* d : *n.diagnostics()) {
      found += d->code()->string_view() == code ? 1U : 0U;
    }
  }
  if (n.children() != nullptr) {
    for (const auto* c : *n.children()) {
      found += count_code(*c, code);
    }
  }
  return found;
}

size_t count_in_tree(const std::vector<uint8_t>& buf, std::string_view code) {
  const auto* tree = flatbuffers::GetRoot<ovt::fb::ContainerTree>(buf.data());
  size_t found = 0;
  for (const auto* n : *tree->root()) {
    found += count_code(*n, code);
  }
  return found;
}

TEST_CASE("diag_coverage: WI-1.224e CNT-0040 is one notice per encrypted track, also after moof expansion",
          "[container][isobmff][diag_coverage][fast]") {
  // The fragmented cenc file with its two moof+mdat pairs repeated 40 times: 80 moofs, more than the walk expands
  // eagerly (kEagerMoofLimit), so the reader defers them until expand().
  auto bytes = broken_bytes("cenc_unprotected.mp4");
  const size_t first_moof = type_at(bytes, "moof") - 4;
  const std::vector<uint8_t> fragments(bytes.begin() + static_cast<std::ptrdiff_t>(first_moof), bytes.end());
  for (int i = 1; i < 40; ++i) {
    bytes.insert(bytes.end(), fragments.begin(), fragments.end());
  }
  const ovt::io::MemoryFile file(bytes);
  iso::IsobmffReader reader(file);
  REQUIRE(reader.open());
  REQUIRE(reader.unexpanded() > 0);
  CHECK(count_in_tree(reader.tree(), "CNT-0040") == 1);
  for (size_t at = first_moof; at + 8 <= bytes.size();) {
    const uint32_t size = (uint32_t{bytes[at]} << 24U) | (uint32_t{bytes[at + 1]} << 16U) |
                          (uint32_t{bytes[at + 2]} << 8U) | bytes[at + 3];
    REQUIRE(size >= 8);
    CHECK(reader.expand(at) == OVT_OK);
    at += size;
  }
  CHECK(reader.unexpanded() == 0);
  CHECK(count_in_tree(reader.tree(), "CNT-0040") == 1);
  static_cast<void>(reader.validate(iso::ValidationLevel::Standard));
  CHECK(count_in_tree(reader.tree(), "CNT-0040") == 1);
  // A track without a sinf raises nothing (encv_no_sinf.mp4 is CNT-6012's file), nor does a clear file.
  CHECK_FALSE(emitted_codes(broken_bytes("encv_no_sinf.mp4")).contains("CNT-0040"));
  CHECK_FALSE(emitted_codes(broken_bytes("tkhd_mdhd_duration.mp4")).contains("CNT-0040"));
}

TEST_CASE("diag_coverage: WI-1.224e no clean ISOBMFF corpus file raises a new Warning it does not declare",
          "[container][isobmff][diag_coverage][needs-corpus][fast]") {
  // The Warning rows of WI-1.224e: a valid file that hits one lists it in its manifest `expected.diagnostics`
  // (the Info rows describe valid files: CNT-1034 anamorphic presentation, CNT-1035 a track not marked in the movie,
  // as MPEG conformance files write it, #1475, CNT-6011 dual PIFF/CENC signalling).
  // CNT-0040 is the encrypted-track notice (#1471): every encrypted corpus file declares it.
  static constexpr std::array<std::string_view, 7> kNew = {"CNT-0040", "CNT-1031", "CNT-1033", "CNT-2032",
                                                           "CNT-2033", "CNT-6012", "CNT-6013"};
  const size_t checked = for_each_clean_isobmff([&](const nlohmann::json& entry, const std::set<std::string>& codes) {
    const auto& declared =
        entry.value("expected", nlohmann::json::object()).value("diagnostics", nlohmann::json::array());
    for (const std::string_view code : kNew) {
      CAPTURE(code);
      const bool listed = std::find(declared.begin(), declared.end(), std::string(code)) != declared.end();
      CHECK(codes.contains(std::string(code)) == listed);  // a declared Warning is expected, not exempted
    }
  });
  if (checked == 0) {
    SKIP("no ISOBMFF corpus file fetched (tools/fetch_corpora.py --tags container-smoke)");
  }
}
