// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The user's colour override (chapter 4 FR-HDR-005, rung 3 of FR-HDR-001; WI-1.472a): matrix, range, primaries and
// transfer chosen in the HDR panel's Display tab replace the decoded picture's own colour description for display.
// The main window's PictureHost shows with_color_override() of each decoded frame: a view of the same samples under
// a new generation, so the planes are uploaded again but never decoded again. The HDR monitor window follows that
// view, and everything the surface derives from the description (the picture, the plane views, pick(), measure(),
// export_png()'s tags) follows it. The file's own values (HdrMetadata, the Metadata tab, core and CLI output, slot B)
// never change: rung 3 is a display-time override and never part of the ovt_ColorDescription core reports.
//
// SPEC-ASSUMPTION(#1369): the values offered, the Dolby Vision rule and the lifetime (cleared on a change of file and
// on an A/B swap, never saved) are the answer proposed on #1369 for WI-1.472 (comment 7994076855) with Reviewer D's
// ruling (comment 7994130549).

#ifndef OVT_APP_COLOR_OVERRIDE_H
#define OVT_APP_COLOR_OVERRIDE_H

#include <QString>

#include <cstdint>
#include <memory>
#include <span>

#include "ovt/color.h"

namespace ovt::app {

struct PictureFrame;

enum class ColorField : std::uint8_t { Matrix, Range, Primaries, Transfer };

// One entry of a field's combo: the H.273 code (range: 0 limited, 1 full) and its short label.
struct ColorChoice {
  int code = 0;
  const char* label = "";
};

// Each field is kFromFile (-1) or one of the codes of color_choices(field).
struct ColorOverride {
  static constexpr int kFromFile = -1;
  int matrix = kFromFile;
  int range = kFromFile;
  int primaries = kFromFile;
  int transfer = kFromFile;

  [[nodiscard]] bool active() const noexcept {
    return matrix != kFromFile || range != kFromFile || primaries != kFromFile || transfer != kFromFile;
  }
  friend bool operator==(const ColorOverride&, const ColorOverride&) = default;
};

// The values a field offers, in combo order (without "From file").
[[nodiscard]] std::span<const ColorChoice> color_choices(ColorField field) noexcept;

// True when `code` is one of color_choices(field) (or kFromFile).
[[nodiscard]] bool color_choice_valid(ColorField field, int code) noexcept;

// The short label of a code: the choice label when offered, otherwise the H.273 name ("Unspecified", …) or
// "code N". Range: "limited" / "full".
[[nodiscard]] QString color_code_label(ColorField field, int code);

// `color` with the overridden fields replaced; the rest (bit depth, siting, static HDR metadata, Dolby Vision
// presence) is the file's own.
[[nodiscard]] ovt_ColorDescription apply_color_override(const ovt_ColorDescription& color, const ColorOverride& o);

// The picture PictureHost shows for `frame` under `o` (C1 of the #1369 ruling): a view of the samples of `frame`'s
// owning frame (kept alive by it) with apply_color_override()'s description and a new generation, also when `o` is
// empty (a cleared override never returns to an earlier generation, §10.2.1). Any overridden field drops the Dolby
// Vision RPU, which reshapes into its own description (chapter 10 §10.3.7). nullptr for nullptr.
[[nodiscard]] std::shared_ptr<const PictureFrame> with_color_override(const std::shared_ptr<const PictureFrame>& frame,
                                                                      const ColorOverride& o);

// "range full, matrix BT.601" in the field order of the Display tab; "" without an override.
[[nodiscard]] QString color_override_summary(const ColorOverride& o);

}  // namespace ovt::app

#endif  // OVT_APP_COLOR_OVERRIDE_H
