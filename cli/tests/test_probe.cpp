// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.503: `ovt probe` (chapter 12 §12.2.2) run in-process through ovt::cli::run(). The fast cases use a fragmented
// MP4 built here (no corpus media is committed); the [needs-corpus] cases run acceptance tests 1, 3 and 4 and the
// step 7 MP4Box -diso parity on the corpus files they name.
// Goldens: cli/tests/golden/probe/ (OVT_UPDATE_GOLDEN=1 rewrites them).

#include <unistd.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app.h"
#include "completions.h"
#include "container/diagnostics.h"
#include "test_support/corpus.h"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using nlohmann::json;

// ---- a fragmented MP4: ftyp, moov (one avc1 track, empty tables, mvex/trex), then moof+mdat pairs -------------------

void put(Bytes& b, std::uint64_t v, int nbytes) {
  for (int s = (nbytes - 1) * 8; s >= 0; s -= 8) {
    b.push_back(static_cast<std::uint8_t>(v >> static_cast<unsigned>(s)));
  }
}
void put_str(Bytes& b, std::string_view s) {
  b.insert(b.end(), s.begin(), s.end());
}
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes b;
  for (const Bytes& p : parts) {
    b.insert(b.end(), p.begin(), p.end());
  }
  return b;
}
Bytes box(std::string_view type, const Bytes& payload = {}) {
  Bytes b;
  put(b, 8 + payload.size(), 4);
  put_str(b, type);
  return cat({b, payload});
}
Bytes full_box(std::string_view type, std::uint32_t version_flags, const Bytes& payload) {
  Bytes p;
  put(p, version_flags, 4);
  return box(type, cat({p, payload}));
}
Bytes words(std::initializer_list<std::uint64_t> v, int nbytes = 4) {
  Bytes b;
  for (const std::uint64_t x : v) {
    put(b, x, nbytes);
  }
  return b;
}
Bytes matrix() {
  return words({0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000});
}

// `elst` (WI-4.216b), when given, goes into an `edts` placed in the trak after tkhd. `complete`: also the boxes and
// parameter sets the Standard rules ask for (dinf/dref, one SPS and one PPS in avcC), so that ovt_container_validate
// finds no Error (WI-1.224g); the goldens use the bare file.
Bytes moov(bool encrypted = false, const Bytes& elst = {}, bool complete = false) {
  const Bytes mvhd = full_box(
      "mvhd", 0, cat({words({0, 0, 1000, 0, 0x10000}), Bytes{1, 0}, Bytes(10, 0), matrix(), Bytes(24, 0), words({2})}));
  const Bytes tkhd =
      full_box("tkhd", 3, cat({words({0, 0, 1, 0, 0}), Bytes(16, 0), matrix(), words({64U << 16U, 32U << 16U})}));
  const Bytes mdhd = full_box("mdhd", 0, cat({words({0, 0, 1000, 0}), words({0x15C7, 0}, 2)}));
  const Bytes hdlr = full_box("hdlr", 0, cat({words({0}), Bytes{'v', 'i', 'd', 'e'}, Bytes(13, 0)}));
  Bytes entry = Bytes(6, 0);
  put(entry, 1, 2);
  entry =
      cat({entry, Bytes(16, 0), words({64, 32}, 2), words({0x480000, 0x480000, 0}), words({1}, 2), Bytes(32, 0),
           words({0x18, 0xFFFF}, 2),
           box("avcC", complete ? Bytes{0x01, 0x4D, 0x40, 0x0A, 0xFF, 0xE1, 0x00, 0x17, 0x67, 0x4D, 0x40, 0x0A, 0xEC,
                                        0xA2, 0x3D, 0x80, 0x88, 0x00, 0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x03, 0x01,
                                        0x90, 0x78, 0x91, 0x2C, 0xB0, 0x01, 0x00, 0x05, 0x68, 0xEA, 0xE3, 0xCB, 0x20}
                                // the avcC of core/tests/data/container_stream/h264.mp4
                                : Bytes{1, 0x64, 0x00, 0x1F, 0xFF, 0xE0, 0})});
  if (encrypted) {  // a cenc sinf: frma avc1, schm cenc, tenc (protected, 8-byte IVs, KID a0..af)
    Bytes kid;
    for (std::uint8_t i = 0; i < 16; ++i) {
      kid.push_back(static_cast<std::uint8_t>(0xA0 + i));
    }
    entry = cat({entry, box("sinf", cat({box("frma", Bytes{'a', 'v', 'c', '1'}),
                                         full_box("schm", 0, cat({Bytes{'c', 'e', 'n', 'c'}, words({0x10000})})),
                                         box("schi", full_box("tenc", 0, cat({words({0}, 2), Bytes{1, 8}, kid})))}))});
  }
  const Bytes stbl = box("stbl", cat({full_box("stsd", 0, cat({words({1}), box(encrypted ? "encv" : "avc1", entry)})),
                                      full_box("stts", 0, words({0})), full_box("stsc", 0, words({0})),
                                      full_box("stsz", 0, words({0, 0})), full_box("stco", 0, words({0}))}));
  const Bytes dinf = complete ? box("dinf", full_box("dref", 0, cat({words({1}), full_box("url ", 1, {})}))) : Bytes{};
  const Bytes minf = box("minf", cat({full_box("vmhd", 1, Bytes(8, 0)), dinf, stbl}));
  const Bytes edts = elst.empty() ? Bytes{} : box("edts", elst);
  const Bytes trak = box("trak", cat({tkhd, edts, box("mdia", cat({mdhd, hdlr, minf}))}));
  const Bytes mvex = box("mvex", full_box("trex", 0, words({1, 1, 100, 0, 0})));
  return box("moov", cat({mvhd, trak, mvex}));
}

// One fragment of `n` samples of 16 bytes and duration 100; the first sample of each fragment is sync. With `seig_kid`
// (16 bytes) the traf carries a `seig` sample group (traf-level `sgpd` v1 + `sbgp`) that maps every sample to that KID
// (WI-4.212b AT1, #1453).
Bytes fragment(std::uint32_t seq, std::uint64_t base_time, std::uint32_t n, bool senc = false,
               const Bytes& seig_kid = {}) {
  const auto build = [&](std::uint32_t data_offset) {
    Bytes trun_entries;
    for (std::uint32_t i = 0; i < n; ++i) {
      put(trun_entries, 100, 4);
      put(trun_entries, 16, 4);
      put(trun_entries, i == 0 ? 0x02000000 : 0x01010000, 4);
    }
    Bytes senc_box;
    if (senc) {  // per sample: an 8-byte IV and one subsample of 4 clear and 12 protected bytes
      Bytes records = words({n});
      for (std::uint32_t i = 0; i < n; ++i) {
        records = cat({records, words({0x1000 + i}, 8), words({1}, 2), words({4}, 2), words({12})});
      }
      senc_box = full_box("senc", 2, records);
    }
    Bytes groups;
    if (!seig_kid.empty()) {  // one CencSampleEncryptionInformationGroupEntry (protected, 8-byte IVs, `seig_kid`)
      const Bytes entry = cat({Bytes{0, 0, 1, 8}, seig_kid});
      groups = cat({full_box("sgpd", 0x01000000, cat({Bytes{'s', 'e', 'i', 'g'}, words({20, 1}), entry})),
                    full_box("sbgp", 0, cat({Bytes{'s', 'e', 'i', 'g'}, words({1, n, 0x10001})}))});
    }
    const Bytes traf =
        box("traf", cat({full_box("tfhd", 0x020000, words({1})), full_box("tfdt", 0x01000000, words({base_time}, 8)),
                         full_box("trun", 0x000701, cat({words({n, data_offset}), trun_entries})), groups, senc_box}));
    return box("moof", cat({full_box("mfhd", 0, words({seq})), traf}));
  };
  const Bytes moof = build(static_cast<std::uint32_t>(build(0).size() + 8));
  return cat({moof, box("mdat", Bytes(std::size_t{16} * n, 0xAB))});
}

