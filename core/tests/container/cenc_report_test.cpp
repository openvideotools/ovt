// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the encryption report (chapter 08 §8.10, WI-4.212): the `pssh` payload summaries (PlayReady, Widevine), PIFF
// parity (the `uuid` track and sample encryption boxes map into the same EncryptionInfo fields as `tenc` / `senc`) and
// the key-rotation summary. Files are built in memory; AT1 appends a PlayReady `pssh` to the corpus file
// `syn_mp4_cenc_cbcs` and AT2 reads `syn_mp4_piff` ([needs-corpus]).

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/isobmff/cenc_report.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt_container_generated.h"
#include "test_support/corpus.h"

namespace {

namespace iso = ovt::container::isobmff;
using Bytes = std::vector<uint8_t>;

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
Bytes uuid_box(const std::array<uint8_t, 16>& usertype, const Bytes& payload) {
  return cat({be(24 + payload.size(), 4), str("uuid"), Bytes(usertype.begin(), usertype.end()), payload});
}

constexpr uint32_t kTrack = 1;
const Bytes kKid = [] {
  Bytes k;
  for (uint8_t i = 0; i < 16; ++i) {
    k.push_back(static_cast<uint8_t>(0xA0 + i));
  }
  return k;
}();
constexpr std::string_view kKidText = "a0a1a2a3-a4a5-a6a7-a8a9-aaabacadaeaf";

constexpr std::array<uint8_t, 16> kPlayReadyId = {0x9a, 0x04, 0xf0, 0x79, 0x98, 0x40, 0x42, 0x86,
                                                  0xab, 0x92, 0xe6, 0x5b, 0xe0, 0x88, 0x5f, 0x95};
constexpr std::array<uint8_t, 16> kWidevineId = {0xed, 0xef, 0x8b, 0xa9, 0x79, 0xd6, 0x4a, 0xce,
                                                 0xa3, 0xc8, 0x27, 0xdc, 0xd5, 0x1d, 0x21, 0xed};
constexpr std::array<uint8_t, 16> kPiffTenc = {0x89, 0x74, 0xdb, 0xce, 0x7b, 0xe7, 0x4c, 0x51,
                                               0x84, 0xf9, 0x71, 0x48, 0xf9, 0x88, 0x25, 0x54};
constexpr std::array<uint8_t, 16> kPiffSenc = {0xa2, 0x39, 0x4f, 0x52, 0x5a, 0x9b, 0x4f, 0x14,
                                               0xa2, 0x44, 0x6c, 0x42, 0x7c, 0x64, 0x8d, 0xf4};

std::string base64(const Bytes& in) {
  static constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < in.size(); i += 3) {
    const uint32_t n = (uint32_t{in[i]} << 16U) | (i + 1 < in.size() ? uint32_t{in[i + 1]} << 8U : 0U) |
                       (i + 2 < in.size() ? uint32_t{in[i + 2]} : 0U);
    out += kDigits[(n >> 18U) & 63U];
    out += kDigits[(n >> 12U) & 63U];
    out += i + 1 < in.size() ? kDigits[(n >> 6U) & 63U] : '=';
    out += i + 2 < in.size() ? kDigits[n & 63U] : '=';
  }
  return out;
}

// The KID as a PlayReady GUID: the first three groups little-endian.
Bytes guid_of(Bytes kid) {
  std::swap(kid[0], kid[3]);
  std::swap(kid[1], kid[2]);
  std::swap(kid[4], kid[5]);
  std::swap(kid[6], kid[7]);
  return kid;
}

Bytes utf16le(std::string_view s) {
  Bytes b;
  for (const char c : s) {
    b.push_back(static_cast<uint8_t>(c));
    b.push_back(0);
  }
  return b;
}

Bytes le(uint64_t v, unsigned nbytes) {
  Bytes b = be(v, nbytes);
  std::ranges::reverse(b);
  return b;
}

