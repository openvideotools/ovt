// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.472a (FR-HDR-005): the colour override without a GPU. The rules of color_override.h (what each field offers,
// the description it produces, the colour-override view of a frame with its generation, source and Dolby Vision rule)
// and the HdrView side of the Display tab (setters that ignore values a field does not offer, the badge text, Clear
// and Reset). The rendered pixels are ovt_tests_app_picture's WI-1.472a cases.

#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <cstdint>
#include <memory>

#include "color_override.h"
#include "models/hdr_metadata_model.h"
#include "picture_frame.h"

namespace {

using ovt::app::ColorField;
using ovt::app::ColorOverride;
using ovt::app::PictureFrame;

ovt_ColorDescription pq_bt2020() {
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  c.primaries = 9;
  c.transfer = 16;
  c.matrix = 9;
  c.full_range = 0;
  c.chroma_siting = 3;
  c.chroma_format = 1;
  c.bit_depth = 10;
  c.max_cll = 1000;
  return c;
}

}  // namespace

TEST_CASE("WI-1.472a: each field offers the #1369 values and nothing else", "[fast][gui]") {
  CHECK(ovt::app::color_choices(ColorField::Matrix).size() == 3);
  CHECK(ovt::app::color_choices(ColorField::Range).size() == 2);
  CHECK(ovt::app::color_choices(ColorField::Primaries).size() == 6);
  CHECK(ovt::app::color_choices(ColorField::Transfer).size() == 6);
  CHECK(ovt::app::color_choice_valid(ColorField::Matrix, 6));
  CHECK(ovt::app::color_choice_valid(ColorField::Matrix, ColorOverride::kFromFile));
  CHECK_FALSE(ovt::app::color_choice_valid(ColorField::Matrix, 14));  // ICtCp is not offered
  CHECK_FALSE(ovt::app::color_choice_valid(ColorField::Range, 2));
  CHECK(ovt::app::color_choice_valid(ColorField::Transfer, 18));
  CHECK(ovt::app::color_code_label(ColorField::Matrix, 6) == QStringLiteral("BT.601"));
  CHECK(ovt::app::color_code_label(ColorField::Range, 1) == QStringLiteral("full"));
  // A file's code that is not offered still gets its H.273 name for "From file (…)".
  CHECK(ovt::app::color_code_label(ColorField::Primaries, 2) == QStringLiteral("Unspecified"));
  CHECK(ovt::app::color_code_label(ColorField::Transfer, 14) == QStringLiteral("BT.2020 (10-bit)"));
  CHECK(ovt::app::color_code_label(ColorField::Matrix, 200) == QStringLiteral("code 200"));
}

TEST_CASE("WI-1.472a: the override replaces only the fields set, and the summary names them in tab order",
          "[fast][gui]") {
  const ovt_ColorDescription file = pq_bt2020();
  const ColorOverride none;
  CHECK_FALSE(none.active());
  const ovt_ColorDescription same = ovt::app::apply_color_override(file, none);
  CHECK(same.matrix == 9);
  CHECK(same.transfer == 16);
  CHECK(ovt::app::color_override_summary(none).isEmpty());

  ColorOverride o;
  o.transfer = 1;
  o.range = 1;
  CHECK(o.active());
  const ovt_ColorDescription out = ovt::app::apply_color_override(file, o);
  CHECK(out.transfer == 1);
  CHECK(out.full_range == 1);
  CHECK(out.primaries == 9);  // from the file
  CHECK(out.matrix == 9);
  CHECK(out.max_cll == 1000);  // static metadata stays the file's
  CHECK(out.bit_depth == 10);
  CHECK(ovt::app::color_override_summary(o) == QStringLiteral("range full, transfer BT.709"));
}

