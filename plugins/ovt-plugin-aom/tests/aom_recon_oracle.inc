// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: BSD-2-Clause
//
// The oracle of the hidden-frame reconstruction tests (WI-2.159b): libaom itself, driven the way examples/inspect.c's
// read_frame() loop does (one aom_codec_decode() call per frame, user_priv set), reading for every frame with tile data
// - its reference-buffer contents (AV1_GET_REFERENCE on a slot the frame refreshed), read right after the call, before
//   the next frame can overwrite the slot: the stock decoder's own copy of the reconstruction, which needs no patch;
// - for a shown frame, the output image (aom_codec_get_frame, film grain skipped as the plugin does);
// - patch 0003's INSP_SNAPSHOT_RECON, when the linked libaom carries it.
// Not a .hpp on purpose: it needs Catch2 and libaom's semi-public headers (tp::aom_inspection), like
// aom_accounting_oracle.inc. Included after the libaom headers (aom/aom_decoder.h, aom/aomdx.h,
// av1/decoder/decoder.h, av1/decoder/inspection.h).
#ifndef OVT_PLUGIN_AOM_TESTS_AOM_RECON_ORACLE_INC
#define OVT_PLUGIN_AOM_TESTS_AOM_RECON_ORACLE_INC

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "aom_test_util.inc"

