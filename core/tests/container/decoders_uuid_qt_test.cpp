// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the group K and M hand decoders (chapter 08 §8.3.9 / §8.3.10, WI-1.216): the PIFF and Smooth Streaming
// `uuid` boxes, the XMP uuid with Motion Photo detection, unknown usertypes, and the QuickTime boxes `tapt/clef`,
// `gmhd/gmin|text`, `wave` (with its terminator) and `chan`.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "test_support/corpus.h"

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
Bytes str(std::string_view s) {
  return {s.begin(), s.end()};
}
Bytes box(std::string_view type, const Bytes& payload = {}) {
  return cat({be(8 + payload.size(), 4), str(type), payload});
}
Bytes full(uint8_t version, uint32_t flags, const Bytes& body) {
  return cat({be(version, 1), be(flags, 3), body});
}
Bytes filled(size_t n, uint8_t v) {
  return Bytes(n, v);
}
Bytes uuid_box(const std::array<uint8_t, 16>& usertype, const Bytes& payload) {
  return cat({be(24 + payload.size(), 4), str("uuid"), Bytes(usertype.begin(), usertype.end()), payload});
}

constexpr std::array<uint8_t, 16> kPiffTenc = {0x89, 0x74, 0xdb, 0xce, 0x7b, 0xe7, 0x4c, 0x51,
                                               0x84, 0xf9, 0x71, 0x48, 0xf9, 0x88, 0x25, 0x54};
constexpr std::array<uint8_t, 16> kPiffSenc = {0xa2, 0x39, 0x4f, 0x52, 0x5a, 0x9b, 0x4f, 0x14,
                                               0xa2, 0x44, 0x6c, 0x42, 0x7c, 0x64, 0x8d, 0xf4};
constexpr std::array<uint8_t, 16> kTfxd = {0x6d, 0x1d, 0x9b, 0x05, 0x42, 0xd5, 0x44, 0xe6,
                                           0x80, 0xe2, 0x14, 0x1d, 0xaf, 0xf7, 0x57, 0xb2};
constexpr std::array<uint8_t, 16> kTfrf = {0xd4, 0x80, 0x7e, 0xf2, 0xca, 0x39, 0x46, 0x95,
                                           0x8e, 0x54, 0x26, 0xcb, 0x9e, 0x46, 0xa7, 0x9f};
constexpr std::array<uint8_t, 16> kPiffPssh = {0xd0, 0x8a, 0x4f, 0x18, 0x10, 0xf3, 0x4a, 0x82,
                                               0xb6, 0xc8, 0x32, 0xd8, 0xab, 0xa1, 0x83, 0xd3};
constexpr std::array<uint8_t, 16> kXmp = {0xbe, 0x7a, 0xcf, 0xcb, 0x97, 0xa9, 0x42, 0xe8,
                                          0x9c, 0x71, 0x99, 0x94, 0x91, 0xe3, 0xaf, 0xac};
constexpr std::array<uint8_t, 16> kOther = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                                            0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10};

const Bytes kKid = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
constexpr std::string_view kKidText = "01234567-89ab-cdef-0123-456789abcdef";

const FieldT* child(const std::vector<std::unique_ptr<FieldT>>& fields, std::string_view name) {
  for (const auto& f : fields) {
    if (f->name == name) {
      return f.get();
    }
  }
  return nullptr;
}

