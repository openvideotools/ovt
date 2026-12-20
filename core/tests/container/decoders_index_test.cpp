// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the group E part 2 hand decoders (chapter 08 §8.3.5, WI-1.212): tfra with variable-width numbers, mfro and
// the located mfra, sidx absolute byte and time ranges, ssix, prft (NTP to ISO 8601) and emsg v0/v1 with the ID3,
// SCTE 35 and DASH event previews, plus the field comparison against the MP4Box goldens and the DASH-IF segment.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "test_support/corpus.h"
#include "test_support/golden_compare.h"

namespace {

namespace iso = ovt::container::isobmff;
using Bytes = std::vector<uint8_t>;
using ovt::fb::BoxNodeT;
using ovt::fb::FieldT;

Bytes be(uint64_t v, unsigned nbytes) {
  Bytes b;
  for (unsigned i = nbytes; i > 0; --i) {
    b.push_back(static_cast<uint8_t>(v >> (8U * (i - 1U))));
  }
  return b;
}
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes b;
  for (const Bytes& p : parts) {
    b.insert(b.end(), p.begin(), p.end());
  }
  return b;
}
Bytes text(std::string_view s) {
  return Bytes(s.begin(), s.end());
}
Bytes cstr(std::string_view s) {
  Bytes b = text(s);
  b.push_back(0);
  return b;
}
Bytes box(std::string_view type, const Bytes& payload = {}) {
  return cat({be(8 + payload.size(), 4), text(type), payload});
}
Bytes full(uint8_t version, uint32_t flags, const Bytes& body) {
  return cat({be(version, 1), be(flags, 3), body});
}
Bytes ftyp() {
  return box("ftyp", cat({text("isom"), be(0, 4)}));
}

iso::WalkResult walk_bytes(const Bytes& data) {
  const ovt::io::MemoryFile file(data);
  return iso::walk(file);
}

BoxNodeT* find(std::vector<std::unique_ptr<BoxNodeT>>& boxes, std::string_view type) {
  const auto it = std::ranges::find_if(boxes, [&](const auto& b) { return b->fourcc == type; });
  return it == boxes.end() ? nullptr : it->get();
}

const FieldT* child(const std::vector<std::unique_ptr<FieldT>>& fields, std::string_view name) {
  const auto it = std::ranges::find_if(fields, [&](const auto& f) { return f->name == name; });
  return it == fields.end() ? nullptr : it->get();
}

const FieldT& field(const BoxNodeT& n, std::string_view path) {
  const std::vector<std::unique_ptr<FieldT>>* level = &n.fields;
  const FieldT* f = nullptr;
  while (!path.empty()) {
    const size_t slash = path.find('/');
    f = child(*level, path.substr(0, slash));
    REQUIRE(f != nullptr);
    level = &f->children;
    path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
  }
  REQUIRE(f != nullptr);
  return *f;
}

bool has_code(const BoxNodeT& n, std::string_view code) {
  return std::ranges::any_of(n.diagnostics, [&](const auto& d) { return d->code == code; });
}

BoxNodeT& top(iso::WalkResult& w, std::string_view type) {
  BoxNodeT* b = find(w.top_level, type);
  REQUIRE(b != nullptr);
  return *b;
}

// One tfra entry with the given widths in bytes.
Bytes tfra_entry(uint64_t time, uint64_t moof, bool wide, uint64_t traf, uint64_t trun, uint64_t sample,
                 unsigned traf_len, unsigned trun_len, unsigned sample_len) {
  return cat(
      {be(time, wide ? 8 : 4), be(moof, wide ? 8 : 4), be(traf, traf_len), be(trun, trun_len), be(sample, sample_len)});
}

}  // namespace