// C1, C3 of the #1369 ruling: a view of the same samples under a new generation that keeps its source alive, with
// the Dolby Vision RPU dropped for any field; clearing makes another view, never the file's generation again.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.472a: the colour-override view shares the samples, keeps them alive and moves the generation on",
          "[fast][gui]") {
  ovt_ColorDescription file = pq_bt2020();
  file.has_dolby_vision = 1;
  std::shared_ptr<PictureFrame> decoded = ovt::app::make_picture_frame(16, 8, file);
  REQUIRE(decoded != nullptr);
  static const std::array<std::uint8_t, 4> kRpu{1, 2, 3, 4};
  decoded->picture.dovi_rpu = kRpu.data();
  decoded->picture.dovi_rpu_len = kRpu.size();
  const void* luma = decoded->picture.planes[0].data;
  const std::uint64_t g0 = decoded->picture.generation;
  const std::weak_ptr<const PictureFrame> alive = decoded;

  ColorOverride o;
  o.range = 1;  // not the matrix: any field drops the RPU (C3)
  std::shared_ptr<const PictureFrame> view = ovt::app::with_color_override(decoded, o);
  decoded.reset();
  REQUIRE(view != nullptr);
  CHECK_FALSE(alive.expired());  // the view keeps the decoded samples
  CHECK(view->color_overridden);
  CHECK(view->picture.planes[0].data == luma);
  CHECK(view->planes.at(0).empty());
  CHECK(view->picture.generation > g0);
  CHECK(view->picture.color.full_range == 1);
  CHECK(view->picture.dovi_rpu == nullptr);
  CHECK(view->picture.dovi_rpu_len == 0);
  CHECK(&ovt::app::owning_frame(*view) == view->source.get());
  CHECK(ovt::app::owning_frame(*view).picture.color.full_range == 0);  // the file's own description

  // A view of a view is a view of the decoded frame, not a chain.
  const std::shared_ptr<const PictureFrame> cleared = ovt::app::with_color_override(view, ColorOverride{});
  CHECK(cleared->source == view->source);
  CHECK_FALSE(cleared->color_overridden);
  CHECK(cleared->picture.generation > view->picture.generation);
  CHECK(cleared->picture.color.full_range == 0);
  CHECK(cleared->picture.dovi_rpu == kRpu.data());  // no override: the RPU applies again
  CHECK(ovt::app::with_color_override(nullptr, o) == nullptr);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.472a: HdrView's override fields, badge text, Clear and Reset", "[fast][gui]") {
  ovt::app::HdrViewSettings view;
  const QSignalSpy changed(&view, &ovt::app::HdrViewSettings::changed);
  CHECK_FALSE(view.color_override_active());
  view.set_matrix_override(14);  // not offered: ignored
  CHECK(view.matrix_override() == -1);
  CHECK(changed.empty());
  view.set_matrix_override(6);
  view.set_range_override(1);
  CHECK(changed.size() == 2);
  CHECK(view.color_override_active());
  CHECK(view.color_override_text() == QStringLiteral("matrix BT.601, range full"));
  CHECK(view.property("colorOverrideText").toString() == QStringLiteral("matrix BT.601, range full"));

  const QVariantList choices = view.colorChoices(QStringLiteral("range"));
  REQUIRE(choices.size() == 2);
  CHECK(choices.at(1).toMap().value(QStringLiteral("code")).toInt() == 1);
  CHECK(choices.at(1).toMap().value(QStringLiteral("label")).toString() == QStringLiteral("full"));
  CHECK(view.colorChoices(QStringLiteral("gamma")).isEmpty());
  CHECK(view.colorLabel(QStringLiteral("primaries"), 9) == QStringLiteral("BT.2020"));

  view.clearColorOverride();
  CHECK_FALSE(view.color_override_active());
  CHECK(view.range_override() == -1);
  const auto after_clear = changed.size();
  view.clearColorOverride();  // nothing to clear: no signal
  CHECK(changed.size() == after_clear);

  view.set_transfer_override(16);
  view.setProperty("toneMap", 2);
  view.reset();
  CHECK(view.transfer_override() == -1);
  CHECK(view.property("toneMap").toInt() == 0);
}
