// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// HRD buffer model (chapter 7 §7.4.8, WI-4.112): the CPB arrival / removal trace of H.264 / H.265 Annex C as a
// post-pass over a finished StreamIndex (module-internal; the C API is ovt_index_hrd_trace() in ovt/hrd.h). HrdModel
// is the arithmetic of items 1–8 in 90 kHz ticks; build_hrd_trace() feeds it from the index and the file's SEIs.

#ifndef OVT_INDEX_HRD_MODEL_H
#define OVT_INDEX_HRD_MODEL_H

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt_model_generated.h"

namespace ovt::index {

/// The options of ovt_HrdOptions (chapter 12 §12.2.21 flags).
struct HrdOptions {
  int sched_sel_idx = 0;
  bool nal_hrd = true;                          // true = type II with the NAL HRD; false = type I with the VCL HRD
  int64_t initial_removal_delay_override = -1;  // 90 kHz ticks; -1 = none
};

/// Thrown when the stream cannot be modelled; `code` is "DEC-HRD-0001" (AV1) or "SYN-HRD-0001" (no
/// hrd_parameters() of the requested kind, or sched_sel_idx beyond cpb_cnt_minus1). The C API maps it to
/// OVT_E_UNSUPPORTED.
struct HrdUnsupported : std::runtime_error {
  HrdUnsupported(std::string code_, const std::string& message) : std::runtime_error(message), code(std::move(code_)) {}
  std::string code;
};

/// a * b / c rounded to nearest (half up), exact in 128-bit intermediate arithmetic. c must be > 0.
[[nodiscard]] uint64_t muldiv64(uint64_t a, uint64_t b, uint64_t c) noexcept;
/// Ceil(a * b / c), exact in 128-bit intermediate arithmetic. c must be > 0.
[[nodiscard]] uint64_t muldiv64_ceil(uint64_t a, uint64_t b, uint64_t c) noexcept;

/// The hrd_parameters() values an access unit is modelled with (§7.4.8 "Variables"); may change at a new coded
/// video sequence.
struct HrdParams {
  uint64_t bit_rate = 0;           // BitRate[SchedSelIdx], bits per second
  uint64_t cpb_size = 0;           // CpbSize[SchedSelIdx], bits
  bool cbr = false;                // cbr_flag[SchedSelIdx]
  bool low_delay = false;          // low_delay_hrd_flag
  uint32_t num_units_in_tick = 1;  // tc = num_units_in_tick / time_scale seconds
  uint32_t time_scale = 90000;
  uint32_t cpb_removal_delay_bits = 24;  // cpb_removal_delay_length_minus1 + 1 (au_cpb_removal_delay_… for H.265)
  bool sub_pic_hrd = false;              // H.265 sub_pic_hrd_params_present_flag (decoding-unit level not modelled)
};

/// One access unit as the model sees it.
struct HrdAuInput {
  uint32_t decode_index = 0;
  uint64_t bits = 0;  // b(n) for the selected conformance type
  HrdParams params;
  bool buffering_period = false;  // carries a buffering_period SEI (first access unit of a buffering period)
  // buffering_period values of the selected hrd_parameters() and SchedSelIdx, 90 kHz ticks (used when
  // buffering_period is true):
  uint64_t initial_cpb_removal_delay = 0;
  uint64_t initial_cpb_removal_delay_offset = 0;
  bool concatenation_flag = false;                 // H.265 D.3.2
  uint32_t au_cpb_removal_delay_delta_minus1 = 0;  // H.265 D.3.2
  // pic_timing:
  bool pic_timing = false;                   // carries a pic_timing SEI with the CPB delays
  uint32_t cpb_removal_delay = 0;            // the field as coded (wraps at 2^cpb_removal_delay_bits); for H.265 the
                                             // au_cpb_removal_delay_minus1 field, i.e. AuCpbRemovalDelayVal - 1
  bool cpb_removal_delay_is_minus1 = false;  // H.265: AuCpbRemovalDelayVal = cpb_removal_delay + 1
  bool non_discardable = true;  // H.265 C.2.3 prevNonDiscardablePic candidate (TemporalId 0, not RASL/RADL/SLNR)
};

/// One HrdPoint of the trace.
struct HrdPointOut {
  uint32_t decode_index = 0;
  uint64_t init_arrival_time_90k = 0;
  uint64_t final_arrival_time_90k = 0;
  uint64_t removal_time_90k = 0;
  uint64_t cpb_fullness_bits = 0;
  bool overflow = false;
  bool underflow = false;
};

struct HrdDiagnostic {
  fb::Severity severity = fb::Severity::Error;
  std::string code;
  std::string message;
  std::string spec_ref;
};

struct HrdResult {
  std::vector<HrdPointOut> points;
  std::vector<HrdDiagnostic> diagnostics;
  uint32_t overflow_count = 0;
  uint32_t underflow_count = 0;
  HrdParams params;  // of the first modelled access unit
  bool has_params = false;
};

/// The arithmetic of §7.4.8 over access units in decode order. Access units before the first buffering period
/// are left out (a pic_timing without a buffering period raises DEC-HRD-0002 once per gap); access units without a
/// pic_timing inside a period are left out with DEC-HRD-0002 too.
class HrdModel {
 public:
  explicit HrdModel(int64_t initial_removal_delay_override = -1) : override_(initial_removal_delay_override) {}
  void add(const HrdAuInput& au);
  [[nodiscard]] HrdResult finish();

