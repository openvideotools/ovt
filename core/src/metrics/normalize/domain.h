// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Working-domain conversions of the normalisation stage (chapter 9 §9.2.4 step 7, §9.2.5 (a)-(f); WI-3.303): code
// value to normalised signal, Y'CbCr to R'G'B', the PQ / HLG / BT.1886 / sRGB EOTFs, primaries matrices, PU21 and
// ICtCp, and the display-model presets. Internal header of the metrics module (not installed).
//
// Sources of the formulas and constants (all published standards or papers; no third-party code is used):
//   PQ           SMPTE ST 2084:2014 and ITU-R BT.2100-2 Table 4.
//   HLG          ITU-R BT.2100-2 Table 5 (inverse OETF, OOTF with Ys and γ = 1.2 + 0.42·log10(Lw/1000)).
//   BT.1886      ITU-R BT.1886 Annex 1 (γ = 2.4, a and b from Lw, Lb).
//   sRGB         IEC 61966-2-1:1999 §5.2 (piecewise curve), scaled to Lw as chapter 10 §10.3.3 does.
//   Y'CbCr       ITU-T H.273 (07/2024) Eq. 38-40 and Table 4 (Kr, Kb), §8.3 range equations.
//   Primaries    ITU-R BT.709-6 / BT.2020-2 primaries and D65, RGB↔XYZ matrices as tabulated in §9.2.5 (d).
//   PU21         R. Mantiuk and M. Azimi, "PU21: A novel perceptually uniform encoding for adapting existing quality
//                metrics for HDR", Picture Coding Symposium 2021; banding_glare coefficients as published (#1313).
//   ICtCp        ITU-R BT.2100-2 Table 7 (PQ variant), ΔE-ITP per ITU-R BT.2124-0.

#ifndef OVT_SRC_METRICS_NORMALIZE_DOMAIN_H
#define OVT_SRC_METRICS_NORMALIZE_DOMAIN_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "ovt/abi/metric_v1.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics {

// ---- (c) transfer functions (transfer.cpp) ----------------------------------------------------------------

enum class Eotf : uint8_t { Pq, Hlg, Bt1886, Srgb };

// The EOTF OVT's own kernels apply to an H.273 transfer code: 16 → PQ, 18 → HLG, 13 → sRGB, 1/6/14/15 → BT.1886;
// nullopt for any other code (the RGB plan converts those to transfer 1 through zimg first, #1314).
[[nodiscard]] std::optional<Eotf> eotf_for_transfer(uint8_t transfer) noexcept;

// PQ (ST 2084): E' ∈ [0,1] ↔ absolute luminance in cd/m² (L/10000 normalisation inside).
[[nodiscard]] double pq_eotf(double e) noexcept;
[[nodiscard]] double pq_inverse_eotf(double nits) noexcept;
// HLG inverse OETF: E' ∈ [0,1] → scene-linear E ∈ [0,1].
[[nodiscard]] double hlg_inverse_oetf(double e) noexcept;
// HLG OOTF on scene-linear R,G,B in place: X = α·Ys^(γ−1)·X + β with α = Lw − Lb, β = Lb.
void hlg_ootf(double& r, double& g, double& b, double lw, double lb, double gamma) noexcept;
// The HLG system gamma for a display peak Lw: 1.2 + 0.42·log10(Lw/1000).
[[nodiscard]] double hlg_gamma_for_peak(double lw) noexcept;
// BT.1886: L = a·max(E' + b, 0)^2.4.
[[nodiscard]] double bt1886_eotf(double e, double lw, double lb) noexcept;
// sRGB (IEC 61966-2-1) scaled to Lw.
[[nodiscard]] double srgb_eotf(double e, double lw) noexcept;

// Float plane kernels, `n` samples, `in == out` allowed. The *_scalar versions compute each sample in double; the
// dispatched versions use the Highway kernels of transfer_hwy.cpp (hwy::Exp/Log from contrib/math), which agree with
// the scalar ones within float32 precision (1e-4 relative at worst, see transfer_hwy.cpp).
void pq_eotf_plane(const float* in, float* out, size_t n) noexcept;
void pq_inverse_eotf_plane(const float* in, float* out, size_t n) noexcept;
// The BT.1886, sRGB and HLG EOTFs of a plane (HLG: inverse OETF and OOTF on three planes in place), on double lanes
// of the same Highway dispatch (#1767). Each sample is the result of bt1886_eotf(), srgb_eotf() or
// hlg_inverse_oetf() + hlg_ootf() above, up to one float ulp on the rare sample near a rounding boundary.
void bt1886_eotf_plane(const float* in, float* out, size_t n, double lw, double lb) noexcept;
void srgb_eotf_plane(const float* in, float* out, size_t n, double lw) noexcept;
void hlg_eotf_planes(float* r, float* g, float* b, size_t n, double lw, double lb, double gamma) noexcept;
void pq_eotf_plane_scalar(const float* in, float* out, size_t n) noexcept;
void pq_inverse_eotf_plane_scalar(const float* in, float* out, size_t n) noexcept;

