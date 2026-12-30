// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.224f (FR-CNT-008, #1471): ovt_stream_open() refuses an encrypted selected track with OVT_E_UNSUPPORTED and
// the CNT-0040 last error, and still opens a clear track of the same file. Hand-built ISOBMFF, no corpus media.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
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

const Bytes kAvcc = box("avcC", Bytes{1, 100, 0, 30, 0xFF, 0xE0, 0});

Bytes protection() {
  const Bytes tenc = box("tenc", full(0, 0, cat({be(0, 1), be(0, 1), be(1, 1), be(8, 1), Bytes(16, 0xA5)})));
  return box("sinf", cat({box("frma", str("avc1")), box("schm", full(0, 0, cat({str("cenc"), be(0x10000, 4)}))),
                          box("schi", tenc)}));
}

Bytes trak(uint32_t id, const Bytes& entry) {
  const Bytes tkhd = box("tkhd", full(0, 3,
                                      cat({be(0, 4), be(0, 4), be(id, 4), be(0, 4), be(0, 4), Bytes(8, 0), be(0, 4),
                                           be(0, 4), Bytes(36, 0), be(0, 4), be(0, 4)})));
  const Bytes mdhd = box("mdhd", full(0, 0, cat({be(0, 8), be(1000, 4), be(0, 8)})));
  const Bytes hdlr = box("hdlr", full(0, 0, cat({be(0, 4), str("vide"), Bytes(12, 0), Bytes{0}})));
  const Bytes stsd = box("stsd", full(0, 0, cat({be(1, 4), entry})));
  const Bytes tables = cat({box("stts", full(0, 0, be(0, 4))), box("stsc", full(0, 0, be(0, 4))),
                            box("stsz", full(0, 0, cat({be(0, 4), be(0, 4)}))), box("stco", full(0, 0, be(0, 4)))});
  return box("trak", cat({tkhd, box("mdia", cat({mdhd, hdlr, box("minf", box("stbl", cat({stsd, tables})))}))}));
}

// A file with an encrypted AVC track (ID 1) followed by a clear AVC track (ID 2).
Bytes two_track_file() {
  const Bytes encrypted = box("encv", cat({Bytes(78, 0), kAvcc, protection()}));
  const Bytes clear = box("avc1", cat({Bytes(78, 0), kAvcc}));
  return cat({box("ftyp", cat({str("isom"), be(0, 4), str("isom")})),
              box("moov", cat({trak(1, encrypted), trak(2, clear)}))});
}

std::string last_error_code() {
  const ovt_Buffer b = ovt_last_error();
  if (b.data == nullptr) {
    return "";
  }
  flatbuffers::Verifier v(b.data, b.size);
  REQUIRE(v.VerifyBuffer<fb::Diagnostic>(nullptr));
  const auto* d = flatbuffers::GetRoot<fb::Diagnostic>(b.data);
  return d->code() == nullptr ? "" : d->code()->str();
}

}  // namespace

TEST_CASE("WI-1.224f: ovt_stream_open refuses an encrypted selected track and opens the clear one",
          "[index][api][cenc][fast]") {
  const Bytes bytes = two_track_file();
  ovt_File file;
  file.file = std::make_unique<ovt::io::MemoryFile>(bytes, "two.mp4");
  ovt_Container* container = nullptr;
  REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
  REQUIRE(ovt_container_track_count(container) == 2);

  ovt_Stream* stream = nullptr;
  SECTION("the encrypted track, by index") {
    CHECK(ovt_stream_open(container, 0, &stream) == OVT_E_UNSUPPORTED);
    CHECK(stream == nullptr);
    CHECK(last_error_code() == "CNT-0040");
  }
  SECTION("the default track is the first video track, the encrypted one") {
    CHECK(ovt_stream_open(container, -1, &stream) == OVT_E_UNSUPPORTED);
    CHECK(stream == nullptr);
    CHECK(last_error_code() == "CNT-0040");
  }
  SECTION("only the selected track counts: the clear track opens") {
    CHECK(ovt_stream_open(container, 1, &stream) == OVT_OK);
    CHECK(stream != nullptr);
    CHECK(last_error_code().empty());
  }
  ovt_stream_close(stream);
  ovt_container_close(container);
}
