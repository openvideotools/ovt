// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Golden suite of the StreamIndex (chapter 14 §14.12, WI-1.573 part a): the index of a corpus stream against the
// committed oracle goldens.
//
//  * AV1: every stream with a libaom `inspect` golden (tests/golden/av1/<id>.aom-inspect.json.gz, listed in
//    av1-index.json). `inspect` lists one entry per decoded frame (no show_existing_frame headers) with frame_type,
//    show_frame and frame_number (the display-order distance, i.e. the order hint of the frame). The index frames
//    that are not show_existing_frame headers must be those frames, in that order, with the same type, shown flag
//    and order hint (acceptance test 2 on the hidden/show-existing stream).
//  * H.265: POC lists of HM live in test_index_h265_rps.cpp, H.264 POC and reference lists of JM in
//    test_index_h264_dpb.cpp; this file adds the stream-level acceptance test 1 (RASL pictures and RAP flags).
//
// WI-1.573 split note (1.0-rc83): part a is this file, part b (WI-1.573b, bench_index_*) follows. No ovt-index.json
// files are committed: the index is built in-process and compared with the oracle goldens.
//
// Streams come from the corpus cache; a test whose stream is not fetched is skipped (failed under
// OVT_REQUIRE_CORPORA=1).

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "container/format.hpp"
#include "container/ivf.hpp"
#include "container/obu.hpp"
#include "container/split_types.hpp"
#include "index/rap_map.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/cxx/model/validator.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

namespace fb = ovt::fb;
namespace idx = ovt::index;
using Bytes = std::vector<uint8_t>;
using json = nlohmann::json;

constexpr std::array<uint8_t, 32> kHash = {7, 7, 7};

Bytes read_file(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string read_gz(const std::filesystem::path& path) {
  REQUIRE(std::filesystem::exists(path));
  const std::string cmd = "gzip -dc '" + path.string() + "'";
  std::unique_ptr<FILE, int (*)(FILE*)> pipe(popen(cmd.c_str(), "r"),  // NOLINT(cert-env33-c): fixed command
                                             pclose);
  REQUIRE(pipe != nullptr);
  std::string text;
  std::array<char, 65536> chunk{};
  size_t n = 0;
  while ((n = std::fread(chunk.data(), 1, chunk.size(), pipe.get())) > 0) {
    text.append(chunk.data(), n);
  }
  return text;
}

const fb::StreamIndex& root(const Bytes& index) {
  return *flatbuffers::GetRoot<fb::StreamIndex>(index.data());
}

void check_valid(const Bytes& index) {
  for (const auto& v : ovt::model::validate_stream_index(index)) {
    FAIL_CHECK(v.rule << ": " << v.message << " at " << v.path);
  }
}

size_t count_code(const fb::StreamIndex& si, std::string_view code) {
  if (si.diagnostics() == nullptr) {
    return 0;
  }
  return static_cast<size_t>(std::ranges::count_if(
      *si.diagnostics(), [code](const fb::Diagnostic* d) { return d->code()->string_view() == code; }));
}

idx::UnitInput input_of(const ovt::syntax::ScannedUnit& u) {
  idx::UnitInput in;
  in.file_offset = u.file_offset;
  in.bytes = u.bytes;
  in.prefix_span = u.prefix_span;
  in.sample_index = u.container_sample_index;
  in.temporal_unit_start = u.temporal_unit_start;
  return in;
}

// ---- AV1 -----------------------------------------------------------------------------------------------------------

// The first `max_tus` temporal units of an IVF file as one Section 5 OBU stream; empty when the file is not IVF.
Bytes ivf_prefix(const std::filesystem::path& path, size_t max_tus) {
  const Bytes data = read_file(path);
  if (data.size() < 4 || std::string_view(reinterpret_cast<const char*>(data.data()), 4) != "DKIF") {
    return {};
  }
  const ovt::io::MemoryFile file(data, path.filename().string());
  const auto ivf = ovt::container::ivf::parse(file);
  REQUIRE(ivf.has_value());
  Bytes out;
  for (size_t i = 0; i < ivf->frames.size() && i < max_tus; ++i) {
    const auto& fr = ivf->frames[i];
    REQUIRE(fr.size == fr.declared_size);
    const auto* begin = data.data() + fr.payload_offset();
    out.insert(out.end(), begin, begin + fr.size);
  }
  return out;
}

// The first `max_tus` temporal units of a raw AV1 OBU file (§8.6.4) as one Section 5 stream: a Section 5 OBU is copied
// as it is; an Annex B OBU without obu_has_size_field gets the flag and an obu_size. Empty when the file is no OBU
// stream.
Bytes obu_prefix(const Bytes& data, size_t max_tus) {
  const auto detected = ovt::container::obu_detect(data, data.size());
  if (detected.framing == ovt::container::ObuFraming::NotAv1) {
    return {};
  }
  Bytes out;
  ovt::container::ObuVisitor visitor;
  visitor.on_obu = [&](const ovt::container::ObuNode& n) {
    if (n.temporal_unit_index >= max_tus) {
      return;
    }
    const auto* obu = data.data() + n.file_span.offset;
    if (n.header.has_size_field) {
      out.insert(out.end(), obu, obu + n.file_span.length);
      return;
    }
    const size_t header = n.header.header_bytes;
    out.push_back(static_cast<uint8_t>(obu[0] | 0x02U));  // obu_has_size_field
    out.insert(out.end(), obu + 1, obu + header);
    ovt::container::append_leb128(out, n.obu_size);
    out.insert(out.end(), obu + header, obu + header + n.obu_size);
  };
  std::vector<ovt::container::Finding> findings;
  static_cast<void>(ovt::container::obu_walk(data, 0, detected.framing, visitor,
                                             [&](const ovt::container::Finding& f) { findings.push_back(f); }));
  CHECK(findings.empty());
  return out;
}

// The first `max_tus` samples of the first track of an ISOBMFF file, one temporal unit each (AV1-in-ISOBMFF §2.4),
// as one Section 5 stream.
Bytes isobmff_prefix(const Bytes& data, size_t max_tus) {
  ovt_File handle{std::make_unique<ovt::io::MemoryFile>(data)};
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open(&handle, &c) == OVT_OK);
  const std::unique_ptr<ovt_Container, decltype(&ovt_container_close)> owner(c, &ovt_container_close);
  ovt_Buffer b{nullptr, 0};
  REQUIRE(ovt_container_sample_table(c, 0, 0, static_cast<uint32_t>(max_tus), &b) == OVT_OK);
  const std::unique_ptr<const uint8_t[]> table(b.data);  // NOLINT(*-avoid-c-arrays): a new[] buffer (rule 3a)
  const auto* t = flatbuffers::GetRoot<fb::SampleTable>(b.data);
  Bytes out;
  REQUIRE(t->offset() != nullptr);
  REQUIRE(t->size() != nullptr);
  for (flatbuffers::uoffset_t i = 0; i < t->offset()->size() && i < max_tus; ++i) {
    const uint64_t at = t->offset()->Get(i);
    const uint64_t n = t->size()->Get(i);
    REQUIRE(at + n <= data.size());
    out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(at),
               data.begin() + static_cast<std::ptrdiff_t>(at + n));
  }
  return out;
}

