// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_decode_md5_run: one test of the decoded-picture MD5 suite (chapter 14 §14.5.2/§14.5.3, WI-1.574 acceptance
// test 1). CMake registers one CTest `decode_md5_<id>` per corpus manifest entry whose "tests" list "md5".
//
//   ovt_decode_md5_run (--corpus <id> | --input <file>) [--yuv-md5-member <name> | --frame-md5 <file>]
//                      [--list <file>] [--expect-refusal <code>]
//
// Decodes the stream with OVT's playback software path (ovt_decoder_open, OVT_PLAYBACK_SOFTWARE) and compares the
// cropped output pictures (§14.5.3 byte layout) with the stream's reference:
//   --yuv-md5-member <name>  the conformance package's MD5 of the whole decoded YUV file (JCT-VC `*_yuv.md5`),
//                            extracted by tools/fetch_corpora.py next to the stream (manifest `extract.md5_member`);
//   --frame-md5 <file>       a per-frame list `<md5>  <anything>` (AOM test data `<name>.md5`, the libaom
//                            test_vector_test layout; committed under tests/golden/md5/);
//   neither                  the in-process FFmpeg decode (`ffmpeg -i <in> -f framemd5`), §14.5.2's fast second
//                            reference for H.264 and H.265 streams whose package hash is not fetched (#1086).
// On a mismatch it names the first differing picture (per-frame references directly; for a whole-file hash through
// the FFmpeg decode) and the plane, position and values of its first differing sample against FFmpeg's picture.
// --expect-refusal <code> (#1538): the stream uses a tool the playback decoder does not support, and the result is
// ovt_decoder_open's OVT_E_UNSUPPORTED with that diagnostic (DEC-PLAY-0004) instead of pictures; any picture, or any
// other result, fails. Without it such a refusal fails too: only "no decoder for this codec" (DEC-PLUGIN-0001) skips.
// --list writes OVT's per-frame `<md5>  <decode_index>` lines and the sequence MD5 (the `ovt dump --md5` text layout).
// The reference order is §14.5.2's (#1086); the analysis plugins' Reconstruction hashes are WI-2.581..2.583, and
// `ovt dump --md5` (cli/tests/test_dump_md5.py) is WI-1.574b.
// Exit: 0 equal, 1 different or undecodable, 2 usage, 77 skipped (corpus not fetched and OVT_REQUIRE_CORPORA unset,
// or this libavcodec has no decoder for the codec).

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "md5_support.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/log.h"
#include "ovt/status.h"
#include "test_support/corpus.h"

namespace dt = ovt::test::decode;

