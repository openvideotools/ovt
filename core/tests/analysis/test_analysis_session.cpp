// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.151 acceptance tests: the GOP-local analysis Session (chapter 7 §7.5.3) driven through the mock plugin
// with synthetic StreamIndex buffers ("scripted decode"). A spy function table forwards to the real mock plugin and
// records create/push calls, so the tests see exactly what the host feeds the decoder.

#include <flatbuffers/flatbuffers.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "analysis_frame.hpp"
#include "fb_rewrite.hpp"
#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/model/canonical.hpp"
#include "ovt/cxx/model/picture_store.hpp"
#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/model/validator.hpp"
#include "ovt_model_generated.h"
#include "session.hpp"

using ovt::analysis::LoadedPlugin;
using ovt::analysis::PluginRegistry;
using ovt::analysis::Session;
using ovt::analysis::SessionOptions;

namespace {

struct Push {
  int32_t hint;
  std::vector<uint8_t> bytes;
};

struct Spy {
  const ovt_AnalysisDecoderApi* real = nullptr;
  int creates = 0;
  int destroys = 0;
  int flushes = 0;
  std::vector<Push> pushes;
  struct Pull {
    uint32_t mask;
    std::size_t pushes_before;  // pushes seen when this pull was issued
  };
  std::vector<Pull> pulls;
  ovt_status record_status = OVT_OK;  // what create() returns when it is given a codec_private record (not the mock's)
  std::vector<size_t> create_lens;    // the `len` of every create() call
  ovt::jobs::Cancel* cancel_on = nullptr;  // requested when the first unit of `cancel_at` is pushed
  int cancel_at = -1;
  // #1811: decode indices whose picture the "decoder" holds back while it is the last one pushed, the way libavcodec
  // holds a first field until its second field; a flush after such a push outputs nothing more.
  std::vector<int32_t> held;
  bool flushed_on_held = false;
  // #1832: an output delay with reordering, like a DPB's bumping process. `delay` > 0: the "decoder" keeps `delay`
  // pictures and outputs the one with the smallest key (`keys[decode index]`, identity when empty) whenever it holds
  // more; `flush_only`: it outputs nothing before a flush; a flush outputs what it holds in key order. The pulled
  // buffers stay unreleased in `hold`, so their planes stay valid until the host releases them.
  int delay = 0;
  bool flush_only = false;
  std::vector<int> keys;
  std::vector<std::pair<int, ovt_Buffer>> hold;  // (key, the mock's buffer)
  bool flushing = false;
  // A "decoder" that cannot pick the stages per picture: every picture it holds carries these stages' planes, whatever
  // the pull that made it asked for (the host must still deliver only the requested ones).
  uint32_t force_mask = 0;
  int fail_push_at = -1;  // a push of this decode index returns OVT_E_INTERNAL (the decoder is then destroyed)
  [[nodiscard]] bool delaying() const { return delay > 0 || flush_only; }
  void clear_calls() {
    creates = destroys = flushes = 0;
    create_lens.clear();
    pushes.clear();
    pulls.clear();
  }
};
Spy g_spy;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): C function table needs global state

ovt_status spy_create(const uint8_t* cp, size_t len, int threads, ovt_AnalysisDecoder** out) noexcept {
  ++g_spy.creates;
  g_spy.create_lens.push_back(len);
  if (cp != nullptr && g_spy.record_status != OVT_OK) {
    return g_spy.record_status;
  }
  return g_spy.real->create(cp, len, threads, out);
}
void spy_destroy(ovt_AnalysisDecoder* dec) noexcept {
  ++g_spy.destroys;
  g_spy.flushed_on_held = false;
  g_spy.hold.clear();  // the mock frees what it has not seen released
  g_spy.flushing = false;
  g_spy.real->destroy(dec);
}
ovt_status spy_push(ovt_AnalysisDecoder* dec, const uint8_t* unit, size_t len, int32_t hint, int64_t pts) noexcept {
  try {
    g_spy.pushes.push_back({hint, std::vector<uint8_t>(unit, unit + len)});
  } catch (...) {
    return OVT_E_NOMEM;
  }
  if (g_spy.cancel_on != nullptr && hint == g_spy.cancel_at) {
    g_spy.cancel_on->request();
  }
  if (hint == g_spy.fail_push_at) {
    return OVT_E_INTERNAL;
  }
  return g_spy.real->push(dec, unit, len, hint, pts);
}
bool last_push_held() {
  return !g_spy.pushes.empty() &&
         std::find(g_spy.held.begin(), g_spy.held.end(), g_spy.pushes.back().hint) != g_spy.held.end();
}
// The delayed output of the mock: everything it has made goes into `hold`, one picture leaves at a time.
ovt_status delayed_pull(ovt_AnalysisDecoder* dec, uint32_t mask, ovt_Buffer* out) {
  for (;;) {
    ovt_Buffer made{nullptr, 0};
    if (const ovt_status st = g_spy.real->pull(dec, mask | g_spy.force_mask, &made); st != OVT_OK) {
      return st;
    }
    if (made.data == nullptr) {
      break;
    }
    flatbuffers::Verifier v(made.data, made.size);
    if (!ovt::fb::VerifyFrameAnalysisBuffer(v)) {
      return OVT_E_PLUGIN;
    }
    const int idx = ovt::fb::GetFrameAnalysis(made.data)->frame()->id()->decode_index();
    const auto at = static_cast<std::size_t>(idx);
    g_spy.hold.emplace_back(at < g_spy.keys.size() ? g_spy.keys[at] : idx, made);
  }
  const bool may_output = g_spy.flushing || (!g_spy.flush_only && static_cast<int>(g_spy.hold.size()) > g_spy.delay);
  if (g_spy.hold.empty() || !may_output) {
    *out = ovt_Buffer{nullptr, 0};
    return OVT_OK;
  }
  const auto first = std::min_element(g_spy.hold.begin(), g_spy.hold.end(),
                                      [](const auto& a, const auto& b) { return a.first < b.first; });
  *out = first->second;
  g_spy.hold.erase(first);
  return OVT_OK;
}
ovt_status spy_pull(ovt_AnalysisDecoder* dec, uint32_t mask, ovt_Buffer* out) noexcept {
  try {
    g_spy.pulls.push_back({mask, g_spy.pushes.size()});
    if (g_spy.delaying()) {
      return delayed_pull(dec, mask, out);
    }
  } catch (...) {
    return OVT_E_NOMEM;
  }
  if (g_spy.flushed_on_held || last_push_held()) {
    *out = ovt_Buffer{nullptr, 0};  // the mock keeps the picture queued until a later push
    return OVT_OK;
  }
  return g_spy.real->pull(dec, mask, out);
}
ovt_status spy_flush(ovt_AnalysisDecoder* dec) noexcept {
  ++g_spy.flushes;
  g_spy.flushing = true;
  g_spy.flushed_on_held = g_spy.flushed_on_held || last_push_held();
  return g_spy.real->flush(dec);
}

// The mock plugin `sub/libovt_plugin_<id>` wrapped in the spy.
LoadedPlugin spy_plugin(const char* sub, const char* id) {
  static std::map<std::string, std::unique_ptr<PluginRegistry>> registries;
  auto& reg = registries[sub];
  if (!reg) {
    PluginRegistry::Options o;
    o.ovt_plugin_path = std::string(OVT_MOCK_PLUGIN_ROOT) + "/" + sub;
    o.defaults = std::vector<std::string>{};
    reg = std::make_unique<PluginRegistry>(std::move(o));
  }
  const LoadedPlugin* real = reg->find(id);
  REQUIRE(real != nullptr);
  static ovt_AnalysisDecoderApi api{};
  api = *real->api;  // pull/plane/release go straight to the mock
  api.create = spy_create;
  api.destroy = spy_destroy;
  api.push = spy_push;
  api.pull = spy_pull;
  api.flush = spy_flush;
  g_spy = Spy{};
  g_spy.real = real->api;
  LoadedPlugin p = *real;
  p.api = &api;
  return p;
}

// A further unit of a frame (#1823): its Unit.type, the first byte(s) of its payload and its Unit.layer_id.
struct ExtraUnit {
  uint8_t type = 1;
  std::vector<uint8_t> head = {0x01};  // NOLINT(readability-redundant-member-init)
  uint8_t layer_id = 0;
};

struct ScriptFrame {
  bool rap = false;
  uint8_t vcl_type = 1;  // nal_unit_type / obu_type of the frame's unit
  int show_existing_of = -1;
  bool shown = true;
  uint8_t first_byte = 0x01;  // 0xFF makes the mock's push return OVT_E_CORRUPT
  uint8_t layer_id = 0;
  uint8_t temporal_id = 0;
  // Bytes between first_byte and the decode index, e.g. the start of an H.264 slice header (#1538).
  std::vector<uint8_t> after_first_byte = {};  // NOLINT(readability-redundant-member-init)
  // Decode indices of RefPicList0/1 → FrameInfo.ref_state (AvcRefMarking / HevcRps). The `= {}` keeps GCC's
  // -Wmissing-field-initializers quiet on the designated initialisers above.
  std::vector<int> l0 = {};  // NOLINT(readability-redundant-member-init)
  std::vector<int> l1 = {};  // NOLINT(readability-redundant-member-init)
  // #1811: a field picture; `pairs_previous` gives it the display_index of the frame before it (the second field of
  // a complementary pair).
  ovt::fb::PictureStructure structure = ovt::fb::PictureStructure::Frame;
  bool pairs_previous = false;
  // Further units of the frame after its first (#1823): a second slice {1, {0x01}}, an SEI {6, {0x06}}, an AUD
  // whose bytes look like a slice {9, {0x01}}, H.264 data partitions, or an H.265 unit of a higher layer.
  std::vector<ExtraUnit> more_units = {};  // NOLINT(readability-redundant-member-init)
  // #1839: the index's coded size (also its crop) and bit depth (0: left unset, as the mock's records carry their own).
  ovt::fb::Rect coded_size = {};  // NOLINT(readability-redundant-member-init)
  uint8_t bit_depth = 0;
};

// FrameInfo.ref_state for a frame with the lists `l0`/`l1` (§7.4.4): H.264 lists index dpb_after, H.265 lists carry
// the frames directly.
std::vector<uint8_t> ref_state_of(ovt::fb::Codec codec, const std::vector<int>& l0, const std::vector<int>& l1) {
  flatbuffers::FlatBufferBuilder nb;
  if (codec == ovt::fb::Codec::H264) {
    ovt::fb::AvcRefMarkingT m;
    auto list_of = [&m](const std::vector<int>& l) {
      std::vector<int8_t> out;
      for (const int d : l) {
        if (d < 0) {
          out.push_back(-1);  // a non-existing frame: no reference picture (#1599)
          continue;
        }
        auto pic = std::make_unique<ovt::fb::AvcRefPicT>();
        pic->frame = std::make_unique<ovt::fb::FrameId>(d, d);
        pic->is_reference = true;
        m.dpb_after.push_back(std::move(pic));
        out.push_back(static_cast<int8_t>(m.dpb_after.size() - 1));
      }
      return out;
    };
    m.RefPicList0 = list_of(l0);
    m.RefPicList1 = list_of(l1);
    nb.Finish(ovt::fb::AvcRefMarking::Pack(nb, &m));
  } else {
    ovt::fb::HevcRpsT r;
    auto list_of = [](const std::vector<int>& l) {
      std::vector<std::unique_ptr<ovt::fb::HevcRpsPicT>> out;
      for (const int d : l) {
        out.push_back(std::make_unique<ovt::fb::HevcRpsPicT>());
        out.back()->frame = std::make_unique<ovt::fb::FrameId>(d, d);
      }
      return out;
    };
    r.RefPicList0 = list_of(l0);
    r.RefPicList1 = list_of(l1);
    nb.Finish(ovt::fb::HevcRps::Pack(nb, &r));
  }
  return {nb.GetBufferPointer(), nb.GetBufferPointer() + nb.GetSize()};
}