// The containers the manifest lists for `id` (tests/corpora/manifest.json `containers`).
std::vector<std::string> manifest_containers(std::string_view id) {
  static const json manifest = [] {
    std::ifstream in(std::filesystem::path(OVT_GOLDEN_AV1_DIR) / ".." / ".." / "corpora" / "manifest.json");
    REQUIRE(in.good());
    return json::parse(in);
  }();
  for (const json& e : manifest.at("entries")) {
    if (e.at("id") == id) {
      return e.value("containers", std::vector<std::string>{});
    }
  }
  return {};
}

Bytes index_section5(const Bytes& stream) {
  idx::StreamIndexBuilder b(idx::BuilderOptions{fb::Codec::AV1});
  ovt::syntax::scan_obu_low_overhead(
      stream, 0, ovt::syntax::kNoContainerSample, ovt::syntax::ObuSpanKind::Section5Stream,
      [&b](const ovt::syntax::ScannedUnit& u) { b.add_unit(input_of(u)); },
      [&b](const ovt::syntax::ScanDiagnostic& d) { b.add_scan_diagnostic(d); });
  const flatbuffers::DetachedBuffer finished = b.finish(kHash);
  Bytes index(finished.data(), finished.data() + finished.size());
  return index;
}

// libaom frame_type (0 KEY, 1 INTER, 2 INTRA_ONLY, 3 S_FRAME) as the index names it.
fb::FrameType av1_type(int64_t frame_type) {
  switch (frame_type) {
    case 0:
      return fb::FrameType::Key;
    case 1:
      return fb::FrameType::Inter;
    case 2:
      return fb::FrameType::IntraOnly;
    case 3:
      return fb::FrameType::Switch;
    default:
      return fb::FrameType::Unknown;
  }
}