// `rotate_from`: the first sample (a multiple of 4) whose fragments map their samples to `kRotatedKid` through `seig`.
const Bytes kRotatedKid(16, 0x5C);
Bytes fragmented_mp4(int fragments, bool encrypted = false, const Bytes& elst = {},
                     std::optional<std::uint32_t> rotate_from = std::nullopt, bool complete = false) {
  Bytes b =
      cat({box("ftyp", cat({Bytes{'i', 's', 'o', '6'}, words({0}), Bytes{'i', 's', 'o', '6', 'm', 'p', '4', '1'}})),
           moov(encrypted, elst, complete)});
  for (int i = 0; i < fragments; ++i) {
    const bool rotated = rotate_from && static_cast<std::uint32_t>(i) * 4U >= *rotate_from;
    b = cat({b, fragment(static_cast<std::uint32_t>(i + 1), 400U * static_cast<std::uint64_t>(i), 4, encrypted,
                         rotated ? kRotatedKid : Bytes{})});
  }
  return b;
}

// An `elst` (version 0) of (segment_duration, media_time) entries at rate 1.
Bytes elst_box(const std::vector<std::pair<std::uint32_t, std::int32_t>>& edits) {
  Bytes p = words({edits.size()});
  for (const auto& [duration, media_time] : edits) {
    put(p, duration, 4);
    put(p, static_cast<std::uint32_t>(media_time), 4);
    put(p, 0x00010000, 4);
  }
  return full_box("elst", 0, p);
}

// ---- running the CLI -----------------------------------------------------------------------------------------

