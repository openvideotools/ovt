// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_picture_export_plane() (ovt/decode.h; chapter 10 §10.8, chapter 12 §12.3.9; WI-2.488b, #1238): one plane of a
// decoded picture as binary PGM, or the whole picture as a one-frame Y4M, from the CPU planes. The Y4M header and the
// plane bytes come from the io module's builder that `ovt dump` compiles too, so the Studio's export and the CLI's
// agree byte for byte. The entry point lives here rather than in api/decode_api.cpp because the work item's Produces
// line names this file; it goes through the same §12.3.1 rule 8 guard.

#include <fmt/format.h>

#include <cerrno>
#include <cstdio>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "api/last_error.hpp"
#include "io/y4m_header.h"
#include "ovt/decode.h"
#include "ovt/status.h"

namespace {

constexpr std::string_view kModule = "decode";
constexpr std::string_view kSpecRef = "chapter 10 §10.8";

// SPEC-ASSUMPTION(#1315): a picture never carries a frame rate, so the one-frame Y4M takes the §12.2.6 default.
constexpr std::uint32_t kDefaultFpsNum = 25;
constexpr std::uint32_t kDefaultFpsDen = 1;

bool exportable(const ovt_PlaneView& v) {
  return v.data != nullptr && v.width > 0 && v.height > 0 && v.is_signed == 0 &&
         (v.sample_bytes == 1 || v.sample_bytes == 2) && v.bit_depth >= 1 && v.bit_depth <= 16;
}

// The bytes of `pic` as the format asks: OVT_OK with `out` filled, else the status and why.
ovt_status build(const ovt_Picture& pic, int plane, std::string_view format, std::vector<std::uint8_t>& out,
                 std::string& why) {
  const int present = pic.chroma_format == 0 ? 1 : 3;
  if (format == "pgm") {
    if (plane < 0 || plane >= present) {
      why = fmt::format("plane {} is not present in a {} picture", plane, present == 1 ? "4:0:0" : "three-plane");
      return OVT_E_INVALID_ARG;
    }
    const ovt_PlaneView& v = pic.planes[plane];
    if (v.data == nullptr) {
      why = fmt::format("plane {} has no samples", plane);
      return OVT_E_INVALID_ARG;
    }
    if (!exportable(v)) {
      why = fmt::format("plane {} is not an unsigned 1- or 2-byte sample plane", plane);
      return OVT_E_UNSUPPORTED;
    }
    // SPEC-ASSUMPTION(#1315): the conformance window of that plane, at the plane's own depth.
    const ovt::io::PlaneRect r = ovt::io::plane_rect(pic, plane, true);
    const std::string header = fmt::format("P5\n{} {}\n{}\n", r.w, r.h, (1U << v.bit_depth) - 1U);
    out.assign(header.begin(), header.end());
    ovt::io::append_plane(v, r, v.bit_depth, true, out);
    return OVT_OK;
  }
  if (format == "y4m") {
    if (plane >= 0) {
      why = "a Y4M export takes every plane: plane must be negative";
      return OVT_E_INVALID_ARG;
    }
    for (int p = 0; p < present; ++p) {
      if (pic.planes[p].data == nullptr) {
        why = fmt::format("plane {} has no samples", p);
        return OVT_E_INVALID_ARG;
      }
      if (!exportable(pic.planes[p])) {
        why = fmt::format("plane {} is not an unsigned 1- or 2-byte sample plane", p);
        return OVT_E_UNSUPPORTED;
      }
    }
    std::vector<std::uint8_t> planes;
    const ovt::io::PictureFormat f = ovt::io::append_planes(pic, ovt::io::PlaneSelection{}, planes);
    const std::string header =
        ovt::io::y4m_header({f, kDefaultFpsNum, kDefaultFpsDen, pic.color.full_range != 0, pic.color.chroma_siting});
    out.assign(header.begin(), header.end());
    out.insert(out.end(), ovt::io::kY4mFrame.begin(), ovt::io::kY4mFrame.end());
    out.insert(out.end(), planes.begin(), planes.end());
    return OVT_OK;
  }
  why = fmt::format("unknown format '{}': expected pgm or y4m", format);
  return OVT_E_INVALID_ARG;
}

// strerror() is not thread-safe; std::error_category::message() is (as core/src/io/random_access_file.cpp does).
std::string errno_text(int err) {
  return std::generic_category().message(err);
}

// Writes `bytes` to `path`; on failure removes what was written and returns OVT_E_IO with the last error set.
ovt_status write_file(const char* path, const std::vector<std::uint8_t>& bytes) {
  std::FILE* f = std::fopen(path, "wb");  // NOLINT(cppcoreguidelines-owning-memory): closed below
  if (f == nullptr) {
    ovt::api::set_last_error("API-0004", fmt::format("cannot create '{}': {}", path, errno_text(errno)), kSpecRef);
    return OVT_E_IO;
  }
  const bool written = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  const int saved = errno;
  const bool closed = std::fclose(f) == 0;  // NOLINT(cppcoreguidelines-owning-memory)
  if (written && closed) {
    return OVT_OK;
  }
  ovt::api::set_last_error("API-0004", fmt::format("cannot write '{}': {}", path, errno_text(written ? errno : saved)),
                           kSpecRef);
  static_cast<void>(std::remove(path));
  return OVT_E_IO;
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_picture_export_plane(const ovt_Picture* picture, int plane, const char* format,
                                            const char* path) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    if (picture == nullptr || format == nullptr || path == nullptr || picture->struct_size < sizeof(ovt_Picture) ||
        picture->chroma_format > 3) {
      return OVT_E_INVALID_ARG;
    }
    std::vector<std::uint8_t> bytes;
    std::string why;
    // SPEC-ASSUMPTION(#1315): the statuses of the argument checks.
    if (const ovt_status st = build(*picture, plane, format, bytes, why); st != OVT_OK) {
      ovt::api::set_last_error("API-0004", why, kSpecRef);
      return st;
    }
    return write_file(path, bytes);
  });
}

}  // extern "C"