// Acceptance test 2 of WI-1.573 on any AV1 index: display_order holds exactly the shown frames (a frame shown by
// show_existing_frame counts as the frame that shows it), and every show_existing_of points to an earlier hidden frame.
void check_hidden_and_show_existing(const fb::StreamIndex& si) {
  size_t shown = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    const int32_t d = f->id()->decode_index();
    CAPTURE(d);
    if (f->shown()) {
      ++shown;
    }
    if (f->show_existing_of() >= 0) {
      CHECK(f->show_existing_of() < d);
      CHECK_FALSE(si.frames()->Get(static_cast<uint32_t>(f->show_existing_of()))->shown());
    }
  }
  CHECK(si.display_order()->size() == shown);
  std::set<int32_t> seen;
  for (const int32_t d : *si.display_order()) {
    CHECK(seen.insert(d).second);
    CHECK(si.frames()->Get(static_cast<uint32_t>(d))->shown());
  }
}

enum class Compared : uint8_t { Done, Absent, NotRead };

// Compares the index of the first temporal units of `id` with its inspect golden.
Compared compare_with_inspect(std::string_view id, const json& entry) {
  const auto path = ovt::test::corpus_path(id);
  if (!path) {
    if (ovt::test::require_corpora()) {
      FAIL("corpus file missing: " << id);
    }
    return Compared::Absent;
  }
  const json& golden_entry = entry.at("goldens").at("aom-inspect");
  const size_t tus = golden_entry.at("temporal_units").get<size_t>();
  // The fetched file may be IVF, a raw OBU stream (Annex B or Section 5) or ISOBMFF: the format sniffer picks the way
  // to its first temporal units. Matroska is the one container this test reads no units from (the container-backed
  // index is container_stream_test.cpp's, WI-1.131), so it is NotRead.
  const Bytes data = read_file(*path);
  const ovt::io::MemoryFile file(data, path->filename().string());
  Bytes stream;
  switch (ovt::container::sniff(file)) {
    case ovt::container::Format::Ivf:
      stream = ivf_prefix(*path, tus);
      break;
    case ovt::container::Format::Obu:
      stream = obu_prefix(data, tus);
      break;
    case ovt::container::Format::Isobmff:
      stream = isobmff_prefix(data, tus);
      break;
    default:
      return Compared::NotRead;
  }
  REQUIRE_FALSE(stream.empty());
  const json golden =
      json::parse(read_gz(std::filesystem::path(OVT_GOLDEN_AV1_DIR) / (std::string(id) + ".aom-inspect.json.gz")));
  const Bytes index = index_section5(stream);
  check_valid(index);
  const fb::StreamIndex& si = root(index);

  std::vector<const fb::FrameInfo*> decoded;
  for (const fb::FrameInfo* f : *si.frames()) {
    if (f->show_existing_of() < 0) {
      decoded.push_back(f);
    }
  }
  const json& frames = golden.at("frames");
  REQUIRE(decoded.size() == frames.size());
  size_t shown_golden = 0;
  size_t shown_index = 0;
  for (size_t i = 0; i < frames.size(); ++i) {
    CAPTURE(id, i);
    const json& h = frames[i].at("header");
    CHECK(decoded[i]->type() == av1_type(h.at("frame_type").get<int64_t>()));
    CHECK(decoded[i]->shown() == (h.at("show_frame").get<int64_t>() != 0));
    CHECK(decoded[i]->poc() == h.at("frame_number").get<int64_t>());
    shown_golden += h.at("show_frame").get<int64_t>() != 0 ? 1U : 0U;
    shown_index += decoded[i]->shown() ? 1U : 0U;
  }
  CHECK(shown_index == shown_golden);
  // `inspect` does not list the show_existing_frame headers: the golden's own counts say how many there are.
  CHECK(si.frames()->size() - decoded.size() == golden_entry.at("show_existing").get<size_t>());
  check_hidden_and_show_existing(si);
  return Compared::Done;
}

// ---- H.265 ---------------------------------------------------------------------------------------------------------

Bytes index_h265(const Bytes& stream) {
  idx::StreamIndexBuilder b(idx::BuilderOptions{fb::Codec::H265});
  ovt::syntax::scan_annexb(stream, 0, ovt::syntax::kNoContainerSample,
                           [&b](const ovt::syntax::ScannedUnit& u) { b.add_unit(input_of(u)); });
  const flatbuffers::DetachedBuffer finished = b.finish(kHash);
  Bytes index(finished.data(), finished.data() + finished.size());
  return index;
}

// nal_unit_type of the first VCL unit of frame `f`; 64 when it has none.
unsigned vcl_type(const fb::StreamIndex& si, const fb::FrameInfo& f) {
  for (const uint32_t u : *f.units()) {
    if (si.units()->Get(u)->type() < 32) {
      return si.units()->Get(u)->type();
    }
  }
  return 64;
}