const FieldT& field(const BoxNodeT& n, std::string_view path) {
  const std::vector<std::unique_ptr<FieldT>>* level = &n.fields;
  const FieldT* f = nullptr;
  while (!path.empty()) {
    const size_t slash = path.find('/');
    f = child(*level, path.substr(0, slash));
    INFO("field path " << path);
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

const BoxNodeT* find_box(const std::vector<std::unique_ptr<BoxNodeT>>& boxes, std::string_view type) {
  for (const auto& b : boxes) {
    if (b->fourcc == type) {
      return b.get();
    }
    if (const BoxNodeT* in = find_box(b->children, type); in != nullptr) {
      return in;
    }
  }
  return nullptr;
}

void collect_all(const std::vector<std::unique_ptr<BoxNodeT>>& boxes, std::vector<const BoxNodeT*>& out) {
  for (const auto& b : boxes) {
    out.push_back(b.get());
    collect_all(b->children, out);
  }
}

std::vector<const BoxNodeT*> uuid_nodes(const iso::WalkResult& w) {
  std::vector<const BoxNodeT*> all;
  collect_all(w.top_level, all);
  std::erase_if(all, [](const BoxNodeT* n) { return n->fourcc != "uuid"; });
  return all;
}

bool any_code(const iso::WalkResult& w, std::string_view code) {
  std::vector<const BoxNodeT*> all;
  collect_all(w.top_level, all);
  return std::ranges::any_of(all, [&](const BoxNodeT* n) { return has_code(*n, code); });
}

// Every `xmp.derived` String sibling of the node (one per finding, §8.3.9).
std::vector<std::string> derived_of(const BoxNodeT& n) {
  std::vector<std::string> out;
  for (const auto& f : n.fields) {
    if (f->name == "xmp.derived") {
      out.push_back(f->svalue);
    }
  }
  return out;
}

bool has_derived(const BoxNodeT& n, std::string_view text) {
  const auto all = derived_of(n);
  return std::ranges::find(all, text) != all.end();
}

bool has_derived_containing(const BoxNodeT& n, std::string_view part) {
  const auto all = derived_of(n);
  return std::ranges::any_of(all, [&](const std::string& d) { return d.find(part) != std::string::npos; });
}

// The `GCamera:MicroVideoOffset` value written in an XMP packet; 0 when absent.
uint64_t xmp_micro_video_offset(const std::string& xmp) {
  constexpr std::string_view key = "GCamera:MicroVideoOffset=\"";
  const size_t at = xmp.find(key);
  if (at == std::string::npos) {
    return 0;
  }
  return std::stoull(xmp.substr(at + key.size()));
}

iso::WalkResult walk_bytes(const Bytes& bytes) {
  const ovt::io::MemoryFile mem(bytes);
  return iso::walk(mem);
}

}  // namespace

// ---- group K ----------------------------------------------------------------------------------------------------

TEST_CASE("PIFF tenc, senc and pssh uuid boxes decode like their CENC counterparts and raise CNT-6010",
          "[container][decoders][uuid][fast]") {
  const Bytes tenc = uuid_box(kPiffTenc, full(0, 0, cat({be(1, 3), be(8, 1), kKid})));
  const Bytes senc = uuid_box(kPiffSenc, full(0, 0, cat({be(2, 4), filled(8, 0x11), filled(8, 0x22)})));
  const Bytes systemid(16, 0x9a);
  const Bytes pssh = uuid_box(kPiffPssh, full(0, 0, cat({systemid, be(3, 4), Bytes{1, 2, 3}})));
  const iso::WalkResult w = walk_bytes(cat({tenc, senc, pssh}));
  const auto nodes = uuid_nodes(w);
  REQUIRE(nodes.size() == 3);

  CHECK(nodes[0]->description == "PIFF TrackEncryptionBox");
  CHECK(has_code(*nodes[0], "CNT-6010"));
  CHECK(field(*nodes[0], "default_AlgorithmID").svalue == "AES-CTR");
  CHECK(field(*nodes[0], "default_IV_size").uvalue == 8);
  CHECK(field(*nodes[0], "default_KID").svalue == kKidText);

  CHECK(nodes[1]->description == "PIFF SampleEncryptionBox");
  CHECK(has_code(*nodes[1], "CNT-6010"));
  CHECK(!has_code(*nodes[1], "CNT-6001"));
  CHECK(field(*nodes[1], "sample_count").uvalue == 2);
  CHECK(field(*nodes[1], "Per_Sample_IV_Size").svalue == "8 (tenc (context))");
  CHECK(field(*nodes[1], "samples/sample[1]/InitializationVector").bytes == Bytes(8, 0x22));

  CHECK(nodes[2]->description == "PIFF ProtectionSystemSpecificHeaderBox");
  CHECK(has_code(*nodes[2], "CNT-6010"));
  CHECK(field(*nodes[2], "DataSize").uvalue == 3);
}

TEST_CASE("PIFF senc with the override flag and subsamples", "[container][decoders][uuid][fast]") {
  const Bytes body = cat({be(1, 3), be(8, 1), kKid, be(1, 4), filled(8, 0x33), be(1, 2), be(16, 2), be(32, 4)});
  const iso::WalkResult w = walk_bytes(uuid_box(kPiffSenc, full(0, 0x3, body)));
  const auto nodes = uuid_nodes(w);
  REQUIRE(nodes.size() == 1);
  CHECK(field(*nodes[0], "KID").svalue == kKidText);
  CHECK(field(*nodes[0], "samples/sample[0]/subsamples/subsample[0]/BytesOfProtectedData").uvalue == 32);
  CHECK(field(*nodes[0], "samples/sample[0]").svalue == "clear 16 + protected 32 = 48 bytes");
}

TEST_CASE("tfxd and tfrf decode times in the 10 MHz default timescale", "[container][decoders][uuid][fast]") {
  const Bytes tfxd = uuid_box(kTfxd, full(1, 0, cat({be(25'000'000, 8), be(20'000'000, 8)})));
  const Bytes tfrf = uuid_box(
      kTfrf, full(0, 0, cat({be(2, 1), be(45'000'000, 4), be(20'000'000, 4), be(65'000'000, 4), be(20'000'000, 4)})));
  const iso::WalkResult w = walk_bytes(cat({tfxd, tfrf}));
  const auto nodes = uuid_nodes(w);
  REQUIRE(nodes.size() == 2);
  CHECK(!has_code(*nodes[0], "CNT-6010"));
  CHECK(field(*nodes[0], "fragment_absolute_time").uvalue == 25'000'000);
  CHECK(field(*nodes[0], "fragment_absolute_time").svalue == "2.500 s (assumed 10 MHz timescale)");
  CHECK(field(*nodes[0], "fragment_duration").svalue == "2.000 s (assumed 10 MHz timescale)");
  CHECK(field(*nodes[1], "fragment_count").uvalue == 2);
  CHECK(field(*nodes[1], "fragments/fragment[1]/fragment_absolute_time").svalue ==
        "6.500 s (assumed 10 MHz timescale)");
}

TEST_CASE("an XMP uuid detects a Google MicroVideo and derives the video offset", "[container][decoders][uuid][fast]") {
  // The embedded video is appended last: an `ftyp` box and a `free` box of 1000 bytes. MicroVideoOffset counts back
  // from the end of the file to the start of its `ftyp`.
  const Bytes video =
      cat({box("ftyp", cat({str("mp42"), be(0, 4), str("mp42"), str("isom")})), box("free", filled(1000, 0))});
  const uint64_t n = video.size();
  const std::string xmp =
      "<?xpacket begin='' id='W5M0MpCehiHzreSzNTczkc9d'?><x:xmpmeta xmlns:x='adobe:ns:meta/'>"
      "<rdf:Description xmlns:GCamera='http://ns.google.com/photos/1.0/camera/' GCamera:MicroVideo=\"1\" "
      "GCamera:MicroVideoVersion=\"1\" GCamera:MicroVideoOffset=\"" +
      std::to_string(n) + R"(" GCamera:MicroVideoPresentationTimestampUs="1500000"/></x:xmpmeta><?xpacket end='w'?>)";
  const Bytes xmp_box = uuid_box(kXmp, str(xmp));
  const Bytes mdat = box("mdat", filled(30000, 0));
  const Bytes file = cat({xmp_box, mdat, video});
  const iso::WalkResult w = walk_bytes(file);
  const auto nodes = uuid_nodes(w);
  REQUIRE(nodes.size() == 1);
  CHECK(nodes[0]->description == "XMP packet (Adobe uuid)");
  CHECK(field(*nodes[0], "xmp").svalue == xmp);
  CHECK(has_derived(*nodes[0], "Google Motion Photo (MicroVideo)"));
  // AT2: n equals the value written in the XMP ...
  CHECK(xmp_micro_video_offset(field(*nodes[0], "xmp").svalue) == n);
  CHECK(has_derived(*nodes[0], "MicroVideoOffset=" + std::to_string(n)));
  // ... and file_size - n is the start of the embedded video: an `ftyp` box, named by its own derived text.
  const uint64_t start = file.size() - n;
  REQUIRE(start + 8 <= file.size());
  CHECK(std::string(file.begin() + static_cast<std::ptrdiff_t>(start) + 4,
                    file.begin() + static_cast<std::ptrdiff_t>(start) + 8) == "ftyp");
  CHECK(start > xmp_box.size() + 8);
  CHECK(has_derived(*nodes[0], "video starts at file offset " + std::to_string(start)));
  CHECK(has_derived_containing(*nodes[0], "MicroVideoPresentationTimestampUs=1500000"));
}