constexpr std::string_view kLaUrl = "https://license.example/rightsmanager.asmx";

// A PlayReady `pssh` v0 whose WRMHEADER 4.0.0.0 carries `kid`.
Bytes playready_pssh(const Bytes& kid, std::string_view la_url = kLaUrl, std::string_view algid = "AESCTR") {
  const std::string xml =
      "<WRMHEADER xmlns=\"http://schemas.microsoft.com/DRM/2007/03/PlayReadyHeader\" version=\"4.0.0.0\"><DATA>"
      "<PROTECTINFO><KEYLEN>16</KEYLEN><ALGID>" +
      std::string(algid) + "</ALGID></PROTECTINFO><KID>" + base64(guid_of(kid)) + "</KID><LA_URL>" +
      std::string(la_url) + "</LA_URL></DATA></WRMHEADER>";
  const Bytes record = cat({le(1, 2), le(utf16le(xml).size(), 2), utf16le(xml)});
  const Bytes object = cat({le(6 + record.size(), 4), le(1, 2), record});
  return box("pssh", full(0, 0, cat({Bytes(kPlayReadyId.begin(), kPlayReadyId.end()), be(object.size(), 4), object})));
}

Bytes widevine_pssh(const Bytes& provider = str("test"), const Bytes& policy = str("pol")) {
  const auto varint = [](size_t n) {
    Bytes b;
    for (; n >= 0x80; n >>= 7U) {
      b.push_back(static_cast<uint8_t>(0x80U | (n & 0x7FU)));
    }
    b.push_back(static_cast<uint8_t>(n));
    return b;
  };
  const Bytes data = cat({Bytes{0x12, 16}, kKid, Bytes{0x1a}, varint(provider.size()), provider, Bytes{0x32},
                          varint(policy.size()), policy});
  return box("pssh", full(0, 0, cat({Bytes(kWidevineId.begin(), kWidevineId.end()), be(data.size(), 4), data})));
}

Bytes ftyp() {
  return box("ftyp", cat({str("isom"), be(0, 4), str("isom"), str("cmfc")}));
}

// A PIFF-encrypted AVC entry: one `sinf` with schm `piff` and the PIFF TrackEncryptionBox in `schi`.
Bytes piff_entry(uint32_t algorithm, uint8_t iv_size) {
  const Bytes tenc = uuid_box(kPiffTenc, full(0, 0, cat({be(algorithm, 3), be(iv_size, 1), kKid})));
  const Bytes sinf = box("sinf", cat({box("frma", str("avc1")),
                                      box("schm", full(0, 0, cat({str("piff"), be(0x10001, 4)}))), box("schi", tenc)}));
  return box("encv", cat({Bytes(78, 0), box("avcC", Bytes{1, 100, 0, 30, 0xFF, 0xE0, 0}), sinf}));
}

Bytes trak(const Bytes& entry) {
  const Bytes tkhd = box("tkhd", full(0, 3,
                                      cat({be(0, 4), be(0, 4), be(kTrack, 4), be(0, 4), be(0, 4), Bytes(8, 0), be(0, 4),
                                           be(0, 4), Bytes(36, 0), be(0, 4), be(0, 4)})));
  const Bytes mdhd = box("mdhd", full(0, 0, cat({be(0, 8), be(1000, 4), be(0, 8)})));
  const Bytes hdlr = box("hdlr", full(0, 0, cat({be(0, 4), str("vide"), Bytes(12, 0), Bytes{0}})));
  const Bytes stsd = box("stsd", full(0, 0, cat({be(1, 4), entry})));
  const Bytes tables = cat({box("stts", full(0, 0, be(0, 4))), box("stsc", full(0, 0, be(0, 4))),
                            box("stsz", full(0, 0, cat({be(0, 4), be(0, 4)}))), box("stco", full(0, 0, be(0, 4)))});
  return box("trak", cat({tkhd, box("mdia", cat({mdhd, hdlr, box("minf", box("stbl", cat({stsd, tables})))}))}));
}