TEST_CASE("tfra reads variable-width traf, trun and sample numbers", "[container][decoders][tfra][fast]") {
  // length_size fields 0, 1, 2 -> 1, 2 and 3 bytes.
  const Bytes entries = cat(
      {tfra_entry(900, 60187, false, 1, 3, 1, 1, 2, 3), tfra_entry(1800, 122019, false, 2, 0x0102, 0x010203, 1, 2, 3)});
  const Bytes tfra = box("tfra", full(0, 0, cat({be(7, 4), be((0U << 4U) | (1U << 2U) | 2U, 4), be(2, 4), entries})));
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("mfra", tfra)}));
  BoxNodeT& mfra = top(w, "mfra");
  const BoxNodeT& t = *mfra.children.at(0);
  CHECK(field(t, "track_ID").uvalue == 7);
  CHECK(field(t, "length_size_of_trun_num").uvalue == 1);
  CHECK(field(t, "entries").uvalue == 2);
  CHECK(field(t, "entries/entry[0]/time").uvalue == 900);
  CHECK(field(t, "entries/entry[0]/time").svalue == "timescale unknown");
  CHECK(field(t, "entries/entry[0]/moof_offset").uvalue == 60187);
  CHECK(field(t, "entries/entry[0]/trun_number").uvalue == 3);
  CHECK(field(t, "entries/entry[1]/traf_number").uvalue == 2);
  CHECK(field(t, "entries/entry[1]/trun_number").uvalue == 0x0102);
  CHECK(field(t, "entries/entry[1]/sample_number").uvalue == 0x010203);
  CHECK(field(t, "entries/entry[1]/sample_number").span->bit_length() == 24);
  CHECK_FALSE(has_code(t, "CNT-1014"));
  CHECK_FALSE(has_code(t, "CNT-1015"));
}

TEST_CASE("tfra version 1 uses 64-bit times and offsets", "[container][decoders][tfra][fast]") {
  const Bytes e = tfra_entry(0x1'0000'0000ULL, 0x2'0000'0010ULL, true, 1, 1, 1, 1, 1, 1);
  const Bytes tfra = box("tfra", full(1, 0, cat({be(1, 4), be(0, 4), be(1, 4), e})));
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("mfra", tfra)}));
  const BoxNodeT& t = *top(w, "mfra").children.at(0);
  CHECK(field(t, "entries/entry[0]/time").uvalue == 0x1'0000'0000ULL);
  CHECK(field(t, "entries/entry[0]/moof_offset").uvalue == 0x2'0000'0010ULL);
}

TEST_CASE("tfra with more entries than bytes keeps what is there and raises CNT-1014",
          "[container][decoders][tfra][fast]") {
  const Bytes e = tfra_entry(5, 6, false, 1, 1, 1, 1, 1, 1);
  const Bytes tfra = box("tfra", full(0, 0, cat({be(1, 4), be(0, 4), be(0xFFFFFFFFU, 4), e})));
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("mfra", tfra)}));
  const BoxNodeT& t = *top(w, "mfra").children.at(0);
  CHECK(has_code(t, "CNT-1014"));
  CHECK(field(t, "entries").uvalue == 1);
  CHECK(field(t, "entries/entry[0]/time").uvalue == 5);
}

TEST_CASE("an mfra at the end of the file: mfro.size equals the mfra size", "[container][decoders][mfra][fast]") {
  // Acceptance test 3.
  const Bytes tfra = box("tfra", full(0, 0, cat({be(1, 4), be(0, 4), be(0, 4)})));
  const uint64_t mfra_size = 8 + tfra.size() + 16;
  const Bytes mfro = box("mfro", full(0, 0, be(mfra_size, 4)));
  const Bytes moof = box("moof", box("mfhd", full(0, 0, be(1, 4))));
  iso::WalkResult w = walk_bytes(cat({ftyp(), moof, box("mfra", cat({tfra, mfro}))}));
  BoxNodeT& mfra = top(w, "mfra");
  REQUIRE(mfra.children.size() == 2);
  const BoxNodeT& m = *mfra.children.at(1);
  CHECK(m.fourcc == "mfro");
  CHECK(field(m, "size").uvalue == mfra.file_span->length());
  CHECK(mfra.file_span->length() == mfra_size);
  CHECK_FALSE(has_code(m, "CNT-1003"));
}