namespace {

constexpr int kSkip = 77;

struct Args {
  std::string corpus;
  std::string input;
  std::string yuv_md5_member;
  std::string frame_md5;
  std::string list;
  std::string expect_refusal;
};

int usage(std::string_view why) {
  std::cerr << "ovt_decode_md5_run: " << why
            << "\nusage: ovt_decode_md5_run (--corpus <id> | --input <file>) [--yuv-md5-member <name> | --frame-md5 "
               "<file>] [--list <file>] [--expect-refusal <code>]\n";
  return 2;
}

std::optional<Args> parse_args(std::span<char*> argv) {
  Args a;
  for (size_t i = 1; i + 1 < argv.size(); i += 2) {
    const std::string_view arg = argv[i];
    std::string value = argv[i + 1];
    if (arg == "--corpus") {
      a.corpus = std::move(value);
    } else if (arg == "--input") {
      a.input = std::move(value);
    } else if (arg == "--yuv-md5-member") {
      a.yuv_md5_member = std::move(value);
    } else if (arg == "--frame-md5") {
      a.frame_md5 = std::move(value);
    } else if (arg == "--list") {
      a.list = std::move(value);
    } else if (arg == "--expect-refusal") {
      a.expect_refusal = std::move(value);
    } else {
      return std::nullopt;
    }
  }
  if (argv.size() % 2 == 0 || a.corpus.empty() == a.input.empty() ||
      (!a.yuv_md5_member.empty() && !a.frame_md5.empty()) ||
      (!a.expect_refusal.empty() && (!a.yuv_md5_member.empty() || !a.frame_md5.empty() || !a.list.empty()))) {
    return std::nullopt;
  }
  return a;
}

// The leading 32-hex token of every non-empty line of `path`, lowercased (the `<md5>  <name>` layout of md5sum,
// aomdec/dav1d per-frame lists and the JCT-VC `*_yuv.md5` files, some of which are upper case or carry a BOM).
std::vector<std::string> read_md5_tokens(const std::filesystem::path& path) {
  std::ifstream in(path);
  if (!in) {
    throw std::runtime_error(fmt::format("cannot read {}", path.string()));
  }
  std::vector<std::string> out;
  for (std::string line; std::getline(in, line);) {
    const size_t start = line.find_first_of("0123456789abcdefABCDEF");
    if (start == std::string::npos) {
      continue;
    }
    std::string token = line.substr(start, 32);
    std::ranges::transform(token, token.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (token.size() != 32 || !std::ranges::all_of(token, [](char c) { return std::isxdigit(c) != 0; })) {
      throw std::runtime_error(fmt::format("{}: not an MD5 line: {}", path.string(), line));
    }
    out.push_back(std::move(token));
  }
  return out;
}

struct OvtPicture {
  std::string md5;
  int32_t decode_index = -1;
  int32_t display_index = -1;
};

struct OvtRun {
  std::vector<OvtPicture> pictures;
  std::string sequence_md5;
  std::string decoder_id;
  std::string corrupt;  // ovt_decoder_next's OVT_E_CORRUPT error (DEC-PLAY-0001), empty when the stream played out
  std::string refused;  // ovt_decoder_open's OVT_E_UNSUPPORTED error other than DEC-PLUGIN-0001 (#1538), or empty
};

struct ReleasePicture {
  void operator()(ovt_Picture* p) const { ovt_picture_release(p); }
};
using PicturePtr = std::unique_ptr<ovt_Picture, ReleasePicture>;

// An indexed stream with a software decoder over a file. Throws on any library error.
class OvtDecode {
 public:
  explicit OvtDecode(const std::filesystem::path& path) {
    check(ovt_file_open(path.string().c_str(), &file_), "ovt_file_open");
    check(ovt_container_open(file_, &container_), "ovt_container_open");
    check(ovt_stream_open(container_, 0, &stream_), "ovt_stream_open");
    ovt_Buffer index{nullptr, 0};
    check(ovt_stream_build_index(stream_, nullptr, &index), "ovt_stream_build_index");
    delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory): the module objects link without ovt_buffer_free
    status_ = ovt_decoder_open(stream_, OVT_PLAYBACK_SOFTWARE, &decoder_);
    if (status_ != OVT_OK && status_ != OVT_E_UNSUPPORTED) {
      check(status_, "ovt_decoder_open");
    }
    if (status_ == OVT_E_UNSUPPORTED) {
      open_error_ = ovt_last_error_json();
    }
  }
  ~OvtDecode() {
    ovt_decoder_close(decoder_);
    ovt_stream_close(stream_);
    ovt_container_close(container_);
    ovt_file_close(file_);
  }
  OvtDecode(const OvtDecode&) = delete;
  OvtDecode& operator=(const OvtDecode&) = delete;
  OvtDecode(OvtDecode&&) = delete;
  OvtDecode& operator=(OvtDecode&&) = delete;

  /// False when no decoder of this build handles the stream's codec (OVT_E_UNSUPPORTED, DEC-PLUGIN-0001).
  [[nodiscard]] bool supported() const {
    return decoder_ != nullptr || open_error_.find("DEC-PLUGIN-0001") == std::string::npos;
  }
  /// ovt_decoder_open's OVT_E_UNSUPPORTED error, or empty when the decoder opened.
  [[nodiscard]] const std::string& open_error() const { return open_error_; }
  [[nodiscard]] std::string id() const { return ovt_decoder_id(decoder_); }

  /// The next output picture, or nullptr at the end of the stream. With `corrupt`, OVT_E_CORRUPT (the decoder output
  /// nothing since the random access point, #1190) ends the stream and leaves the error there.
  PicturePtr next(std::string* corrupt = nullptr) {
    ovt_Picture* raw = nullptr;
    const ovt_status st = ovt_decoder_next(decoder_, &raw);
    if (st == OVT_E_CORRUPT && corrupt != nullptr) {
      *corrupt = ovt_last_error_json();
      return nullptr;
    }
    check(st, "ovt_decoder_next");
    return PicturePtr(raw);
  }

 private:
  static void check(ovt_status st, std::string_view what) {
    if (st != OVT_OK) {
      throw std::runtime_error(fmt::format("{} returned {}: {}", what, static_cast<int>(st), ovt_last_error_json()));
    }
  }
  ovt_File* file_ = nullptr;
  ovt_Container* container_ = nullptr;
  ovt_Stream* stream_ = nullptr;
  ovt_Decoder* decoder_ = nullptr;
  ovt_status status_ = OVT_OK;
  std::string open_error_;
};

// The OVT side: every output picture's MD5 and FrameId, and the sequence MD5. nullopt when the codec is unsupported.
std::optional<OvtRun> run_ovt(const std::filesystem::path& path) {
  OvtDecode dec(path);
  if (!dec.supported()) {
    return std::nullopt;
  }
  OvtRun run;
  if (!dec.open_error().empty()) {
    run.refused = dec.open_error();
    return run;
  }
  run.decoder_id = dec.id();
  dt::SequenceMd5 sequence;
  while (const PicturePtr pic = dec.next(&run.corrupt)) {
    if (pic->hw_decoded != 0) {
      throw std::runtime_error("the software path returned a hardware picture");
    }
    const dt::Planes planes = dt::picture_planes(*pic);
    sequence.add(planes);
    run.pictures.push_back({dt::planes_md5(planes), pic->id.decode_index, pic->id.display_index});
  }
  run.sequence_md5 = sequence.finish();
  return run;
}

// OVT's k-th output picture (0-based), decoded again from the start.
dt::Planes ovt_picture(const std::filesystem::path& path, size_t k) {
  OvtDecode dec(path);
  for (size_t i = 0;; ++i) {
    const PicturePtr pic = dec.next();
    if (!pic) {
      throw std::runtime_error("OVT output ended early");
    }
    if (i == k) {
      return dt::picture_planes(*pic);
    }
  }
}

struct FfmpegRun {
  std::vector<std::string> frames;
  std::string sequence_md5;
  std::optional<dt::Planes> kept;  // the planes of the frame asked for
  int bit_depth = 8;
};

FfmpegRun run_ffmpeg(const std::filesystem::path& path, std::optional<size_t> keep = std::nullopt) {
  FfmpegRun run;
  dt::SequenceMd5 sequence;
  std::string why;
  const bool ok = dt::ffmpeg_decode(
      path,
      [&](const AVFrame& f) {
        dt::Planes planes = dt::frame_planes(f);
        sequence.add(planes);
        run.frames.push_back(dt::planes_md5(planes));
        if (keep && *keep + 1 == run.frames.size()) {
          run.kept = std::move(planes);
        }
      },
      &why);
  if (!ok) {
    throw std::runtime_error("FFmpeg reference: " + why);
  }
  run.sequence_md5 = sequence.finish();
  return run;
}

std::optional<size_t> first_frame_difference(const std::vector<OvtPicture>& ovt, const std::vector<std::string>& ref) {
  const size_t n = std::min(ovt.size(), ref.size());
  for (size_t i = 0; i < n; ++i) {
    if (ovt[i].md5 != ref[i]) {
      return i;
    }
  }
  return ovt.size() != ref.size() ? std::optional<size_t>(n) : std::nullopt;
}

// Step 4 of WI-1.574: names OVT's first differing picture and its first differing sample against FFmpeg's picture.
void localise(const std::filesystem::path& path, const OvtRun& ovt, std::optional<size_t> k,
              const std::string& reference_sequence) {
  FfmpegRun ff = run_ffmpeg(path);
  if (!reference_sequence.empty()) {
    std::cout << (ff.sequence_md5 == reference_sequence
                      ? "  FFmpeg's decode matches the reference\n"
                      : fmt::format("  FFmpeg's decode does not match the reference either (sequence {}): a corpus or "
                                    "toolchain problem rather than an OVT one (§14.5.2)\n",
                                    ff.sequence_md5));
  }
  if (!k) {
    k = first_frame_difference(ovt.pictures, ff.frames);
  }
  if (!k) {
    std::cout << "  OVT's pictures equal FFmpeg's picture for picture\n";
    return;
  }
  if (*k >= ovt.pictures.size() || *k >= ff.frames.size()) {
    std::cout << fmt::format("  first differing picture: output #{} (OVT {} pictures, FFmpeg {})\n", *k,
                             ovt.pictures.size(), ff.frames.size());
    return;
  }
  const OvtPicture& p = ovt.pictures[*k];
  std::cout << fmt::format("  first differing picture: output #{} (decode_index {}, display_index {}), OVT md5 {}\n",
                           *k, p.decode_index, p.display_index, p.md5);
  ff = run_ffmpeg(path, *k);
  const dt::FirstDiff d = dt::first_difference(ovt_picture(path, *k), *ff.kept);
  if (!d.found) {
    std::cout << "  that picture equals FFmpeg's\n";
  } else if (!d.why.empty()) {
    std::cout << "  against FFmpeg's picture: " << d.why << "\n";
  } else {
    std::cout << fmt::format(
        "  first differing sample against FFmpeg's picture: plane {} x {} y {}: OVT {} FFmpeg {}\n", d.plane, d.x, d.y,
        d.a, d.b);
  }
}

void write_list(const std::string& file, const OvtRun& run) {
  std::ofstream out(file);
  for (const OvtPicture& p : run.pictures) {
    out << p.md5 << "  " << p.decode_index << "\n";
  }
  out << run.sequence_md5 << "\n";
  if (!out) {
    throw std::runtime_error("cannot write " + file);
  }
}

// #1538: a tool the playback decoder does not support. Karl approved the expected refusal for FMO
// (decode/CMakeLists.txt); a refusal no entry expects fails like any other wrong result. nullopt: neither applies.
std::optional<int> refusal_result(const Args& args, const std::string& name, const OvtRun& ovt) {
  if (args.expect_refusal.empty() && ovt.refused.empty()) {
    return std::nullopt;
  }
  if (!args.expect_refusal.empty() && ovt.refused.find(args.expect_refusal) != std::string::npos) {
    std::cout << name << ": refused as expected with " << args.expect_refusal << ": " << ovt.refused << "\n";
    return 0;
  }
  std::cout << name << ": expected " << (args.expect_refusal.empty() ? "pictures" : args.expect_refusal) << ", got "
            << (ovt.refused.empty() ? fmt::format("{} pictures", ovt.pictures.size()) : ovt.refused) << "\n";
  return 1;
}

int run(const Args& args) {
  std::filesystem::path path(args.input);
  if (!args.corpus.empty()) {
    const auto found = ovt::test::corpus_path(args.corpus);
    if (!found) {
      std::cout << "corpus file missing: " << args.corpus << "\n";
      return ovt::test::require_corpora() ? 1 : kSkip;
    }
    path = *found;
  }
  const std::string name = args.corpus.empty() ? path.filename().string() : args.corpus;

  // The reference: a per-frame list, a whole-sequence hash, or (neither) FFmpeg's per-frame list.
  std::vector<std::string> ref_frames;
  std::string ref_sequence;
  std::string ref_kind;
  if (!args.frame_md5.empty()) {
    ref_frames = read_md5_tokens(args.frame_md5);
    ref_kind = "per-frame list " + std::filesystem::path(args.frame_md5).filename().string();
  } else if (!args.yuv_md5_member.empty()) {
    const std::vector<std::string> tokens = read_md5_tokens(path.parent_path() / args.yuv_md5_member);
    if (tokens.size() != 1) {
      throw std::runtime_error(fmt::format("{}: {} MD5 lines, expected 1", args.yuv_md5_member, tokens.size()));
    }
    ref_sequence = tokens.front();
    ref_kind = "whole-YUV MD5 " + args.yuv_md5_member;
  }

  const std::optional<OvtRun> ovt = run_ovt(path);
  if (!ovt) {
    std::cout << name << ": skipped: no playback decoder for this codec in this build\n" << ovt_last_error_json();
    return kSkip;
  }
  if (const std::optional<int> exit = refusal_result(args, name, *ovt)) {
    return *exit;
  }
  if (!args.list.empty()) {
    write_list(args.list, *ovt);
  }
  if (ref_kind.empty()) {
    ref_frames = run_ffmpeg(path).frames;
    ref_kind = "FFmpeg decode (no package hash fetched)";
  }

  bool equal = false;
  std::optional<size_t> k;
  if (!ovt->corrupt.empty()) {
    // OVT_E_CORRUPT: no picture came out. Equal only to an FFmpeg reference that decodes no frame either (a stream
    // this libavcodec cannot decode, e.g. 12-bit luma with 8-bit chroma); a package hash or list always differs.
    std::cout << name << ": ovt_decoder_next returned OVT_E_CORRUPT: " << ovt->corrupt << "\n";
    equal = ref_sequence.empty() && ref_frames.empty() && ref_kind.starts_with("FFmpeg");
  } else if (!ref_sequence.empty()) {
    equal = ovt->sequence_md5 == ref_sequence;
  } else {
    k = first_frame_difference(ovt->pictures, ref_frames);
    equal = !k.has_value();
  }
  std::cout << fmt::format("{}: {}: {} pictures, sequence md5 {}, reference {}: {}\n", name, ovt->decoder_id,
                           ovt->pictures.size(), ovt->sequence_md5, ref_kind, equal ? "equal" : "DIFFERENT");
  if (equal) {
    return 0;
  }
  if (!ref_sequence.empty()) {
    std::cout << "  reference sequence md5 " << ref_sequence << "\n";
  } else if (k && *k < ref_frames.size()) {
    std::cout << fmt::format("  reference picture #{} md5 {} ({} reference pictures)\n", *k, ref_frames[*k],
                             ref_frames.size());
  }
  localise(path, *ovt, k, ref_sequence);
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::optional<Args> args = parse_args(std::span<char*>(argv, static_cast<size_t>(argc)));
    if (!args) {
      return usage("bad arguments");
    }
    ovt_set_log_level(OVT_LOG_ERROR);
    return run(*args);
  } catch (const std::exception& e) {
    (void)std::fprintf(stdout, "error: %s\n", e.what());
  } catch (...) {
    (void)std::fputs("error: unknown exception\n", stdout);
  }
  return 1;
}