// True when the frame ends with an end of sequence or end of bitstream unit.
bool ends_sequence(const fb::StreamIndex& si, const fb::FrameInfo& f) {
  const unsigned last = si.units()->Get(f.units()->Get(f.units()->size() - 1))->type();
  return last == 36 || last == 37;
}

json av1_index() {
  std::ifstream in(std::filesystem::path(OVT_GOLDEN_AV1_DIR) / ".." / "av1-index.json");
  REQUIRE(in.good());
  return json::parse(in).at("entries");
}

}  // namespace

// Every AV1 stream with an `inspect` golden: frame types, shown flags and order hints of the index equal libaom's.
TEST_CASE("index_golden_av1: frames equal the libaom inspect golden", "[index][av1][fast][needs-corpus]") {
  const json entries = av1_index();
  size_t compared = 0;
  for (const auto& [id, entry] : entries.items()) {
    if (!entry.at("goldens").contains("aom-inspect")) {
      continue;
    }
    const Compared result = compare_with_inspect(id, entry);
    CAPTURE(id);
    // A fetched file the test cannot read would otherwise go unchecked: only an entry the manifest lists as Matroska
    // may be (the container-backed index is covered by container_stream_test.cpp, WI-1.131).
    const std::vector<std::string> containers = manifest_containers(id);
    CHECK((result != Compared::NotRead || std::ranges::find(containers, std::string("matroska")) != containers.end()));
    compared += result == Compared::Done ? 1U : 0U;
  }
  WARN("compared " << compared << " AV1 streams with their inspect goldens");
  if (compared == 0) {
    SKIP("no AV1 corpus stream with an inspect golden is fetched");
  }
}

// Acceptance test 2: Given syn_av1_hidden_altref_showexisting, When indexed, Then display_order has one slot per shown
// frame and every show_existing_of points to an earlier decode_index.
TEST_CASE("index_golden_av1: hidden altref and show_existing_frame", "[index][av1][fast][needs-corpus]") {
  constexpr std::string_view id = "syn_av1_hidden_altref_showexisting";
  const json entries = av1_index();
  REQUIRE(entries.contains(std::string(id)));
  const std::filesystem::path path = ovt::test::corpus_or_skip(id);
  const Bytes stream = ivf_prefix(path, 1000000);
  REQUIRE_FALSE(stream.empty());
  const Bytes index = index_section5(stream);
  check_valid(index);
  const fb::StreamIndex& si = root(index);
  size_t hidden = 0;
  size_t show_existing = 0;
  size_t shown = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    hidden += f->shown() || f->show_existing_of() >= 0 ? 0U : 1U;
    show_existing += f->show_existing_of() >= 0 ? 1U : 0U;
    shown += f->shown() ? 1U : 0U;
  }
  CHECK(hidden > 0);
  CHECK(show_existing > 0);
  CHECK(si.display_order()->size() == shown);
  check_hidden_and_show_existing(si);
  CHECK(compare_with_inspect(id, entries.at(std::string(id))) == Compared::Done);
}

// Acceptance test 1: Given jctvc_RAP_A_docomo_6, When indexed, Then is_rap is set on every CRA, the RASL pictures of a
// CRA with NoRaslOutputFlag = 1 (here the stream-start CRA) are not shown and skipped when random access starts at
// that CRA, and the full index carries no SYN-H265-0101 (that Info is for the analysis path that starts at a CRA).
TEST_CASE("index_golden_h265: RAP_A CRA and RASL pictures", "[index][h265][fast][needs-corpus]") {
  const Bytes index = index_h265(read_file(ovt::test::corpus_or_skip("jctvc_RAP_A_docomo_6")));
  check_valid(index);
  const fb::StreamIndex& si = root(index);
  const idx::RapMap raps(si);
  size_t cras = 0;
  size_t rasl = 0;
  bool irap_is_fresh = false;
  for (uint32_t d = 0; d < si.frames()->size(); ++d) {
    CAPTURE(d);
    const fb::FrameInfo& f = *si.frames()->Get(d);
    const unsigned type = vcl_type(si, f);
    if (type == 21) {  // CRA_NUT
      ++cras;
      CHECK(f.is_rap());
    }
    if (f.is_rap()) {
      irap_is_fresh = d == 0 || ends_sequence(si, *si.frames()->Get(d - 1));
    }
    if (type == 8 || type == 9) {  // RASL_N, RASL_R
      ++rasl;
      CHECK(f.shown() == !irap_is_fresh);
      CHECK(raps.skip_when_starting_at_rap(d));
    }
  }
  CHECK(cras > 0);
  CHECK(rasl > 0);
  CHECK(count_code(si, "SYN-H265-0101") == 0);
}