TEST_CASE("sidx derives absolute byte and time ranges that match the moofs", "[container][decoders][sidx][fast]") {
  // Acceptance test 1 on a synthetic segment: sidx, then two fragments, each moof + mdat.
  const Bytes moof1 = box("moof", box("mfhd", full(0, 0, be(1, 4))));
  const Bytes mdat1 = box("mdat", Bytes(40, 0xAA));
  const Bytes moof2 = box("moof", box("mfhd", full(0, 0, be(2, 4))));
  const Bytes mdat2 = box("mdat", Bytes(24, 0xBB));
  const uint64_t size1 = moof1.size() + mdat1.size();
  const uint64_t size2 = moof2.size() + mdat2.size();
  const auto ref = [](uint64_t type, uint64_t size, uint32_t duration, uint64_t sap, uint64_t sap_type) {
    return cat({be((type << 31U) | size, 4), be(duration, 4), be((sap << 31U) | (sap_type << 28U), 4)});
  };
  const Bytes body = cat({be(1, 4), be(90000, 4), be(180000, 4), be(0, 4), be(0, 2), be(2, 2),
                          ref(0, size1, 90000, 1, 1), ref(0, size2, 45000, 0, 0)});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("sidx", full(0, 0, body)), moof1, mdat1, moof2, mdat2}));
  const BoxNodeT& sidx = top(w, "sidx");
  CHECK(field(sidx, "earliest_presentation_time").svalue == "2.000 s");
  CHECK(field(sidx, "references").uvalue == 2);
  CHECK(field(sidx, "references/reference[0]/referenced_size").uvalue == size1);
  CHECK(field(sidx, "references/reference[0]/reference_type").svalue == "media");
  CHECK(field(sidx, "references/reference[0]/SAP_type").svalue == "SAP 1 (closed GOP, no reordering)");
  CHECK(field(sidx, "references/reference[0]/starts_with_SAP").uvalue == 1);
  std::vector<const BoxNodeT*> moofs;
  for (const auto& b : w.top_level) {
    if (b->fourcc == "moof") {
      moofs.push_back(b.get());
    }
  }
  REQUIRE(moofs.size() == 2);
  for (uint32_t k = 0; k < 2; ++k) {
    const std::string r = "references/reference[" + std::to_string(k) + "]/";
    CHECK(field(sidx, r + "absolute_offset").uvalue == moofs.at(k)->file_span->offset());
  }
  CHECK(field(sidx, "references/reference[0]/absolute_end").uvalue ==
        field(sidx, "references/reference[1]/absolute_offset").uvalue);
  CHECK(field(sidx, "references/reference[1]/absolute_end").uvalue ==
        w.top_level.back()->file_span->offset() + w.top_level.back()->file_span->length());
  CHECK(field(sidx, "references/reference[0]/start_time").svalue == "2.000 s");
  CHECK(field(sidx, "references/reference[1]/start_time").svalue == "3.000 s");
  CHECK(field(sidx, "references/reference[1]/end_time").svalue == "3.500 s");
  CHECK(child(sidx.fields, "summary") != nullptr);
  CHECK_FALSE(has_code(sidx, "CNT-1014"));
}

TEST_CASE("sidx version 1 adds first_offset and marks hierarchical references", "[container][decoders][sidx][fast]") {
  const auto ref = [](uint64_t type, uint64_t size, uint32_t duration) {
    return cat({be((type << 31U) | size, 4), be(duration, 4), be(0, 4)});
  };
  const Bytes body =
      cat({be(2, 4), be(1000, 4), be(5000, 8), be(100, 8), be(0, 2), be(2, 2), ref(1, 52, 3000), ref(0, 1000, 2000)});
  const Bytes sidx = box("sidx", full(1, 0, body));
  iso::WalkResult w = walk_bytes(cat({ftyp(), sidx}));
  const BoxNodeT& s = top(w, "sidx");
  const uint64_t end = ftyp().size() + sidx.size();
  CHECK(field(s, "earliest_presentation_time").uvalue == 5000);
  CHECK(field(s, "first_offset").uvalue == 100);
  CHECK(field(s, "references/reference[0]/reference_type").svalue == "sidx");
  CHECK(field(s, "references/reference[0]/absolute_offset").uvalue == end + 100);
  CHECK(field(s, "references/reference[1]/absolute_offset").uvalue == end + 152);
  CHECK(field(s, "references/reference[1]/start_time").uvalue == 8000);
  CHECK(field(s, "summary").svalue.find("1 media, 1 sidx") != std::string::npos);
}

