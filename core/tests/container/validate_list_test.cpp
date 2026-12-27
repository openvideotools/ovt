// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_container_validate and ovt_container_validate_ex (chapter 12 §12.3.7, WI-1.224g, WI-1.224h, #1485, #1719): the
// rules of the container's format at a §8.5 level as one DiagnosticList, in file order and capped at 10 000 entries
// with the CNT-0112 marker; cancellable through an ovt_Job. The fast cases use committed isobmff-broken files and OBU
// streams built here.

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "container/container.hpp"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/jobs.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

using Bytes = std::vector<uint8_t>;

struct Row {
  std::string code;
  std::string message;
  uint64_t bit_offset = 0;
  bool operator==(const Row&) const = default;
};

Bytes take(ovt_Buffer& b) {
  Bytes v;
  if (b.data != nullptr) {
    v.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  delete[] b.data;  // NOLINT(cppcoreguidelines-owning-memory): ovt_buffer_free() is in the shared library; rule 3a
                    // buffers are new[]
  b = ovt_Buffer{nullptr, 0};
  return v;
}

std::vector<Row> rows(const Bytes& list) {
  flatbuffers::Verifier verifier(list.data(), list.size());
  REQUIRE(verifier.VerifyBuffer<ovt::fb::DiagnosticList>("OVTD"));
  std::vector<Row> out;
  const auto* root = flatbuffers::GetRoot<ovt::fb::DiagnosticList>(list.data());
  if (root->diagnostics() != nullptr) {
    for (const ovt::fb::Diagnostic* d : *root->diagnostics()) {
      out.push_back({d->code()->str(), d->message()->str(), d->span() != nullptr ? d->span()->bit_offset() : 0});
    }
  }
  return out;
}

struct Opened {
  ovt_File handle;
  ovt_Container* c = nullptr;
  ~Opened() { ovt_container_close(c); }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;
  explicit Opened(const Bytes& bytes) : handle{std::make_unique<ovt::io::MemoryFile>(bytes)} {
    REQUIRE(ovt_container_open(&handle, &c) == OVT_OK);
  }
};

// The status and, on OVT_OK, the list of one call.
std::pair<ovt_status, Bytes> validate(ovt_Container* c) {
  ovt_Buffer out{nullptr, 0};
  const ovt_status st = ovt_container_validate(c, &out);
  if (st != OVT_OK) {
    CHECK(out.data == nullptr);
  }
  return {st, take(out)};
}

// The status and, on OVT_OK, the list of one ovt_container_validate_ex call.
std::pair<ovt_status, Bytes> validate_ex(ovt_Container* c, ovt_ValidationLevel level, ovt_Job* job = nullptr) {
  ovt_Buffer out{nullptr, 0};
  const ovt_status st = ovt_container_validate_ex(c, level, job, &out);
  if (st != OVT_OK) {
    CHECK(out.data == nullptr);
    CHECK(out.size == 0);
  }
  return {st, take(out)};
}

Bytes broken(std::string_view name) {
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/corpora/synthetic/isobmff-broken" / name,
                   std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool in_file_order(const std::vector<Row>& r) {
  return std::ranges::is_sorted(
      r, [](const Row& a, const Row& b) { return std::tie(a.bit_offset, a.code) < std::tie(b.bit_offset, b.code); });
}

// The findings `ovt probe --validate` reported before WI-1.224g: every diagnostic on the fully expanded tree, CNT-0007
// excepted, as "<message> (<fourcc> @<offset>)".
// NOLINTNEXTLINE(misc-no-recursion): bounded by the reader's depth limit
void tree_rows(const ovt::fb::BoxNode& n, std::set<std::pair<std::string, std::string>>& out) {
  const uint64_t offset = n.file_span() != nullptr ? n.file_span()->offset() : 0;
  if (n.diagnostics() != nullptr) {
    for (const ovt::fb::Diagnostic* d : *n.diagnostics()) {
      if (d->code()->string_view() != "CNT-0007") {
        out.emplace(d->code()->str(),
                    d->message()->str() + " (" + n.fourcc()->str() + " @" + std::to_string(offset) + ")");
      }
    }
  }
  if (n.children() != nullptr) {
    for (const ovt::fb::BoxNode* c : *n.children()) {
      tree_rows(*c, out);
    }
  }
}

std::set<std::pair<std::string, std::string>> fallback(ovt_Container* c) {
  REQUIRE(ovt_container_expand_all(c, nullptr) == OVT_OK);
  const ovt_Buffer t = ovt_container_tree(c);
  const auto* tree = flatbuffers::GetRoot<ovt::fb::ContainerTree>(t.data);
  std::set<std::pair<std::string, std::string>> out;
  for (const ovt::fb::BoxNode* n : *tree->root()) {
    tree_rows(*n, out);
  }
  return out;
}

}  // namespace

TEST_CASE("ovt_container_validate AT1: the ISOBMFF list is the expanded tree's findings plus the driver's rules",
          "[container][validate][fast]") {
  for (const std::string_view name : {"tkhd_mdhd_duration.mp4", "tkhd_flags_reserved.mp4", "frag_zero_duration.mp4"}) {
    CAPTURE(name);
    const Bytes bytes = broken(name);
    const Opened before(bytes);
    const auto old = fallback(before.c);
    const Opened opened(bytes);
    const auto [st, list] = validate(opened.c);
    REQUIRE(st == OVT_OK);
    const std::vector<Row> r = rows(list);
    CHECK(in_file_order(r));
    std::set<std::pair<std::string, std::string>> now;
    for (const Row& x : r) {
      now.emplace(x.code, x.message);
    }
    // Every finding the old fallback showed is in the list, with the same text.
    for (const auto& f : old) {
      CAPTURE(f.first, f.second);
      CHECK(now.contains(f));
    }
    // Deterministic, and a second call adds nothing (the driver is idempotent).
    CHECK(validate(opened.c).second == list);
  }
  // The driver's own rules are in the list (they never ran for `probe --validate` before).
  const Opened d(broken("tkhd_mdhd_duration.mp4"));
  const std::vector<Row> r = rows(validate(d.c).second);
  CHECK(std::ranges::any_of(r, [](const Row& x) { return x.code == "CNT-1033"; }));
  const Opened f(broken("tkhd_flags_reserved.mp4"));
  const std::vector<Row> rf = rows(validate(f.c).second);
  CHECK(std::ranges::any_of(rf, [](const Row& x) { return x.code == "CNT-1004" && x.message.ends_with(")"); }));
}

TEST_CASE("ovt_container_validate AT1: corpus syn_mp4_frag lists what the old probe fallback showed",
          "[container][validate][needs-corpus]") {
  // syn_mp4_frag is a DASH segment set (its primary file is the MPD): the file validated is the init segment followed
  // by the media segments in manifest order, as `probe AT1 on syn_mp4_frag` joins them.
  const std::filesystem::path dir = ovt::test::corpus_or_skip("syn_mp4_frag").parent_path();
  Bytes bytes;
  for (const char* name : {"seg_init.mp4", "seg_1.m4s", "seg_2.m4s"}) {
    std::ifstream in(dir / name, std::ios::binary);
    REQUIRE(in.good());
    bytes.insert(bytes.end(), std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  const Opened before(bytes);
  const auto old = fallback(before.c);
  const Opened opened(bytes);
  const auto [st, list] = validate(opened.c);
  REQUIRE(st == OVT_OK);
  std::set<std::pair<std::string, std::string>> now;
  for (const Row& x : rows(list)) {
    now.emplace(x.code, x.message);
  }
  for (const auto& f : old) {
    CAPTURE(f.first, f.second);
    CHECK(now.contains(f));
  }
}

TEST_CASE("ovt_container_validate AT2: the OBU walk reports a bad length and a malformed header",
          "[container][validate][obu][fast]") {
  // Section 5: temporal delimiter, a 1-byte sequence header, a temporal delimiter (the three OBUs the detection
  // checks), then a frame OBU whose obu_size (127) overruns the file.
  const Bytes overrun = {0x12, 0x00, 0x0A, 0x01, 0x00, 0x12, 0x00, 0x32, 0x7F, 0x00, 0x00};
  const Opened a(overrun);
  const std::vector<Row> ra = rows(validate(a.c).second);
  REQUIRE(ra.size() == 1);
  CHECK(ra[0].code == "CNT-OBU-0003");
  CHECK(ra[0].bit_offset == uint64_t{8} * 8U);  // the obu_size field after the header byte at 7
  // The same start, then a header byte with the forbidden bit set.
  const Bytes bad = {0x12, 0x00, 0x0A, 0x01, 0x00, 0x12, 0x00, 0x80, 0x00};
  const Opened b(bad);
  const std::vector<Row> rb = rows(validate(b.c).second);
  REQUIRE(rb.size() == 1);
  CHECK(rb[0].code == "CNT-OBU-0004");
  // A clean stream lists nothing; the both-framings stream lists the detection's CNT-OBU-0002 first.
  const Opened clean(Bytes{0x12, 0x00, 0x0A, 0x01, 0x00, 0x12, 0x00});
  CHECK(rows(validate(clean.c).second).empty());
  const Opened both(Bytes{0x0A, 0x04, 0x01, 0x10, 0x00, 0x00, 0x12, 0x00, 0x12, 0x00, 0x00});
  const std::vector<Row> rboth = rows(validate(both.c).second);
  REQUIRE_FALSE(rboth.empty());
  CHECK(rboth[0].code == "CNT-OBU-0002");
  CHECK(in_file_order(rboth));
}

TEST_CASE("ovt_container_validate AT3: a hostile OBU stream gives exactly 10000 entries, the last CNT-0112",
          "[container][validate][obu][fast]") {
  // Annex B: two valid temporal units (a temporal delimiter each, the two the detection checks), then 20 000 units
  // whose only OBU has obu_length 0 (CNT-OBU-0004 each).
  Bytes s = {0x03, 0x02, 0x01, 0x10, 0x03, 0x02, 0x01, 0x10};
  constexpr uint64_t kBad = 20000;
  for (uint64_t i = 0; i < kBad; ++i) {
    s.insert(s.end(), {0x02, 0x01, 0x00});
  }
  const Opened o(s);
  const std::vector<Row> r = rows(validate(o.c).second);
  REQUIRE(r.size() == ovt::container::kMaxListFindings);
  CHECK(std::ranges::all_of(r.begin(), r.end() - 1, [](const Row& x) { return x.code == "CNT-OBU-0004"; }));
  CHECK(r.back().code == "CNT-0112");
  CHECK(r.back().message ==
        "diagnostics list truncated: 9999 shown, " + std::to_string(kBad - 9999) + " further findings not listed");
  CHECK(in_file_order({r.begin(), r.end() - 1}));
}

TEST_CASE("ovt_container_validate AT4: a format without chapter 08 rules is OVT_E_UNSUPPORTED",
          "[container][validate][fast]") {
  const Opened a(Bytes{0x00, 0x00, 0x00, 0x01, 0x09, 0x10, 0x00, 0x00, 0x00, 0x01, 0x09, 0x10});
  REQUIRE(std::string_view(ovt_container_format(a.c)) == "annexb");
  CHECK(validate(a.c).first == OVT_E_UNSUPPORTED);
}

// ---- WI-1.224h: ovt_container_validate_ex (level and job) ----------------------------------------------------------

namespace {

// True when every row of `small` is in `big` at least as many times (`big` and `small` are each in file order).
bool contains_all(std::vector<Row> big, std::vector<Row> small) {
  const auto key = [](const Row& a, const Row& b) {
    return std::tie(a.bit_offset, a.code, a.message) < std::tie(b.bit_offset, b.code, b.message);
  };
  std::ranges::sort(big, key);
  std::ranges::sort(small, key);
  return std::ranges::includes(big, small, key);
}

bool has_code(const std::vector<Row>& r, std::string_view code) {
  return std::ranges::any_of(r, [&](const Row& x) { return x.code == code; });
}

// A progress callback that cancels its job on the first report.
void cancel_on_report(const ovt_JobProgress* /*p*/, void* user) {
  ovt_job_cancel(static_cast<ovt_Job*>(user));
}

}  // namespace

TEST_CASE("ovt_container_validate_ex AT1: the quick list is in the standard list, the standard list in the deep list",
          "[container][validate][fast]") {
  for (const std::string_view name :
       {"syn_mp4_broken_av01_unsized_obu.mp4", "tkhd_mdhd_duration.mp4", "frag_zero_duration.mp4"}) {
    CAPTURE(name);
    const Opened o(broken(name));
    const auto [sq, quick] = validate_ex(o.c, OVT_VALIDATION_QUICK);
    const auto [ss, standard] = validate_ex(o.c, OVT_VALIDATION_STANDARD);
    const auto [sd, deep] = validate_ex(o.c, OVT_VALIDATION_DEEP);
    REQUIRE(sq == OVT_OK);
    REQUIRE(ss == OVT_OK);
    REQUIRE(sd == OVT_OK);
    const std::vector<Row> q = rows(quick);
    const std::vector<Row> s = rows(standard);
    const std::vector<Row> d = rows(deep);
    CHECK(in_file_order(q));
    CHECK(in_file_order(d));
    CHECK(contains_all(s, q));
    CHECK(contains_all(d, s));
    // Quick is groups 0 and 1 only.
    CHECK(std::ranges::all_of(q,
                              [](const Row& x) { return x.code.starts_with("CNT-0") || x.code.starts_with("CNT-1"); }));
    // A list depends on its level alone: after the deep run, a fresh handle's standard and quick lists are the same.
    CHECK(validate_ex(o.c, OVT_VALIDATION_STANDARD).second == standard);
    CHECK(validate_ex(o.c, OVT_VALIDATION_QUICK).second == quick);
    const Opened fresh(broken(name));
    CHECK(validate_ex(fresh.c, OVT_VALIDATION_STANDARD).second == standard);
  }
  // The Deep-only finding: CNT-7009 (an Error) reads sample bytes, so only the deep list has it.
  const Opened u(broken("syn_mp4_broken_av01_unsized_obu.mp4"));
  CHECK(has_code(rows(validate_ex(u.c, OVT_VALIDATION_DEEP).second), "CNT-7009"));
  CHECK_FALSE(has_code(rows(validate_ex(u.c, OVT_VALIDATION_STANDARD).second), "CNT-7009"));
  // A Standard-only group 1 rule: CNT-1033 (the per-track header rules do not run at Quick).
  const Opened t(broken("tkhd_mdhd_duration.mp4"));
  CHECK(has_code(rows(validate_ex(t.c, OVT_VALIDATION_STANDARD).second), "CNT-1033"));
  CHECK_FALSE(has_code(rows(validate_ex(t.c, OVT_VALIDATION_QUICK).second), "CNT-1033"));
}

TEST_CASE("ovt_container_validate_ex AT2: a cancelled job is OVT_E_CANCELLED and leaves the output empty",
          "[container][validate][fast]") {
  ovt_Job* job = nullptr;
  REQUIRE(ovt_job_create(&job) == OVT_OK);
  const Bytes obu = {0x12, 0x00, 0x0A, 0x01, 0x00, 0x12, 0x00, 0x32, 0x7F, 0x00, 0x00};
  for (const Bytes& bytes : {broken("frag_zero_duration.mp4"), broken("tkhd_mdhd_duration.mp4"), obu}) {
    for (const ovt_ValidationLevel level : {OVT_VALIDATION_QUICK, OVT_VALIDATION_STANDARD, OVT_VALIDATION_DEEP}) {
      CAPTURE(level);
      // Cancelled before the call.
      const Opened before(bytes);
      ovt_job_reset(job);
      ovt_job_cancel(job);
      CHECK(validate_ex(before.c, level, job).first == OVT_E_CANCELLED);
      // Cancelled by its first progress report: the next check between boxes, rule passes or OBUs stops the run.
      const Opened during(bytes);
      ovt_job_reset(job);
      ovt_job_set_progress_callback(job, &cancel_on_report, job);
      CHECK(validate_ex(during.c, level, job).first == OVT_E_CANCELLED);
      ovt_job_set_progress_callback(job, nullptr, nullptr);
      // The handle still validates after a cancelled run, with the same list as a fresh one.
      const Opened fresh(bytes);
      CHECK(validate_ex(during.c, level).second == validate_ex(fresh.c, level).second);
    }
  }
  ovt_job_free(job);
}

TEST_CASE("ovt_container_validate_ex AT3: Standard without a job is ovt_container_validate, byte for byte",
          "[container][validate][fast]") {
  Bytes hostile = {0x03, 0x02, 0x01, 0x10, 0x03, 0x02, 0x01, 0x10};
  for (int i = 0; i < 20000; ++i) {
    hostile.insert(hostile.end(), {0x02, 0x01, 0x00});
  }
  const std::vector<Bytes> files = {broken("tkhd_mdhd_duration.mp4"),
                                    broken("tkhd_flags_reserved.mp4"),
                                    broken("frag_zero_duration.mp4"),
                                    broken("syn_mp4_broken_av01_unsized_obu.mp4"),
                                    Bytes{0x12, 0x00, 0x0A, 0x01, 0x00, 0x12, 0x00, 0x80, 0x00},
                                    hostile};
  for (const Bytes& bytes : files) {
    const Opened a(bytes);
    const Opened b(bytes);
    const auto [st, list] = validate(a.c);
    REQUIRE(st == OVT_OK);
    const auto [st_ex, list_ex] = validate_ex(b.c, OVT_VALIDATION_STANDARD);
    REQUIRE(st_ex == OVT_OK);
    CHECK(list_ex == list);
  }
}

TEST_CASE("ovt_container_validate_ex: OBU lists the same at every level; bad arguments",
          "[container][validate][fast]") {
  Bytes hostile = {0x03, 0x02, 0x01, 0x10, 0x03, 0x02, 0x01, 0x10};
  for (int i = 0; i < 20000; ++i) {
    hostile.insert(hostile.end(), {0x02, 0x01, 0x00});
  }
  const Opened o(hostile);
  const Bytes standard = validate_ex(o.c, OVT_VALIDATION_STANDARD).second;
  const std::vector<Row> r = rows(standard);
  REQUIRE(r.size() == ovt::container::kMaxListFindings);  // the same cap at every level
  CHECK(r.back().code == "CNT-0112");
  CHECK(validate_ex(o.c, OVT_VALIDATION_QUICK).second == standard);
  CHECK(validate_ex(o.c, OVT_VALIDATION_DEEP).second == standard);
  // A level outside 0..2, a NULL container or output.
  ovt_Buffer out{nullptr, 0};
  CHECK(ovt_container_validate_ex(o.c, static_cast<ovt_ValidationLevel>(3), nullptr, &out) == OVT_E_INVALID_ARG);
  CHECK(out.data == nullptr);
  CHECK(ovt_container_validate_ex(nullptr, OVT_VALIDATION_STANDARD, nullptr, &out) == OVT_E_INVALID_ARG);
  CHECK(ovt_container_validate_ex(o.c, OVT_VALIDATION_STANDARD, nullptr, nullptr) == OVT_E_INVALID_ARG);
  // A format without rules is OVT_E_UNSUPPORTED at every level.
  const Opened a(Bytes{0x00, 0x00, 0x00, 0x01, 0x09, 0x10, 0x00, 0x00, 0x00, 0x01, 0x09, 0x10});
  CHECK(validate_ex(a.c, OVT_VALIDATION_QUICK).first == OVT_E_UNSUPPORTED);
  CHECK(validate_ex(a.c, OVT_VALIDATION_DEEP).first == OVT_E_UNSUPPORTED);
}