// A file holding every unit's bytes back to back and the StreamIndex that describes it. Parameter-set units (all
// before frame 0) come first; each frame has one unit {first_byte, decode_index, 0xAB}.
struct Script {
  std::filesystem::path path;
  std::vector<uint8_t> index;
  std::unique_ptr<ovt::io::RandomAccessFile> file;
  ~Script() {
    file.reset();
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
};

std::unique_ptr<Script> make_script(ovt::fb::Codec codec, const std::vector<ScriptFrame>& frames,
                                    const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& param_sets) {
  auto s = std::make_unique<Script>();
  static int counter = 0;
  s->path = std::filesystem::temp_directory_path() /
            ("ovt_session_" + std::to_string(::getpid()) + "_" + std::to_string(counter++) + ".bin");
  std::vector<uint8_t> bytes;
  ovt::fb::StreamIndexT idx;
  idx.codec = codec;
  idx.schema_version = 1;
  idx.source_hash.assign(32, 0x5A);
  auto add_unit = [&](uint8_t type, const std::vector<uint8_t>& payload, int frame, uint8_t layer_id = 0) {
    auto u = std::make_unique<ovt::fb::UnitT>();
    u->index = static_cast<uint32_t>(idx.units.size());
    u->file_span = std::make_unique<ovt::fb::ByteSpan>(bytes.size(), payload.size());
    u->type = type;
    u->layer_id = layer_id;
    u->frame = std::make_unique<ovt::fb::FrameId>(frame, -1);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    const uint32_t index = u->index;
    idx.units.push_back(std::move(u));
    return index;
  };
  for (const auto& [type, payload] : param_sets) {
    add_unit(type, payload, -1);
    auto ps = std::make_unique<ovt::fb::UnitT>();  // StreamIndex.parameter_sets repeats the unit
    ps->index = idx.units.back()->index;
    ps->file_span = std::make_unique<ovt::fb::ByteSpan>(*idx.units.back()->file_span);
    ps->type = type;
    ps->frame = std::make_unique<ovt::fb::FrameId>(-1, -1);
    idx.parameter_sets.push_back(std::move(ps));
  }
  int display = 0;
  for (std::size_t d = 0; d < frames.size(); ++d) {
    const auto& sf = frames[d];
    std::vector<uint8_t> payload{sf.first_byte};
    payload.insert(payload.end(), sf.after_first_byte.begin(), sf.after_first_byte.end());
    payload.insert(payload.end(), {static_cast<uint8_t>(d), 0xAB});
    if (codec == ovt::fb::Codec::AV1) {
      // OBU header without obu_has_size_field (Annex B form), then the payload.
      payload = {static_cast<uint8_t>(sf.vcl_type << 3U), sf.first_byte, static_cast<uint8_t>(d), 0xAB};
    }
    const uint32_t u = add_unit(sf.vcl_type, payload, static_cast<int>(d));
    std::vector<uint32_t> units{u};
    std::size_t size_bytes = payload.size();
    for (const ExtraUnit& x : sf.more_units) {
      std::vector<uint8_t> more = x.head;
      more.insert(more.end(), {static_cast<uint8_t>(d), 0xAB});
      units.push_back(add_unit(x.type, more, static_cast<int>(d), x.layer_id));
      size_bytes += more.size();
    }
    auto f = std::make_unique<ovt::fb::FrameInfoT>();
    const int shown_display = sf.pairs_previous ? display - 1 : display++;
    f->id = std::make_unique<ovt::fb::FrameId>(static_cast<int>(d), sf.shown ? shown_display : -1);
    f->structure = sf.structure;
    f->type = sf.rap ? ovt::fb::FrameType::I : ovt::fb::FrameType::P;
    f->is_rap = sf.rap;
    f->shown = sf.shown;
    f->show_existing_of = sf.show_existing_of;
    f->layer_id = sf.layer_id;
    f->temporal_id = sf.temporal_id;
    f->pts = static_cast<int64_t>(d) * 1000;
    f->timebase_num = 1;  // a record the validator accepts (V-002) through ovt::test::analysis_frame
    f->timebase_den = 1000;
    f->size_bytes = size_bytes;
    f->units = std::move(units);
    if (sf.bit_depth != 0) {
      f->coded_size = std::make_unique<ovt::fb::Rect>(sf.coded_size);
      f->crop = std::make_unique<ovt::fb::Rect>(sf.coded_size);
      f->bit_depth_luma = sf.bit_depth;
      f->bit_depth_chroma = sf.bit_depth;
    }
    f->dpb_after = {0, 0, 0, 0, 0, 0, 0, static_cast<int>(d)};
    if (!sf.l0.empty() || !sf.l1.empty()) {
      f->ref_state = ref_state_of(codec, sf.l0, sf.l1);
      f->ref_state_type = codec == ovt::fb::Codec::H264 ? "AvcRefMarking" : "HevcRps";
    }
    idx.frames.push_back(std::move(f));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, &idx));
  s->index.assign(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
  {
    std::ofstream out(s->path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
              static_cast<std::streamsize>(bytes.size()));
  }
  s->file = ovt::io::RandomAccessFile::open(s->path.string());
  return s;
}

// H.264 stream: SPS (7) and PPS (8) up front, RAPs every `gop` frames.
std::unique_ptr<Script> h264_script(int count, int gop) {
  std::vector<ScriptFrame> frames(static_cast<std::size_t>(count));
  for (int d = 0; d < count; d += gop) {
    frames[static_cast<std::size_t>(d)].rap = true;
    frames[static_cast<std::size_t>(d)].vcl_type = 5;
  }
  return make_script(ovt::fb::Codec::H264, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
}

std::vector<int32_t> hints() {
  std::vector<int32_t> h;
  for (const auto& p : g_spy.pushes) {
    if (std::find(h.begin(), h.end(), p.hint) == h.end()) {
      h.push_back(p.hint);
    }
  }
  return h;
}

const ovt::fb::FrameAnalysis* as_fa(const std::vector<uint8_t>& buf) {
  flatbuffers::Verifier v(buf.data(), buf.size());
  REQUIRE(ovt::fb::VerifyFrameAnalysisBuffer(v));
  return ovt::fb::GetFrameAnalysis(buf.data());
}

std::string diag_message(const Session& s, const char* code) {
  for (const auto& d : s.diagnostics()) {
    if (d.code == code) {
      return d.message;
    }
  }
  return {};
}

// #1811: 0/1 an IDR field pair, 2/3 a P field pair (bottom field first), 4 an unpaired top field, 5 a frame.
std::vector<ScriptFrame> paff_frames() {
  using PS = ovt::fb::PictureStructure;
  std::vector<ScriptFrame> frames(6);
  frames[0] = {.rap = true, .vcl_type = 5, .structure = PS::TopField};
  frames[1] = {.structure = PS::BottomField, .pairs_previous = true};
  frames[2] = {.structure = PS::BottomField};
  frames[3] = {.structure = PS::TopField, .pairs_previous = true};
  frames[4] = {.structure = PS::TopField};
  return frames;
}

bool has_diag(const Session& s, const char* code) {
  return std::any_of(s.diagnostics().begin(), s.diagnostics().end(), [code](const auto& d) { return d.code == code; });
}

}  // namespace

TEST_CASE("AT1: frame T then T+1 reuses the warm decoder", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(90, 30);
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;

  out = ovt::test::analysis_frame(session, 45, 0);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 45);
  CHECK(g_spy.creates == 1);
  // Cold start at RAP 30: the active SPS and PPS, then frames 30..45.
  REQUIRE(g_spy.pushes.size() == 2 + 16);
  CHECK(g_spy.pushes[0].bytes == std::vector<uint8_t>{0x67, 0x42});
  CHECK(g_spy.pushes[1].bytes == std::vector<uint8_t>{0x68, 0xCE});
  CHECK(g_spy.pushes[0].hint == 30);
  CHECK(g_spy.pushes.back().hint == 45);

  g_spy.clear_calls();
  out = ovt::test::analysis_frame(session, 46, 0);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 46);
  CHECK(g_spy.creates == 0);
  REQUIRE(g_spy.pushes.size() == 1);
  CHECK(g_spy.pushes[0].hint == 46);
  CHECK(g_spy.pushes[0].bytes == std::vector<uint8_t>{0x01, 46, 0xAB});
  CHECK(g_spy.flushes == 0);  // never flush when the target appeared
}

TEST_CASE("WI-4.215: Annex B extradata sets are pushed first, unless the index pushes the same bytes",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(90, 30);
  SessionOptions options;
  options.parameter_sets = {{0x67, 0x42}, {0x68, 0x99}};  // the SPS is also in the index, the PPS is not
  Session session(*s->file, s->index, plugin, std::move(options));
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 45, 0);
  // Cold start at RAP 30: the extradata PPS only (the SPS is a duplicate), then the index's SPS and PPS, then 16
  // frames.
  REQUIRE(g_spy.pushes.size() == 3 + 16);
  CHECK(g_spy.pushes[0].bytes == std::vector<uint8_t>{0x68, 0x99});
  CHECK(g_spy.pushes[1].bytes == std::vector<uint8_t>{0x67, 0x42});
  CHECK(g_spy.pushes[2].bytes == std::vector<uint8_t>{0x68, 0xCE});
  CHECK(g_spy.pushes[0].hint == 30);
}

TEST_CASE("WI-4.215: a rejected codec_private record retries once without it, other create() errors stand",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(90, 30);
  const auto options = [] {
    SessionOptions o;
    o.codec_private = {0x01, 0x42, 0x00};
    o.codec_private_fourcc = "avcC";
    return o;
  };
  std::vector<uint8_t> out;
  SECTION("OVT_E_CORRUPT: create(nullptr, 0) follows, ANA-0013 names the fourcc, the frame is analysed") {
    g_spy.record_status = OVT_E_CORRUPT;
    Session session(*s->file, s->index, plugin, options());
    out = ovt::test::analysis_frame(session, 45, 0);
    CHECK(g_spy.create_lens == std::vector<size_t>{3, 0});
    REQUIRE(has_diag(session, "ANA-0013"));
    const auto it = std::find_if(session.diagnostics().begin(), session.diagnostics().end(),
                                 [](const auto& d) { return d.code == "ANA-0013"; });
    CHECK(it->severity == ovt::fb::Severity::Warning);
    CHECK(it->message.find("avcC") != std::string::npos);
    CHECK(as_fa(out)->frame()->id()->decode_index() == 45);
    // A seek back restarts the decoder: the rejected record is not offered again and ANA-0013 is not raised again.
    g_spy.clear_calls();
    out = ovt::test::analysis_frame(session, 40, 0);
    CHECK(g_spy.create_lens == std::vector<size_t>{0});
    CHECK_FALSE(has_diag(session, "ANA-0013"));
  }
  SECTION("another status is returned as it is, with no retry") {
    g_spy.record_status = OVT_E_PLUGIN;
    Session session(*s->file, s->index, plugin, options());
    CHECK(session.frame(45, 0, nullptr, out) == OVT_E_PLUGIN);
    CHECK(g_spy.create_lens == std::vector<size_t>{3});
    CHECK_FALSE(has_diag(session, "ANA-0013"));
  }
  SECTION("no record, no retry") {
    g_spy.record_status = OVT_E_CORRUPT;
    Session session(*s->file, s->index, plugin, {});
    out = ovt::test::analysis_frame(session, 45, 0);
    CHECK(g_spy.create_lens == std::vector<size_t>{0});
  }
}

TEST_CASE("#449: a planes request primes the decoder with one pull before the first push",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(90, 30);
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  constexpr uint32_t kPreDeblock = 1U << 3U;
  out = ovt::test::analysis_frame(session, 45, kPreDeblock | 1U);
  REQUIRE(!g_spy.pulls.empty());
  CHECK(g_spy.pulls[0].mask == (kPreDeblock | 1U));
  CHECK(g_spy.pulls[0].pushes_before == 0);  // issued right after create(), before any push
  CHECK(g_spy.creates == 1);

  // A warm decoder already saw the request: no second priming pull.
  g_spy.clear_calls();
  out = ovt::test::analysis_frame(session, 46, kPreDeblock);
  CHECK(g_spy.creates == 0);
  for (const auto& p : g_spy.pulls) {
    CHECK(p.pushes_before > 0);
  }

  // Recreating the decoder (earlier frame) primes again.
  g_spy.clear_calls();
  out = ovt::test::analysis_frame(session, 40, kPreDeblock);
  CHECK(g_spy.creates == 1);
  REQUIRE(!g_spy.pulls.empty());
  CHECK(g_spy.pulls[0].pushes_before == 0);
}

TEST_CASE("#449: Reconstruction-only or empty masks send no priming pull", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(60, 30);
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 5, 0);
  out = ovt::test::analysis_frame(session, 35, 1U);
  for (const auto& p : g_spy.pulls) {
    CHECK(p.pushes_before > 0);
  }
}

TEST_CASE("frame T-1 after T recreates the decoder from the RAP", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(90, 30);
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 46, 0);
  g_spy.clear_calls();
  out = ovt::test::analysis_frame(session, 45, 0);
  CHECK(g_spy.creates == 1);
  CHECK(g_spy.destroys == 1);
  CHECK(hints() == std::vector<int32_t>{30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45});
  CHECK(as_fa(out)->frame()->id()->decode_index() == 45);
  CHECK(as_fa(out)->frame()->pts() == 45000);  // filled from the index (A6)
  CHECK(as_fa(out)->frame()->id()->display_index() == 45);
}

TEST_CASE("AT2: cancellation between frames keeps the decoder for reuse", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(60, 30);
  Session session(*s->file, s->index, plugin, {});
  ovt::jobs::Cancel cancel;
  g_spy.cancel_on = &cancel;
  g_spy.cancel_at = 20;  // the job is cancelled while frame 20 of the 30-frame GOP decodes
  std::vector<uint8_t> out;
  CHECK(session.frame(29, 0, &cancel, out) == OVT_E_CANCELLED);
  CHECK(out.empty());
  CHECK(session.has_decoder());
  CHECK(session.last_decoded() == 20);

  g_spy.clear_calls();
  g_spy.cancel_on = nullptr;
  cancel.reset();
  REQUIRE(session.frame(25, 0, &cancel, out) == OVT_OK);
  CHECK(g_spy.creates == 0);
  CHECK(hints() == std::vector<int32_t>{21, 22, 23, 24, 25});
  CHECK(as_fa(out)->frame()->id()->decode_index() == 25);
}

TEST_CASE("AT3: 32 consecutive OVT_E_CORRUPT pushes abort with a Diagnostic", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  std::vector<ScriptFrame> frames(40);
  frames[0].rap = true;
  for (std::size_t d = 1; d < frames.size(); ++d) {
    frames[d].first_byte = 0xFF;
  }
  auto s = make_script(ovt::fb::Codec::H264, frames, {});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  CHECK(session.frame(39, 0, nullptr, out) == OVT_E_CORRUPT);
  CHECK(has_diag(session, "ANA-0003"));
  CHECK(has_diag(session, "ANA-0002"));
  CHECK(g_spy.pushes.size() == 1 + 32);  // frame 0, then 32 failures; frame 33 onwards never pushed
  CHECK_FALSE(session.has_decoder());
}

TEST_CASE("fewer than 32 corrupt pushes do not abort the session", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  std::vector<ScriptFrame> frames(40);
  frames[0].rap = true;
  for (std::size_t d = 1; d <= 31; ++d) {
    frames[d].first_byte = 0xFF;
  }
  auto s = make_script(ovt::fb::Codec::H264, frames, {});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 32, 0);
  CHECK(has_diag(session, "ANA-0002"));
  CHECK_FALSE(has_diag(session, "ANA-0003"));
  // Frame 31 produced nothing: asking for it flushes, finds nothing and destroys the decoder.
  out = ovt::test::analysis_frame(session, 39, 0);
  CHECK(session.frame(31, 0, nullptr, out) == OVT_E_CORRUPT);
  CHECK(has_diag(session, "ANA-0004"));
  CHECK_FALSE(session.has_decoder());
}

TEST_CASE("AT4: an AV1 show_existing_frame target decodes only up to the shown frame", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("av1", "mockav1");
  // 0 KEY, 1 hidden ALTREF, 2 INTER, 3 show_existing of 1, 4 INTER. OBU type 6 = OBU_FRAME.
  std::vector<ScriptFrame> frames(5);
  for (auto& f : frames) {
    f.vcl_type = 6;
  }
  frames[0].rap = true;
  frames[1].shown = false;
  frames[3].show_existing_of = 1;
  frames[3].vcl_type = 3;  // OBU_FRAME_HEADER
  auto s = make_script(ovt::fb::Codec::AV1, frames, {{1, {0x08, 0x00, 0x00}}});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  REQUIRE(session.frame(3, 0, nullptr, out) == OVT_OK);  // the AV1 mock record does not meet the AV1 rules (V-027)
  const auto* fa = as_fa(out);
  CHECK(fa->frame()->show_existing_of() == 1);
  CHECK(fa->frame()->id()->decode_index() == 3);
  CHECK(fa->frame()->shown());
  CHECK(hints() == std::vector<int32_t>{0, 1});  // nothing beyond the referenced frame
  // Annex B OBUs reach the plugin with obu_has_size_field = 1 and obu_size inserted (A4).
  REQUIRE(g_spy.pushes.size() == 3);  // sequence header, frame 0, frame 1
  CHECK(g_spy.pushes[0].bytes == std::vector<uint8_t>{0x0A, 0x02, 0x00, 0x00});
  CHECK(g_spy.pushes[2].bytes == std::vector<uint8_t>{0x32, 0x03, 0x01, 0x01, 0xAB});
}

TEST_CASE("av1_obu_with_size_field rewrites Annex B OBUs only", "[analysis][session][fast]") {
  using ovt::analysis::av1_obu_with_size_field;
  const std::vector<uint8_t> with_size{0x32, 0x01, 0x07};
  CHECK(av1_obu_with_size_field(with_size) == with_size);
  // Extension header kept, 200-byte payload gets a two-byte leb128 size.
  std::vector<uint8_t> ext{0x34, 0x28};
  ext.resize(2 + 200, 0x11);
  const auto rewritten = av1_obu_with_size_field(ext);
  REQUIRE(rewritten.size() == 2 + 2 + 200);
  CHECK(rewritten[0] == 0x36);
  CHECK(rewritten[1] == 0x28);
  CHECK(rewritten[2] == (0x80 | (200 & 0x7F)));
  CHECK(rewritten[3] == 200 >> 7);
}