TEST_CASE("sidx with a huge reference_count and no data raises CNT-1014", "[container][decoders][sidx][fast]") {
  const Bytes body = cat({be(1, 4), be(1000, 4), be(0, 4), be(0, 4), be(0, 2), be(0xFFFF, 2)});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("sidx", full(0, 0, body))}));
  const BoxNodeT& s = top(w, "sidx");
  CHECK(has_code(s, "CNT-1014"));
  CHECK(field(s, "references").uvalue == 0);
}

TEST_CASE("sidx offsets that overflow 64 bits are left out", "[container][decoders][sidx][fast]") {
  const Bytes ref = cat({be(100, 4), be(10, 4), be(0, 4)});
  const Bytes body = cat({be(1, 4), be(1000, 4), be(0, 8), be(0xFFFFFFFFFFFFFFFFULL, 8), be(0, 2), be(1, 2), ref});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("sidx", full(1, 0, body))}));
  const BoxNodeT& s = top(w, "sidx");
  const FieldT& r = field(s, "references/reference[0]");
  CHECK(child(r.children, "absolute_offset") == nullptr);
  CHECK(child(r.children, "start_time") != nullptr);
}

TEST_CASE("ssix lists the byte ranges per level", "[container][decoders][ssix][fast]") {
  const auto range = [](uint8_t level, uint32_t size) { return cat({be(level, 1), be(size, 3)}); };
  const Bytes body = cat({be(2, 4), be(2, 4), range(0, 100), range(1, 40), be(1, 4), range(0, 60)});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("ssix", full(0, 0, body))}));
  const BoxNodeT& s = top(w, "ssix");
  CHECK(field(s, "subsegment_count").uvalue == 2);
  CHECK(field(s, "subsegments/subsegment[0]/range_count").uvalue == 2);
  CHECK(field(s, "subsegments/subsegment[0]/ranges/range[1]/level").uvalue == 1);
  CHECK(field(s, "subsegments/subsegment[0]/ranges/range[1]/range_size").uvalue == 40);
  CHECK(field(s, "subsegments/subsegment[0]/ranges/range[1]/offset_in_subsegment").uvalue == 100);
  CHECK(field(s, "subsegments/subsegment[1]/ranges/range[0]/range_size").uvalue == 60);
  CHECK(field(s, "summary").svalue == "level 0: 160 bytes; level 1: 40 bytes");
  CHECK_FALSE(has_code(s, "CNT-1014"));
  CHECK_FALSE(has_code(s, "CNT-1015"));
}

TEST_CASE("ssix counts larger than the box are clamped", "[container][decoders][ssix][fast]") {
  const Bytes body = cat({be(0xFFFFFFFFU, 4), be(0xFFFFFFFFU, 4), be(0, 1), be(10, 3)});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("ssix", full(0, 0, body))}));
  const BoxNodeT& s = top(w, "ssix");
  CHECK(has_code(s, "CNT-1014"));
}

TEST_CASE("prft converts the NTP timestamp to ISO 8601 and names the flags", "[container][decoders][prft][fast]") {
  // 2021-01-01T00:00:00.5Z is Unix 1609459200; NTP seconds add 2208988800.
  const uint64_t ntp = ((1609459200ULL + 2208988800ULL) << 32U) | 0x80000000ULL;
  const Bytes body = cat({be(1, 4), be(ntp, 8), be(90000, 4)});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("prft", full(0, 0x5, body))}));
  const BoxNodeT& p = top(w, "prft");
  CHECK(field(p, "reference_track_ID").uvalue == 1);
  CHECK(field(p, "ntp_timestamp").uvalue == ntp);
  CHECK(field(p, "ntp_timestamp").svalue == "2021-01-01T00:00:00.500000Z");
  CHECK(field(p, "flags").svalue == "media-time-first-sample-of-next-moof|ntp-is-production-time");
  CHECK(field(p, "media_time").uvalue == 90000);
  CHECK_FALSE(has_code(p, "CNT-1015"));
}