struct TempFile {
  fs::path path;
  explicit TempFile(const Bytes& bytes) {
    static int n = 0;
    path = fs::temp_directory_path() / ("ovt_probe_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(path);
    path /= "a.mp4";
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  ~TempFile() {
    std::error_code ec;
    fs::remove_all(path.parent_path(), ec);
  }
};

std::string slurp(std::FILE* f) {
  std::string s;
  std::rewind(f);
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

Result invoke(std::vector<std::string> args) {
  args.insert(args.begin(), "probe");
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  Result r;
  r.code = ovt::cli::run(args, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

json run_json(const fs::path& file, std::vector<std::string> extra = {}) {
  extra.insert(extra.begin(), {file.string(), "-f", "json"});
  const Result r = invoke(extra);
  INFO(r.err);
  REQUIRE(r.code == 0);
  return json::parse(r.out);
}

std::vector<std::string> lines(const std::string& s) {
  std::vector<std::string> v;
  for (std::size_t at = 0; at < s.size();) {
    const std::size_t nl = s.find('\n', at);
    v.push_back(s.substr(at, nl - at));
    at = nl == std::string::npos ? s.size() : nl + 1;
  }
  return v;
}

void check_golden(const std::string& name, const std::string& actual) {
  const fs::path golden = fs::path(OVT_CLI_TEST_GOLDEN_DIR) / "probe" / name;
  if (std::getenv("OVT_UPDATE_GOLDEN") != nullptr) {  // NOLINT(concurrency-mt-unsafe)
    std::ofstream(golden, std::ios::binary) << actual;
  }
  std::ifstream in(golden, std::ios::binary);
  REQUIRE(in.good());
  const std::string expected((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  CHECK(actual == expected);
}

// Depth of the deepest box that carries `fields`, 0 when none does.
// NOLINTNEXTLINE(misc-no-recursion): the test files are a few levels deep
int deepest_with_fields(const json& boxes, int depth = 1) {
  int deepest = 0;
  for (const json& b : boxes) {
    if (b.contains("fields")) {
      deepest = std::max(deepest, depth);
    }
    if (b.contains("children")) {
      deepest = std::max(deepest, deepest_with_fields(b.at("children"), depth + 1));
    }
  }
  return deepest;
}

Bytes read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The top-level `moof` boxes of `file`, counted straight from the box headers.
std::size_t count_moofs(const Bytes& file) {
  std::size_t n = 0;
  for (std::size_t at = 0; at + 8 <= file.size();) {
    const std::size_t size = (std::size_t{file[at]} << 24U) | (std::size_t{file[at + 1]} << 16U) |
                             (std::size_t{file[at + 2]} << 8U) | file[at + 3];
    n += std::string_view(reinterpret_cast<const char*>(&file[at + 4]), 4) == "moof" ? 1U : 0U;
    at += std::max<std::size_t>(size, 8);
  }
  return n;
}

// ---- a PlayReady `pssh` (WI-4.212 AT1 / WI-4.212b AT2): WRMHEADER 4.0.0.0 carrying the KID as a PlayReady GUID ------

std::string base64(const Bytes& in) {
  static constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (std::size_t i = 0; i < in.size(); i += 3) {
    const std::uint32_t n = (std::uint32_t{in[i]} << 16U) | (i + 1 < in.size() ? std::uint32_t{in[i + 1]} << 8U : 0U) |
                            (i + 2 < in.size() ? std::uint32_t{in[i + 2]} : 0U);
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
    b.push_back(static_cast<std::uint8_t>(c));
    b.push_back(0);
  }
  return b;
}

Bytes le(std::uint64_t v, int nbytes) {
  Bytes b;
  put(b, v, nbytes);
  std::ranges::reverse(b);
  return b;
}

Bytes playready_pssh(const Bytes& kid) {
  const std::string xml =
      "<WRMHEADER xmlns=\"http://schemas.microsoft.com/DRM/2007/03/PlayReadyHeader\" version=\"4.0.0.0\"><DATA>"
      "<PROTECTINFO><KEYLEN>16</KEYLEN><ALGID>AESCBC</ALGID></PROTECTINFO><KID>" +
      base64(guid_of(kid)) + "</KID><LA_URL>https://license.example/rightsmanager.asmx</LA_URL></DATA></WRMHEADER>";
  const Bytes record = cat({le(1, 2), le(utf16le(xml).size(), 2), utf16le(xml)});
  const Bytes object = cat({le(6 + record.size(), 4), le(1, 2), record});
  const Bytes system_id = {0x9a, 0x04, 0xf0, 0x79, 0x98, 0x40, 0x42, 0x86,
                           0xab, 0x92, 0xe6, 0x5b, 0xe0, 0x88, 0x5f, 0x95};
  return full_box("pssh", 0, cat({system_id, words({object.size()}), object}));
}

// Appends `extra` to the `moov` box of `file` (a 32-bit-size `moov`).
Bytes append_to_moov(Bytes file, const Bytes& extra) {
  for (std::size_t at = 0; at + 8 <= file.size();) {
    const std::size_t size = (std::size_t{file[at]} << 24U) | (std::size_t{file[at + 1]} << 16U) |
                             (std::size_t{file[at + 2]} << 8U) | file[at + 3];
    REQUIRE(size >= 8);
    if (std::string_view(reinterpret_cast<const char*>(&file[at + 4]), 4) == "moov") {
      Bytes grown;
      put(grown, size + extra.size(), 4);
      std::copy(grown.begin(), grown.end(), file.begin() + static_cast<std::ptrdiff_t>(at));
      file.insert(file.begin() + static_cast<std::ptrdiff_t>(at + size), extra.begin(), extra.end());
      return file;
    }
    at += size;
  }
  FAIL("no moov");
  return file;
}

// The `tenc` default_KID of `file` (16 bytes after version/flags, reserved, pattern, isProtected and IV size).
Bytes tenc_kid_of(const Bytes& file) {
  const auto it =
      std::search(file.begin(), file.end(), std::string_view("tenc").begin(), std::string_view("tenc").end());
  REQUIRE(it != file.end());
  const auto kid = it + 4 + 4 + 4;
  REQUIRE(std::distance(kid, file.end()) >= 16);
  return {kid, kid + 16};
}

std::string hex(const Bytes& b, bool dashed = false) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string s;
  for (std::size_t i = 0; i < b.size(); ++i) {
    if (dashed && (i == 4 || i == 6 || i == 8 || i == 10)) {
      s += '-';
    }
    s += kHex[b[i] >> 4U];
    s += kHex[b[i] & 15U];
  }
  return s;
}

}  // namespace

// ---- acceptance tests ----------------------------------------------------------------------------------------

TEST_CASE("probe AT1: --fragments -f csv has one row per moof", "[cli][probe][fast]") {
  const Bytes mp4 = fragmented_mp4(5);
  const TempFile f(mp4);
  const Result r = invoke({f.path.string(), "--fragments", "-f", "csv"});
  REQUIRE(r.code == 0);
  const std::vector<std::string> rows = lines(r.out);
  CHECK(rows.front() ==
        "sequence_number,moof_offset,moof_size,base_data_offset,earliest_dts,duration,sample_count,data_offset,data_"
        "size");
  CHECK(rows.size() - 1 == count_moofs(mp4));
  CHECK(rows.size() - 1 == 5);
  check_golden("syn_frag5.fragments.csv", r.out);
}

// WI-4.216b AT1 (#1304): an empty edit then a normal edit, in json, csv and text.
TEST_CASE("probe WI-4.216b AT1: --edits lists the empty and the normal edit of the elst", "[cli][probe][fast]") {
  // Five fragments of four 100-tick samples: 500 ticks of nothing, then the media from tick 100 on.
  const TempFile f(fragmented_mp4(5, false, elst_box({{500, -1}, {1900, 100}})));
  const json result = run_json(f.path, {"--edits"}).at("result");
  REQUIRE(result.contains("edit_lists"));
  REQUIRE(result.at("edit_lists").size() == 1);
  const json list = result.at("edit_lists").at(0);
  CHECK(list.at("track_id") == 1);
  REQUIRE(list.at("segments").size() == 2);
  CHECK(list.at("segments").at(0).at("kind") == "empty");
  CHECK(list.at("segments").at(0).at("segment_duration") == 500);
  CHECK(list.at("segments").at(1).at("kind") == "normal");
  CHECK(list.at("segments").at(1).at("media_time") == 100);
  CHECK(list.at("segments").at(1).at("first_sample") == 1);
  CHECK(list.at("segments").at(1).at("last_sample") == 19);
  CHECK(list.at("implied_start_offset") == 100);
  CHECK_FALSE(result.contains("fragment_timelines"));  // only the view asked for

  const Result csv = invoke({f.path.string(), "--edits", "-f", "csv"});
  REQUIRE(csv.code == 0);
  const std::vector<std::string> rows = lines(csv.out);
  REQUIRE(rows.size() == 3);
  CHECK(rows[0] ==
        "index,kind,segment_duration,media_time,media_rate,presentation_start,presentation_end,first_sample,last_"
        "sample");
  CHECK(rows[1] == "0,empty,500,-1,1,0,500,-1,-1");
  CHECK(rows[2] == "1,normal,1900,100,1,500,2400,1,19");

  const Result text = invoke({f.path.string(), "--edits", "-f", "text"});
  REQUIRE(text.code == 0);
  CHECK(text.out.find("edits (track 0)") != std::string::npos);
  CHECK(text.out.find("empty") != std::string::npos);
  CHECK(text.out.find("normal") != std::string::npos);
}

TEST_CASE("probe: --edits on the h264.mp4 fixture is one normal edit at the composition delay", "[cli][probe][fast]") {
  const fs::path file = fs::path(OVT_CLI_TEST_CORE_DATA_DIR) / "container_stream" / "h264.mp4";
  const json list = run_json(file, {"--edits"}).at("result").at("edit_lists").at(0);
  REQUIRE(list.at("segments").size() == 1);
  CHECK(list.at("segments").at(0).at("kind") == "normal");
  CHECK(list.at("segments").at(0).at("media_time") == 1024);
  CHECK(list.at("implied_start_offset") == 1024);
  CHECK(list.at("negative_cts_compensation") == true);
}

// WI-4.216b AT2 as run: a track without `elst` is OVT_OK; chapter 08 §8.4.2 step 1 gives it the one implicit normal
// segment (media_time 0, rate 1), see the deviation recorded on #1304.
TEST_CASE("probe: --edits on a track without elst is the implicit normal segment, not CLI-0012", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(2));
  const json env = run_json(f.path, {"--edits"});
  const json list = env.at("result").at("edit_lists").at(0);
  CHECK(list.at("track_id") == 1);
  REQUIRE(list.at("segments").size() == 1);
  CHECK(list.at("segments").at(0).at("kind") == "normal");
  CHECK(list.at("segments").at(0).at("media_time") == 0);
  CHECK(list.at("implied_start_offset") == 0);
  for (const json& d : env.at("diagnostics")) {
    CHECK(d.at("code") != "CLI-0012");
  }
}

TEST_CASE("probe --enc -f csv: header in SampleEncryption schema order, no rows for a clear track",
          "[cli][probe][fast]") {
  // §12.2.2 (#1304): the csv column set of --enc.
  const TempFile f(fragmented_mp4(2));
  const Result r = invoke({f.path.string(), "--enc", "-f", "csv"});
  REQUIRE(r.code == 0);
  const std::vector<std::string> rows = lines(r.out);
  REQUIRE(rows.size() == 1);
  CHECK(
      rows.front() ==
      "sample_index,is_protected,kid,iv,scheme,crypt_byte_block,skip_byte_block,subsample_count,clear_bytes,protected_"
      "bytes,senc_entry_offset");
  CHECK(invoke({f.path.string(), "--enc", "--fragments", "-f", "csv"}).code == 2);  // one table per csv run
}

TEST_CASE("WI-4.216a AT3: probe --enc -f csv of a cenc file has one row per protected sample", "[cli][probe][fast]") {
  // §12.2.2 (#1304): the csv column set of --enc.
  const TempFile f(fragmented_mp4(2, true));
  const Result r = invoke({f.path.string(), "--enc", "-f", "csv"});
  REQUIRE(r.code == 0);
  const std::vector<std::string> rows = lines(r.out);
  REQUIRE(rows.size() == 1 + 8);  // two fragments of four samples
  CHECK(
      rows.front() ==
      "sample_index,is_protected,kid,iv,scheme,crypt_byte_block,skip_byte_block,subsample_count,clear_bytes,protected_"
      "bytes,senc_entry_offset");
  CHECK(rows[1].starts_with("0,1,a0a1a2a3a4a5a6a7a8a9aaabacadaeaf,0000000000001000,cenc,0,0,1,4,12,"));
}

// WI-4.212b (#1309): the CLI-only `key_rotation` of --enc, derived from samples[] by ovt/cxx/model/key_rotation.hpp.
TEST_CASE("WI-4.212b AT1: probe --enc -f json lists two key_rotation runs when seig switches the KID at sample 48",
          "[cli][probe][fast]") {
  // §12.2.2 `--enc` / §8.4.4 rule 7 (#1453, rc126): the file is built in memory by the test (not derived from
  // syn_mp4_cenc_cbcs).
  const TempFile f(fragmented_mp4(16, true, {}, 48));
  const json r = run_json(f.path, {"--enc"}).at("result");
  const json& runs = r.at("key_rotation");
  REQUIRE(runs.size() == 2);
  CHECK(runs[0].at("track_id") == 1);
  CHECK(runs[0].at("first_sample") == 0);
  CHECK(runs[0].at("last_sample") == 47);
  CHECK(runs[0].at("sample_count") == 48);
  CHECK(runs[0].at("kid") == "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
  CHECK(runs[1].at("first_sample") == 48);
  CHECK(runs[1].at("last_sample") == 63);
  CHECK(runs[1].at("sample_count") == 16);
  CHECK(runs[1].at("kid") == hex(kRotatedKid));  // the seig KID
  CHECK(r.at("encryption").at(0).at("samples").at(48).at("kid") == hex(kRotatedKid));
  CHECK(r.at("encryption").at(0).at("default_kid") == "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
}

TEST_CASE("probe --enc -f text: key_rotation lines per run, or the none line", "[cli][probe][fast]") {
  SECTION("a track whose KID rotates") {
    const TempFile f(fragmented_mp4(16, true, {}, 48));
    const Result r = invoke({f.path.string(), "--enc", "-f", "text"});
    REQUIRE(r.code == 0);
    CHECK(r.out.find("\nencryption (track 0)\n  scheme = cenc\n"
                     "  key_rotation: kid=a0a1a2a3a4a5a6a7a8a9aaabacadaeaf samples 0..47 (48)\n"
                     "  key_rotation: kid=" +
                     hex(kRotatedKid) + " samples 48..63 (16)\n") != std::string::npos);
  }
  SECTION("a track with one KID, the default") {
    const TempFile f(fragmented_mp4(2, true));
    const Result r = invoke({f.path.string(), "--enc", "-f", "text"});
    REQUIRE(r.code == 0);
    CHECK(r.out.find("  scheme = cenc\n  key_rotation: none (single KID = default_KID)\n") != std::string::npos);
    CHECK(run_json(f.path, {"--enc"}).at("result").at("key_rotation").size() == 1);
  }
  SECTION("a clear track has no per-sample map") {
    // §12.2.2 `--enc` / §8.4.4 rule 7 (#1453, rc126): `none (no samples)` instead of claiming a single KID.
    const TempFile f(fragmented_mp4(2));
    const Result r = invoke({f.path.string(), "--enc", "-f", "text"});
    REQUIRE(r.code == 0);
    CHECK(r.out.find("  key_rotation: none (no samples)\n") != std::string::npos);
    CHECK(run_json(f.path, {"--enc"}).at("result").at("key_rotation") == json::array());
  }
}

TEST_CASE("WI-4.212b AT2: probe --enc --format json of syn_mp4_cenc_cbcs with a PlayReady pssh shows the WRMHEADER KID",
          "[cli][probe][needs-corpus][fast]") {
  const fs::path dir = ovt::test::corpus_or_skip("syn_mp4_edit_list_frag_cenc").parent_path();
  const fs::path path = dir / "syn_mp4_cenc_cbcs.mp4";
  if (!fs::is_regular_file(path)) {
    INFO("corpus file missing: syn_mp4_cenc_cbcs.mp4");
    CHECK_FALSE(ovt::test::require_corpora());
    SKIP("syn_mp4_cenc_cbcs.mp4 is not in the corpus cache");
  }
  const Bytes plain = read_file(path);
  const Bytes kid = tenc_kid_of(plain);
  const TempFile f(append_to_moov(plain, playready_pssh(kid)));
  const Result r = invoke({f.path.string(), "--enc", "--format", "json"});
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json e = json::parse(r.out).at("result").at("encryption").at(0);
  REQUIRE_FALSE(e.at("pssh").empty());
  // §12.2.2 `--enc` / §8.4.4 rule 7 (#1453, rc126): the recipe's Common pssh comes first, so the appended PlayReady box
  // is the last entry.
  const json& pssh = e.at("pssh").back();
  CHECK(pssh.at("system_name") == "PlayReady");
  CHECK(pssh.at("summary").get<std::string>().find("KID=" + hex(kid, true)) != std::string::npos);
  REQUIRE_FALSE(e.at("samples").empty());
  CHECK(e.at("samples").at(0).at("kid") == hex(kid));
  CHECK(json::parse(r.out).at("result").at("key_rotation").size() == 1);  // one key: the recipe's single KID
}

TEST_CASE("probe AT1 on syn_mp4_frag: init and media segments joined", "[cli][probe][needs-corpus]") {
  // #829: syn_mp4_frag is a DASH segment set, so the file probed is the init segment followed by the media segments
  // in manifest order.
  const fs::path dir = ovt::test::corpus_or_skip("syn_mp4_frag").parent_path();
  Bytes joined;
  for (const char* name : {"seg_init.mp4", "seg_1.m4s", "seg_2.m4s"}) {
    const Bytes part = read_file(dir / name);
    REQUIRE_FALSE(part.empty());
    joined.insert(joined.end(), part.begin(), part.end());
  }
  const TempFile f(joined);
  const Result r = invoke({f.path.string(), "--fragments", "-f", "csv"});
  REQUIRE(r.code == 0);
  CHECK(lines(r.out).size() - 1 == count_moofs(joined));
}

TEST_CASE("probe AT2: --expand 1 leaves every box below level 1 without fields", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(3));
  const json r = run_json(f.path, {"--expand", "1"}).at("result");
  CHECK(deepest_with_fields(r.at("root")) == 1);
  CHECK(deepest_with_fields(run_json(f.path, {"--expand", "2"}).at("result").at("root")) == 2);
  CHECK(deepest_with_fields(run_json(f.path, {"--expand", "none"}).at("result").at("root")) == 0);
  CHECK(deepest_with_fields(run_json(f.path).at("result").at("root")) > 2);
  check_golden("syn_frag3.expand1.json", r.dump(2) + "\n");
}

TEST_CASE("probe AT3: --hdr flags the colr vs SPS VUI mismatch with a CNT-50xx finding", "[cli][probe][needs-corpus]") {
  // #829: HdrMetadata has no `conflicts`; a container vs bitstream disagreement is box_vs_bitstream_mismatch plus one
  // CNT-5001..CNT-5006 row in hdr[].diagnostics (§8.4.6 rule 4).
  const fs::path file = ovt::test::corpus_or_skip("syn_h265_main10_pq_hdr_mismatch");
  const json hdr = run_json(file, {"--hdr"}).at("result").at("hdr");
  REQUIRE(hdr.size() == 1);
  CHECK(hdr[0].at("box_vs_bitstream_mismatch") == true);
  const json& diags = hdr[0].value("diagnostics", json::array());
  CHECK(std::any_of(diags.begin(), diags.end(), [](const json& d) {
    const std::string code = d.at("code").get<std::string>();
    return code >= "CNT-5001" && code <= "CNT-5006";
  }));
}

TEST_CASE("probe AT4: -f json is byte-identical across runs", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(4));
  for (const std::vector<std::string>& extra :
       {std::vector<std::string>{}, std::vector<std::string>{"--expand", "moov,tfdt"}}) {
    std::vector<std::string> args = {f.path.string(), "-f", "json"};
    args.insert(args.end(), extra.begin(), extra.end());
    const Result a = invoke(args);
    const Result b = invoke(args);
    REQUIRE(a.code == 0);
    CHECK(a.out == b.out);
  }
}

TEST_CASE("probe AT4 on a corpus file", "[cli][probe][needs-corpus]") {
  const fs::path file = ovt::test::corpus_or_skip("syn_h265_main10_pq_hdr_mismatch");
  const Result a = invoke({file.string(), "-f", "json"});
  const Result b = invoke({file.string(), "-f", "json"});
  REQUIRE(a.code == 0);
  CHECK(a.out == b.out);
}

TEST_CASE("probe AT5: --list-diagnostics lists the registry without an input", "[cli][probe][fast]") {
  // #829: the rows come from ovt::container::all_diagnostics() until ovt_container_list_diagnostics returns the
  // DiagnosticRegistry table (#772).
  const Result r = invoke({"--list-diagnostics", "-f", "csv"});
  REQUIRE(r.code == 0);
  CHECK(r.out == ovt::container::diagnostics_csv());
  const auto registry = ovt::container::all_diagnostics();
  const std::vector<std::string> rows = lines(r.out);
  REQUIRE(rows.size() == registry.size() + 1);
  CHECK(rows[1].starts_with(std::string(registry.front().code) + ","));
  CHECK(rows.back().starts_with(std::string(registry.back().code) + ","));
  const json j = json::parse(invoke({"--list-diagnostics", "-f", "json"}).out).at("result");
  CHECK(j.at("family") == "CNT");
  REQUIRE(j.at("entries").size() == registry.size());
  CHECK(j.at("entries").at(0).at("code") == std::string(registry.front().code));
}

TEST_CASE("probe: text tree line format", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(2));
  const Result r = invoke({f.path.string(), "-f", "text"});
  REQUIRE(r.code == 0);
  const std::vector<std::string> l = lines(r.out);
  CHECK(l[0] == "ftyp   @0 +24");
  CHECK(l[1].starts_with("  major_brand = \"iso6\" (bits 64..96, ISO/IEC 14496-12"));
  CHECK(r.out.find("\n  mvhd   @") != std::string::npos);
  CHECK(r.out.find("  v0 f=0x3\n") != std::string::npos);  // tkhd
  check_golden("syn_frag2.txt", r.out);
}

TEST_CASE("probe: flattened csv of the tree", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(2));
  const Result r = invoke({f.path.string(), "-f", "csv", "--expand", "moov,mvhd"});
  REQUIRE(r.code == 0);
  const std::vector<std::string> l = lines(r.out);
  CHECK(l[0] == "depth,path,name,descriptor,value,bit_offset,bit_length,spec_ref");
  CHECK(r.out.find("\n3,moov/mvhd/timescale,timescale,UInt,1000,") != std::string::npos);
  CHECK(r.out.find("\n1,moof[1],moof,box,") != std::string::npos);
  CHECK(r.out.find("moov/trak/tkhd/") == std::string::npos);  // trak is not on the list: no fields below it
  check_golden("syn_frag2.moov_mvhd.csv", r.out);
}

namespace {

// The child chain of `box` named by `path` (null when a link is missing).
json descend(json box, std::initializer_list<const char*> path) {
  for (const char* cc : path) {
    if (!box.contains("children")) {
      return nullptr;
    }
    const json& kids = box.at("children");
    const auto it = std::find_if(kids.begin(), kids.end(), [&](const json& k) { return k.at("fourcc") == cc; });
    if (it == kids.end()) {
      return nullptr;
    }
    box = *it;
  }
  return box;
}

}  // namespace

TEST_CASE("probe: --expand <fourcc list> expands the listed boxes and their ancestors", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(2));
  const json root = run_json(f.path, {"--expand", "stsd"}).at("result").at("root");
  const json& moov = root.at(1);
  REQUIRE(moov.at("fourcc") == "moov");
  CHECK_FALSE(moov.at("children").at(0).contains("fields"));  // mvhd: not on the path to stsd
  const json box = descend(moov.at("children").at(1), {"mdia", "minf", "stbl", "stsd"});  // from trak
  REQUIRE(box.at("fourcc") == "stsd");
  CHECK(box.contains("fields"));                             // stsd
  CHECK_FALSE(box.at("children").at(0).contains("fields"));  // avc1: shown, not expanded
  CHECK_FALSE(root.at(0).contains("fields"));                // ftyp
}

TEST_CASE("probe: --offset prints one subtree, an unknown offset is exit 2", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(2));
  const json root = run_json(f.path, {"--offset", "24"}).at("result").at("root");
  REQUIRE(root.size() == 1);
  CHECK(root[0].at("fourcc") == "moov");
  const Result bad = invoke({f.path.string(), "--offset", "3"});
  CHECK(bad.code == 2);
  CHECK(bad.err.find("CLI-0003") != std::string::npos);
}