TEST_CASE("H.265 RASL pictures after a CRA start are skipped", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("hevc", "mockhevc");
  // 0 IDR, 1..9 TRAIL, 10 CRA, 11 and 12 RASL_N, 13 TRAIL.
  std::vector<ScriptFrame> frames(14);
  frames[0] = {.rap = true, .vcl_type = 19};
  frames[10] = {.rap = true, .vcl_type = 21};
  frames[11].vcl_type = 8;
  frames[12].vcl_type = 8;
  auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 13, 0);
  CHECK(hints() == std::vector<int32_t>{10, 13});

  CHECK(session.frame(12, 0, nullptr, out) == OVT_E_UNSUPPORTED);
  CHECK(has_diag(session, "ANA-0006"));

  g_spy.clear_calls();
  REQUIRE(session.frame(12, 0, nullptr, out, {.from_previous_rap = true}) == OVT_OK);
  CHECK(hints().front() == 0);
  CHECK(hints().back() == 12);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 12);
}

// #1839, §7.5.3 A5: a RASL picture of a BLA (jctvc_NUT_A_ericsson_5 frame 26) is decoded by no decoder; the index
// marks it shown = false. When the flush brings nothing out, the request gives the index's FrameInfo, no block data,
// and Info ANA-0011, not ANA-0004 / OVT_E_CORRUPT. A shown frame that comes out of no flush keeps ANA-0004.
TEST_CASE("#1839: a frame the index marks not shown and the decoder drops gives ANA-0011",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("hevc", "mockhevc");
  // 0 IDR, 1 TRAIL, 2 BLA_W_LP, 3 RASL_N (not output: its BLA has NoRaslOutputFlag = 1), 4 TRAIL.
  std::vector<ScriptFrame> frames(5);
  frames[0] = {.rap = true, .vcl_type = 19};
  frames[2] = {.rap = true, .vcl_type = 16};
  frames[3] = {.vcl_type = 8, .shown = false, .coded_size = ovt::fb::Rect(0, 0, 64, 32), .bit_depth = 8};
  auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
  const auto* idx = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data());
  g_spy.held = {3};  // the "decoder" discards it: nothing comes out for it, the flush included
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  const uint32_t all_stages = 0xFFFFFFFFU;
  REQUIRE(session.frame(3, all_stages, nullptr, out) == OVT_OK);
  ovt::test::require_valid_frame_analysis(out, ovt::fb::Codec::H265);
  CHECK(has_diag(session, "ANA-0011"));
  CHECK_FALSE(has_diag(session, "ANA-0004"));
  CHECK_FALSE(has_diag(session, "ANA-0001"));  // no stage is missing from a frame that has none
  CHECK(g_spy.flushes == 1);
  CHECK(hints() == std::vector<int32_t>{2, 3});  // no look-ahead past a frame the index marks not shown
  const auto* fa = as_fa(out);
  CHECK(fa->frame()->id()->decode_index() == 3);
  CHECK_FALSE(fa->frame()->shown());
  CHECK(fa->frame()->pts() == idx->frames()->Get(3)->pts());
  CHECK(fa->frame()->units()->size() == idx->frames()->Get(3)->units()->size());
  CHECK(fa->plugin_id()->string_view() == "mockhevc");
  REQUIRE(fa->blocks()->size() == 1);  // the virtual root alone: no block data
  CHECK(fa->blocks()->Get(0)->rect()->w() == 64);
  CHECK(fa->grid()->cells_w() == 16);
  CHECK(fa->grid()->cells_h() == 8);
  CHECK(fa->grid()->qp() == nullptr);
  CHECK(fa->planes() == nullptr);
  CHECK(fa->partitions() == nullptr);
  // In the record too (#1904), so `ovt analyze` and a cache hit carry it.
  REQUIRE(fa->diagnostics() != nullptr);
  REQUIRE(fa->diagnostics()->size() == 1);
  CHECK(fa->diagnostics()->Get(0)->code()->string_view() == "ANA-0011");
  CHECK(fa->diagnostics()->Get(0)->severity() == ovt::fb::Severity::Info);
  CHECK(fa->diagnostics()->Get(0)->message()->string_view() == "frame 3 is not output by the decoder; no block data");
  // The GOP goes on: frame 4 decodes from the BLA again.
  out = ovt::test::analysis_frame(session, 4, 0);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 4);

  // The same drop of a frame the index marks shown is still an error.
  frames[3].shown = true;
  auto shown = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
  g_spy.held = {3, 4};
  Session other(*shown->file, shown->index, plugin, {});
  CHECK(other.frame(4, 0, nullptr, out) == OVT_E_CORRUPT);
  CHECK(has_diag(other, "ANA-0004"));
  CHECK_FALSE(has_diag(other, "ANA-0011"));
  g_spy.held.clear();
}

// #1811: a decoder that outputs a field pair only once its second field is decoded (libavcodec) gives the first field
// when the host pushes on to the second field; a flush after the first field alone would output nothing (ANA-0004).
TEST_CASE("#1811: a first field target decodes on to its second field", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = make_script(ovt::fb::Codec::H264, paff_frames(), {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  g_spy.held = {0, 2};  // the first fields of the two pairs
  std::vector<uint8_t> out;

  REQUIRE(session.frame(0, 0, nullptr, out) == OVT_OK);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 0);
  CHECK(hints() == std::vector<int32_t>{0, 1});
  CHECK(g_spy.flushes == 0);
  CHECK(session.last_decoded() == 1);

  // The warm decoder goes on from the second field to the next pair's first field and then its second field.
  g_spy.clear_calls();
  REQUIRE(session.frame(2, 0, nullptr, out) == OVT_OK);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 2);
  CHECK(g_spy.creates == 0);
  CHECK(hints() == std::vector<int32_t>{2, 3});

  // Frame 1 after frame 2: its record was kept when frame 0 came out (#1832: the queue holds every picture that comes
  // out with a target), so stepping back is served without a decoder.
  g_spy.clear_calls();
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 1);
  CHECK(g_spy.creates == 0);
  CHECK(hints().empty());
}