TEST_CASE("prft version 1 has a 64-bit media_time and a 1970 timestamp", "[container][decoders][prft][fast]") {
  const uint64_t ntp = 2208988800ULL << 32U;
  const Bytes body = cat({be(2, 4), be(ntp, 8), be(0x1'0000'0000ULL, 8)});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("prft", full(1, 0, body))}));
  const BoxNodeT& p = top(w, "prft");
  CHECK(field(p, "ntp_timestamp").svalue == "1970-01-01T00:00:00.000000Z");
  CHECK(field(p, "media_time").uvalue == 0x1'0000'0000ULL);
}

namespace {

// An ID3v2 tag with frames; `major` 4 uses syncsafe frame sizes, 3 plain ones.
Bytes id3_tag(unsigned major, const std::vector<std::pair<std::string, Bytes>>& frames, size_t padding = 0) {
  Bytes body;
  for (const auto& [id, payload] : frames) {
    const Bytes size = major == 4 ? cat({be((payload.size() >> 21U) & 0x7FU, 1), be((payload.size() >> 14U) & 0x7FU, 1),
                                         be((payload.size() >> 7U) & 0x7FU, 1), be(payload.size() & 0x7FU, 1)})
                                  : be(payload.size(), 4);
    body = cat({body, text(id), size, be(0, 2), payload});
  }
  body = cat({body, Bytes(padding, 0)});
  const Bytes tag_size = cat({be((body.size() >> 21U) & 0x7FU, 1), be((body.size() >> 14U) & 0x7FU, 1),
                              be((body.size() >> 7U) & 0x7FU, 1), be(body.size() & 0x7FU, 1)});
  return cat({text("ID3"), be(major, 1), be(0, 1), be(0, 1), tag_size, body});
}

}  // namespace

TEST_CASE("emsg version 1 with the ID3 scheme lists the frame ids", "[container][decoders][emsg][fast]") {
  // Acceptance test 2.
  const Bytes tag =
      id3_tag(4, {{"TXXX", cat({be(3, 1), cstr("key"), cstr("value")})}, {"PRIV", cat({cstr("owner"), be(1, 1)})}}, 6);
  const Bytes payload = cat({be(1, 1), be(0, 3), be(90000, 4), be(270000, 8), be(0xFFFFFFFFU, 4), be(77, 4),
                             cstr("https://aomedia.org/emsg/ID3"), cstr("1"), tag});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("emsg", payload)}));
  const BoxNodeT& e = top(w, "emsg");
  CHECK(e.version == 1);
  CHECK(field(e, "version").uvalue == 1);
  CHECK(field(e, "scheme_id_uri").svalue == "https://aomedia.org/emsg/ID3");
  CHECK(field(e, "value").svalue == "1");
  CHECK(field(e, "timescale").uvalue == 90000);
  CHECK(field(e, "presentation_time").uvalue == 270000);
  CHECK(field(e, "presentation_time").svalue == "3.000 s");
  CHECK(field(e, "event_duration").svalue == "unknown");
  CHECK(field(e, "id").uvalue == 77);
  CHECK(field(e, "message_data").bytes.size() == tag.size());
  CHECK(field(e, "message_preview").svalue == "ID3v2.4.0 frames: TXXX, PRIV");
}

TEST_CASE("emsg version 0 with ID3v2.3 frames", "[container][decoders][emsg][fast]") {
  const Bytes tag = id3_tag(3, {{"TIT2", Bytes(5, 'x')}, {"APIC", Bytes(300, 0)}});
  const Bytes payload = cat({be(0, 4), cstr("https://developer.apple.com/streaming/emsg-id3"), cstr(""), be(1000, 4),
                             be(500, 4), be(2000, 4), be(9, 4), tag});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("emsg", payload)}));
  const BoxNodeT& e = top(w, "emsg");
  CHECK(field(e, "presentation_time_delta").svalue == "0.500 s");
  CHECK(field(e, "event_duration").svalue == "2.000 s");
  CHECK(field(e, "message_preview").svalue == "ID3v2.3.0 frames: TIT2, APIC");
}