TEST_CASE("an XMP uuid detects the Motion Photo container directory, Samsung motion photos and GSpherical",
          "[container][decoders][uuid][fast]") {
  const std::string xmp =
      "<x:xmpmeta xmlns:x='adobe:ns:meta/'><Container:Directory><rdf:Seq>"
      "<rdf:li><Container:Item Item:Mime=\"image/jpeg\" Item:Semantic=\"Primary\" Item:Length=\"0\"/></rdf:li>"
      "<rdf:li><Container:Item Item:Mime=\"video/mp4\" Item:Semantic=\"MotionPhoto\" Item:Length=\"4096\" "
      "Item:Padding=\"0\"/></rdf:li></rdf:Seq></Container:Directory>"
      "<rdf:Description GCamera:MotionPhoto=\"1\" Camera:MotionPhoto=\"1\" GSpherical:Spherical=\"true\"/>"
      "</x:xmpmeta>";
  const iso::WalkResult w = walk_bytes(uuid_box(kXmp, str(xmp)));
  const auto nodes = uuid_nodes(w);
  REQUIRE(nodes.size() == 1);
  CHECK(has_derived(*nodes[0], "Google Motion Photo (Container directory)"));
  CHECK(has_derived(*nodes[0], "MotionPhoto Item:Length=4096"));
  CHECK(has_derived_containing(*nodes[0], "Samsung Motion Photo"));
  CHECK(has_derived(*nodes[0], "spherical video (GSpherical)"));
}