TEST_CASE("probe: usage errors", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(1));
  CHECK(invoke({"-f", "json"}).code == 2);  // no input
  const Result bad = invoke({f.path.string(), "--expand", "toolong"});
  CHECK(bad.code == 2);
  CHECK(bad.err.find("CLI-0001") != std::string::npos);
  CHECK(invoke({f.path.string(), "--expand", "moov,,trak"}).code == 2);
  CHECK(invoke({f.path.string(), "--samples", "9-3"}).code == 2);
  CHECK(invoke({f.path.string(), "--bitrate", "0s"}).code == 2);
  CHECK(invoke({f.path.string(), "--hdr", "-f", "csv"}).code == 2);
  CHECK(invoke({f.path.string(), "--edits", "--fragments", "-f", "csv"}).code == 2);  // two tables
  CHECK(invoke({f.path.string(), "--bytes", "0:4", "--brands"}).code == 2);
  CHECK(invoke({f.path.string(), "--tracks", "--fragments", "-f", "csv"}).code == 2);
  CHECK(invoke({f.path.string(), "--bytes", "0:4", "--tracks"}).code == 2);  // standalone result (#829)
  CHECK(invoke({f.path.string(), "--list-diagnostics", "--bytes", "0:4"}).code == 2);
  CHECK(invoke({f.path.string(), "-t", "4", "--fragments"}).code == 2);
  CHECK(invoke({"--list-diagnostics", "-f", "fb", "-o", (f.path.parent_path() / "x.fb").string()}).code == 2);
}