// #1815 (D's S1): the second field that came out with its first field is kept, so a sequential run over a field stream
// decodes every field once and never restarts.
TEST_CASE("#1815: the second field right after its first field comes from the kept record",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = make_script(ovt::fb::Codec::H264, paff_frames(), {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  g_spy.held = {0, 2};
  std::vector<uint8_t> out;
  for (const int t : {0, 1, 2, 3}) {
    CAPTURE(t);
    REQUIRE(session.frame(t, 0, nullptr, out) == OVT_OK);
    CHECK(as_fa(out)->frame()->id()->decode_index() == t);
    CHECK(as_fa(out)->frame()->pts() == static_cast<int64_t>(t) * 1000);  // A6 ran on the kept record too
  }
  CHECK(g_spy.creates == 1);
  CHECK(g_spy.destroys == 0);
  CHECK(hints() == std::vector<int32_t>{0, 1, 2, 3});
  CHECK(g_spy.pushes.size() == 2 + 4);  // SPS, PPS and each field once
  // The kept record is gone once used: frame 3 again is a restart from the RAP.
  g_spy.clear_calls();
  REQUIRE(session.frame(3, 0, nullptr, out) == OVT_OK);
  CHECK(g_spy.creates == 1);
}

TEST_CASE("#1811: no look-ahead past a field that came out, an unpaired field or a frame",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  using PS = ovt::fb::PictureStructure;
  std::vector<ScriptFrame> frames(5);
  frames[0] = {.rap = true, .vcl_type = 5, .structure = PS::TopField};
  frames[1] = {.structure = PS::BottomField, .pairs_previous = true};
  frames[2] = {.structure = PS::TopField};  // unpaired: frame 3 has its own display_index
  frames[3] = {.structure = PS::BottomField};
  auto s = make_script(ovt::fb::Codec::H264, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  std::vector<uint8_t> out;
  {
    Session session(*s->file, s->index, plugin, {});
    // The mock outputs every field at once: the target is out after its own field, so frame 1 is never pushed.
    REQUIRE(session.frame(0, 0, nullptr, out) == OVT_OK);
    CHECK(hints() == std::vector<int32_t>{0});
    CHECK(session.last_decoded() == 0);
  }
  for (const int t : {2, 4}) {
    CAPTURE(t);
    g_spy.clear_calls();
    g_spy.held = {t};
    Session session(*s->file, s->index, plugin, {});
    // An unpaired field and a frame have no second field to push: the held picture stays out (ANA-0004).
    CHECK(session.frame(t, 0, nullptr, out) == OVT_E_CORRUPT);
    CHECK(has_diag(session, "ANA-0004"));
    // #1815 (D's N2): an unpaired field is named as such, so it does not read as corruption.
    CHECK(diag_message(session, "ANA-0004") == (t == 2 ? "frame 2 is an unpaired field; the decoder does not output it"
                                                       : "plugin produced no analysis for frame 4"));
    CHECK(hints().back() == t);
    CHECK(g_spy.flushes == 1);
    g_spy.flushed_on_held = false;
  }
  g_spy.held.clear();
}

TEST_CASE("WI-4.111: H.264 enhancement-layer frames are skipped with ANA-0012", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  // 0 base IDR, 1 layer-1 picture marked RAP (an MVC anchor view component), 2 base P, 3 layer-1 picture.
  std::vector<ScriptFrame> frames(4);
  frames[0] = {.rap = true, .vcl_type = 5};
  frames[1] = {.rap = true, .vcl_type = 20, .layer_id = 1};
  frames[3] = {.vcl_type = 20, .layer_id = 1};
  auto s = make_script(ovt::fb::Codec::H264, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  // The base picture decodes from the base IDR, and the layer-1 picture between them is never pushed.
  out = ovt::test::analysis_frame(session, 2, 0);
  CHECK(hints() == std::vector<int32_t>{0, 2});
  CHECK(as_fa(out)->frame()->id()->decode_index() == 2);
  g_spy.clear_calls();
  CHECK(session.frame(3, 0, nullptr, out) == OVT_E_UNSUPPORTED);
  CHECK(has_diag(session, "ANA-0012"));
  CHECK(g_spy.pushes.empty());
}

// #1538 (Spec rc126 (#1538)): the ffmpeg H.264 analysis plugin decodes through libavcodec, which has no FMO. When
// a slice refers to a PPS with slice groups, every frame is refused before the plugin sees a byte, with one
// DEC-PLAY-0004 per session; an FMO PPS that no slice refers to changes nothing, and other plugins are not refused.
TEST_CASE("#1538: block analysis refuses a stream that uses FMO with DEC-PLAY-0004", "[analysis][session][fast]") {
  auto plugin = spy_plugin("mock", "mock");
  plugin.id = "ffmpeg";  // the spy forwards to the mock; the check looks at the id only
  // PPS 1: num_slice_groups_minus1 = 1, slice_group_map_type 0 (§7.3.2.2); PPS 0 has one slice group.
  const std::vector<std::pair<uint8_t, std::vector<uint8_t>>> sets{
      {7, {0x67, 0x42}}, {8, {0x68, 0xCE}}, {8, {0x68, 0x51, 0x7C, 0x79}}};
  // Slice header starts (§7.3.3): first_mb_in_slice 0, slice_type 0, pic_parameter_set_id 0 (0xE0) or 1 (0xD4).
  std::vector<ScriptFrame> frames(3);
  frames[0] = {.rap = true, .vcl_type = 5, .after_first_byte = {0xE0}};
  frames[1].after_first_byte = {0xE0};
  frames[2].after_first_byte = {0xE0};
  std::vector<uint8_t> out;
  const auto refusals = [](const Session& session) {
    return std::ranges::count_if(session.diagnostics(), [](const auto& d) { return d.code == "DEC-PLAY-0004"; });
  };
  SECTION("a slice refers to the FMO PPS") {
    frames[2].after_first_byte = {0xD4};
    auto s = make_script(ovt::fb::Codec::H264, frames, sets);
    Session session(*s->file, s->index, plugin, {});
    for (const int t : {0, 1, 2}) {
      g_spy.clear_calls();
      CHECK(session.frame(t, 0, nullptr, out) == OVT_E_UNSUPPORTED);
      CHECK(refusals(session) == (t == 0 ? 1 : 0));  // reported once per session
      CHECK(g_spy.pushes.empty());
    }
  }
  SECTION("a plugin other than ffmpeg decides for itself") {
    frames[2].after_first_byte = {0xD4};
    auto s = make_script(ovt::fb::Codec::H264, frames, sets);
    const auto mock = spy_plugin("mock", "mock");
    Session session(*s->file, s->index, mock, {});
    out = ovt::test::analysis_frame(session, 2, 0);
    CHECK(refusals(session) == 0);
  }
  SECTION("the FMO PPS is present but unused") {
    auto s = make_script(ovt::fb::Codec::H264, frames, sets);
    Session session(*s->file, s->index, plugin, {});
    out = ovt::test::analysis_frame(session, 2, 0);
    CHECK(refusals(session) == 0);
  }
}

namespace {
struct FakeCache final : ovt::analysis::SessionCache {
  std::map<uint32_t, ovt::analysis::CachedAnalysis> entries;
  std::optional<ovt::analysis::CachedAnalysis> lookup(uint32_t decode_index) noexcept override {
    auto it = entries.find(decode_index);
    return it == entries.end() ? std::nullopt : std::optional(it->second);
  }
  std::optional<ovt::model::PlaneView> lookup_plane(uint32_t /*decode_index*/, ovt::fb::PlaneStage /*stage*/,
                                                    uint8_t /*plane*/) noexcept override {
    return std::nullopt;
  }
  void store(uint32_t decode_index, std::span<const uint8_t> fa, uint32_t stage_mask,
             std::span<const ovt::model::PlaneView> /*planes*/) noexcept override {
    entries[decode_index] = {{fa.begin(), fa.end()}, stage_mask};
  }
};
}  // namespace

// #1815 (D's N1): with a cache, a first-field target is stored and its second field is not (it is kept for the next
// request only); the next request for the first field is a cache hit.
TEST_CASE("#1815: a first-field target is cached, its look-ahead field is not", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = make_script(ovt::fb::Codec::H264, paff_frames(), {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  FakeCache cache;
  ovt::analysis::SessionOptions options;
  options.cache = &cache;
  Session session(*s->file, s->index, plugin, std::move(options));
  g_spy.held = {0, 2};
  std::vector<uint8_t> out;
  REQUIRE(session.frame(0, 0, nullptr, out) == OVT_OK);
  CHECK(hints() == std::vector<int32_t>{0, 1});
  CHECK(cache.entries.size() == 1);
  CHECK(cache.entries.contains(0));
  CHECK_FALSE(cache.entries.contains(1));
  g_spy.clear_calls();
  std::vector<uint8_t> again;
  REQUIRE(session.frame(0, 0, nullptr, again) == OVT_OK);
  CHECK(g_spy.pushes.empty());
  CHECK(again == out);
  g_spy.held.clear();
}

// #1839/#1904: the not-output record is cached (no stages) and a hit gives the same bytes, ANA-0011 in its
// diagnostics[], without a decode.
TEST_CASE("#1839: a frame the decoder does not output is a cache hit with ANA-0011", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("hevc", "mockhevc");
  std::vector<ScriptFrame> frames(5);
  frames[0] = {.rap = true, .vcl_type = 19};
  frames[2] = {.rap = true, .vcl_type = 16};
  frames[3] = {.vcl_type = 8, .shown = false, .coded_size = ovt::fb::Rect(0, 0, 64, 32), .bit_depth = 8};
  auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
  FakeCache cache;
  ovt::analysis::SessionOptions options;
  options.cache = &cache;
  Session session(*s->file, s->index, plugin, std::move(options));
  g_spy.held = {3};
  std::vector<uint8_t> out;
  REQUIRE(session.frame(3, 0, nullptr, out) == OVT_OK);
  CHECK(cache.entries.contains(3));
  g_spy.clear_calls();
  std::vector<uint8_t> again;
  REQUIRE(session.frame(3, 0, nullptr, again) == OVT_OK);
  CHECK(g_spy.pushes.empty());
  CHECK(again == out);
  const auto* diags = as_fa(again)->diagnostics();
  REQUIRE(diags != nullptr);
  CHECK(std::any_of(diags->begin(), diags->end(),
                    [](const ovt::fb::Diagnostic* d) { return d->code()->string_view() == "ANA-0011"; }));
  g_spy.held.clear();
}

TEST_CASE("cache seam: intermediate frames are stored, a covering hit skips decoding", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(30, 30);
  FakeCache cache;
  ovt::analysis::SessionOptions options;
  options.cache = &cache;
  Session session(*s->file, s->index, plugin, std::move(options));
  std::vector<uint8_t> first;
  REQUIRE(session.frame(5, 1U, nullptr, first) == OVT_OK);  // Reconstruction requested
  CHECK(cache.entries.size() == 6);
  CHECK(cache.entries.at(3).stage_mask == 0);
  CHECK(cache.entries.at(5).stage_mask == 1U);
  // The mock exports no planes: ANA-0001 in the result and in the call's diagnostics.
  const auto* fa = as_fa(first);
  REQUIRE(fa->diagnostics() != nullptr);
  CHECK(fa->diagnostics()->Get(0)->code()->str() == "ANA-0001");
  CHECK(has_diag(session, "ANA-0001"));
  // qp_hist computed by the host (A6): 256 bins summing to the cell count.
  REQUIRE(fa->qp_hist() != nullptr);
  CHECK(fa->qp_hist()->size() == 256);
  uint32_t sum = 0;
  for (const uint32_t b : *fa->qp_hist()) {
    sum += b;
  }
  CHECK(sum == fa->grid()->cells_w() * fa->grid()->cells_h());

  g_spy.clear_calls();
  std::vector<uint8_t> second;
  REQUIRE(session.frame(5, 1U, nullptr, second) == OVT_OK);
  CHECK(g_spy.pushes.empty());
  CHECK(second == first);
}

TEST_CASE("invalid requests", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  std::vector<ScriptFrame> frames(3);  // no RAP at all
  auto s = make_script(ovt::fb::Codec::H264, frames, {});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  CHECK(session.frame(-1, 0, nullptr, out) == OVT_E_INVALID_ARG);
  CHECK(session.frame(3, 0, nullptr, out) == OVT_E_INVALID_ARG);
  CHECK(session.frame(1, 0, nullptr, out) == OVT_E_UNSUPPORTED);
  CHECK(has_diag(session, "ANA-0005"));
  const std::vector<uint8_t> junk{1, 2, 3};
  CHECK_THROWS_AS(Session(*s->file, junk, plugin, {}), std::invalid_argument);
}

TEST_CASE("frames are deterministic across sessions", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = h264_script(60, 30);
  std::vector<uint8_t> a;
  std::vector<uint8_t> b;
  Session first(*s->file, s->index, plugin, {});
  Session second(*s->file, s->index, plugin, {});
  REQUIRE(first.frame(40, 0, nullptr, a) == OVT_OK);
  REQUIRE(second.frame(40, 0, nullptr, b) == OVT_OK);
  CHECK(a == b);
}

TEST_CASE("#1796: the Session delivers canonical bytes (V-032), with and without planes", "[analysis][session][fast]") {
  const auto s = h264_script(12, 6);
  const auto plugin = spy_plugin("planes", "mockplanes");
  ovt::model::PictureStore store{ovt::model::PictureStore::Limits{}};
  ovt::analysis::SessionOptions options;
  options.store = &store;
  Session session(*s->file, s->index, plugin, std::move(options));
  for (const uint32_t mask : {0U, 1U, 3U}) {  // none, Reconstruction, Reconstruction | Prediction
    for (const int t : {0, 5, 7}) {
      std::vector<uint8_t> out;
      out = ovt::test::analysis_frame(session, t, mask);
      const auto canonical = ovt::model::canonicalize(out, ovt::model::SchemaId::Model, "ovt.fb.FrameAnalysis");
      INFO("frame " << t << " mask " << mask << ": " << out.size() << " bytes, canonical " << canonical.size());
      CHECK(out == canonical);
    }
  }
}

namespace {

// `fa` copied through the rewrite with blocks[1].ext replaced by `ext`.
std::vector<uint8_t> with_canonical_ext(const std::vector<uint8_t>& fa, const std::vector<uint8_t>& ext) {
  using ovt::analysis::detail::copy_table_with;
  using ovt::analysis::detail::FieldOverrides;
  using ovt::analysis::detail::model_object;
  const auto* src = as_fa(fa);
  FieldOverrides block;
  block.offsets["ext"] = [&ext](flatbuffers::FlatBufferBuilder& b) { return b.CreateVector(ext).o; };
  FieldOverrides root;
  root.offsets["blocks"] = [src, &block](flatbuffers::FlatBufferBuilder& b) {
    std::vector<flatbuffers::Offset<flatbuffers::Table>> blocks;
    blocks.reserve(src->blocks()->size());
    for (flatbuffers::uoffset_t i = 0; i < src->blocks()->size(); ++i) {
      blocks.emplace_back(copy_table_with(b, model_object("ovt.fb.Block"),
                                          reinterpret_cast<const flatbuffers::Table*>(  // NOLINT(*-reinterpret-cast)
                                              src->blocks()->Get(i)),
                                          i == 1 ? block : FieldOverrides{}));
    }
    return b.CreateVector(blocks).o;
  };
  flatbuffers::FlatBufferBuilder fbb;
  const auto off = copy_table_with(fbb, model_object("ovt.fb.FrameAnalysis"),
                                   reinterpret_cast<const flatbuffers::Table*>(src),  // NOLINT(*-reinterpret-cast)
                                   root);
  ovt::fb::FinishFrameAnalysisBuffer(fbb, flatbuffers::Offset<ovt::fb::FrameAnalysis>(off));
  return {fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize()};
}

}  // namespace

TEST_CASE("#1796: a plugin's non-canonical ext buffer passes through and its struct padding is zeroed",
          "[analysis][session][fast]") {
  const auto s = h264_script(6, 6);
  const auto plugin = spy_plugin("noncanonical", "mocknoncanon");
  Session session(*s->file, s->index, plugin, {});
  for (const int t : {0, 3}) {
    std::vector<uint8_t> out;
    REQUIRE(session.frame(t, 0, nullptr, out) == OVT_OK);  // not analysis_frame(): the record fails V-032 by design
    const auto* fa = as_fa(out);
    // The plugin's content is delivered …
    REQUIRE(fa->blocks()->size() == 2);
    REQUIRE(fa->blocks()->Get(1)->ext_type()->str() == "AvcMb");
    const auto* mb = flatbuffers::GetRoot<ovt::fb::AvcMb>(fa->blocks()->Get(1)->ext()->Data());
    CHECK(mb->mb_addr() == static_cast<uint32_t>(t));
    CHECK((mb->QPY() == 26 + t % 10 && mb->slice_index() == 1 && mb->bit_position_end() == 4096));
    CHECK((mb->mvL0_x()->size() == 16 && mb->mvL0_x()->Get(0) == t - 8));
    CHECK(mb->mb_type_raw() == 255);
    REQUIRE((fa->diagnostics() != nullptr && fa->diagnostics()->size() == 1));
    const auto* span = fa->diagnostics()->Get(0)->span();
    CHECK((span->bit_offset() == 8 && span->bit_length() == 16));
    // … the struct padding is zeroed …
    std::array<uint8_t, sizeof(ovt::fb::BitSpan)> raw{};
    std::memcpy(raw.data(), span, raw.size());
    CHECK((raw[12] == 0 && raw[15] == 0));
    // … and the nested buffer passes through as the plugin wrote it (SPEC-ASSUMPTION(#1803): its canonical form is
    // the plugin's duty), so the record is not canonical, but only there: with the ext replaced by its canonical
    // form, the Session's bytes are exactly canonicalize()'s, and the validator names the plugin's buffer.
    const auto* ext = fa->blocks()->Get(1)->ext();
    const std::vector<uint8_t> ext_bytes(ext->begin(), ext->end());
    const auto canonical_ext = ovt::model::canonicalize(ext_bytes, ovt::model::SchemaId::Model, "ovt.fb.AvcMb");
    CHECK(ext_bytes != canonical_ext);
    CHECK(ovt::model::structural_diff(ext_bytes, canonical_ext, ovt::model::SchemaId::Model, "ovt.fb.AvcMb").empty());
    const auto canonical = ovt::model::canonicalize(out, ovt::model::SchemaId::Model, "ovt.fb.FrameAnalysis");
    CHECK(out != canonical);
    CHECK(with_canonical_ext(out, canonical_ext) == canonical);
    // (The mock's synthetic grid and tree break other rules; only V-032 is of interest here.)
    std::vector<std::string> v032_paths;
    for (const auto& v : ovt::model::validate_frame_analysis(out, ovt::fb::Codec::H264)) {
      if (v.rule == "V-032") {
        v032_paths.push_back(v.path);
      }
    }
    CHECK(v032_paths == std::vector<std::string>{"blocks[1].ext"});
  }
}

TEST_CASE("#1796: the rewrite zeroes the padding of structs in a struct vector", "[analysis][session][fast]") {
  using ovt::analysis::detail::copy_table_with;
  using ovt::analysis::detail::model_object;
  ovt::fb::FrameTypeStat stat(ovt::fb::FrameType::I, 3, 100);
  std::array<uint8_t, sizeof(ovt::fb::FrameTypeStat)> dirty{};
  std::memcpy(dirty.data(), &stat, dirty.size());
  dirty[1] = 0xBE;  // the three padding bytes after `type`
  dirty[3] = 0xEF;
  std::memcpy(&stat, dirty.data(), dirty.size());
  flatbuffers::FlatBufferBuilder src;
  src.Finish(ovt::fb::CreateIndexSummary(src, 3, 4, 1, 0, 2, src.CreateVectorOfStructs(&stat, 1)));
  const std::vector<uint8_t> in(src.GetBufferPointer(), src.GetBufferPointer() + src.GetSize());

  flatbuffers::FlatBufferBuilder fbb;
  const auto off = copy_table_with(fbb, model_object("ovt.fb.IndexSummary"),
                                   reinterpret_cast<const flatbuffers::Table*>(  // NOLINT(*-reinterpret-cast)
                                       flatbuffers::GetRoot<ovt::fb::IndexSummary>(in.data())),
                                   {});
  fbb.Finish(flatbuffers::Offset<ovt::fb::IndexSummary>(off));
  const std::vector<uint8_t> out(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
  const auto* copied = flatbuffers::GetRoot<ovt::fb::IndexSummary>(out.data())->stats()->Get(0);
  CHECK((copied->type() == ovt::fb::FrameType::I && copied->count() == 3 && copied->avg_bytes() == 100));
  std::memcpy(dirty.data(), copied, dirty.size());
  CHECK((dirty[1] == 0 && dirty[2] == 0 && dirty[3] == 0));
  CHECK(out == ovt::model::canonicalize(in, ovt::model::SchemaId::Model, "ovt.fb.IndexSummary"));
}

TEST_CASE("FrameAnalysis rewrite copies every field and applies overrides", "[analysis][session][fast]") {
  using ovt::analysis::detail::copy_table_with;
  using ovt::analysis::detail::FieldOverrides;
  using ovt::analysis::detail::model_object;
  // A FrameAnalysis with nested tables, structs, strings and vectors of every kind the schema uses.
  flatbuffers::FlatBufferBuilder src;
  const ovt::fb::Rect rect(4, 8, 16, 16);
  const ovt::fb::FrameId id(7, 3);
  const ovt::fb::FrameId ref_frame(0, 0);
  const auto block = ovt::fb::CreateBlock(src, 1, -1, 0, ovt::fb::BlockKind::CU, &rect, 2, 3);
  const auto mv = ovt::fb::CreateMotionVector(src, 1, 0, 1, &rect, -32, 48);
  const auto ref = ovt::fb::CreateRefSlot(src, 1, &ref_frame, src.CreateString("LAST"), false, 9, 2);
  const auto plane =
      ovt::fb::CreatePlaneRef(src, ovt::fb::PlaneStage::Prediction, 1, 8, 8, 64, 8, 1, false, src.CreateString("blob"));
  const std::vector<uint32_t> units{4, 5};
  const auto info =
      ovt::fb::CreateFrameInfo(src, &id, ovt::fb::FrameType::B, true, -1, ovt::fb::PictureStructure::Frame, 0, 0, false,
                               12, 0, 0, 0, 0, 0, src.CreateVector(units));
  const std::vector<std::string> names{"a", "b"};
  const auto fa_off =
      ovt::fb::CreateFrameAnalysis(src, 1, src.CreateString("mock"), src.CreateString("1.0.0"), info, 0,
                                   src.CreateVector(std::vector<flatbuffers::Offset<ovt::fb::Block>>{block}),
                                   src.CreateVector(std::vector<flatbuffers::Offset<ovt::fb::MotionVector>>{mv}),
                                   src.CreateVector(std::vector<flatbuffers::Offset<ovt::fb::RefSlot>>{ref}), 0, 0, 0,
                                   src.CreateVector(std::vector<flatbuffers::Offset<ovt::fb::PlaneRef>>{plane}), 0,
                                   src.CreateVectorOfStrings(names));
  ovt::fb::FinishFrameAnalysisBuffer(src, fa_off);
  const auto* fa = ovt::fb::GetFrameAnalysis(src.GetBufferPointer());

  flatbuffers::FlatBufferBuilder fbb;
  FieldOverrides slot;
  slot.set_struct("frame", ovt::fb::FrameId(5, 2));
  FieldOverrides root;
  root.offsets["refs"] = [fa, &slot](flatbuffers::FlatBufferBuilder& b) {
    return b
        .CreateVector(std::vector<flatbuffers::Offset<flatbuffers::Table>>{copy_table_with(
            b, model_object("ovt.fb.RefSlot"),
            reinterpret_cast<const flatbuffers::Table*>(fa->refs()->Get(0)),  // NOLINT(*-reinterpret-cast)
            slot)})
        .o;
  };
  root.scalars["schema_version"] = 1;
  const auto off = copy_table_with(fbb, model_object("ovt.fb.FrameAnalysis"),
                                   reinterpret_cast<const flatbuffers::Table*>(fa),  // NOLINT(*-reinterpret-cast)
                                   root);
  ovt::fb::FinishFrameAnalysisBuffer(fbb, flatbuffers::Offset<ovt::fb::FrameAnalysis>(off));
  const std::span<const uint8_t> built(fbb.GetBufferPointer(), fbb.GetSize());
  const std::vector<uint8_t> out(built.begin(), built.end());
  const auto* copy = as_fa(out);
  CHECK(copy->plugin_id()->str() == "mock");
  CHECK((copy->frame()->id()->decode_index() == 7 && copy->frame()->type() == ovt::fb::FrameType::B));
  CHECK((copy->frame()->poc() == 12 && copy->frame()->units()->size() == 2));
  CHECK((copy->blocks()->Get(0)->rect()->w() == 16 && copy->blocks()->Get(0)->partition_type() == 3));
  CHECK((copy->mvs()->Get(0)->mv_x() == -32 && copy->mvs()->Get(0)->mv_y() == 48));
  CHECK((copy->planes()->Get(0)->blob_id()->str() == "blob" && copy->planes()->Get(0)->stride_bytes() == 64));
  CHECK(copy->symbol_names()->Get(1)->str() == "b");
  const auto* r = copy->refs()->Get(0);
  CHECK((r->name()->str() == "LAST" && r->slot() == 2 && r->usage_cells() == 9));
  CHECK((r->frame()->decode_index() == 5 && r->frame()->display_index() == 2));
}

// ---- WI-2.151b: the plane path and the A6 RefSlot fill -------------------------------------------------------------

namespace {

constexpr const char* kHashHex = "5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a";

// The mock's sample at (x, y) of plane `plane`, stage `stage` of frame `d` (mock_plugin.cpp).
uint8_t mock_sample(int d, unsigned stage, unsigned plane, uint32_t x, uint32_t y) {
  return static_cast<uint8_t>((x + 2 * y + static_cast<uint32_t>(d) + 7 * stage + 13 * plane) & 0xFFU);
}

}  // namespace

TEST_CASE("plane path: the target's planes are copied into the store under §6.6.2 ids", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("planes", "mockplanes");
  auto s = h264_script(60, 30);
  ovt::model::PictureStore store(ovt::model::PictureStore::Limits{});
  ovt::analysis::SessionOptions options;
  options.store = &store;
  Session session(*s->file, s->index, plugin, std::move(options));
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 5, 0x3U);
  const auto* fa = as_fa(out);
  REQUIRE(fa->planes() != nullptr);
  REQUIRE(fa->planes()->size() == 6);  // recon and pred × Y, U, V
  CHECK(fa->planes()->Get(0)->blob_id()->str() == std::string(kHashHex) + "/5/recon/y");
  CHECK(fa->planes()->Get(4)->blob_id()->str() == std::string(kHashHex) + "/5/pred/u");
  CHECK(!has_diag(session, "ANA-0001"));
  CHECK(store.stats().plane_frames == 1);
  CHECK(store.stats().plane_blobs == 6);
  for (const auto* p : *fa->planes()) {
    const auto blob = session.plane(p->blob_id()->string_view());
    REQUIRE(blob != nullptr);
    const ovt::model::PlaneView& v = blob->view();
    CHECK((v.width == p->width() && v.height == p->height() && v.stage == static_cast<uint8_t>(p->stage())));
    CHECK(v.stride_bytes % ovt::model::kPlaneAlignment == 0);  // copied into aligned rows, not the plugin's stride
    CHECK(v.stride_bytes != p->stride_bytes());
    for (uint32_t y = 0; y < v.height; ++y) {
      for (uint32_t x = 0; x < v.width; ++x) {
        const uint8_t sample = v.data[y * v.stride_bytes + x];  // NOLINT(*-pro-bounds-pointer-arithmetic)
        REQUIRE(sample == mock_sample(5, v.stage, v.plane, x, y));
      }
    }
  }
  // Intermediate frames carry no planes (mask 0 for d < T) and the plugin-local id of frame 5 is not a store key.
  CHECK(session.plane("5/recon/y") == nullptr);
  CHECK(session.plane(std::string(kHashHex) + "/4/recon/y") == nullptr);
}

TEST_CASE("plane path: without a store the ids are still rewritten and no plane is kept", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("planes", "mockplanes");
  auto s = h264_script(60, 30);
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 2, 1U);
  const auto* fa = as_fa(out);
  REQUIRE(fa->planes()->size() == 3);
  CHECK(fa->planes()->Get(2)->blob_id()->str() == std::string(kHashHex) + "/2/recon/v");
  CHECK(session.plane(fa->planes()->Get(2)->blob_id()->string_view()) == nullptr);
}

TEST_CASE("plane path: a blob id outside the plugin-local form is ANA-0009 / OVT_E_PLUGIN",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("bad_blob", "mockbadblob");
  auto s = h264_script(60, 30);
  ovt::model::PictureStore store(ovt::model::PictureStore::Limits{});
  ovt::analysis::SessionOptions options;
  options.store = &store;
  Session session(*s->file, s->index, plugin, std::move(options));
  std::vector<uint8_t> out;
  REQUIRE(session.frame(2, 1U, nullptr, out) == OVT_E_PLUGIN);
  CHECK(has_diag(session, "ANA-0009"));
  CHECK(!session.has_decoder());
  CHECK(store.stats().plane_blobs == 0);
  out = ovt::test::analysis_frame(session, 2, 0);  // no planes requested: nothing to reject
}

TEST_CASE("A6: H.264 RefSlot.frame is filled from RefPicList0/1 of the index", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("planes", "mockplanes");
  std::vector<ScriptFrame> frames(6);
  frames[0].rap = true;
  frames[0].vcl_type = 5;
  frames[4].l0 = {3, 1};
  frames[4].l1 = {2};
  auto s = make_script(ovt::fb::Codec::H264, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 4, 0);
  const auto* refs = as_fa(out)->refs();
  REQUIRE((refs != nullptr && refs->size() == 4));
  CHECK((refs->Get(0)->name()->str() == "L0[0]" && refs->Get(0)->frame()->decode_index() == 3));
  CHECK((refs->Get(1)->name()->str() == "L0[1]" && refs->Get(1)->frame()->decode_index() == 1));
  CHECK((refs->Get(2)->name()->str() == "L1[0]" && refs->Get(2)->frame()->decode_index() == 2));
  CHECK(refs->Get(2)->frame()->display_index() == 2);
  CHECK(refs->Get(3)->frame()->decode_index() == -1);  // "S1:L0[0]": a later slice's list is not resolved
  // A frame without ref_state keeps the plugin's -1.
  out = ovt::test::analysis_frame(session, 5, 0);
  CHECK(as_fa(out)->refs()->Get(0)->frame()->decode_index() == -1);
}

TEST_CASE("A6: a reference the stream never contained leaves the slot unresolved (#1599)",
          "[analysis][session][fast]") {
  // The index writes decode_index -1 (H.265) or the list byte -1 (H.264) for a missing reference; the host must
  // not substitute another frame for it.
  const auto codec = GENERATE(ovt::fb::Codec::H264, ovt::fb::Codec::H265);
  const auto plugin = spy_plugin(codec == ovt::fb::Codec::H264 ? "planes" : "hevc_planes",
                                 codec == ovt::fb::Codec::H264 ? "mockplanes" : "mockhevcp");
  std::vector<ScriptFrame> frames(4);
  frames[0].rap = true;
  frames[0].vcl_type = codec == ovt::fb::Codec::H264 ? 5 : 19;
  frames[3].l0 = {-1, 2};
  frames[3].l1 = {1};
  auto s = make_script(codec, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  REQUIRE(session.frame(3, 0, nullptr, out) == OVT_OK);
  const auto* refs = as_fa(out)->refs();
  REQUIRE((refs != nullptr && refs->size() >= 3));
  CHECK((refs->Get(0)->name()->str() == "L0[0]" && refs->Get(0)->frame()->decode_index() == -1));
  CHECK((refs->Get(1)->name()->str() == "L0[1]" && refs->Get(1)->frame()->decode_index() == 2));
  CHECK((refs->Get(2)->name()->str() == "L1[0]" && refs->Get(2)->frame()->decode_index() == 1));
}

// #1925: a record cached while the index had no ref_state keeps (-1, -1) in its L0[i] / L1[i] slots; an A1 hit
// against an index that has the lists resolves them, idempotently, so the hit equals a fresh decode.
TEST_CASE("A1 (#1925): a cached record with unresolved reference slots is resolved on a hit",
          "[analysis][session][fast]") {
  const auto codec = GENERATE(ovt::fb::Codec::H264, ovt::fb::Codec::H265);
  const auto plugin = spy_plugin(codec == ovt::fb::Codec::H264 ? "planes" : "hevc_planes",
                                 codec == ovt::fb::Codec::H264 ? "mockplanes" : "mockhevcp");
  using ParamSets = std::vector<std::pair<uint8_t, std::vector<uint8_t>>>;
  const ParamSets sets = codec == ovt::fb::Codec::H264
                             ? ParamSets{{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}}
                             : ParamSets{{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}};
  std::vector<ScriptFrame> frames(4);
  frames[0].rap = true;
  frames[0].vcl_type = codec == ovt::fb::Codec::H264 ? 5 : 19;
  auto deliver = [&](const std::vector<ScriptFrame>& f, ovt::analysis::SessionCache* cache) {
    auto s = make_script(codec, f, sets);
    ovt::analysis::SessionOptions options;
    options.cache = cache;
    Session session(*s->file, s->index, plugin, std::move(options));
    std::vector<uint8_t> out;
    REQUIRE(session.frame(3, 0, nullptr, out) == OVT_OK);
    return out;
  };
  FakeCache cache;
  const std::vector<uint8_t> before = deliver(frames, &cache);  // an index without lists: slots stay (-1, -1)
  REQUIRE_FALSE(cache.entries.empty());
  REQUIRE(as_fa(before)->refs()->Get(0)->frame()->decode_index() == -1);
  frames[3].l0 = {2};
  frames[3].l1 = {0, 2};
  const std::vector<uint8_t> hit = deliver(frames, &cache);  // the same record, served against the rebuilt index
  const std::vector<uint8_t> fresh = deliver(frames, nullptr);
  const auto* refs = as_fa(hit)->refs();
  CHECK(refs->Get(0)->frame()->decode_index() == 2);
  CHECK(refs->Get(0)->frame()->display_index() >= 0);
  CHECK(refs->Get(2)->frame()->decode_index() == 0);
  CHECK(hit == fresh);
  const std::vector<uint8_t> again = deliver(frames, &cache);  // a hit on an already-resolved record: unchanged
  CHECK(again == hit);
}

TEST_CASE("A6: H.265 RefSlot.frame is filled from the HevcRps lists", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("hevc_planes", "mockhevcp");
  std::vector<ScriptFrame> frames(4);
  frames[0].rap = true;
  frames[0].vcl_type = 19;  // IDR_W_RADL
  frames[3].l0 = {2};
  frames[3].l1 = {0, 2};
  auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  out = ovt::test::analysis_frame(session, 3, 0);
  const auto* refs = as_fa(out)->refs();
  CHECK(refs->Get(0)->frame()->decode_index() == 2);
  CHECK(refs->Get(1)->frame()->decode_index() == -1);  // L0[1] beyond the list
  CHECK(refs->Get(2)->frame()->decode_index() == 0);
}

TEST_CASE("A6: a plugin-resolved RefSlot.frame gets its display_index from the index (#1599)",
          "[analysis][session][fast]") {
  // The hm plugin fills RefSlot.frame = (decode_index, -1) and leaves the display index to the host; the host used
  // to touch only slots without a decode index, so hm's slots kept -1 and verify mode saw every inter cell's ref0
  // differ from de265's host-resolved (decode, display) pair.
  const auto plugin = spy_plugin("hevc_planes", "mockhevcp");
  std::vector<ScriptFrame> frames(4);
  frames[0].rap = true;
  frames[0].vcl_type = 19;
  auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
  REQUIRE(::setenv("OVT_MOCK_REF_DECODE", "mockhevcp:2,-1,0,1", 1) == 0);  // NOLINT(concurrency-mt-unsafe)
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  const ovt_status st = session.frame(3, 0, nullptr, out);
  REQUIRE(::unsetenv("OVT_MOCK_REF_DECODE") == 0);  // NOLINT(concurrency-mt-unsafe)
  REQUIRE(st == OVT_OK);
  const auto* refs = as_fa(out)->refs();
  REQUIRE((refs != nullptr && refs->size() == 4));
  const auto* index = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data());
  const auto display_of = [index](int d) {
    return index->frames()->Get(static_cast<uint32_t>(d))->id()->display_index();
  };
  CHECK((refs->Get(0)->frame()->decode_index() == 2 && refs->Get(0)->frame()->display_index() == display_of(2)));
  CHECK((refs->Get(1)->frame()->decode_index() == -1 && refs->Get(1)->frame()->display_index() == -1));
  CHECK((refs->Get(2)->frame()->decode_index() == 0 && refs->Get(2)->frame()->display_index() == display_of(0)));
  // A later slice's slot is completed too: the plugin resolved it, only the display index was missing.
  CHECK((refs->Get(3)->frame()->decode_index() == 1 && refs->Get(3)->frame()->display_index() == display_of(1)));
  CHECK(refs->Get(0)->frame()->display_index() >= 0);
}

TEST_CASE("A6: AV1 RefSlot.frame comes from the previous frame's dpb_after[slot]", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("av1_planes", "mockav1p");
  std::vector<ScriptFrame> frames(4);
  for (auto& f : frames) {
    f.vcl_type = 6;
  }
  frames[0].rap = true;
  auto s = make_script(ovt::fb::Codec::AV1, frames, {{1, {0x08, 0x00, 0x00}}});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  REQUIRE(session.frame(3, 0, nullptr, out) == OVT_OK);  // the AV1 mock record does not meet the AV1 rules (V-027)
  const auto* refs = as_fa(out)->refs();
  REQUIRE((refs != nullptr && refs->size() == 8));
  // The script's dpb_after of frame 2 is {0, 0, 0, 0, 0, 0, 0, 2}: slots 0..6 hold frame 0, slot 7 frame 2.
  CHECK(refs->Get(0)->frame()->decode_index() == -1);  // INTRA placeholder
  CHECK((refs->Get(1)->slot() == 0 && refs->Get(1)->frame()->decode_index() == 0));
  CHECK((refs->Get(7)->slot() == 7 && refs->Get(7)->frame()->decode_index() == 2));
  CHECK(refs->Get(7)->frame()->display_index() == 2);
  // Frame 0 has no earlier frame: nothing to fill.
  REQUIRE(session.frame(0, 0, nullptr, out) == OVT_OK);  // the AV1 mock record does not meet the AV1 rules (V-027)
  CHECK(as_fa(out)->refs()->Get(1)->frame()->decode_index() == -1);
}

// ---- #1815, reviewer D's second look: the carry holds its planes, serves the next request only, keeps A2 --------

namespace {

ovt::model::PlaneView test_plane(const std::vector<uint8_t>& bytes, uint32_t w, uint32_t h) {
  ovt::model::PlaneView v;
  v.data = bytes.data();
  v.width = w;
  v.height = h;
  v.stride_bytes = w;
  v.bit_depth = 8;
  v.sample_bytes = 1;
  v.format = ovt::model::SampleFormat::U8;
  return v;
}

}  // namespace

// B1: T+1's planes stay in the carry, not in the plane LRU, so nothing put in between can evict them, and T+1 does
// not take T's slot (on Android the LRU holds 2 frames).
TEST_CASE("#1815: the kept second field's planes survive a full plane LRU", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("planes", "mockplanes");
  auto s = make_script(ovt::fb::Codec::H264, paff_frames(), {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  ovt::model::PictureStore::Limits limits;
  limits.plane_frames = 1;
  ovt::model::PictureStore store(limits);
  ovt::analysis::SessionOptions options;
  options.store = &store;
  Session session(*s->file, s->index, plugin, std::move(options));
  g_spy.held = {0, 2};
  std::vector<uint8_t> out;
  REQUIRE(session.frame(0, 1U, nullptr, out) == OVT_OK);
  CHECK(hints() == std::vector<int32_t>{0, 1});
  CHECK(store.stats().plane_frames == 1);  // frame 0 only: frame 1's planes are not in the store yet
  CHECK(session.plane(std::string(kHashHex) + "/0/recon/y") != nullptr);
  CHECK(session.plane(std::string(kHashHex) + "/1/recon/y") == nullptr);
  // Another frame's plane fills the one-frame LRU and evicts frame 0.
  const std::vector<uint8_t> bytes(16, 0x80);
  store.put(std::string(kHashHex) + "/4/recon/y", test_plane(bytes, 4, 4));
  CHECK(session.plane(std::string(kHashHex) + "/0/recon/y") == nullptr);
  g_spy.clear_calls();
  REQUIRE(session.frame(1, 1U, nullptr, out) == OVT_OK);
  CHECK(g_spy.creates == 0);  // from the carry
  CHECK(g_spy.pushes.empty());
  const auto* fa = as_fa(out);
  CHECK(fa->frame()->id()->decode_index() == 1);
  REQUIRE(fa->planes() != nullptr);
  REQUIRE(fa->planes()->size() == 3);
  for (const auto* p : *fa->planes()) {
    const auto blob = session.plane(p->blob_id()->string_view());
    REQUIRE(blob != nullptr);
    const ovt::model::PlaneView& v = blob->view();
    CHECK(v.data[0] == mock_sample(1, v.stage, v.plane, 0, 0));
  }
  g_spy.held.clear();
}

// S2: "decode from the previous RAP" is never answered from the carry; A2 runs and reports ANA-0005 here.
TEST_CASE("#1815: a from_previous_rap request does not take the kept record", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = make_script(ovt::fb::Codec::H264, paff_frames(), {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  g_spy.held = {0, 2};
  std::vector<uint8_t> out;
  REQUIRE(session.frame(0, 0, nullptr, out) == OVT_OK);
  CHECK(session.frame(1, 0, nullptr, out, {.from_previous_rap = true}) == OVT_E_UNSUPPORTED);
  CHECK(has_diag(session, "ANA-0005"));
  g_spy.held.clear();
}

// #1832 replaces D's N1 (the carry serves only the request right after): the queue keeps an entry until it is taken,
// evicted or replaced by the next decoder run, also across a cache hit that leaves the decoder where it was.
TEST_CASE("#1832: a kept record survives a cache hit and serves the request for it", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto s = make_script(ovt::fb::Codec::H264, paff_frames(), {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  FakeCache cache;
  ovt::analysis::SessionOptions options;
  options.cache = &cache;
  Session session(*s->file, s->index, plugin, std::move(options));
  g_spy.held = {0, 2};
  std::vector<uint8_t> out;
  REQUIRE(session.frame(0, 0, nullptr, out) == OVT_OK);
  REQUIRE(session.frame(0, 0, nullptr, out) == OVT_OK);  // a cache hit
  CHECK(session.has_decoder());
  g_spy.clear_calls();
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 1);
  CHECK(g_spy.creates == 0);  // served from the queue
  CHECK(hints().empty());
  g_spy.held.clear();
}

// #1823: the host, not the plugin, knows which unit carries a slice. The mock emits one Slice per VCL unit it was
// pushed with unit_index 0 and no file_span; A6 maps the k-th slice to the frame's k-th VCL unit.
TEST_CASE("A6 (#1823): partitions take unit_index and file_span from the frame's VCL units",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("partitions", "mockparts");
  std::vector<ScriptFrame> frames(3);
  frames[0].rap = true;
  frames[0].vcl_type = 5;
  frames[1].more_units = {{1, {0x01}}};  // two slices; a field pair (#1820) looks the same: two VCL units in order
  frames[2].more_units = {{6, {0x06}}};  // an SEI among the frame's units carries no slice
  auto s = make_script(ovt::fb::Codec::H264, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  const auto* idx = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data());
  for (int t = 0; t < 3; ++t) {
    INFO("frame " << t);
    const auto out = ovt::test::analysis_frame(session, t, 0);  // V-017 holds on the delivered record
    const auto* fa = as_fa(out);
    const auto* f = idx->frames()->Get(static_cast<uint32_t>(t));
    REQUIRE(fa->partitions() != nullptr);
    REQUIRE(fa->partitions()->size() == (t == 1 ? 2U : 1U));
    for (uint32_t k = 0; k < fa->partitions()->size(); ++k) {
      const auto* p = fa->partitions()->Get(k);
      const uint32_t u = f->units()->Get(k);  // the SPS and PPS belong to no frame; the SEI comes after the slice
      CHECK(p->unit_index() == u);
      REQUIRE(p->file_span() != nullptr);
      CHECK(p->file_span()->offset() == idx->units()->Get(u)->file_span()->offset());
      CHECK(p->file_span()->length() == idx->units()->Get(u)->file_span()->length());
    }
  }
  CHECK_FALSE(has_diag(session, "ANA-0014"));
  // Delivered twice, the same bytes (§0.7.5): the fill is deterministic and leaves no dead bytes.
  CHECK(ovt::test::analysis_frame(session, 1, 0) == ovt::test::analysis_frame(session, 1, 0));
}

TEST_CASE("A6 (#1823): a slice count that differs from the frame's VCL units fills nothing and warns",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("partitions", "mockparts");
  std::vector<ScriptFrame> frames(2);
  frames[0].rap = true;
  frames[0].vcl_type = 5;
  frames[1].more_units = {{9, {0x01}}};  // the index says AUD, the bytes look like a slice: the plugin sees two
  auto s = make_script(ovt::fb::Codec::H264, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  std::vector<uint8_t> out;
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);
  const auto* fa = as_fa(out);
  REQUIRE(fa->partitions() != nullptr);
  REQUIRE(fa->partitions()->size() == 2);
  for (const auto* p : *fa->partitions()) {
    CHECK(p->unit_index() == 0);  // not mapped to a unit it might not be
    CHECK(p->file_span() == nullptr);
  }
  REQUIRE(has_diag(session, "ANA-0014"));
  const auto& d = *std::find_if(session.diagnostics().begin(), session.diagnostics().end(),
                                [](const auto& x) { return x.code == "ANA-0014"; });
  CHECK(d.severity == ovt::fb::Severity::Warning);
  CHECK(d.message ==
        "frame 1 has 2 slice partitions but 1 VCL units (a lost, repeated or redundant unit, or merged slices); "
        "partition units left unfilled");
  // The record carries it too (like ANA-0001), so `ovt analyze -f json` shows it and a cache hit reads the same.
  REQUIRE(fa->diagnostics() != nullptr);
  REQUIRE(fa->diagnostics()->size() == 1);
  CHECK(fa->diagnostics()->Get(0)->code()->str() == "ANA-0014");
  CHECK(fa->diagnostics()->Get(0)->severity() == ovt::fb::Severity::Warning);
  CHECK(fa->diagnostics()->Get(0)->message()->str() == d.message);
  // The validator then says what is unset, instead of a wrong unit passing V-017.
  std::set<std::string> unset;
  for (const auto& v : ovt::model::validate_frame_analysis(out, ovt::fb::Codec::H264)) {
    if (v.rule == "V-017") {
      unset.insert(v.path);
    }
  }
  CHECK(unset == std::set<std::string>{"partitions[0].unit_index", "partitions[1].unit_index"});
}

TEST_CASE("A6 (#1823): H.264 data partitions B and C belong to partition A's slice", "[analysis][session][fast]") {
  const auto plugin = spy_plugin("partitions", "mockparts");
  std::vector<ScriptFrame> frames(2);
  frames[0].rap = true;
  frames[0].vcl_type = 5;
  frames[1].vcl_type = 2;  // slice data partition A (Extended profile) ...
  frames[1].first_byte = 0x02;
  frames[1].more_units = {{3, {0x03}}, {4, {0x04}}, {2, {0x02}}, {3, {0x03}}};  // ... B, C; then a second slice A, B
  auto s = make_script(ovt::fb::Codec::H264, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  Session session(*s->file, s->index, plugin, {});
  const auto out = ovt::test::analysis_frame(session, 1, 0);
  const auto* fa = as_fa(out);
  const auto* f = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data())->frames()->Get(1);
  REQUIRE(fa->partitions() != nullptr);
  REQUIRE(fa->partitions()->size() == 2);
  CHECK(fa->partitions()->Get(0)->unit_index() == f->units()->Get(0));  // partition A of slice 0
  CHECK(fa->partitions()->Get(1)->unit_index() == f->units()->Get(3));  // partition A of slice 1
  CHECK_FALSE(has_diag(session, "ANA-0014"));
}

TEST_CASE("A6 (#1823): an H.265 slice of a higher layer is not a carrier of the base-layer frame",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("hevc_partitions", "mockhevcparts");
  std::vector<ScriptFrame> frames(2);
  frames[0].rap = true;
  frames[0].vcl_type = 19;  // IDR_W_RADL
  frames[0].first_byte = 0x26;
  frames[0].after_first_byte = {0x01};  // nuh_layer_id 0, TemporalId 0
  frames[1].first_byte = 0x02;          // TRAIL_R
  frames[1].after_first_byte = {0x01};
  // The same picture in layer 1 (SHVC): a VCL unit the base-layer plugin drops; Unit.layer_id says so.
  frames[1].more_units = {{1, {0x02, 0x09}, 1}};
  auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
  Session session(*s->file, s->index, plugin, {});
  const auto out = ovt::test::analysis_frame(session, 1, 0);
  const auto* fa = as_fa(out);
  const auto* f = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data())->frames()->Get(1);
  REQUIRE(fa->partitions() != nullptr);
  REQUIRE(fa->partitions()->size() == 1);
  CHECK(fa->partitions()->Get(0)->unit_index() == f->units()->Get(0));
  CHECK_FALSE(has_diag(session, "ANA-0014"));
}

TEST_CASE("A6 (#1823): an H.265 dependent slice segment is a carrier of its own, under its slice",
          "[analysis][session][fast]") {
  // The de265 plugin writes one partition per slice segment: the independent segment as the Slice, a dependent one
  // as a SliceSegment whose parent is that Slice; each is a VCL NAL unit, so both are mapped in order.
  const auto plugin = spy_plugin("hevc_partitions", "mockhevcparts");
  std::vector<ScriptFrame> frames(2);
  frames[0].rap = true;
  frames[0].vcl_type = 19;  // IDR_W_RADL
  frames[0].first_byte = 0x26;
  frames[0].after_first_byte = {0x01};
  frames[1].first_byte = 0x02;  // TRAIL_R, the slice's independent segment ...
  frames[1].after_first_byte = {0x01};
  frames[1].more_units = {{1, {0x02, 0x01, 0x80}, 0}};  // ... and its dependent segment (mock convention: 0x80)
  auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
  Session session(*s->file, s->index, plugin, {});
  const auto out = ovt::test::analysis_frame(session, 1, 0);
  const auto* fa = as_fa(out);
  const auto* f = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data())->frames()->Get(1);
  REQUIRE(f->units()->size() == 2);
  REQUIRE(fa->partitions() != nullptr);
  REQUIRE(fa->partitions()->size() == 2);
  CHECK(fa->partitions()->Get(0)->kind() == ovt::fb::PartitionKind::Slice);
  CHECK(fa->partitions()->Get(0)->parent() == -1);
  CHECK(fa->partitions()->Get(0)->unit_index() == f->units()->Get(0));
  CHECK(fa->partitions()->Get(1)->kind() == ovt::fb::PartitionKind::SliceSegment);
  CHECK(fa->partitions()->Get(1)->parent() == 0);
  CHECK(fa->partitions()->Get(1)->unit_index() == f->units()->Get(1));
  CHECK_FALSE(has_diag(session, "ANA-0014"));
}

TEST_CASE("A6 (#1827): a parentless H.265 tile takes the unit of the slice segment that holds it whole",
          "[analysis][session][fast]") {
  // de265 writes tiles without a parent beside the slice segments. Carrier partitions and tiles are both contiguous
  // block ranges (decode order / tile order), so running block counts say which segment holds a tile.
  const auto plugin = spy_plugin("hevc_partitions", "mockhevcparts");
  std::vector<ScriptFrame> frames(2);
  frames[0].rap = true;
  frames[0].vcl_type = 19;
  frames[0].first_byte = 0x26;
  frames[0].after_first_byte = {0x01};
  frames[1].first_byte = 0x02;
  frames[1].after_first_byte = {0x01, 0x40};  // mock convention: tiled picture, slice 0 of two blocks, two tiles of two
  SECTION("one slice segment per tile: every tile is placed") {
    frames[1].more_units = {{1, {0x02, 0x01}, 0}};
    auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
    Session session(*s->file, s->index, plugin, {});
    const auto out = ovt::test::analysis_frame(session, 1, 0);  // validates: V-017 is clean
    const auto* fa = as_fa(out);
    const auto* f = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data())->frames()->Get(1);
    REQUIRE(f->units()->size() == 2);
    REQUIRE(fa->partitions()->size() == 4);
    CHECK(fa->partitions()->Get(2)->kind() == ovt::fb::PartitionKind::Tile);
    CHECK(fa->partitions()->Get(2)->unit_index() == f->units()->Get(0));  // slice 0 holds blocks 0-1 = tile 0
    CHECK(fa->partitions()->Get(2)->file_span() == nullptr);              // a tile's bytes inside its unit: unknown
    CHECK(fa->partitions()->Get(3)->unit_index() == f->units()->Get(1));  // slice 1 holds block 2 = tile 1
    CHECK_FALSE(has_diag(session, "ANA-0014"));
  }
  SECTION("a tile of two slice segments takes the segment that holds its first block") {
    frames[1].more_units = {{1, {0x02, 0x01}, 0}, {1, {0x02, 0x01}, 0}};
    auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
    Session session(*s->file, s->index, plugin, {});
    const auto out = ovt::test::analysis_frame(session, 1, 0);  // validates: V-017 is clean
    const auto* fa = as_fa(out);
    const auto* f = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data())->frames()->Get(1);
    REQUIRE(f->units()->size() == 3);
    REQUIRE(fa->partitions()->size() == 5);
    for (uint32_t k = 0; k < 3; ++k) {
      CHECK(fa->partitions()->Get(k)->unit_index() == f->units()->Get(k));
    }
    CHECK(fa->partitions()->Get(3)->unit_index() == f->units()->Get(0));  // tile 0 = slice 0
    CHECK(fa->partitions()->Get(4)->unit_index() == f->units()->Get(1));  // tile 1 = slices 1 and 2: the first
    CHECK(fa->partitions()->Get(4)->file_span() == nullptr);
    CHECK_FALSE(has_diag(session, "ANA-0014"));
    CHECK(fa->diagnostics() == nullptr);
  }
  SECTION("tiles whose block counts disagree with the slices' are an inconsistent record: nothing filled") {
    frames[1].after_first_byte = {0x01, 0x60};  // mock convention: the tiles claim one block more
    frames[1].more_units = {{1, {0x02, 0x01}, 0}};
    auto s = make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
    Session session(*s->file, s->index, plugin, {});
    std::vector<uint8_t> out;
    REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);  // the unset partitions fail V-017 by design
    const auto* fa = as_fa(out);
    REQUIRE(fa->partitions()->size() == 4);
    for (const auto* p : *fa->partitions()) {
      CHECK(p->unit_index() == 0);
    }
    REQUIRE(has_diag(session, "ANA-0014"));
    REQUIRE(fa->diagnostics() != nullptr);
    REQUIRE(fa->diagnostics()->size() == 1);
    CHECK(fa->diagnostics()->Get(0)->code()->str() == "ANA-0014");
    CHECK(fa->diagnostics()->Get(0)->message()->str() ==
          "frame 1 has 2 tile partitions covering 4 blocks but its 2 carrier partitions cover 3; partition units "
          "left unfilled");
  }
}

TEST_CASE("A6 (#1823): AV1 tiles without a tile group take the frame's only carrier unit, or none of several",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("av1_partitions", "mockav1parts");
  std::vector<ScriptFrame> frames(3);
  frames[0].rap = true;
  frames[0].vcl_type = 6;  // OBU_FRAME: header and tile group in one unit
  frames[1].vcl_type = 6;
  frames[1].more_units = {{5, {0x28}}};                           // a metadata OBU is no carrier
  frames[2].vcl_type = 3;                                         // OBU_FRAME_HEADER ...
  frames[2].more_units = {{4, {0x20, 0x80}}, {4, {0x20, 0xE0}}};  // ... and two OBU_TILE_GROUPs of one tile each
  auto s = make_script(ovt::fb::Codec::AV1, frames, {{1, {0x08, 0x00}}});
  Session session(*s->file, s->index, plugin, {});
  const auto* idx = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data());
  std::vector<uint8_t> out;
  for (int t = 0; t < 2; ++t) {
    INFO("frame " << t);
    REQUIRE(session.frame(t, 0, nullptr, out) == OVT_OK);  // the AV1 mock record fails V-027: no full validation
    const auto* fa = as_fa(out);
    REQUIRE(fa->partitions() != nullptr);
    REQUIRE(fa->partitions()->size() == 2);
    for (const auto* p : *fa->partitions()) {
      CHECK(p->kind() == ovt::fb::PartitionKind::Tile);
      CHECK(p->unit_index() == idx->frames()->Get(static_cast<uint32_t>(t))->units()->Get(0));
      CHECK(p->file_span() == nullptr);  // a tile's bytes inside the unit are not known to the host
    }
  }
  CHECK_FALSE(has_diag(session, "ANA-0014"));
  // Two tile groups: the headers say which holds which tile (#1827). NumTiles 2, tileBits 1: flag 1, start, end.
  REQUIRE(session.frame(2, 0, nullptr, out) == OVT_OK);
  const auto* f2 = idx->frames()->Get(2);
  CHECK(as_fa(out)->partitions()->Get(0)->unit_index() == f2->units()->Get(1));
  CHECK(as_fa(out)->partitions()->Get(1)->unit_index() == f2->units()->Get(2));
  CHECK_FALSE(has_diag(session, "ANA-0014"));
  CHECK(as_fa(out)->diagnostics() == nullptr);
}

// The tile group header bits of the tests below (AV1 5.11.1): tile_start_and_end_present_flag, tg_start, tg_end with
// tileBits = ceil(log2(TileCols)) + ceil(log2(TileRows)) bits each, then byte alignment.
TEST_CASE("A6 (#1827): AV1 tiles over several tile groups take the unit whose header names them",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("av1_partitions", "mockav1parts");
  std::vector<ScriptFrame> frames(5);
  // Frame 0 (svc_L2T2 frame 0 shape): temporal delimiter, sequence header (a parameter set, not a frame unit), frame
  // header, three tile groups of one tile each: 3x1 tiles, tileBits 2.
  frames[0].rap = true;
  frames[0].vcl_type = 2;    // OBU_TEMPORAL_DELIMITER first
  frames[0].first_byte = 0;  // its payload is empty in a real stream; the mock reads the grid from the frame header
  frames[0].more_units = {{3, {0x18, 0x31}},         // OBU_FRAME_HEADER: 3 columns, 1 row
                          {4, {0x20, 0x80}},         // 1 00 00: tile 0
                          {4, {0x20, 0xA8}},         // 1 01 01: tile 1
                          {4, {0x22, 0x03, 0xD0}}};  // 1 10 10: tile 2, with obu_has_size_field and obu_size
  // Frame 1 (svc_L2T2 frame 1): header, two groups of two tiles over a 2x2 grid, tileBits 2.
  frames[1].vcl_type = 3;
  frames[1].first_byte = 0x22;
  frames[1].more_units = {{4, {0x20, 0x88}}, {4, {0x20, 0xD8}}};  // 1 00 01: tiles 0-1; 1 10 11: tiles 2-3
  // Frame 2: tile_start_and_end_present_flag 0: the one group holds all four tiles.
  frames[2].vcl_type = 3;
  frames[2].first_byte = 0x22;
  frames[2].more_units = {{4, {0x20, 0x00}}};
  // Frame 3: OBU_FRAME (header and the first tile group, unparsed) followed by an OBU_TILE_GROUP for tiles 2-3.
  frames[3].vcl_type = 6;
  frames[3].first_byte = 0x22;
  frames[3].more_units = {{4, {0x20, 0xD8}}};
  // Frame 4: headers that do not cover the grid (tiles 0-1 then 0-3): an inconsistent record.
  frames[4].vcl_type = 3;
  frames[4].first_byte = 0x22;
  frames[4].more_units = {{4, {0x20, 0x88}}, {4, {0x20, 0x98}}};
  auto s = make_script(ovt::fb::Codec::AV1, frames, {{1, {0x08, 0x00}}});
  Session session(*s->file, s->index, plugin, {});
  const auto* idx = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data());
  std::vector<uint8_t> out;
  const auto units_of = [&](int t, std::initializer_list<uint32_t> expected) {
    INFO("frame " << t);
    REQUIRE(session.frame(t, 0, nullptr, out) == OVT_OK);  // the AV1 mock record fails V-027: no full validation
    const auto* fa = as_fa(out);
    const auto* f = idx->frames()->Get(static_cast<uint32_t>(t));
    REQUIRE(fa->partitions()->size() == expected.size());
    uint32_t k = 0;
    for (const uint32_t unit_of_frame : expected) {
      CHECK(fa->partitions()->Get(k)->kind() == ovt::fb::PartitionKind::Tile);
      CHECK(fa->partitions()->Get(k)->unit_index() == f->units()->Get(unit_of_frame));
      CHECK(fa->partitions()->Get(k)->file_span() == nullptr);
      ++k;
    }
    for (const auto& v : ovt::model::validate_frame_analysis(out, ovt::fb::Codec::AV1)) {
      CHECK(v.rule != "V-017");
    }
    CHECK_FALSE(has_diag(session, "ANA-0014"));
  };
  units_of(0, {2, 3, 4});
  units_of(1, {1, 1, 2, 2});
  units_of(2, {1, 1, 1, 1});
  units_of(3, {0, 0, 1, 1});
  REQUIRE(session.frame(4, 0, nullptr, out) == OVT_OK);
  for (const auto* p : *as_fa(out)->partitions()) {
    CHECK(p->unit_index() == 0);
  }
  REQUIRE(has_diag(session, "ANA-0014"));
  REQUIRE(as_fa(out)->diagnostics() != nullptr);
  CHECK(as_fa(out)->diagnostics()->Get(0)->message()->str() ==
        "frame 4 has 4 tile partitions but the tile group header of unit " +
            std::to_string(idx->frames()->Get(4)->units()->Get(2)) +
            " starts at tile 0, not 2; partition units left unfilled");
}

TEST_CASE("A0 (#1840): a show_existing_frame record keeps the hidden frame's tiles and their units",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("av1_partitions", "mockav1parts");
  // 0 KEY, 1 hidden ALTREF, 2 show_existing of 1 (a frame header OBU only). OBU type 6 = OBU_FRAME.
  std::vector<ScriptFrame> frames(3);
  frames[0].rap = true;
  frames[0].vcl_type = 6;
  frames[1].vcl_type = 6;
  frames[1].shown = false;
  frames[2].show_existing_of = 1;
  frames[2].vcl_type = 3;  // OBU_FRAME_HEADER
  auto s = make_script(ovt::fb::Codec::AV1, frames, {{1, {0x08, 0x00, 0x00}}});
  Session session(*s->file, s->index, plugin, {});
  const auto* idx = flatbuffers::GetRoot<ovt::fb::StreamIndex>(s->index.data());
  const uint32_t hidden_unit = idx->frames()->Get(1)->units()->Get(0);
  std::vector<uint8_t> out;
  // The hidden frame's own record: its tiles sit in its OBU_FRAME unit.
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);  // the AV1 mock record fails V-027: no full validation
  REQUIRE(as_fa(out)->partitions()->size() == 2);
  for (const auto* p : *as_fa(out)->partitions()) {
    CHECK(p->unit_index() == hidden_unit);
  }
  // The show_existing entry: the same tiles with the same units (their bytes are there, §7.5.3 A0), although
  // this entry's own units are the header OBU; V-017 exempts the record from its frame.units clause.
  REQUIRE(session.frame(2, 0, nullptr, out) == OVT_OK);
  const auto* fa = as_fa(out);
  CHECK(fa->frame()->id()->decode_index() == 2);
  CHECK(fa->frame()->show_existing_of() == 1);
  CHECK(fa->frame()->units()->size() == 1);
  CHECK(fa->frame()->units()->Get(0) != hidden_unit);
  REQUIRE(fa->partitions()->size() == 2);
  for (const auto* p : *fa->partitions()) {
    CHECK(p->kind() == ovt::fb::PartitionKind::Tile);
    CHECK(p->unit_index() == hidden_unit);
  }
  std::vector<std::string> v017;
  for (const auto& v : ovt::model::validate_frame_analysis(out, ovt::fb::Codec::AV1)) {
    if (v.rule == "V-017") {
      v017.push_back(v.path + ": " + v.message);
    }
  }
  CHECK(v017.empty());
  CHECK_FALSE(has_diag(session, "ANA-0014"));
}

// ---- #1831 / #1832: a decoder with output delay keeps its run (§7.5.3 A3-A5) ---------------------------------------

namespace {

// A B-pyramid of groups "P B B": decode order 0, P1, B2, B3, P4, B5, B6 ... outputs in display order 0, B2, B3, P1 ...
std::vector<int> bframe_keys(int count) {
  std::vector<int> keys(static_cast<std::size_t>(count));
  for (int d = 1; d < count; ++d) {
    const int group = (d - 1) / 3;
    const int pos = (d - 1) % 3;
    keys[static_cast<std::size_t>(d)] = 3 * group + (pos == 0 ? 3 : pos);
  }
  return keys;
}

// Each GOP's frames by display key: 0, B2, B3, P1 ...
std::vector<int> display_order(int count, int gop_size) {
  const auto keys = bframe_keys(count);
  std::vector<int> display;
  for (int g = 0; g < count; g += gop_size) {
    std::vector<int> gop(static_cast<std::size_t>(std::min(g + gop_size, count) - g));
    std::iota(gop.begin(), gop.end(), g);
    const auto key = [&](int d) { return d == g ? -1 : keys[static_cast<std::size_t>(d - g)]; };
    std::stable_sort(gop.begin(), gop.end(), [&](int x, int y) { return key(x) < key(y); });
    display.insert(display.end(), gop.begin(), gop.end());
  }
  return display;
}

struct DelayCase {
  const char* name;
  int delay;
  bool flush_only;
};
constexpr std::array<DelayCase, 5> kDelays{{{"no delay", 0, false},
                                            {"delay 1", 1, false},
                                            {"delay 2", 2, false},
                                            {"delay 3", 3, false},
                                            {"outputs only at flush", 0, true}}};

void set_delay(const DelayCase& c, int count) {
  g_spy.delay = c.delay;
  g_spy.flush_only = c.flush_only;
  g_spy.keys = c.delay > 0 ? bframe_keys(count) : std::vector<int>{};
}

// The bytes a Session delivers for frame t on its own, the way every request was served before #1832, with the
// "decoder" without delay.
std::vector<uint8_t> fresh_frame(const LoadedPlugin& plugin, const Script& s, int t, uint32_t mask,
                                 ovt::model::PictureStore* store) {
  const int delay = std::exchange(g_spy.delay, 0);
  const bool flush_only = std::exchange(g_spy.flush_only, false);
  const auto keys = std::exchange(g_spy.keys, {});
  // The spy has one decoder's state: park the caller's decoder's held pictures while this one runs.
  auto parked = std::exchange(g_spy.hold, {});
  const bool flushing = std::exchange(g_spy.flushing, false);
  ovt::analysis::SessionOptions options;
  options.store = store;
  std::vector<uint8_t> out;
  {
    Session session(*s.file, s.index, plugin, std::move(options));
    REQUIRE(session.frame(t, mask, nullptr, out) == OVT_OK);
  }  // its decoder is destroyed here, before the caller's state is back
  g_spy.hold = std::move(parked);
  g_spy.flushing = flushing;
  g_spy.delay = delay;
  g_spy.flush_only = flush_only;
  g_spy.keys = keys;
  return out;
}

// Every frame of `order` asked of one Session, against a Session of its own per frame.
void check_order(const LoadedPlugin& plugin, const Script& script, const std::vector<int>& order, bool planes,
                 bool cached) {
  const uint32_t mask = planes ? 1U : 0U;
  g_spy.force_mask = mask;
  ovt::model::PictureStore store_a{ovt::model::PictureStore::Limits{}};
  ovt::model::PictureStore store_b{ovt::model::PictureStore::Limits{}};
  FakeCache cache;
  ovt::analysis::SessionOptions options;
  options.store = planes ? &store_a : nullptr;
  options.cache = cached ? &cache : nullptr;
  Session session(*script.file, script.index, plugin, std::move(options));
  for (const int t : order) {
    CAPTURE(t);
    std::vector<uint8_t> out;
    REQUIRE(session.frame(t, mask, nullptr, out) == OVT_OK);
    CHECK(out == fresh_frame(plugin, script, t, mask, planes ? &store_b : nullptr));
  }
}

}  // namespace

// The invariant of #1832: whatever the decoder's delay, the order the frames are asked in, the stage mask and the
// cache, a frame's bytes are those of a request on its own.
TEST_CASE("#1832: a frame's bytes do not depend on the output delay, the request order, the mask or the cache",
          "[analysis][session][fast]") {
  constexpr int kFrames = 25;
  auto script = h264_script(kFrames, 12);  // GOPs 0-11, 12-23 and a one-frame third
  std::vector<int> sequential(kFrames);
  for (int d = 0; d < kFrames; ++d) {
    sequential[static_cast<std::size_t>(d)] = d;
  }
  std::vector<int> reverse(sequential.rbegin(), sequential.rend());
  std::vector<int> shuffled{7, 3, 11, 0, 20, 14, 2, 9, 13, 1, 24, 5, 17, 23, 10, 6, 4, 22, 8, 19, 12, 15, 21, 16, 18};
  const std::vector<int> display = display_order(kFrames, 12);
  const std::array<std::pair<const char*, const std::vector<int>*>, 4> orders{
      {{"sequential", &sequential}, {"reverse", &reverse}, {"shuffled", &shuffled}, {"display", &display}}};
  for (const bool planes : {false, true}) {
    for (const bool cached : {false, true}) {
      const auto plugin = planes ? spy_plugin("planes", "mockplanes") : spy_plugin("mock", "mock");
      for (const DelayCase& dc : kDelays) {
        for (const auto& [order_name, order] : orders) {
          CAPTURE(planes, cached, dc.name, order_name);
          set_delay(dc, kFrames);
          check_order(plugin, *script, *order, planes, cached);
        }
      }
    }
  }
  g_spy.delay = 0;
  g_spy.flush_only = false;
  g_spy.force_mask = 0;
}

TEST_CASE("#1832: a sequential pass over a GOP creates one decoder and pushes every unit once",
          "[analysis][session][fast]") {
  for (const DelayCase& dc : kDelays) {
    CAPTURE(dc.name);
    const auto plugin = spy_plugin("mock", "mock");
    auto script = h264_script(8, 8);
    set_delay(dc, 8);
    Session session(*script->file, script->index, plugin, {});
    std::vector<uint8_t> out;
    for (int t = 0; t < 8; ++t) {
      CAPTURE(t);
      REQUIRE(session.frame(t, 0, nullptr, out) == OVT_OK);
      CHECK(as_fa(out)->frame()->id()->decode_index() == t);
    }
    CHECK(g_spy.creates == 1);
    CHECK(g_spy.pushes.size() == 2 + 8);  // SPS, PPS and each frame's unit once
    CHECK(g_spy.flushes <= 1);
  }
  g_spy.delay = 0;
  g_spy.flush_only = false;
}

TEST_CASE("#1832: the look-ahead stops before the next GOP, and its tail is served without a decoder",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto script = h264_script(24, 12);
  set_delay(kDelays[3], 24);  // a delay of 3
  Session session(*script->file, script->index, plugin, {});
  std::vector<uint8_t> out;
  REQUIRE(session.frame(10, 0, nullptr, out) == OVT_OK);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 10);
  for (const auto& p : g_spy.pushes) {
    CHECK(p.hint < 12);  // never a unit of the next GOP
  }
  CHECK(g_spy.flushes == 1);  // the bound was the end of the GOP
  CHECK_FALSE(session.has_decoder());
  g_spy.clear_calls();
  REQUIRE(session.frame(11, 0, nullptr, out) == OVT_OK);  // from the queue the flush filled
  CHECK(as_fa(out)->frame()->id()->decode_index() == 11);
  CHECK(g_spy.creates == 0);
  CHECK(g_spy.pushes.empty());
  g_spy.delay = 0;
}

TEST_CASE("#1832: a request for a frame below the last one restarts, as T-1 after T does",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto script = h264_script(12, 12);
  set_delay(kDelays[2], 12);
  Session session(*script->file, script->index, plugin, {});
  std::vector<uint8_t> out;
  REQUIRE(session.frame(8, 0, nullptr, out) == OVT_OK);
  g_spy.clear_calls();
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 1);
  CHECK(g_spy.creates == 1);
  g_spy.delay = 0;
}