TEST_CASE("an XMP packet without markers has no derived text", "[container][decoders][uuid][fast]") {
  const iso::WalkResult w = walk_bytes(uuid_box(kXmp, str("<x:xmpmeta xmlns:x='adobe:ns:meta/'/>")));
  const auto nodes = uuid_nodes(w);
  REQUIRE(nodes.size() == 1);
  CHECK(child(nodes[0]->fields, "xmp") != nullptr);
  CHECK(child(nodes[0]->fields, "xmp.derived") == nullptr);
}

TEST_CASE("an unknown usertype is described, not flagged as an unknown box", "[container][decoders][uuid][fast]") {
  SECTION("opaque payload") {
    const iso::WalkResult w = walk_bytes(uuid_box(kOther, Bytes{0xDE, 0xAD, 0xBE, 0xEF}));
    const auto nodes = uuid_nodes(w);
    REQUIRE(nodes.size() == 1);
    CHECK(nodes[0]->description == "unknown uuid");
    REQUIRE(nodes[0]->payload_span != nullptr);
    CHECK(nodes[0]->payload_span->length() == 4);
    CHECK(!has_code(*nodes[0], "CNT-1001"));
  }
  SECTION("an XMP packet under a non-standard usertype") {
    const iso::WalkResult w =
        walk_bytes(uuid_box(kOther, str("<?xpacket begin='' id='x'?><x:xmpmeta GCamera:MicroVideoOffset=\"7\"/>")));
    const auto nodes = uuid_nodes(w);
    REQUIRE(nodes.size() == 1);
    CHECK(nodes[0]->description == "XMP (non-standard uuid)");
    CHECK(has_derived(*nodes[0], "MicroVideoOffset=7"));
  }
  SECTION("an empty payload") {
    const iso::WalkResult w = walk_bytes(uuid_box(kOther, {}));
    const auto nodes = uuid_nodes(w);
    REQUIRE(nodes.size() == 1);
    CHECK(nodes[0]->description == "unknown uuid");
  }
}