 private:
  struct Point {
    uint64_t removal = 0;
    uint64_t bits = 0;
  };
  [[nodiscard]] uint64_t init_delay(const HrdAuInput& au) const;
  [[nodiscard]] static uint64_t tc_ticks(const HrdParams& p, uint64_t units);
  void diag(fb::Severity severity, std::string code, std::string message, std::string spec_ref);

  int64_t override_;
  HrdResult result_;
  bool started_ = false;       // the HRD was initialised (first buffering period seen)
  bool gap_reported_ = false;  // DEC-HRD-0002 raised for the current run of unmodelled access units
  bool sub_pic_reported_ = false;
  // previous modelled access unit
  uint64_t prev_t_af_ = 0;
  uint64_t prev_t_rn_ = 0;
  uint64_t prev_delay_ = 0;  // unwrapped cpb_removal_delay of the previous access unit (same base as the next one)
  // buffering periods
  uint64_t t_rn_nb_ = 0;             // t_r,n(n_b): nominal removal time of the first access unit of the current period
  uint64_t t_rn_nb_prev_ = 0;        // t_r,n(n_b,prev)
  uint64_t period_init_delay_ = 0;   // initial_cpb_removal_delay of the current period (override applied)
  uint64_t period_init_offset_ = 0;  // initial_cpb_removal_delay_offset of the current period
  bool have_non_discardable_ = false;
  uint64_t t_rn_non_discardable_ = 0;  // t_r,n(prevNonDiscardablePic), H.265 C.2.3
  std::vector<Point> pending_;         // access units in the CPB (removal time still ahead), decode order
};

/// Test hook (acceptance test 4): edits the per-access-unit bit counts before the trace is computed. Index i is the
/// i-th access unit that build_hrd_trace() hands to the model, in decode order.
using HrdSizeMutator = std::function<void(std::vector<uint64_t>& bits)>;

/// Builds the HrdTrace FlatBuffer (chapter 6 §6.3) of `index`, which must have been built from `file`.
/// `byte_stream` is true for Annex B input: type-II counts then include the start codes (prefix_span).
/// Throws HrdUnsupported (DEC-HRD-0001 / SYN-HRD-0001), io::IoError, std::bad_alloc.
[[nodiscard]] std::vector<uint8_t> build_hrd_trace(const fb::StreamIndex& index, const io::RandomAccessFile& file,
                                                   const HrdOptions& opts, bool byte_stream,
                                                   const HrdSizeMutator& mutate = {});

}  // namespace ovt::index

#endif  // OVT_INDEX_HRD_MODEL_H
