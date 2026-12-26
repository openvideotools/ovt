// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "color_override.h"

#include <QStringList>

#include <algorithm>
#include <array>
#include <string_view>

#include "picture_frame.h"
#include "syntax/common/h273_names.h"

namespace ovt::app {

namespace {

// SPEC-ASSUMPTION(#1369): FR-HDR-005 lists the matrices; the primaries and transfers are the ones a mislabelled
// SDR, P3 or HDR file needs most often.
constexpr std::array<ColorChoice, 3> kMatrices{{{6, "BT.601"}, {1, "BT.709"}, {9, "BT.2020-NCL"}}};
constexpr std::array<ColorChoice, 2> kRanges{{{0, "limited"}, {1, "full"}}};
constexpr std::array<ColorChoice, 6> kPrimaries{
    {{1, "BT.709"}, {5, "BT.601-625"}, {6, "BT.601-525"}, {9, "BT.2020"}, {11, "DCI-P3"}, {12, "Display P3"}}};
constexpr std::array<ColorChoice, 6> kTransfers{
    {{1, "BT.709"}, {13, "sRGB"}, {4, "gamma 2.2"}, {8, "linear"}, {16, "PQ"}, {18, "HLG"}}};

const char* field_name(ColorField field) {
  switch (field) {
    case ColorField::Matrix:
      return "matrix";
    case ColorField::Range:
      return "range";
    case ColorField::Primaries:
      return "primaries";
    case ColorField::Transfer:
      return "transfer";
  }
  return "";
}

std::string_view h273_name(ColorField field, int code) {
  const auto c = static_cast<std::uint32_t>(code);
  switch (field) {
    case ColorField::Matrix:
      return syntax::h273_matrix_coefficients_name(c);
    case ColorField::Primaries:
      return syntax::h273_colour_primaries_name(c);
    case ColorField::Transfer:
      return syntax::h273_transfer_characteristics_name(c);
    case ColorField::Range:
      break;
  }
  return {};
}

}  // namespace

std::span<const ColorChoice> color_choices(ColorField field) noexcept {
  switch (field) {
    case ColorField::Matrix:
      return kMatrices;
    case ColorField::Range:
      return kRanges;
    case ColorField::Primaries:
      return kPrimaries;
    case ColorField::Transfer:
      return kTransfers;
  }
  return {};
}

bool color_choice_valid(ColorField field, int code) noexcept {
  if (code == ColorOverride::kFromFile) {
    return true;
  }
  const std::span<const ColorChoice> choices = color_choices(field);
  return std::any_of(choices.begin(), choices.end(), [code](const ColorChoice& c) { return c.code == code; });
}

QString color_code_label(ColorField field, int code) {
  for (const ColorChoice& c : color_choices(field)) {
    if (c.code == code) {
      return QString::fromLatin1(c.label);
    }
  }
  const std::string_view name = h273_name(field, code);
  if (!name.empty()) {
    return QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size()));
  }
  return QStringLiteral("code %1").arg(code);
}

ovt_ColorDescription apply_color_override(const ovt_ColorDescription& color, const ColorOverride& o) {
  ovt_ColorDescription out = color;
  if (o.matrix != ColorOverride::kFromFile) {
    out.matrix = static_cast<std::uint8_t>(o.matrix);
  }
  if (o.range != ColorOverride::kFromFile) {
    out.full_range = static_cast<std::uint8_t>(o.range != 0 ? 1 : 0);
  }
  if (o.primaries != ColorOverride::kFromFile) {
    out.primaries = static_cast<std::uint8_t>(o.primaries);
  }
  if (o.transfer != ColorOverride::kFromFile) {
    out.transfer = static_cast<std::uint8_t>(o.transfer);
  }
  return out;
}

std::shared_ptr<const PictureFrame> with_color_override(const std::shared_ptr<const PictureFrame>& frame,
                                                        const ColorOverride& o) {
  if (frame == nullptr) {
    return nullptr;
  }
  std::shared_ptr<const PictureFrame> base = frame->source != nullptr ? frame->source : frame;
  auto view = std::make_shared<PictureFrame>();
  view->picture = base->picture;  // plane pointers into base's samples
  view->picture.color = apply_color_override(base->picture.color, o);
  if (o.active()) {
    view->picture.dovi_rpu = nullptr;
    view->picture.dovi_rpu_len = 0;
  }
  view->picture.generation = next_picture_generation();
  view->color_overridden = o.active();
  view->source = std::move(base);
  return view;
}

QString color_override_summary(const ColorOverride& o) {
  QStringList parts;
  const std::array<std::pair<ColorField, int>, 4> fields{{{ColorField::Matrix, o.matrix},
                                                          {ColorField::Range, o.range},
                                                          {ColorField::Primaries, o.primaries},
                                                          {ColorField::Transfer, o.transfer}}};
  for (const auto& [field, code] : fields) {
    if (code != ColorOverride::kFromFile) {
      parts << QStringLiteral("%1 %2").arg(QString::fromLatin1(field_name(field)), color_code_label(field, code));
    }
  }
  return parts.join(QStringLiteral(", "));
}

}  // namespace ovt::app