TEST_CASE("a PIFF tenc with a bad IV size raises CNT-6003", "[container][decoders][uuid][fast]") {
  const iso::WalkResult w = walk_bytes(uuid_box(kPiffTenc, full(0, 0, cat({be(1, 3), be(5, 1), kKid}))));
  const auto nodes = uuid_nodes(w);
  REQUIRE(nodes.size() == 1);
  CHECK(has_code(*nodes[0], "CNT-6003"));
}

// ---- group M ----------------------------------------------------------------------------------------------------

TEST_CASE("tapt decodes the clean, production and encoded aperture dimensions", "[container][decoders][qt][fast]") {
  const auto dims = [](uint32_t w, uint32_t h) {
    return full(0, 0, cat({be(uint64_t{w} << 16U, 4), be(uint64_t{h} << 16U, 4)}));
  };
  const Bytes file =
      box("tapt", cat({box("clef", dims(1920, 1080)), box("prof", dims(1920, 1080)), box("enof", dims(1440, 1080))}));
  const iso::WalkResult w = walk_bytes(file);
  const BoxNodeT* clef = find_box(w.top_level, "clef");
  const BoxNodeT* enof = find_box(w.top_level, "enof");
  REQUIRE(clef != nullptr);
  REQUIRE(enof != nullptr);
  CHECK(field(*clef, "width").svalue == "1920.0");
  CHECK(field(*clef, "height").svalue == "1080.0");
  CHECK(field(*enof, "width").svalue == "1440.0");
  CHECK(find_box(w.top_level, "prof") != nullptr);
  CHECK(!any_code(w, "CNT-1001"));
}

TEST_CASE("gmhd decodes gmin and the text matrix", "[container][decoders][qt][fast]") {
  const Bytes gmin =
      box("gmin", full(0, 0, cat({be(0x40, 2), be(0x8000, 2), be(0x8000, 2), be(0x8000, 2), be(0, 2), be(0, 2)})));
  const Bytes identity = cat(
      {be(0x10000, 4), be(0, 4), be(0, 4), be(0, 4), be(0x10000, 4), be(0, 4), be(0, 4), be(0, 4), be(0x40000000, 4)});
  const iso::WalkResult w = walk_bytes(box("gmhd", cat({gmin, box("text", identity)})));
  const BoxNodeT* g = find_box(w.top_level, "gmin");
  const BoxNodeT* t = find_box(w.top_level, "text");
  REQUIRE(g != nullptr);
  REQUIRE(t != nullptr);
  CHECK(field(*g, "graphics_mode").uvalue == 0x40);
  CHECK(field(*g, "graphics_mode").svalue == "dither copy");
  CHECK(field(*g, "opcolor/opcolor[2]").uvalue == 0x8000);
  CHECK(field(*t, "matrix").svalue == "identity");
}