Bytes trex() {
  return box("mvex", box("trex", full(0, 0, cat({be(kTrack, 4), be(1, 4), be(40, 4), be(0, 4), be(0, 4)}))));
}

constexpr uint32_t kSampleSize = 64;

// The override block of a PIFF senc (flag 1): AlgorithmID, IV size and KID of the samples of the box.
struct PiffOverride {
  uint32_t algorithm = 1;
  uint8_t iv_size = 8;
  Bytes kid = kKid;
};

// The PIFF senc payload of two samples (IV `iv_size` bytes of 1.. and one subsample 5 + 59 each); with `o` flag 1 adds
// the override block and the records use its IV size.
Bytes piff_senc_payload(const std::optional<PiffOverride>& o) {
  Bytes records;
  const uint8_t iv_size = o ? o->iv_size : 8;
  for (uint8_t i = 1; i <= 2; ++i) {
    records = cat({records, Bytes(iv_size, i), be(1, 2), be(5, 2), be(kSampleSize - 5, 4)});
  }
  const Bytes override_bytes = o ? cat({be(o->algorithm, 3), be(o->iv_size, 1), o->kid}) : Bytes{};
  return full(0, o ? 3 : 2, cat({override_bytes, be(2, 4), records}));
}

// A fragmented PIFF file: moov (+ `moov_extra`) without samples, one moof with two samples and a PIFF senc.
Bytes piff_file(const std::optional<PiffOverride>& o, const Bytes& moov_extra = {}) {
  Bytes payload;
  Bytes trun = cat({be(2, 4), be(0, 4)});
  for (int i = 0; i < 2; ++i) {
    payload = cat({payload, be(kSampleSize - 4, 4), Bytes{0x65}, Bytes(kSampleSize - 5, 0x11)});
    trun = cat({trun, be(kSampleSize, 4)});
  }
  const auto build = [&](uint32_t data_offset) {
    Bytes t = trun;
    std::copy_n(be(data_offset, 4).begin(), 4, t.begin() + 4);
    const Bytes traf = box("traf", cat({box("tfhd", full(0, 0x20000, be(kTrack, 4))), box("tfdt", full(1, 0, be(0, 8))),
                                        box("trun", full(0, 0x201, t)), uuid_box(kPiffSenc, piff_senc_payload(o))}));
    return box("moof", cat({box("mfhd", full(0, 0, be(1, 4))), traf}));
  };
  const Bytes moov = box("moov", cat({trak(piff_entry(1, 8)), trex(), moov_extra}));
  return cat({ftyp(), moov, build(static_cast<uint32_t>(build(0).size() + 8)), box("mdat", payload)});
}

struct Opened {
  ovt_File handle;
  ovt_Container* c = nullptr;
  explicit Opened(const Bytes& bytes) : handle{std::make_unique<ovt::io::MemoryFile>(bytes)} {
    REQUIRE(ovt_container_open(&handle, &c) == OVT_OK);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;
  ~Opened() { ovt_container_close(c); }
};

std::unique_ptr<ovt::fb::EncryptionInfoT> encryption_of(ovt_Container* c) {
  ovt_Buffer b{};
  REQUIRE(ovt_container_encryption(c, 0, 0, 0, &b) == OVT_OK);
  flatbuffers::Verifier v(b.data, b.size);
  REQUIRE(v.VerifyBuffer<ovt::fb::EncryptionInfo>(nullptr));
  auto info =
      std::unique_ptr<ovt::fb::EncryptionInfoT>(flatbuffers::GetRoot<ovt::fb::EncryptionInfo>(b.data)->UnPack());
  delete[] b.data;  // §12.3.1 rule 3a
  return info;
}

Bytes read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Appends `extra` to the `moov` box of `file` (a 32-bit-size `moov`).
Bytes append_to_moov(Bytes file, const Bytes& extra) {
  size_t at = 0;
  while (at + 8 <= file.size()) {
    const size_t size =
        (size_t{file[at]} << 24U) | (size_t{file[at + 1]} << 16U) | (size_t{file[at + 2]} << 8U) | file[at + 3];
    REQUIRE(size >= 8);
    if (std::string_view(reinterpret_cast<const char*>(&file[at + 4]), 4) == "moov") {
      REQUIRE(size != 1);
      const Bytes grown = be(size + extra.size(), 4);
      std::copy(grown.begin(), grown.end(), file.begin() + static_cast<std::ptrdiff_t>(at));
      file.insert(file.begin() + static_cast<std::ptrdiff_t>(at + size), extra.begin(), extra.end());
      return file;
    }
    at += size;
  }
  FAIL("no moov");
  return file;
}

}  // namespace