// ---- (e) PU21 banding_glare (pu21.cpp) --------------------------------------------------------------------

// V = max(p7·(((p1 + p2·Yc^p4)/(1 + p3·Yc^p4))^p5 − p6), 0) with Yc = clamp(Y, 0.005, 10000) (#1313 adds the max).
[[nodiscard]] double pu21_encode(double nits) noexcept;
void pu21_plane(const float* in, float* out, size_t n) noexcept;
void pu21_plane_scalar(const float* in, float* out, size_t n) noexcept;
// The PU21-PSNR/SSIM peak P_pu is 256, the literal of gfxdisp/pu21 pu21_metric.m (§9.2.5 (e), #1313); WI-4.301
// records it as "peak": 256 and uses it for the SSIM C1/C2.
inline constexpr double kPu21PsnrPeak = 256.0;

// ---- (b), (d) matrices (matrices.cpp) ---------------------------------------------------------------------

using Mat3 = std::array<double, 9>;  // row-major

[[nodiscard]] const Mat3& bt709_to_bt2020() noexcept;
[[nodiscard]] const Mat3& bt2020_to_bt709() noexcept;
[[nodiscard]] const Mat3& bt709_to_xyz() noexcept;
[[nodiscard]] const Mat3& bt2020_to_xyz() noexcept;

// True for the matrices OVT converts itself: 0 (GBR), 1 (BT.709), 9 (BT.2020 NCL).
[[nodiscard]] bool own_ycbcr_matrix(uint8_t matrix) noexcept;

// One 4:4:4 (or 4:0:0) picture of integer code values as the CodeValue step delivers it.
struct CodePlanes {
  std::array<const uint8_t*, 3> data{};
  std::array<ptrdiff_t, 3> stride{};
  uint32_t width = 0, height = 0;
  uint8_t planes = 3;
  uint8_t bit_depth = 8;
  uint8_t sample_bytes = 1;
  uint8_t matrix = 1;  // 0, 1 or 9
  bool full_range = false;
  bool float_rgb = false;  // float32 G'B'R' planes (matrix-0 order, as the pipeline stores zimg's RGB output) in
                           // [0,1] from zimg (matrix outside 0/1/9, #1314); matrix ignored
};

// (a) + (b): code values → R'G'B' ∈ [0,1] (clamped, as for every RGB-like domain), written as three tightly packed
// float planes of width·height samples. A 4:0:0 picture gives R' = G' = B' = Y'; float_rgb planes are only clamped.
void code_to_rgb_prime(const CodePlanes& in, std::array<float*, 3> rgb) noexcept;

// The Y'CbCr → R'G'B' constants of one picture (range map of §9.2.5 (a) and the H.273 Eq. 38-40 coefficients) and the
// Highway row kernel of matrices_hwy.cpp that code_to_rgb_prime uses for 8- and 16-bit three-plane pictures (#1737);
// `sample_bytes` is 1 or 2. Same results as the scalar loop in matrices.cpp.
struct YccParams {
  double y_off, y_scale, c_off, c_scale, cr_r, cb_g, cr_g, cb_b;
};
void ycc_row_hwy(const uint8_t* y, const uint8_t* cb, const uint8_t* cr, uint8_t sample_bytes, float* r, float* g,
                 float* b, size_t width, const YccParams& params) noexcept;

// ---- (f) ICtCp (ictcp.cpp) --------------------------------------------------------------------------------

// Linear BT.2020 R,G,B in cd/m² (negative values clamped to 0) → I, Ct, Cp.
[[nodiscard]] std::array<double, 3> ictcp_from_linear(double r, double g, double b) noexcept;
// The same on three float planes in place (R → I, G → Ct, B → Cp).
void ictcp_planes(std::array<float*, 3> rgb, size_t n) noexcept;
// ΔE_ITP = 720·sqrt(ΔI² + 0.25·ΔCt² + ΔCp²) (BT.2124 Eq. 1).
[[nodiscard]] double delta_e_itp(const std::array<double, 3>& a, const std::array<double, 3>& b) noexcept;

// ---- Display model (display_model.cpp) --------------------------------------------------------------------

// The `display_model` object of a resolved NormalizationConfig.
struct DisplayModelConfig {
  std::string preset = "auto";
  std::optional<double> peak_nits, black_nits, hlg_system_gamma;
  bool clip_to_peak = false;
};

// A resolved display model: the preset name `auto` resolved to, and the parameters the EOTF uses.
struct DisplayModel {
  std::string preset = "bt1886_100";
  double peak_nits = 100.0;
  double black_nits = 0.1;
  double hlg_gamma = 1.2;
  bool clip_to_peak = false;
};