namespace ovt::aom::test {

/// One plane: height rows of width samples, tightly packed (width × sample_bytes bytes per row).
struct OraclePlane {
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t sample_bytes = 1;
  std::vector<uint8_t> rows;
  bool operator==(const OraclePlane&) const = default;
};
using OraclePicture = std::vector<OraclePlane>;  // Y, U, V (Y only for monochrome)

struct OracleFrame {
  int32_t decode_index = -1;  // positional, as the host index numbers frame OBUs (show_existing headers included)
  bool shown = false;
  OraclePicture reference;  // the reference slot the frame was written to; empty when it refreshes none
  OraclePicture output;     // shown frames only
  OraclePicture snapshot;   // patch 0003's INSP_SNAPSHOT_RECON; empty without the patch
};

inline OraclePicture picture_of(const aom_image_t& img) {
  OraclePicture pic;
  const int n = img.monochrome != 0 ? 1 : 3;
  const uint8_t bps = (static_cast<unsigned>(img.fmt) & AOM_IMG_FMT_HIGHBITDEPTH) != 0 ? 2 : 1;
  for (int p = 0; p < n; ++p) {
    const unsigned sx = p == 0 ? 0 : img.x_chroma_shift;
    const unsigned sy = p == 0 ? 0 : img.y_chroma_shift;
    OraclePlane pl;
    pl.width = (img.d_w + sx) >> sx;
    pl.height = (img.d_h + sy) >> sy;
    pl.sample_bytes = bps;
    const size_t row = size_t{pl.width} * bps;
    const auto stride = static_cast<size_t>(img.stride[p]);
    const std::span<const uint8_t> bytes(img.planes[p], stride * (pl.height - 1) + row);
    for (uint32_t y = 0; y < pl.height; ++y) {
      const auto r = bytes.subspan(stride * y, row);
      pl.rows.insert(pl.rows.end(), r.begin(), r.end());
    }
    pic.push_back(std::move(pl));
  }
  return pic;
}

#if defined(INSPECTION_HIDDEN_FRAME_RECON)
inline OraclePicture picture_of(const insp_plane* planes, int num_planes) {
  OraclePicture pic;
  REQUIRE(planes != nullptr);
  const std::span<const insp_plane> src(planes, 3);
  for (int p = 0; p < num_planes; ++p) {
    const insp_plane& sp = src[static_cast<size_t>(p)];
    REQUIRE(sp.width > 0);
    OraclePlane pl;
    pl.width = static_cast<uint32_t>(sp.width);
    pl.height = static_cast<uint32_t>(sp.height);
    pl.sample_bytes = static_cast<uint8_t>(sp.bytes_per_sample);
    const size_t row = size_t{pl.width} * pl.sample_bytes;
    const std::span<const uint8_t> bytes(sp.buf, static_cast<size_t>(sp.stride) * pl.height);
    for (uint32_t y = 0; y < pl.height; ++y) {
      const auto r = bytes.subspan(static_cast<size_t>(sp.stride) * y, row);
      pl.rows.insert(pl.rows.end(), r.begin(), r.end());
    }
    pic.push_back(std::move(pl));
  }
  return pic;
}
#endif

struct ReconOracleRun {
  insp_frame_data fd{};
  bool fired = false;
  bool shown = false;
  int refresh = 0;
  OraclePicture snapshot;
};

inline void on_recon_oracle_frame(void* decoder, void* data) {
  auto* run = static_cast<ReconOracleRun*>(data);
  ifd_inspect(&run->fd, decoder, 0);
  const auto* pbi = static_cast<const AV1Decoder*>(decoder);
  run->fired = true;
  run->shown = run->fd.show_frame != 0;
  run->refresh = pbi->common.current_frame.refresh_frame_flags;
#if defined(INSPECTION_HIDDEN_FRAME_RECON)
  run->snapshot = picture_of(run->fd.snapshots[INSP_SNAPSHOT_RECON], pbi->common.seq_params->monochrome != 0 ? 1 : 3);
#endif
}

// Decode indices of the frames with tile data: frame OBUs count positionally, show_existing headers included.
inline std::vector<int32_t> coded_decode_indices(const std::vector<TemporalUnit>& tus) {
  std::vector<int32_t> coded;
  int32_t d = 0;
  for (const auto& tu : tus) {
    for (const auto& o : tu) {
      if (o.type != 3 && o.type != 6) {
        continue;
      }
      if (!o.show_existing) {
        coded.push_back(d);
      }
      ++d;
    }
  }
  return coded;
}

// The reference slot with the lowest index among @p refresh's bits, read back from the decoder.
inline OraclePicture read_reference(aom_codec_ctx_t* ctx, int refresh) {
  int slot = 0;
  while (((static_cast<unsigned>(refresh) >> static_cast<unsigned>(slot)) & 1U) == 0) {
    ++slot;
  }
  av1_ref_frame_t ref{};
  ref.idx = slot;
  REQUIRE(aom_codec_control(ctx, AV1_GET_REFERENCE, &ref) == AOM_CODEC_OK);
  return picture_of(ref.img);
}

// What libaom holds after the aom_codec_decode() call that decoded one frame with tile data (run.fired).
inline OracleFrame take_oracle_frame(aom_codec_ctx_t* ctx, ReconOracleRun& run, int32_t decode_index) {
  OracleFrame f;
  f.decode_index = decode_index;
  f.shown = run.shown;
  // A hidden frame that no reference slot keeps could never be shown or referenced: libaom streams have none.
  REQUIRE((f.shown || run.refresh != 0));
  if (run.refresh != 0) {
    f.reference = read_reference(ctx, run.refresh);
  }
  f.snapshot = std::move(run.snapshot);
  run.snapshot = {};
  aom_codec_iter_t iter = nullptr;
  while (const aom_image_t* img = aom_codec_get_frame(ctx, &iter)) {
    if (f.shown && f.output.empty()) {
      f.output = picture_of(*img);
    }
  }
  return f;
}

/// Every frame with tile data of @p tus, in decode order.
inline std::vector<OracleFrame> recon_oracle(const std::vector<TemporalUnit>& tus) {
  const std::vector<int32_t> coded = coded_decode_indices(tus);
  ReconOracleRun run;
  aom_codec_ctx_t ctx{};
  aom_codec_dec_cfg_t cfg{};
  cfg.threads = 1;
  cfg.allow_lowbitdepth = 1;
  REQUIRE(aom_codec_dec_init(&ctx, aom_codec_av1_dx(), &cfg, 0) == AOM_CODEC_OK);
  REQUIRE(aom_codec_control(&ctx, AV1D_SET_SKIP_FILM_GRAIN, 1) == AOM_CODEC_OK);
  ifd_init(&run.fd, 8, 8);
  aom_inspect_init ii{};
  ii.inspect_cb = &on_recon_oracle_frame;
  ii.inspect_ctx = &run;
  REQUIRE(aom_codec_control(&ctx, AV1_SET_INSPECTION_CALLBACK, &ii) == AOM_CODEC_OK);
  std::vector<OracleFrame> out;
  for (const auto& tu : tus) {
    std::vector<uint8_t> bytes;
    for (const auto& o : tu) {
      bytes.insert(bytes.end(), o.bytes.begin(), o.bytes.end());
    }
    const uint8_t* p = bytes.data();
    size_t len = bytes.size();
    while (len > 0) {
      run.fired = false;
      Av1DecodeReturn ret{};
      REQUIRE(aom_codec_decode(&ctx, p, len, &ret) == AOM_CODEC_OK);
      const auto consumed = static_cast<size_t>(ret.buf - p);
      if (consumed == 0) {
        break;
      }
      p = ret.buf;
      len -= consumed;
      if (!run.fired) {  // show_existing_frame: its image belongs to a frame decoded earlier
        aom_codec_iter_t iter = nullptr;
        while (aom_codec_get_frame(&ctx, &iter) != nullptr) {
        }
        continue;
      }
      REQUIRE(out.size() < coded.size());
      out.push_back(take_oracle_frame(&ctx, run, coded[out.size()]));
    }
  }
  aom_codec_destroy(&ctx);
  ifd_clear(&run.fd);
  return out;
}

}  // namespace ovt::aom::test

#endif  // OVT_PLUGIN_AOM_TESTS_AOM_RECON_ORACLE_INC