TEST_CASE("cenc report: the PlayReady pssh summary shows the KID, the licence URL and the algorithm",
          "[container][cenc][report][fast]") {
  const Opened o(piff_file(std::nullopt, playready_pssh(kKid)));
  const auto info = encryption_of(o.c);
  REQUIRE(info->pssh.size() == 1);
  CHECK(info->pssh[0]->system_name == "PlayReady");
  CHECK(info->pssh[0]->summary ==
        "PlayReady: KID=" + std::string(kKidText) + ", LA_URL=" + std::string(kLaUrl) + ", ALGID=AESCTR");
}

TEST_CASE("cenc report: the Widevine pssh summary shows the provider, the key ids and the policy",
          "[container][cenc][report][fast]") {
  const Opened o(piff_file(std::nullopt, widevine_pssh()));
  const auto info = encryption_of(o.c);
  REQUIRE(info->pssh.size() == 1);
  CHECK(info->pssh[0]->summary == "Widevine: provider=test, key_ids=[" + std::string(kKidText) + "], policy=pol");
}

TEST_CASE("cenc report: a pssh of another system is summarised by its name", "[container][cenc][report][fast]") {
  ovt::fb::PsshInfoT p;
  p.system_id = Bytes(16, 0x42);
  p.kids = kKid;
  iso::fill_pssh_summary(p, {});
  CHECK(p.summary == "42424242-4242-4242-4242-424242424242 key_ids=[" + std::string(kKidText) + "]");
  p.system_name = "Common";
  p.kids.clear();
  iso::fill_pssh_summary(p, {});
  CHECK(p.summary == "Common");
}

TEST_CASE("cenc report: PIFF uuid boxes fill the same EncryptionInfo fields", "[container][cenc][report][piff][fast]") {
  const Opened o(piff_file(std::nullopt));
  const auto info = encryption_of(o.c);
  CHECK(info->scheme_type == "piff");
  CHECK(info->default_kid == kKid);
  CHECK(info->default_iv_size == 8);
  REQUIRE(info->samples.size() == 2);
  for (uint8_t i = 0; i < 2; ++i) {
    const auto& s = *info->samples[i];
    CHECK(s.is_protected);
    CHECK(s.kid == kKid);
    CHECK(s.iv == Bytes(8, static_cast<uint8_t>(i + 1)));
    REQUIRE(s.subsamples.size() == 1);
    CHECK(s.subsamples[0]->clear_bytes == 5);
    CHECK(s.subsamples[0]->protected_bytes == kSampleSize - 5);
  }
}