TEST_CASE("emsg SCTE 35 shows the splice_command_type", "[container][decoders][emsg][fast]") {
  // table_id 0xFC, section_length, protocol_version, encryption, pts_adjustment (5 bytes), cw_index, tier +
  // splice_command_length (3 bytes), splice_command_type 5 (splice_insert).
  const Bytes section =
      cat({be(0xFC, 1), be(0x3000 | 20, 2), be(0, 1), be(0, 5), be(0xFF, 1), be(0xFFF000, 3), be(5, 1), Bytes(10, 0)});
  const Bytes payload = cat({be(0, 1), be(0, 3), cstr("urn:scte:scte35:2013:bin"), cstr("1001"), be(1000, 4), be(0, 4),
                             be(0, 4), be(1, 4), section});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("emsg", payload)}));
  const BoxNodeT& e = top(w, "emsg");
  CHECK(field(e, "message_preview").svalue == "splice_command_type=5 (splice_insert)");
}

TEST_CASE("emsg DASH event 1, unknown schemes and unknown versions", "[container][decoders][emsg][fast]") {
  const Bytes dash = cat(
      {be(0, 4), cstr("urn:mpeg:dash:event:2012"), cstr("1"), be(1, 4), be(0, 4), be(0, 4), be(1, 4), text("<MPD/>")});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("emsg", dash)}));
  CHECK(field(top(w, "emsg"), "message_preview").svalue == "MPD validity expiration");

  const Bytes other =
      cat({be(0, 4), cstr("urn:example:custom"), cstr(""), be(1, 4), be(0, 4), be(0, 4), be(1, 4), text("payload")});
  iso::WalkResult w2 = walk_bytes(cat({ftyp(), box("emsg", other)}));
  const BoxNodeT& o = top(w2, "emsg");
  CHECK(child(o.fields, "message_preview") == nullptr);
  CHECK(field(o, "message_data").bytes.size() == 7);

  iso::WalkResult w3 = walk_bytes(cat({ftyp(), box("emsg", cat({be(2, 1), be(0, 3), Bytes(20, 0)}))}));
  const BoxNodeT& v2 = top(w3, "emsg");
  CHECK(has_code(v2, "CNT-1003"));
  CHECK(child(v2.fields, "scheme_id_uri") == nullptr);
}

TEST_CASE("emsg with a truncated payload reports CNT-1002 and never overreads", "[container][decoders][emsg][fast]") {
  const Bytes cut = cat({be(0, 4), text("urn:no-terminator")});
  iso::WalkResult w = walk_bytes(cat({ftyp(), box("emsg", cut)}));
  CHECK(has_code(top(w, "emsg"), "CNT-1002"));
  const Bytes cut1 = cat({be(1, 4), be(90000, 4), be(5, 2)});
  iso::WalkResult w1 = walk_bytes(cat({ftyp(), box("emsg", cut1)}));
  CHECK(has_code(top(w1, "emsg"), "CNT-1002"));
}

TEST_CASE("emsg ID3 preview survives a bad tag", "[container][decoders][emsg][fast]") {
  // Frame size past the end of the tag, a v2.5 tag, and a payload that is no ID3 tag at all.
  Bytes tag = id3_tag(4, {{"TXXX", Bytes(4, 0)}});
  tag[tag.size() - 5] = 0x7F;  // the frame size now points past the tag
  const auto msg = [](const Bytes& data) {
    return box("emsg", cat({be(0, 4), cstr("https://aomedia.org/emsg/ID3"), cstr(""), be(1, 4), be(0, 4), be(0, 4),
                            be(1, 4), data}));
  };
  iso::WalkResult w = walk_bytes(cat({ftyp(), msg(tag)}));
  CHECK(field(top(w, "emsg"), "message_preview").svalue == "ID3v2.4.0 frames: TXXX");
  Bytes v5 = tag;
  v5[3] = 5;
  iso::WalkResult w5 = walk_bytes(cat({ftyp(), msg(v5)}));
  CHECK(field(top(w5, "emsg"), "message_preview").svalue == "ID3v2.5.0 (unsupported version)");
  iso::WalkResult wn = walk_bytes(cat({ftyp(), msg(text("hello"))}));
  CHECK(field(top(wn, "emsg"), "message_preview").svalue == "not an ID3v2 tag");
}