TEST_CASE("probe: a view flag makes the result the ContainerRoot image", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(3));
  const json r = run_json(f.path, {"--tracks", "--fragments"}).at("result");
  CHECK(r.at("schema_version") == 1);
  CHECK(r.at("tree").at("format") == "isobmff");
  CHECK_FALSE(r.at("tree").contains("root"));  // only with --boxes
  CHECK(r.at("tree").at("tracks").at(0).at("handler") == "Video");
  CHECK(r.at("fragment_timelines").at(0).at("fragments").size() == 3);
  CHECK(r.at("is_fragmented") == true);
  const json boxes = run_json(f.path, {"--fragments", "--boxes", "--expand", "1"}).at("result");
  CHECK(deepest_with_fields(boxes.at("tree").at("root")) == 1);
  CHECK_FALSE(boxes.at("tree").contains("tracks"));
  const Result tracks = invoke({f.path.string(), "--tracks", "-f", "csv"});
  REQUIRE(tracks.code == 0);
  CHECK(lines(tracks.out).at(0) ==
        "index,handler,codec,codec_string,coded_w,coded_h,crop_w,crop_h,chroma_format,"
        "bit_depth_luma,bit_depth_chroma,fps,sample_count,bitrate_bps,language,encrypted");
  CHECK(lines(tracks.out).at(1).starts_with("0,vide,H264,"));
}

