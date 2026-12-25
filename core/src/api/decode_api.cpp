// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/decode.h entry points (§12.3.9, WI-2.171c): the ovt_Decoder handle over core/src/decode/playback_host.hpp and
// the ovt_Picture reference count (D4 b); every function goes through the §12.3.1 rule 8 guard, host diagnostics
// become the thread's last error (§12.3.3).

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "api/last_error.hpp"
#include "api/stream_internal.hpp"
#include "decode/playback_host.hpp"
#include "ovt/decode.h"
#include "ovt/status.h"

struct ovt_Decoder {
  std::unique_ptr<ovt::decode::PlaybackHost> host;
  std::atomic<bool> busy{false};  // §12.3.1 rule 4: one thread at a time
};

namespace {

using ovt::decode::HostError;
using ovt::decode::PlaybackHost;

constexpr const char* kModule = "decode";
constexpr const char* kSpecRef = "chapter 07 §7.6.3";

// Records the host's diagnostic as the last error when the call failed with one.
ovt_status finish(ovt_status st, const HostError& err) noexcept {
  if (st != OVT_OK && !err.code.empty()) {
    ovt::api::set_last_error(err.code, err.message, kSpecRef);
  }
  return st;
}

// Runs f(host, err) under the handle's busy flag. FR-API-005: a second thread entering while a call runs aborts in
// debug builds and gets OVT_E_INVALID_ARG in release builds.
template <class F>
ovt_status with_host(ovt_Decoder* decoder, F&& f) {
  if (decoder == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  if (decoder->busy.exchange(true)) {
#ifndef NDEBUG
    static_cast<void>(std::fputs("ovt_Decoder used from two threads\n", stderr));
    std::abort();
#endif
    return OVT_E_INVALID_ARG;
  }
  const std::unique_ptr<std::atomic<bool>, void (*)(std::atomic<bool>*)> release(
      &decoder->busy, +[](std::atomic<bool>* busy) { busy->store(false); });
  HostError err;
  return finish(f(*decoder->host, err), err);
}

ovt_status open_decoder(ovt_Stream* stream, const ovt::decode::HostOptions& options, ovt_Decoder** out) {
  *out = nullptr;
  if (stream == nullptr || !stream->built) {
    return OVT_E_INVALID_ARG;
  }
  auto handle = std::make_unique<ovt_Decoder>();
  HostError err;
  const ovt_status st = PlaybackHost::open(*stream, options, &handle->host, &err);
  if (st != OVT_OK) {
    return finish(st, err);
  }
  *out = handle.release();
  return OVT_OK;
}

}  // namespace

extern "C" {

OVT_API void ovt_picture_ref(ovt_Picture* picture) noexcept {
  (void)ovt::api::guarded_or(kModule, 0, [&]() -> int {
    ovt::decode::picture_ref(picture);
    return 0;
  });
}

OVT_API void ovt_picture_release(ovt_Picture* picture) noexcept {
  (void)ovt::api::guarded_or(kModule, 0, [&]() -> int {
    ovt::decode::picture_release(picture);
    return 0;
  });
}

OVT_API ovt_status ovt_decoder_open_ex(ovt_Stream* stream, const ovt_DecoderOptions* options,
                                       ovt_Decoder** out) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    if (out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    *out = nullptr;
    // §12.3.1 rule 7: the v1 size is the whole struct; a caller compiled against a later header passes a larger one
    // and only the members known here are read (WI-1.507d, #1207).
    if (stream == nullptr || options == nullptr || options->struct_size < sizeof(ovt_DecoderOptions) ||
        options->prefer_hw > OVT_PLAYBACK_REQUIRE_HW || options->film_grain > OVT_FILM_GRAIN_SKIP ||
        options->reserved[0] != 0 || options->reserved[1] != 0) {
      return OVT_E_INVALID_ARG;
    }
    ovt::decode::HostOptions host;
    if (options->decoder_id != nullptr) {
      if (!ovt::decode::parse_decoder_id(options->decoder_id, static_cast<uint8_t>(stream->codec), &host)) {
        ovt::api::set_last_error("DEC-PLUGIN-0001", std::string("unknown decoder id: ") + options->decoder_id,
                                 kSpecRef);
        return OVT_E_UNSUPPORTED;
      }
    } else {
      host.prefer_hw = options->prefer_hw;
    }
    host.skip_film_grain = options->film_grain == OVT_FILM_GRAIN_SKIP;
    return open_decoder(stream, host, out);
  });
}

OVT_API ovt_status ovt_decoder_open(ovt_Stream* stream, int prefer_hw, ovt_Decoder** out) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    if (out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    *out = nullptr;
    if (stream == nullptr || prefer_hw < OVT_PLAYBACK_SOFTWARE || prefer_hw > OVT_PLAYBACK_REQUIRE_HW) {
      return OVT_E_INVALID_ARG;
    }
    ovt_DecoderOptions options{};
    options.struct_size = sizeof(options);
    options.prefer_hw = static_cast<uint8_t>(prefer_hw);
    options.film_grain = OVT_FILM_GRAIN_APPLY;
    return ovt_decoder_open_ex(stream, &options, out);
  });
}

OVT_API ovt_status ovt_decoder_open_with(ovt_Stream* stream, const char* decoder_id, ovt_Decoder** out) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    if (out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    *out = nullptr;
    if (stream == nullptr || decoder_id == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    ovt_DecoderOptions options{};
    options.struct_size = sizeof(options);
    options.decoder_id = decoder_id;
    options.film_grain = OVT_FILM_GRAIN_APPLY;
    return ovt_decoder_open_ex(stream, &options, out);
  });
}

OVT_API const char* ovt_decoder_id(const ovt_Decoder* decoder) noexcept {
  if (decoder == nullptr || decoder->host == nullptr) {
    return "";
  }
  return decoder->host->id().c_str();
}

OVT_API ovt_status ovt_decoder_seek(ovt_Decoder* decoder, int display_index) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    return with_host(decoder, [&](PlaybackHost& h, HostError& e) { return h.seek(display_index, &e); });
  });
}

OVT_API ovt_status ovt_decoder_next(ovt_Decoder* decoder, ovt_Picture** out) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    if (out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    *out = nullptr;
    return with_host(decoder, [&](PlaybackHost& h, HostError& e) { return h.next(out, &e); });
  });
}

OVT_API ovt_status ovt_decoder_frame(ovt_Decoder* decoder, int display_index, ovt_Picture** out) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    if (out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    *out = nullptr;
    return with_host(decoder, [&](PlaybackHost& h, HostError& e) {
      if (const ovt_status st = h.seek(display_index, &e); st != OVT_OK) {
        return st;
      }
      if (const ovt_status st = h.next(out, &e); st != OVT_OK) {
        return st;
      }
      if (*out == nullptr) {  // the stream ended before the target: a truncated access unit or a missing picture
        ovt::api::set_last_error("DEC-PLAY-0001",
                                 "the stream ended before display index " + std::to_string(display_index), kSpecRef);
        return OVT_E_CORRUPT;
      }
      return OVT_OK;
    });
  });
}

OVT_API void ovt_decoder_close(ovt_Decoder* decoder) noexcept {
  delete decoder;  // NOLINT(cppcoreguidelines-owning-memory): the C handle's one owner
}

}  // extern "C"