TEST_CASE("wave: frma, the mp4a placeholder, enda and the terminator box", "[container][decoders][qt][fast]") {
  const Bytes wave = box(
      "wave", cat({box("frma", str("mp4a")), box("mp4a", Bytes(4, 0)), box("enda", be(1, 2)), be(8, 4), Bytes(4, 0)}));
  const iso::WalkResult w = walk_bytes(wave);
  const BoxNodeT* wv = find_box(w.top_level, "wave");
  REQUIRE(wv != nullptr);
  REQUIRE(wv->children.size() == 4);
  CHECK(wv->children[0]->fourcc == "frma");
  CHECK(field(*wv->children[0], "data_format").svalue == "mp4a");
  CHECK(wv->children[1]->fourcc == "mp4a");
  CHECK(wv->children[1]->diagnostics.empty());
  CHECK(wv->children[2]->fourcc == "enda");
  CHECK(field(*wv->children[2], "littleEndian").svalue == "little-endian samples");
  CHECK(wv->children[3]->description == "wave terminator");
  CHECK(!has_code(*wv->children[3], "CNT-0109"));
  CHECK(!has_code(*wv->children[3], "CNT-1001"));
  CHECK(wv->children[3]->fourcc == "\\x00\\x00\\x00\\x00");
}

TEST_CASE("a zero-type box outside wave is still CNT-0109", "[container][decoders][qt][fast]") {
  const iso::WalkResult w = walk_bytes(cat({box("free", Bytes(4, 0)), be(8, 4), Bytes(4, 0)}));
  CHECK(any_code(w, "CNT-0109"));
}

TEST_CASE("chan names the layout tag and the channel descriptions", "[container][decoders][qt][fast]") {
  SECTION("a tag only") {
    const Bytes chan = box("chan", full(0, 0, cat({be((121U << 16U) | 6U, 4), be(0, 4), be(0, 4)})));
    const iso::WalkResult w = walk_bytes(chan);
    const BoxNodeT* c = find_box(w.top_level, "chan");
    REQUIRE(c != nullptr);
    CHECK(field(*c, "mChannelLayoutTag").svalue == "MPEG 5.1 A, 6 channels");
    CHECK(c->diagnostics.empty());
  }
  SECTION("stereo") {
    const Bytes chan = box("chan", full(0, 0, cat({be((101U << 16U) | 2U, 4), be(0, 4), be(0, 4)})));
    const iso::WalkResult w = walk_bytes(chan);
    const BoxNodeT* c = find_box(w.top_level, "chan");
    REQUIRE(c != nullptr);
    CHECK(field(*c, "mChannelLayoutTag").svalue == "Stereo, 2 channels");
  }
  SECTION("descriptions") {
    const Bytes d0 = cat({be(1, 4), be(0, 4), be(0x3f800000, 4), be(0, 4), be(0, 4)});
    const Bytes d1 = cat({be(2, 4), be(0, 4), be(0, 4), be(0, 4), be(0, 4)});
    const Bytes chan = box("chan", full(0, 0, cat({be(0, 4), be(0, 4), be(2, 4), d0, d1})));
    const iso::WalkResult w = walk_bytes(chan);
    const BoxNodeT* c = find_box(w.top_level, "chan");
    REQUIRE(c != nullptr);
    CHECK(field(*c, "mChannelLayoutTag").svalue == "UseChannelDescriptions, 0 channels");
    CHECK(field(*c, "channel_descriptions/channel_description[0]/mChannelLabel").svalue == "Left");
    CHECK(field(*c, "channel_descriptions/channel_description[0]/mCoordinates[0]").svalue == "1.0");
    CHECK(field(*c, "channel_descriptions/channel_description[1]/mChannelLabel").svalue == "Right");
  }
  SECTION("a description count beyond the payload is CNT-1002, not a crash") {
    const Bytes chan = box("chan", full(0, 0, cat({be(0, 4), be(0, 4), be(0xFFFFFFFFU, 4), filled(20, 0)})));
    const iso::WalkResult w = walk_bytes(chan);
    const BoxNodeT* c = find_box(w.top_level, "chan");
    REQUIRE(c != nullptr);
    CHECK(has_code(*c, "CNT-1002"));
  }
}

// ---- real files (fetched corpora) --------------------------------------------------------------------------------

