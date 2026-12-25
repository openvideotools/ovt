// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the bitstream probe core (chapter 08 §8.4.6, WI-1.240a): ovt_stream_color hands elementary-stream
// units to probe_unit() with no container in front, so arbitrary bytes reach the SPS VUI, SEI, T.35 and AV1 OBU
// parsers directly. The first byte selects the call; the rest is one unit (header included, no start code).
//
//   selector bits 0-1  codec: 0 H.264, 1 H.265, 2 AV1, 3 H.265
//   selector bit 2     nal28_is_rpu
//   selector bit 3     the sink stops wanting colour after its first colour()
//
// Invariants, each an abort when violated: only ParseError escapes; a sink that no longer wants colour gets no
// further colour(); the same input gives the same findings twice.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>

#include "color/bitstream_probe.hpp"
#include "ovt/cxx/bitreader.hpp"

namespace {

namespace bs = ovt::color::bitstream;

class Recorder final : public bs::Sink {
 public:
  explicit Recorder(bool stop_after_colour) : stop_after_colour_(stop_after_colour) {}

  [[nodiscard]] bool wants_colour() const override { return !stop_after_colour_ || colours_ == 0; }
  void colour(bs::StreamColour s, bs::UnitPos /*at*/) override {
    if (!wants_colour()) {
      std::abort();
    }
    ++colours_;
    log_ += s.source + ':' + std::to_string(s.triple.primaries) + '/' + std::to_string(s.triple.transfer) + '/' +
            std::to_string(s.triple.matrix) + '/' + std::to_string(s.bit_depth) + ';';
  }
  void mdcv(std::string_view source, bs::UnitPos /*at*/, const bs::Mdcv& m) override {
    log_ += std::string(source) + ':' + bs::text(m) + ';';
  }
  void cll(std::string_view source, bs::UnitPos /*at*/, const bs::Cll& c) override {
    log_ += std::string(source) + ':' + bs::text(c) + ';';
  }
  void hdr10plus(std::string_view source, bs::UnitPos /*at*/, uint8_t version, uint8_t windows,
                 std::string summary) override {
    log_ += std::string(source) + ':' + std::to_string(version) + '/' + std::to_string(windows) + summary + ';';
  }
  void dolby_rpu(std::string_view source, bs::UnitPos /*at*/, std::string summary) override { add(source, summary); }
  void dolby_el(std::string_view source, bs::UnitPos /*at*/, std::string summary) override { add(source, summary); }
  void note(std::string_view source, bs::UnitPos /*at*/, std::string summary) override { add(source, summary); }

  [[nodiscard]] const std::string& log() const { return log_; }

 private:
  void add(std::string_view source, const std::string& summary) { log_ += std::string(source) + ':' + summary + ';'; }

  bool stop_after_colour_;
  int colours_ = 0;
  std::string log_;
};

std::string run(bs::Codec codec, std::span<const uint8_t> unit, bool nal28, bool stop) {
  Recorder sink(stop);
  try {
    bs::probe_unit(codec, unit, {0, 0}, sink, nal28);
  } catch (const ovt::ParseError&) {
    // a legal outcome; what the sink received before the throw stays
  }
  return sink.log();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  const unsigned selector = data[0];
  constexpr bs::Codec kCodecs[] = {bs::Codec::H264, bs::Codec::H265, bs::Codec::AV1, bs::Codec::H265};
  const bs::Codec codec = kCodecs[selector & 3U];
  const bool nal28 = (selector & 4U) != 0;
  const bool stop = (selector & 8U) != 0;
  const std::span<const uint8_t> unit(data + 1, size - 1);
  if (run(codec, unit, nal28, stop) != run(codec, unit, nal28, stop)) {
    std::abort();
  }
  return 0;
}