TEST_CASE("probe: --bytes prints the hex layout, and base64 in json", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(1));
  const Result r = invoke({f.path.string(), "--bytes", "0:24", "-f", "text"});
  REQUIRE(r.code == 0);
  CHECK(r.out ==
        "00000000  00 00 00 18 66 74 79 70  69 73 6f 36 00 00 00 00  |....ftypiso6....|\n"
        "00000010  69 73 6f 36 6d 70 34 31                           |iso6mp41|\n");
  const json b = run_json(f.path, {"--bytes", "4:4"}).at("result");
  CHECK(b == json{{"offset", 4}, {"length", 4}, {"data", "ZnR5cA=="}});
  CHECK(invoke({f.path.string(), "--bytes", "0:1048577"}).code == 2);
}

TEST_CASE("probe: -f fb writes the envelope and a ContainerRoot record", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(2));
  const fs::path out = f.path.parent_path() / "out.fb";
  REQUIRE(invoke({f.path.string(), "--tracks", "--fragments", "-f", "fb", "-o", out.string()}).code == 0);
  const Bytes b = read_file(out);
  REQUIRE(b.size() > 32);
  CHECK(std::string_view(reinterpret_cast<const char*>(b.data()), 6) == "OVTFBS");
  CHECK(std::string(b.begin(), b.end()).find("OVTC") != std::string::npos);
}

// --bitrate windows are parsed with integer from_chars only (floating-point from_chars is unavailable in Apple libc++
// before macOS 26, and the presets target 13.0).
namespace {

std::vector<std::string> windows_with_exit(const fs::path& file, std::initializer_list<const char*> windows, int code) {
  std::vector<std::string> out;
  for (const char* w : windows) {
    if (invoke({file.string(), "--bitrate", w, "-f", "json"}).code == code) {
      out.emplace_back(w);
    }
  }
  return out;
}

}  // namespace

TEST_CASE("probe: --bitrate window parsing", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(3));
  const auto good = {"2.5s", ".5s", "250ms", "1.5ms", "3"};
  const auto bad = {"1.s", ".s", "-1s", "+1s", "1e3ms", "0.0001s", "1.2.3s", "abc", "0.1234567890s"};
  CHECK(windows_with_exit(f.path, good, 0).size() == good.size());
  CHECK(windows_with_exit(f.path, bad, 2).size() == bad.size());
  const json half = run_json(f.path, {"--bitrate", "0.25s"}).at("result").at("bitrate");
  REQUIRE_FALSE(half.empty());
  CHECK(half.at(0).at("t_ms") == 0);
  CHECK((half.size() == 1 || half.at(1).at("t_ms") == 250));
}

TEST_CASE("probe: samples, brands and bitrate views", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(3));
  const json r = run_json(f.path, {"--samples", "rap", "--brands", "--bitrate", "1s"}).at("result");
  CHECK(r.at("sample_tables").at(0).at("count") == 3);  // one sync sample per fragment
  CHECK(r.at("brands") == json::array({"iso6", "iso6", "mp41"}));
  CHECK(r.at("bitrate").at(0).at("t_ms") == 0);
  CHECK_FALSE(r.at("tree").contains("root"));  // a view flag without --boxes
  const Result csv = invoke({f.path.string(), "--samples", "4-5", "-f", "csv"});
  REQUIRE(csv.code == 0);
  const std::vector<std::string> rows = lines(csv.out);
  REQUIRE(rows.size() == 3);
  CHECK(rows[0] == "index,offset,size,dts,pts,duration,sync,chunk,sample_group_flags");
  CHECK(rows[1].starts_with("4,"));
  CHECK(rows[2].starts_with("5,"));
}