TEST_CASE("syn_mp4_piff: the PIFF uuid nodes carry their descriptions and CNT-6010",
          "[container][decoders][uuid][needs-corpus]") {
  const auto path = ovt::test::corpus_or_skip("syn_mp4_piff");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const iso::WalkResult w = iso::walk(*file);
  std::vector<const BoxNodeT*> uuids = uuid_nodes(w);
  const auto described = [&](std::string_view d) {
    return std::ranges::any_of(uuids,
                               [&](const BoxNodeT* n) { return n->description == d && has_code(*n, "CNT-6010"); });
  };
  CHECK(described("PIFF TrackEncryptionBox"));
  CHECK(described("PIFF SampleEncryptionBox"));
  // Every PIFF node decodes without an Error, and the fields carry real values.
  bool tenc_seen = false;
  bool senc_seen = false;
  for (const BoxNodeT* n : uuids) {
    for (const auto& d : n->diagnostics) {
      INFO(n->description << ": " << d->code << " " << d->message);
      CHECK(d->severity != ovt::fb::Severity::Error);
    }
    if (n->description == "PIFF TrackEncryptionBox") {
      tenc_seen = true;
      const uint64_t iv = field(*n, "default_IV_size").uvalue;
      CHECK((iv == 8 || iv == 16));
      CHECK(field(*n, "default_KID").svalue.size() == 36);
    } else if (n->description == "PIFF SampleEncryptionBox") {
      senc_seen = true;
      CHECK(field(*n, "sample_count").uvalue > 0);
      CHECK(!has_code(*n, "CNT-6001"));
    }
  }
  CHECK(tenc_seen);
  CHECK(senc_seen);
}

TEST_CASE("misc_pixel_motion_photo: the XMP uuid derives the video offset",
          "[container][decoders][uuid][needs-corpus][slow]") {
  const auto path = ovt::test::corpus_or_skip("misc_pixel_motion_photo");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const iso::WalkResult w = iso::walk(*file);
  const BoxNodeT* xmp_node = nullptr;
  for (const BoxNodeT* n : uuid_nodes(w)) {
    if (!derived_of(*n).empty() && child(n->fields, "xmp") != nullptr) {
      xmp_node = n;
    }
  }
  REQUIRE(xmp_node != nullptr);
  // AT2: n equals the value written in the XMP, and file_size - n is the start of the embedded video (an `ftyp`).
  const uint64_t n = xmp_micro_video_offset(field(*xmp_node, "xmp").svalue);
  REQUIRE(n > 0);
  REQUIRE(n <= file->size());
  CHECK(has_derived(*xmp_node, "MicroVideoOffset=" + std::to_string(n)));
  const uint64_t start = file->size() - n;
  CHECK(has_derived(*xmp_node, "video starts at file offset " + std::to_string(start)));
  std::array<uint8_t, 8> head{};
  REQUIRE(file->read(start, head.size(), head.data()) == head.size());
  CHECK(std::string(head.begin() + 4, head.end()) == "ftyp");
}

TEST_CASE("misc_iphone_hevc_mov: tapt/clef and wave children", "[container][decoders][qt][needs-corpus][slow]") {
  const auto path = ovt::test::corpus_or_skip("misc_iphone_hevc_mov");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const iso::WalkResult w = iso::walk(*file);
  const BoxNodeT* clef = find_box(w.top_level, "clef");
  const BoxNodeT* tkhd = find_box(w.top_level, "tkhd");
  REQUIRE(clef != nullptr);
  REQUIRE(tkhd != nullptr);
  CHECK(field(*clef, "width").svalue == field(*tkhd, "width").svalue);
  // AT3, second half: `wave` children include `frma` and `enda`. A capture without `wave` fails here and becomes a
  // spec-question with the data fact (review of #910).
  const BoxNodeT* wave = find_box(w.top_level, "wave");
  REQUIRE(wave != nullptr);
  CHECK(find_box(wave->children, "frma") != nullptr);
  CHECK(find_box(wave->children, "enda") != nullptr);
}