// ---- corpus checks ----

namespace {

nlohmann::json json_of(const FieldT& f);

nlohmann::json json_of_children(const std::vector<std::unique_ptr<FieldT>>& children) {
  const bool indexed = !children.empty() && std::ranges::all_of(children, [](const auto& c) {
    return !c->name.empty() && c->name.back() == ']';
  });
  if (indexed) {
    nlohmann::json a = nlohmann::json::array();
    for (const auto& c : children) {
      a.push_back(json_of(*c));
    }
    return a;
  }
  nlohmann::json o = nlohmann::json::object();
  for (const auto& c : children) {
    o[c->name] = json_of(*c);
  }
  return o;
}

nlohmann::json json_of(const FieldT& f) {
  if (!f.children.empty()) {
    return json_of_children(f.children);
  }
  switch (f.kind) {
    case ovt::fb::SyntaxValueKind::Int:
    case ovt::fb::SyntaxValueKind::Fixed:
      return f.ivalue;
    case ovt::fb::SyntaxValueKind::String:
      return f.svalue;
    default:
      return f.uvalue;
  }
}

struct Harness {
  std::map<std::string, nlohmann::json> by_path;

  void visit(const std::vector<std::unique_ptr<BoxNodeT>>& boxes, const std::string& parent) {
    std::map<std::string, int> total;
    for (const auto& b : boxes) {
      ++total[b->fourcc];
    }
    std::map<std::string, int> seen;
    for (const auto& b : boxes) {
      std::string path = parent.empty() ? b->fourcc : parent + "/" + b->fourcc;
      if (total[b->fourcc] > 1) {
        path += "[" + std::to_string(++seen[b->fourcc]) + "]";
      }
      if (!b->fields.empty()) {
        by_path[path] = json_of_children(b->fields);
      }
      visit(b->children, path);
    }
  }
};

std::string last_type(const std::string& path) {
  const std::string last = path.substr(path.rfind('/') == std::string::npos ? 0 : path.rfind('/') + 1);
  return last.substr(0, last.find('['));
}

size_t compare_with_golden(std::string_view id) {
  const auto path = ovt::test::corpus_or_skip(id);
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const iso::WalkResult walked = iso::walk(*file);
  Harness h;
  h.visit(walked.top_level, "");
  std::ifstream gf(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/golden/isobmff" /
                   (std::string(id) + ".mp4box-diso.json"));
  REQUIRE(gf.good());
  const auto golden = nlohmann::json::parse(gf);
  size_t compared = 0;
  for (const auto& b : golden) {
    const std::string p = b.at("path").get<std::string>();
    const std::string type = last_type(p);
    if ((type != "tfra" && type != "mfro") || !b.contains("fields")) {
      continue;
    }
    INFO(std::string(id) + " " + p);
    REQUIRE(h.by_path.contains(p));
    const auto diffs = ovt::test::compare_canonical(b.at("fields"), h.by_path.at(p));
    for (const auto& d : diffs) {
      UNSCOPED_INFO(d.path + ": " + d.message);
    }
    CHECK(diffs.empty());
    ++compared;
  }
  return compared;
}

}  // namespace

TEST_CASE("tfra and mfro match the MP4Box golden of mpegff_fragment_random_access_2",
          "[container][decoders][tfra][golden][needs-corpus][fast]") {
  // Outside CHECK: a missing corpus file SKIPs the test case, and a SKIP inside a CHECK expression is a failure.
  const size_t compared = compare_with_golden("mpegff_fragment_random_access_2");
  CHECK(compared >= 2);
}