TEST_CASE("cenc report: a PIFF senc override block replaces the tenc KID and IV size",
          "[container][cenc][report][piff][fast]") {
  const Bytes other_kid(16, 0x5C);
  {
    const Opened o(piff_file(PiffOverride{1, 16, other_kid}));
    const auto info = encryption_of(o.c);
    CHECK(info->default_kid == kKid);  // the track default is still the tenc's
    REQUIRE(info->samples.size() == 2);
    for (uint8_t i = 0; i < 2; ++i) {
      const auto& s = *info->samples[i];
      CHECK(s.is_protected);
      CHECK(s.kid == other_kid);
      CHECK(s.iv == Bytes(16, static_cast<uint8_t>(i + 1)));
      REQUIRE(s.subsamples.size() == 1);
      CHECK(s.subsamples[0]->protected_bytes == kSampleSize - 5);
    }
    const auto runs = iso::key_rotation(*info);
    REQUIRE(runs.size() == 1);
    CHECK(runs[0].kid == other_kid);
  }
  {
    const Opened o(piff_file(PiffOverride{0, 8, other_kid}));  // AlgorithmID 0: not encrypted
    const auto info = encryption_of(o.c);
    REQUIRE(info->samples.size() == 2);
    for (const auto& s : info->samples) {
      CHECK_FALSE(s->is_protected);
    }
  }
}

namespace {

bool printable_utf8(std::string_view s) {
  return std::ranges::none_of(s, [](char ch) {
    const auto c = static_cast<uint8_t>(ch);
    return c < 0x20 || c == 0x7F;
  });
}

}  // namespace

TEST_CASE("cenc report: file text in a summary is escaped and capped", "[container][cenc][report][fast]") {
  SECTION("Widevine provider and policy") {
    Bytes provider = str("a");
    provider.push_back(0);
    provider.push_back('\n');
    provider.push_back(0xFF);                       // not UTF-8
    provider.insert(provider.end(), {0xC3, 0xA9});  // é, well-formed
    const Opened o(piff_file(std::nullopt, widevine_pssh(provider, Bytes(200, 'p'))));
    const auto info = encryption_of(o.c);
    REQUIRE(info->pssh.size() == 1);
    const std::string& text = info->pssh[0]->summary;
    CHECK(printable_utf8(text));
    CHECK(text.find("provider=a\\x00\\x0a\\xff\xC3\xA9,") != std::string::npos);
    CHECK(text.find(std::string(200, 'p')) != std::string::npos);  // under the cap: untouched
  }
  SECTION("an oversized provider is cut with a marker") {
    const Opened o(piff_file(std::nullopt, widevine_pssh(Bytes(300, 'y'), str("z"))));
    const std::string text = encryption_of(o.c)->pssh[0]->summary;
    CHECK(text.find(std::string(256, 'y') + "\xE2\x80\xA6, key_ids") != std::string::npos);
  }
  SECTION("PlayReady licence URL and algorithm") {
    std::string url = "http://x/";
    url.push_back('\x01');
    url += std::string(300, 'u');
    const Opened o(piff_file(std::nullopt, playready_pssh(kKid, url, "A\x07")));
    const std::string text = encryption_of(o.c)->pssh[0]->summary;
    CHECK(printable_utf8(text));
    CHECK(text.find("LA_URL=http://x/\\x01") != std::string::npos);
    CHECK(text.find("\xE2\x80\xA6, ALGID=A\\x07") != std::string::npos);  // cut, then the marker
    CHECK(text.find(std::string(257, 'u')) == std::string::npos);
  }
}

TEST_CASE("cenc report: key_rotation lists the runs of one KID", "[container][cenc][report][fast]") {
  ovt::fb::EncryptionInfoT info;
  const Bytes a(16, 1);
  const Bytes b(16, 2);
  const auto add = [&](uint64_t index, bool prot, const Bytes& kid) {
    auto s = std::make_unique<ovt::fb::SampleEncryptionT>();
    s->sample_index = index;
    s->is_protected = prot;
    s->kid = kid;
    info.samples.push_back(std::move(s));
  };
  add(0, true, a);
  add(1, true, a);
  add(2, true, b);
  add(3, false, b);
  add(4, true, a);
  const auto runs = iso::key_rotation(info);
  REQUIRE(runs.size() == 4);
  CHECK(runs[0].kid == a);
  CHECK(runs[0].first_sample == 0);
  CHECK(runs[0].last_sample == 1);
  CHECK(runs[1].kid == b);
  CHECK(runs[1].first_sample == 2);
  CHECK(runs[1].last_sample == 2);
  CHECK(runs[2].kid.empty());  // the unprotected sample
  CHECK(runs[2].first_sample == 3);
  CHECK(runs[3].kid == a);
  CHECK(runs[3].first_sample == 4);
  CHECK(iso::key_rotation(ovt::fb::EncryptionInfoT{}).empty());
}