TEST_CASE("#1832: a cancel in the look-ahead keeps the decoder, and the same request goes on without pushing again",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto script = h264_script(12, 12);
  set_delay(kDelays[3], 12);
  Session session(*script->file, script->index, plugin, {});
  ovt::jobs::Cancel cancel;
  g_spy.cancel_on = &cancel;
  g_spy.cancel_at = 3;  // frame 1 (display key 3) is out only after frame 5; the job is cancelled at frame 3
  std::vector<uint8_t> out;
  CHECK(session.frame(1, 0, &cancel, out) == OVT_E_CANCELLED);
  CHECK(session.has_decoder());
  CHECK(session.last_decoded() == 3);
  const std::size_t pushed = g_spy.pushes.size();
  g_spy.cancel_on = nullptr;
  cancel.reset();
  g_spy.clear_calls();
  REQUIRE(session.frame(1, 0, &cancel, out) == OVT_OK);
  CHECK(g_spy.creates == 0);
  for (const auto& p : g_spy.pushes) {
    CHECK(p.hint > 3);  // nothing pushed twice
  }
  CHECK(pushed > 0);
  CHECK(out == fresh_frame(plugin, *script, 1, 0, nullptr));
  g_spy.delay = 0;
}

TEST_CASE("#1832: a failure in the look-ahead does not change the target's bytes or diagnostics",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto script = h264_script(12, 12);
  Session fresh(*script->file, script->index, plugin, {});
  std::vector<uint8_t> expected;
  REQUIRE(fresh.frame(1, 0, nullptr, expected) == OVT_OK);
  const std::size_t expected_diags = fresh.diagnostics().size();
  set_delay(kDelays[3], 12);
  g_spy.clear_calls();
  g_spy.fail_push_at = 3;  // two frames after the target: the push fails and the decoder is destroyed
  Session session(*script->file, script->index, plugin, {});
  std::vector<uint8_t> out;
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);  // decoded again without look-ahead
  CHECK(out == expected);
  CHECK(session.diagnostics().size() == expected_diags);
  CHECK(g_spy.creates == 2);  // the first decoder, and the restart without look-ahead
  // The request for the frame that failed fails the same way.
  CHECK(session.frame(3, 0, nullptr, out) == OVT_E_INTERNAL);
  g_spy.fail_push_at = -1;
  g_spy.delay = 0;
}