TEST_CASE("probe: --hdr adds hdr[], --edits adds edit_lists[], nothing is left out with CLI-0012",
          "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(1));
  const json env = run_json(f.path, {"--hdr", "--edits", "--demux-check"});
  CHECK(env.at("result").contains("hdr"));
  CHECK_FALSE(env.at("result").at("hdr").at(0).contains("conflicts"));  // #829: no such field
  CHECK(env.at("result").contains("edit_lists"));                       // WI-4.216b: ovt_container_edit_list
  std::vector<std::string> codes;
  for (const json& d : env.at("diagnostics")) {
    codes.push_back(d.at("code").get<std::string>());
  }
  CHECK(std::count(codes.begin(), codes.end(), "CLI-0012") == 0);  // --demux-check is WI-1.232b
}

// WI-1.232b: --demux-check runs ovt_container_demux_check; its CNT-09xx findings go to the root `diagnostics` and the
// exit code stays 0 without --validate (§12.1.3).
TEST_CASE("probe: --demux-check reports the track-to-stream findings, not CLI-0012", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(2));
  const Result r = invoke({f.path.string(), "--demux-check", "-f", "json"});
  REQUIRE(r.code == 0);
  const json env = json::parse(r.out);
  for (const json& d : env.at("diagnostics")) {
    CHECK(d.at("code").get<std::string>() != "CLI-0012");
  }
  // The synthetic file's one track (track_ID 1, avc1) matches libavformat's one stream: no finding at all.
  CHECK_FALSE(env.at("result").contains("diagnostics"));
  // Text mode prints a finding line per root diagnostic and nothing for a clean match.
  const Result text = invoke({f.path.string(), "--demux-check", "-f", "text"});
  CHECK(text.code == 0);
  CHECK(text.out.find("CLI-0012") == std::string::npos);
}

TEST_CASE("probe: --validate puts its findings in the result and exits 5 on an Error", "[cli][probe][fast]") {
  Bytes mp4 = fragmented_mp4(1, false, {}, std::nullopt, true);
  const TempFile ok(mp4);
  const Result clean = invoke({ok.path.string(), "--validate", "-f", "json"});
  INFO(clean.out);
  CHECK(clean.code == 0);
  mp4.resize(mp4.size() - 10);  // the last mdat now runs past the end of the file
  const TempFile cut(mp4);
  const Result r = invoke({cut.path.string(), "--validate", "-f", "json"});
  CHECK(r.code == 5);
  const json j = json::parse(r.out);
  CHECK(j.at("status") == "CORRUPT");
  CHECK_FALSE(j.at("result").at("diagnostics").empty());
  CHECK(invoke({cut.path.string(), "-f", "json"}).code == 0);  // without --validate the findings do not fail
}

TEST_CASE("probe: --validate-level deep exits 5 on a Deep-only Error, with no CLI-0012", "[cli][probe][fast]") {
  // WI-1.224h AT4: CNT-7009 (Error) reads sample bytes, so only `deep` raises it; the level goes to
  // ovt_container_validate_ex, not a CLI-0012 stub.
  const fs::path file = fs::path(OVT_CLI_TEST_GOLDEN_DIR) /
                        "../../../tests/corpora/synthetic/isobmff-broken/syn_mp4_broken_av01_unsized_obu.mp4";
  REQUIRE(fs::is_regular_file(file));
  const auto codes = [](const Result& r) {
    std::vector<std::string> out;
    const json j = json::parse(r.out);
    for (const auto& d : j.at("result").value("diagnostics", json::array())) {
      out.push_back(d.at("code").get<std::string>());
    }
    return out;
  };
  const Result deep = invoke({file.string(), "--validate", "--validate-level", "deep", "-f", "json"});
  INFO(deep.out);
  CHECK(deep.code == 5);
  const std::vector<std::string> found = codes(deep);
  CHECK(std::ranges::count(found, "CNT-7009") > 0);
  CHECK(std::ranges::count(found, "CLI-0012") == 0);
  for (const char* level : {"standard", "quick"}) {
    CAPTURE(level);
    const Result r = invoke({file.string(), "--validate", "--validate-level", level, "-f", "json"});
    CHECK(r.code == 0);
    CHECK(std::ranges::count(codes(r), "CNT-7009") == 0);
    CHECK(std::ranges::count(codes(r), "CLI-0012") == 0);
  }
}

namespace {

// fnmatch with `*` and `?` only (the KNOWN_DIFFS.md patterns).
// NOLINTNEXTLINE(misc-no-recursion): bounded by the pattern length
bool matches(std::string_view pat, std::string_view s) {
  if (pat.empty()) {
    return s.empty();
  }
  if (pat.front() == '*') {
    return matches(pat.substr(1), s) || (!s.empty() && matches(pat, s.substr(1)));
  }
  return !s.empty() && (pat.front() == '?' || pat.front() == s.front()) && matches(pat.substr(1), s.substr(1));
}

// The KNOWN_DIFFS.md rows (id, path) that excuse an mp4box-diso box or size disagreement.
std::vector<std::pair<std::string, std::string>> diso_known_diffs(const fs::path& md) {
  std::vector<std::pair<std::string, std::string>> rows;
  std::ifstream in(md);
  for (std::string line; std::getline(in, line);) {
    std::vector<std::string> cells;
    for (std::size_t at = line.find('|'); at != std::string::npos && at + 1 < line.size();) {
      const std::size_t next = line.find('|', at + 1);
      std::string c = line.substr(at + 1, next - at - 1);
      std::erase_if(c, [](char ch) { return ch == '`' || ch == ' '; });
      cells.push_back(c);
      at = next;
    }
    if (cells.size() >= 3 && (cells[1].ends_with(":mp4box-diso") || cells[1] == "size")) {
      rows.emplace_back(cells[0], cells[2]);
    }
  }
  return rows;
}

// The `box-tree` paths (1-based `[n]` only among same-fourcc siblings, chapter 14 §14.4.0) and sizes, in file order.
// NOLINTNEXTLINE(misc-no-recursion): bounded by the box depth
void box_paths(const json& boxes, const std::string& parent, std::vector<std::pair<std::string, std::uint64_t>>& out) {
  std::map<std::string, int> count;
  std::map<std::string, int> seen;
  for (const json& b : boxes) {
    ++count[b.at("fourcc").get<std::string>()];
  }
  for (const json& b : boxes) {
    const std::string cc = b.at("fourcc").get<std::string>();
    std::string path = parent.empty() ? cc : std::string(parent).append("/").append(cc);
    if (count[cc] > 1) {
      path.append("[").append(std::to_string(++seen[cc])).append("]");
    }
    out.emplace_back(path, b.at("file_span").at("length").get<std::uint64_t>());
    if (b.contains("children")) {
      box_paths(b.at("children"), path, out);
    }
  }
}

std::vector<std::string> diso_ids() {
  std::vector<std::string> ids;
  for (const auto& e : fs::directory_iterator(fs::path(OVT_CLI_TEST_GOLDEN_DIR) / "../../../tests/golden/isobmff")) {
    const std::string name = e.path().filename().string();
    if (const std::size_t at = name.find(".mp4box-diso.json"); at != std::string::npos) {
      ids.push_back(name.substr(0, at));
    }
  }
  std::sort(ids.begin(), ids.end());
  return ids;
}

}  // namespace