// ---- the real files (AT1, AT2) ---------------------------------------------------------------------------------

// AT1 is checked through the C API instead of `ovt probe --enc --format json` (#1309).
TEST_CASE("cenc report: syn_mp4_cenc_cbcs with a PlayReady pssh reports the WRMHEADER KID",
          "[container][cenc][report][needs-corpus][fast]") {
  const auto primary = ovt::test::corpus_or_skip("syn_mp4_edit_list_frag_cenc");  // the entry's files sit side by side
  const auto path = primary.parent_path() / "syn_mp4_cenc_cbcs.mp4";
  if (!std::filesystem::is_regular_file(path)) {
    INFO("corpus file missing: syn_mp4_cenc_cbcs.mp4");
    CHECK_FALSE(ovt::test::require_corpora());
    SKIP("syn_mp4_cenc_cbcs.mp4 is not in the corpus cache");
  }
  const Opened plain(read_file(path));
  const Bytes tenc_kid = encryption_of(plain.c)->default_kid;
  REQUIRE(tenc_kid.size() == 16);

  const Opened o(append_to_moov(read_file(path), playready_pssh(tenc_kid)));
  const auto info = encryption_of(o.c);
  REQUIRE_FALSE(info->pssh.empty());
  const auto& pssh = *info->pssh.back();
  CHECK(pssh.system_name == "PlayReady");
  REQUIRE_FALSE(info->samples.empty());
  CHECK(info->samples[0]->kid == tenc_kid);
  // The summary carries the KID that samples[0].kid holds, in the dashed form of the CENC byte order.
  std::string expected = "PlayReady: KID=";
  static constexpr std::string_view kHex = "0123456789abcdef";
  for (size_t i = 0; i < tenc_kid.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      expected += '-';
    }
    expected += kHex[tenc_kid[i] >> 4U];
    expected += kHex[tenc_kid[i] & 15U];
  }
  CHECK(pssh.summary.starts_with(expected));
}

TEST_CASE("cenc report: smooth_piff.ismv is scheme piff with per-sample IVs",
          "[container][cenc][report][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_mp4_piff");
  const Opened o(read_file(path));
  const auto info = encryption_of(o.c);
  CHECK(info->scheme_type == "piff");
  REQUIRE_FALSE(info->samples.empty());
  for (const auto& s : info->samples) {
    CHECK(s->is_protected);
    CHECK_FALSE(s->iv.empty());
  }
}

// Writes the fuzz seeds for fuzz_isobmff_tree built from the same fixtures; run by hand:
//   ovt_tests_container "cenc report: write the fuzz seeds" with OVT_FUZZ_SEED_DIR set.
TEST_CASE("cenc report: write the fuzz seeds", "[.][fuzz-seeds]") {
  const char* dir = std::getenv("OVT_FUZZ_SEED_DIR");  // NOLINT(concurrency-mt-unsafe)
  REQUIRE(dir != nullptr);
  const auto write = [&](std::string_view name, const Bytes& bytes) {
    std::ofstream out(std::filesystem::path(dir) / std::string(name), std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(out.good());
  };
  write("seed_pssh_playready_wrmheader.bin", piff_file(std::nullopt, playready_pssh(kKid)));
  write("seed_pssh_widevine.bin", piff_file(std::nullopt, widevine_pssh()));
  write("seed_piff_tenc_senc_override.bin", piff_file(PiffOverride{1, 16, Bytes(16, 0x5C)}));
}