TEST_CASE("#1832: a corrupt unit in the look-ahead is reported by its own frame's call", "[analysis][session][fast]") {
  std::vector<ScriptFrame> frames(12);
  frames[0] = {.rap = true, .vcl_type = 5};
  frames[3].first_byte = 0xFF;  // the mock refuses this unit: ANA-0002, and frame 3 produces nothing
  auto script = make_script(ovt::fb::Codec::H264, frames, {{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}});
  const auto plugin = spy_plugin("mock", "mock");
  set_delay(kDelays[3], 12);
  Session session(*script->file, script->index, plugin, {});
  std::vector<uint8_t> out;
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);
  CHECK_FALSE(has_diag(session, "ANA-0002"));  // frame 3's, not frame 1's
  CHECK(session.frame(3, 0, nullptr, out) == OVT_E_CORRUPT);
  CHECK(has_diag(session, "ANA-0002"));
  g_spy.delay = 0;
}

TEST_CASE("#1832: the queue holds at most 8 pictures; the others are cached as intermediates and served from there",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto script = h264_script(40, 40);
  g_spy.flush_only = true;  // frame 1 is out only after all 16 look-ahead pictures: a queue of more than 8
  FakeCache cache;
  ovt::analysis::SessionOptions options;
  options.cache = &cache;
  Session session(*script->file, script->index, plugin, std::move(options));
  std::vector<uint8_t> out;
  // With a decoder that outputs only at a flush the bound (16 pictures) ends in the flush: every picture it held
  // comes out then, 8 are kept and the rest are cached.
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);
  CHECK(g_spy.flushes == 1);
  CHECK(cache.entries.size() >= 10);  // the target, the 8-entry queue's evictions and the A4 intermediate below it
  g_spy.clear_calls();
  REQUIRE(session.frame(15, 0, nullptr, out) == OVT_OK);  // an evicted one: a cache hit, no decoder
  CHECK(g_spy.creates == 0);
  CHECK(out == fresh_frame(plugin, *script, 15, 0, nullptr));
  g_spy.flush_only = false;
}