namespace {

// The acceptance-test-1 oracle: follows the type-1 references of the first top-level sidx into the child sidx boxes
// (which are top-level boxes too), collects the absolute offsets of every media reference in order and compares them
// with the moof offsets the walker found; every media reference must also end where a top-level box starts, or at the
// end of the file.
void check_sidx_matches_moofs(iso::WalkResult& w, uint64_t file_size) {
  std::map<uint64_t, const BoxNodeT*> sidx_at;
  std::vector<uint64_t> starts;
  std::vector<uint64_t> moofs;
  const BoxNodeT* root = nullptr;
  for (const auto& b : w.top_level) {
    starts.push_back(b->file_span->offset());
    if (b->fourcc == "moof") {
      moofs.push_back(b->file_span->offset());
    } else if (b->fourcc == "sidx") {
      sidx_at[b->file_span->offset()] = b.get();
      root = root != nullptr ? root : b.get();
    }
  }
  REQUIRE(root != nullptr);
  std::vector<uint64_t> media;
  const auto visit = [&](const auto& self, const BoxNodeT& sidx, unsigned depth) -> void {
    REQUIRE(depth < 8);
    const uint64_t count = field(sidx, "references").uvalue;
    REQUIRE(count <= 1024);
    for (uint64_t k = 0; k < count; ++k) {
      INFO("reference " << k << " of the sidx at " << sidx.file_span->offset());
      const std::string r = "references/reference[" + std::to_string(k) + "]/";
      const uint64_t at = field(sidx, r + "absolute_offset").uvalue;
      if (field(sidx, r + "reference_type").uvalue == 1) {
        REQUIRE(sidx_at.contains(at));
        self(self, *sidx_at.at(at), depth + 1);
        continue;
      }
      media.push_back(at);
      const uint64_t end = field(sidx, r + "absolute_end").uvalue;
      CHECK((end == file_size || std::ranges::find(starts, end) != starts.end()));
    }
  };
  visit(visit, *root, 0);
  CHECK(media == moofs);
}

}  // namespace

TEST_CASE("a hierarchical sidx resolves to the moofs through its child sidx boxes",
          "[container][decoders][sidx][fast]") {
  const auto ref = [](uint64_t type, uint64_t size) {
    return cat({be((type << 31U) | size, 4), be(1000, 4), be(0, 4)});
  };
  const auto sidx_box = [](const Bytes& refs, unsigned n) {
    return box("sidx", full(0, 0, cat({be(1, 4), be(1000, 4), be(0, 4), be(0, 4), be(0, 2), be(n, 2), refs})));
  };
  const Bytes moof1 = box("moof", box("mfhd", full(0, 0, be(1, 4))));
  const Bytes mdat1 = box("mdat", Bytes(10, 1));
  const Bytes moof2 = box("moof", box("mfhd", full(0, 0, be(2, 4))));
  const Bytes mdat2 = box("mdat", Bytes(20, 2));
  const Bytes child1 = sidx_box(ref(0, moof1.size() + mdat1.size()), 1);
  const Bytes child2 = sidx_box(ref(0, moof2.size() + mdat2.size()), 1);
  const Bytes top_sidx = sidx_box(
      cat({ref(1, child1.size() + moof1.size() + mdat1.size()), ref(1, child2.size() + moof2.size() + mdat2.size())}),
      2);
  const Bytes data = cat({ftyp(), top_sidx, child1, moof1, mdat1, child2, moof2, mdat2});
  iso::WalkResult w = walk_bytes(data);
  check_sidx_matches_moofs(w, data.size());
}

TEST_CASE("dashif_sidx_m4s: sidx absolute offsets are the moof offsets the walker finds",
          "[container][decoders][sidx][slow][needs-corpus]") {
  // Acceptance test 1. The file is an OnDemand profile one: a top sidx whose type-1 references lead to child sidx
  // boxes (Mac Mini record of 2026-11-29), so the oracle follows the hierarchy.
  const auto path = ovt::test::corpus_or_skip("dashif_sidx_m4s");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  iso::WalkResult w = iso::walk(*file);
  check_sidx_matches_moofs(w, file->size());
}