TEST_CASE("probe step 7: box paths, order and sizes match the MP4Box -diso goldens", "[cli][probe][needs-corpus]") {
  // Fields are compared by the ISOBMFF golden suite (WI-1.571) through the GPAC field map; here the tree itself.
  const fs::path dir = fs::path(OVT_CLI_TEST_GOLDEN_DIR) / "../../../tests/golden/isobmff";
  const std::string id = GENERATE(Catch::Generators::from_range(diso_ids()));
  INFO(id);
  const fs::path file = ovt::test::corpus_or_skip(id);
  std::vector<std::pair<std::string, std::uint64_t>> ours;
  box_paths(run_json(file, {"--expand", "all"}).at("result").at("root"), "", ours);
  const auto known = diso_known_diffs(dir / "KNOWN_DIFFS.md");
  const auto excused = [&](const std::string& path) {
    return std::ranges::any_of(known, [&](const auto& k) { return matches(k.first, id) && matches(k.second, path); });
  };
  std::vector<std::pair<std::string, std::uint64_t>> theirs;
  std::ifstream in(dir / (id + ".mp4box-diso.json"));
  for (const json& b : json::parse(in)) {
    theirs.emplace_back(b.at("path").get<std::string>(), b.at("size").get<std::uint64_t>());
  }
  std::erase_if(ours, [&](const auto& b) { return excused(b.first); });
  std::erase_if(theirs, [&](const auto& b) { return excused(b.first); });
  CHECK(ours == theirs);
}

TEST_CASE("probe: json keys follow the schema field order (§6.8.1)", "[cli][probe][fast]") {
  // The goldens are compared after a parse, so the key order is checked on the raw text here.
  const TempFile f(fragmented_mp4(1));
  const auto in_order = [](const std::string& s, std::initializer_list<std::string_view> keys) {
    std::size_t at = 0;
    for (const std::string_view k : keys) {
      at = s.find("\"" + std::string(k) + "\":", at);
      if (at == std::string::npos) {
        return false;
      }
    }
    return true;
  };
  const Result tree = invoke({f.path.string(), "-f", "json", "--expand", "1"});
  REQUIRE(tree.code == 0);
  CHECK(in_order(tree.out, {"format", "root", "fourcc", "file_span", "header_length"}));
  const Result root = invoke({f.path.string(), "-f", "json", "--tracks"});
  REQUIRE(root.code == 0);
  CHECK(in_order(root.out, {"schema_version", "tree", "format", "tracks", "file_size", "file_name", "is_fragmented"}));
}

namespace {

// The file offsets of the last moof of `f` and of its traf, as text for --offset.
std::pair<std::string, std::string> last_moof_and_traf(const fs::path& f) {
  const json all = run_json(f).at("result").at("root");
  const json& moof = all.at(all.size() - 2);  // the last moof (then its mdat)
  const json& traf = moof.at("children").at(1);
  CHECK(moof.at("fourcc") == "moof");
  CHECK(traf.at("fourcc") == "traf");
  const auto at = [](const json& b) { return std::to_string(b.at("file_span").at("offset").get<std::uint64_t>()); };
  return {at(moof), at(traf)};
}

}  // namespace

// #835: with --offset the selected box is depth 1. More than 64 fragments leave the moofs unexpanded (CNT-0007)
// until asked.
TEST_CASE("probe: with --offset, --expand N counts from the selected box", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(70));
  const auto [moof, traf] = last_moof_and_traf(f.path);
  const json sel = run_json(f.path, {"--offset", moof, "--expand", "2"}).at("result").at("root");
  REQUIRE(sel.size() == 1);
  CHECK(deepest_with_fields(sel) == 2);  // moof and its children (mfhd, traf), not the traf's children
  const json inner = run_json(f.path, {"--offset", traf, "--expand", "2"}).at("result").at("root");
  REQUIRE(inner.size() == 1);
  CHECK(deepest_with_fields(inner) == 2);  // traf is a container: its children (tfhd, tfdt, trun) carry the fields
}

TEST_CASE("probe: --offset inside a lazy moof expands the moof on the way", "[cli][probe][fast]") {
  const TempFile f(fragmented_mp4(70));
  const std::string traf = last_moof_and_traf(f.path).second;
  const json bare = run_json(f.path, {"--offset", traf, "--expand", "none"}).at("result").at("root");
  REQUIRE(bare.size() == 1);
  CHECK(bare[0].at("fourcc") == "traf");
  CHECK(deepest_with_fields(bare) == 0);
}

// #1484: the framing findings of a raw AV1 OBU stream (§8.6.4) reach `ovt probe`.
TEST_CASE("probe: a raw OBU stream that both framings parse carries CNT-OBU-0002 in the tree diagnostics",
          "[cli][probe][fast]") {
  // Section 5: sequence header (0A 04, 4 payload bytes), two temporal delimiters (12 00); Annex B: one temporal unit
  // of 10 bytes holding a frame unit of 4 bytes holding a 1-byte temporal delimiter (obu_test.cpp's stream).
  const TempFile f(Bytes{0x0A, 0x04, 0x01, 0x10, 0x00, 0x00, 0x12, 0x00, 0x12, 0x00, 0x00});
  const json r = run_json(f.path).at("result");  // exit 0: an Info changes no exit code
  CHECK(r.at("format") == "obu");
  const json& diags = r.at("diagnostics");
  INFO(diags.dump());
  REQUIRE(!diags.empty());
  CHECK(diags[0].at("code") == "CNT-OBU-0002");
  CHECK(diags[0].at("severity") == "Info");
  CHECK(diags[0].at("message").get<std::string>().ends_with("the first-byte rule chose annexb"));
  CHECK(diags.size() == 1);  // the open reads no OBU past the detection window, so the walk's findings are absent
  // A stream only Section 5 parses has no framing diagnostic.
  const TempFile plain(Bytes{0x12, 0x00, 0x0A, 0x01, 0x00, 0x12, 0x00});
  CHECK_FALSE(run_json(plain.path).at("result").contains("diagnostics"));
}

TEST_CASE("probe: a raw OBU stream without obu_has_size_field is CNT-OBU-0001 and exit 4", "[cli][probe][fast]") {
  // A sequence header OBU whose header byte (0x08) clears obu_has_size_field; as Annex B its temporal_unit_size (8)
  // overruns the 4-byte file, so neither framing parses (§8.6.4 step 1).
  const TempFile f(Bytes{0x08, 0x00, 0x00, 0x00});
  const Result r = invoke({f.path.string(), "-f", "json"});
  CHECK(r.code == 4);  // OVT_E_UNSUPPORTED, as before #1484
  INFO(r.err);
  const json diag = json::parse(r.err.substr(0, r.err.find('\n')));
  CHECK(diag.at("code") == "CNT-OBU-0001");
  CHECK(r.err.find("CLI-0009") != std::string::npos);
}