TEST_CASE("#1832: past the queue's byte limit a picture keeps its record and loses its planes",
          "[analysis][session][fast]") {
  // 6144x6144 4:2:0: about 54 MB of planes a picture, so the 256 MiB queue holds the planes of four of the seven.
  REQUIRE(setenv("OVT_MOCK_PLANE_SIZE", "6144x6144", 1) == 0);  // NOLINT(concurrency-mt-unsafe): single-threaded test
  const auto plugin = spy_plugin("planes", "mockplanes");
  auto script = h264_script(8, 8);
  g_spy.flush_only = true;
  g_spy.force_mask = 1;
  ovt::model::PictureStore store{ovt::model::PictureStore::Limits{}};
  ovt::analysis::SessionOptions options;
  options.store = &store;
  Session session(*script->file, script->index, plugin, std::move(options));
  std::vector<uint8_t> out;
  REQUIRE(session.frame(0, 1, nullptr, out) == OVT_OK);
  CHECK(g_spy.flushes == 1);
  g_spy.clear_calls();
  // A picture whose planes were kept: from the queue.
  REQUIRE(session.frame(1, 1, nullptr, out) == OVT_OK);
  CHECK(g_spy.creates == 0);
  CHECK(g_spy.pushes.empty());
  // A picture past the limit: its record is there, its planes are not, so a request for the planes decodes again ...
  REQUIRE(session.frame(7, 1, nullptr, out) == OVT_OK);
  CHECK(g_spy.creates == 1);
  CHECK(as_fa(out)->planes() != nullptr);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 7);
  unsetenv("OVT_MOCK_PLANE_SIZE");  // NOLINT(concurrency-mt-unsafe): single-threaded test
  g_spy.flush_only = false;
  g_spy.force_mask = 0;
}

