// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hardware decoder probe of `ovt doctor` (chapter 12 §12.2.16 step 2, WI-4.544).

#include "decode/hw_probe.h"

#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"

namespace ovt::decode {

namespace {

#include "decode/hw_probe_streams.inc"

struct Fixture {
  const char* codec;
  int height;
  std::string_view base64;
};

constexpr std::array<Fixture, 6> kFixtures = {{{"h264", 1080, kH264_1080},
                                               {"h264", 2160, kH264_2160},
                                               {"h265", 1080, kH265_1080},
                                               {"h265", 2160, kH265_2160},
                                               {"av1", 1080, kAv1_1080},
                                               {"av1", 2160, kAv1_2160}}};

std::string base64_decode(std::string_view in) {
  std::string out;
  std::uint32_t acc = 0;
  int bits = 0;
  for (const char c : in) {
    int v = 0;
    if (c >= 'A' && c <= 'Z') {
      v = c - 'A';
    } else if (c >= 'a' && c <= 'z') {
      v = c - 'a' + 26;
    } else if (c >= '0' && c <= '9') {
      v = c - '0' + 52;
    } else if (c == '+') {
      v = 62;
    } else if (c == '/') {
      v = 63;
    } else {
      continue;  // '=' padding
    }
    acc = (acc << 6U) | static_cast<std::uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((acc >> static_cast<unsigned>(bits)) & 0xFFU));
    }
  }
  return out;
}

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
};
struct BufferFree {
  void operator()(ovt_Buffer* b) const noexcept { ovt_buffer_free(b); }
};
struct DecoderClose {
  void operator()(ovt_Decoder* d) const noexcept { ovt_decoder_close(d); }
};

// Writes `bytes` to an unlinked temporary file and returns its descriptor (-1 on failure).
int temp_fd(const std::string& bytes) {
  std::error_code ec;
  std::string path = (std::filesystem::temp_directory_path(ec) / "ovt-hwprobe-XXXXXX").string();
  if (ec) {
    return -1;
  }
  const int fd = mkstemp(path.data());
  if (fd < 0) {
    return -1;
  }
  static_cast<void>(unlink(path.c_str()));
  std::size_t done = 0;
  while (done < bytes.size()) {
    const std::string_view rest = std::string_view(bytes).substr(done);
    const ssize_t n = write(fd, rest.data(), rest.size());
    if (n <= 0) {
      static_cast<void>(close(fd));
      return -1;
    }
    done += static_cast<std::size_t>(n);
  }
  return fd;
}

HwProbeRow fail_row(HwProbeRow row, const char* step, ovt_status st) {
  row.status = "fail";
  row.detail = std::string(step) + ": " + ovt_status_string(st);
  return row;
}

HwProbeRow probe_one(const Fixture& fx) {
  HwProbeRow row;
  row.codec = fx.codec;
  row.height = fx.height;
  const std::string bytes = base64_decode(fx.base64);
  const int fd = temp_fd(bytes);
  if (fd < 0) {
    row.status = "fail";
    row.detail = "cannot create the temporary probe stream";
    return row;
  }
  ovt_File* file_raw = nullptr;
  if (const ovt_status st = ovt_file_open_fd(fd, bytes.size(), 1, "hw-probe", &file_raw); st != OVT_OK) {
    static_cast<void>(close(fd));
    return fail_row(row, "file", st);
  }
  const std::unique_ptr<ovt_File, FileClose> file(file_raw);
  ovt_Container* container_raw = nullptr;
  if (const ovt_status st = ovt_container_open(file.get(), &container_raw); st != OVT_OK) {
    return fail_row(row, "container", st);
  }
  const std::unique_ptr<ovt_Container, ContainerClose> container(container_raw);
  ovt_Stream* stream_raw = nullptr;
  if (const ovt_status st = ovt_stream_open(container.get(), -1, &stream_raw); st != OVT_OK) {
    return fail_row(row, "stream", st);
  }
  const std::unique_ptr<ovt_Stream, StreamClose> stream(stream_raw);
  ovt_Buffer index{nullptr, 0};
  const std::unique_ptr<ovt_Buffer, BufferFree> index_owner(&index);  // the index is the caller's to free
  if (const ovt_status st = ovt_stream_build_index(stream.get(), nullptr, &index); st != OVT_OK) {
    return fail_row(row, "index", st);
  }
  ovt_Decoder* decoder_raw = nullptr;
  const ovt_status open = ovt_decoder_open(stream.get(), 2, &decoder_raw);
  if (open == OVT_E_UNSUPPORTED) {
    row.status = "unavailable";
    row.detail = "no hardware decoder for this codec";
    return row;
  }
  if (open != OVT_OK) {
    return fail_row(row, "open", open);
  }
  const std::unique_ptr<ovt_Decoder, DecoderClose> decoder(decoder_raw);
  row.decoder = ovt_decoder_id(decoder.get());
  int pictures = 0;
  for (;;) {
    ovt_Picture* pic = nullptr;
    const ovt_status st = ovt_decoder_next(decoder.get(), &pic);
    if (st != OVT_OK) {
      row.decoder.clear();
      return fail_row(row, "decode", st);
    }
    if (pic == nullptr) {
      break;
    }
    ovt_picture_release(pic);
    ++pictures;
  }
  if (pictures != 2) {
    row.decoder.clear();
    row.status = "fail";
    row.detail = "decoded " + std::to_string(pictures) + " of 2 pictures";
    return row;
  }
  row.status = "ok";
  return row;
}

}  // namespace

std::vector<HwProbeRow> probe_hw_decoders() {
  std::vector<HwProbeRow> rows;
  for (const Fixture& fx : kFixtures) {
    try {
      rows.push_back(probe_one(fx));
    } catch (const std::exception& e) {
      rows.push_back(HwProbeRow{fx.codec, fx.height, "fail", "", e.what()});
    }
  }
  return rows;
}

}  // namespace ovt::decode