[[nodiscard]] Result<DisplayModelConfig> display_model_config_from_json(const nlohmann::json& resolved);

// A diagnostic raised while the pipeline was set up (reported by the job host, §9.10).
struct NormalizationNote {
  std::string code;  // e.g. "VQ-NORM-0001"
  std::string message;
};

// What resolve_display_model() reads about the reference stream.
struct DisplayModelInput {
  DisplayModelConfig config;
  uint8_t signalled_transfer = 1;          // as the stream signals it (2 = unspecified)
  uint8_t transfer = 1;                    // after colour.assume_unknown_as and the RGB plan's conversion
  uint32_t mdcv_max_luminance = 0;         // ST 2086, 0.0001 cd/m² units, 0 = absent
  bool assumed_transfer_explicit = false;  // the user's config sets colour.assume_unknown_as.transfer itself
};

// True when the user's NormalizationConfig text sets colour.assume_unknown_as.transfer (the schema default does not
// count, #1314 point 4). The caller passes the text before defaults are expanded.
[[nodiscard]] bool config_sets_assumed_transfer(std::string_view text);

// Resolves the display model by the presets table of §9.2.5 and the #1314 rulings. OVT_E_UNSUPPORTED with
// "VQ-HDR-0001" when the preset is auto, no peak_nits is given, the signalled transfer is 2 and the transfer was not
// assumed explicitly; OVT_E_INVALID_ARG for an unknown preset or black_nits >= peak_nits. A named preset whose EOTF
// family differs from the stream's appends a VQ-HDR-0003 warning to `notes`.
// Parameters come only from presets, overrides apply on every preset, γ from the resolved Lw (§9.2.5, #1314).
[[nodiscard]] Result<DisplayModel> resolve_display_model(const DisplayModelInput& in,
                                                         std::vector<NormalizationNote>* notes);

// Writes the resolved display model (preset, peak_nits, black_nits, hlg_system_gamma, clip_to_peak) into a resolved
// NormalizationConfig, as MetricsResult.normalization echoes it (#1314 point 2).
void write_resolved_display_model(nlohmann::json& resolved, const DisplayModel& m);

// ---- Step 7 on one picture --------------------------------------------------------------------------------

// True for the domains that need 4:4:4 RGB (LinearLight, PU21, ICtCp, ModelRGB).
[[nodiscard]] constexpr bool domain_needs_rgb(uint8_t domain) noexcept {
  return domain != OVT_METRIC_DOMAIN_CODE_VALUE;
}

// ---- (g) model_rgb (eetf.cpp, model_rgb.cpp) ---------------------------------------------------------------

// The BT.2390 EETF (ITU-R BT.2390 §5.4.1) from a source range [src_black, src_peak] to [dst_black, dst_peak] cd/m²,
// in PQ code values: the PQ codes of the source range, and minLum, maxLum and KS = 1.5·maxLum − 0.5 normalised to it.
struct Bt2390 {
  double src_lo = 0.0, src_range = 1.0, min_lum = 0.0, max_lum = 1.0, ks = 1.0;
};
[[nodiscard]] Bt2390 bt2390_params(double src_black, double src_peak, double dst_black, double dst_peak) noexcept;
// PQ code value in → PQ code value out. Inputs outside the source range are clipped to it.
[[nodiscard]] double bt2390_eetf(double e, const Bt2390& p) noexcept;
// R'G'B' ∈ [0, 1] (code_to_rgb_prime) of a stream with EOTF `eotf` and primaries 1 or 9 → model_rgb in place:
// 255·E' of BT.709 R'G'B', rounded half up unless `round` is false (§9.2.5 g; the tests compare the pre-rounding
// values). HDR (PQ, HLG) is tone-mapped by the BT.2390 EETF from the display model's [black_nits, peak_nits] to
// [0, 100] cd/m² and re-encoded with the inverse BT.1886 (Lw = 100, Lb = 0).
void model_rgb_planes(std::array<float*, 3> rgb, size_t n, Eotf eotf, uint8_t primaries, const DisplayModel& m,
                      bool round = true) noexcept;

// Converts a 4:4:4 code-value picture with colour description `color` into `domain` (LinearLight, PU21, ICtCp or
// ModelRGB) using the display model. The three float planes are written to `out` (resized), width·height samples
// each. The EOTF is the one of `color.transfer`; the model supplies Lw, Lb and γ (§9.2.5, #1314).
// OVT_E_UNSUPPORTED for a matrix, transfer or (PU21, ICtCp, ModelRGB) primaries the own kernels do not cover; the
// pipeline's RGB plan avoids those.
[[nodiscard]] Result<void> convert_to_domain(const CodePlanes& in, const ovt_ColorDescription& color, uint8_t domain,
                                             const DisplayModel& model, std::array<std::vector<float>, 3>& out);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_NORMALIZE_DOMAIN_H