TEST_CASE("#1832: a request the queue cannot serve restarts the run of the same RAP but keeps its queue",
          "[analysis][session][fast]") {
  const auto plugin = spy_plugin("mock", "mock");
  auto script = h264_script(12, 12);
  g_spy.flush_only = true;
  Session session(*script->file, script->index, plugin, {});  // no cache: nothing but the queue keeps a picture
  std::vector<uint8_t> out;
  REQUIRE(session.frame(0, 0, nullptr, out) == OVT_OK);  // frames 1-8 queued, 9-11 lost to the entry cap
  g_spy.clear_calls();
  REQUIRE(session.frame(10, 0, nullptr, out) == OVT_OK);
  CHECK(as_fa(out)->frame()->id()->decode_index() == 10);
  CHECK(g_spy.creates == 1);
  g_spy.clear_calls();
  for (int t = 1; t <= 7; ++t) {  // the rerun also output frame 0 again: it took the place of the highest one, 8
    CAPTURE(t);
    REQUIRE(session.frame(t, 0, nullptr, out) == OVT_OK);
    CHECK(as_fa(out)->frame()->id()->decode_index() == t);
  }
  CHECK(g_spy.creates == 0);
  CHECK(g_spy.pushes.empty());
  g_spy.flush_only = false;
}

// ---- #1841: A6 fills FrameInfo.layer_id / temporal_id from the index
// ---------------------------------------------------

namespace {

std::unique_ptr<Script> labelled_script(uint8_t layer, uint8_t temporal) {
  std::vector<ScriptFrame> frames(3);
  frames[0] = {.rap = true, .vcl_type = 19, .layer_id = layer, .temporal_id = temporal};
  frames[1] = {.vcl_type = 1, .layer_id = layer, .temporal_id = temporal};
  frames[2] = {.vcl_type = 1, .layer_id = layer, .temporal_id = temporal};
  return make_script(ovt::fb::Codec::H265, frames, {{32, {0x40, 0x01}}, {33, {0x42, 0x01}}, {34, {0x44, 0x01}}});
}

struct Labels {
  int layer = -1;
  int temporal = -1;
  bool note = false;
};

Labels labels_of(const std::vector<uint8_t>& out) {
  const auto* fa = as_fa(out);
  Labels l{fa->frame()->layer_id(), fa->frame()->temporal_id(), false};
  if (fa->diagnostics() != nullptr) {
    for (const auto* d : *fa->diagnostics()) {
      l.note = l.note || d->code()->str() == "ANA-0015";
    }
  }
  return l;
}

// The labels of frame 1 of a script indexed as layer/temporal, from a plugin that writes `plugin` ("" = zeros).
Labels deliver(uint8_t layer, uint8_t temporal, const char* plugin, ovt::analysis::SessionCache* cache = nullptr,
               std::vector<uint8_t>* bytes = nullptr) {
  if (plugin[0] != '\0') {
    REQUIRE(setenv("OVT_MOCK_LAYERS", plugin, 1) == 0);  // NOLINT(concurrency-mt-unsafe): single-threaded test
  }
  const auto mock = spy_plugin("mock", "mock");
  auto script = labelled_script(layer, temporal);
  ovt::analysis::SessionOptions options;
  options.cache = cache;
  Session session(*script->file, script->index, mock, std::move(options));
  std::vector<uint8_t> out;
  REQUIRE(session.frame(1, 0, nullptr, out) == OVT_OK);
  unsetenv("OVT_MOCK_LAYERS");  // NOLINT(concurrency-mt-unsafe): single-threaded test
  if (bytes != nullptr) {
    *bytes = out;
  }
  return labels_of(out);
}

}  // namespace

TEST_CASE("A6 (#1841): a plugin that leaves the layer labels 0 gets the index's", "[analysis][session][fast]") {
  const Labels l = deliver(1, 2, "");
  CHECK(l.layer == 1);
  CHECK(l.temporal == 2);
  CHECK_FALSE(l.note);
}

TEST_CASE("A6 (#1841): labels equal to the index's stay, with no diagnostic", "[analysis][session][fast]") {
  const Labels l = deliver(1, 2, "1:2");
  CHECK(l.layer == 1);
  CHECK(l.temporal == 2);
  CHECK_FALSE(l.note);
}

TEST_CASE("A6 (#1841): a non-zero plugin label that differs from the index's is kept and warned about",
          "[analysis][session][fast]") {
  const Labels l = deliver(1, 0, "2:0");
  CHECK(l.layer == 2);
  CHECK(l.temporal == 0);
  CHECK(l.note);
}

TEST_CASE("A6 (#1841): a cached record with labels 0 is filled on a hit and equals a fresh decode",
          "[analysis][session][fast]") {
  FakeCache cache;
  deliver(0, 0, "", &cache);  // stores frame 1 with the plugin's 0/0
  REQUIRE_FALSE(cache.entries.empty());
  std::vector<uint8_t> hit;
  const Labels h = deliver(1, 2, "", &cache, &hit);  // an index of another stream: a hit that must be filled
  std::vector<uint8_t> fresh;
  deliver(1, 2, "", nullptr, &fresh);
  CHECK(h.layer == 1);
  CHECK(h.temporal == 2);
  CHECK(hit == fresh);
}
