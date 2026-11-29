// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// H.264 pictures of SVC enhancement layers and MVC non-base views (chapter 7 §7.3.9, §7.3.4 row 1), WI-4.111: the
// view order index of an MVC view_id, and the picture detection within one layer.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "h264_index.h"

namespace ovt::index::h264 {

int32_t view_order_index(const syntax::h264::SubsetSps& subset, uint32_t view_id) noexcept {
  using syntax::h264::SubsetSpsExtension;
  if (subset.extension != SubsetSpsExtension::Mvc && subset.extension != SubsetSpsExtension::Mvcd &&
      subset.extension != SubsetSpsExtension::Mvcd3dAvc) {
    return -1;
  }
  const std::vector<uint32_t>& ids = subset.mvc.view_id;
  for (size_t i = 0; i < ids.size(); ++i) {
    if (ids[i] == view_id) {
      return static_cast<int32_t>(i);
    }
  }
  return -1;
}

std::vector<uint8_t> LayerPictures::on_slice(uint32_t layer, const syntax::h264::NalHeader& nal,
                                             const syntax::h264::SliceHeader& sh, uint32_t pic_order_cnt_type) {
  const size_t l = layer & 0xFFU;
  const PictureKey cur = PictureKey::of(nal, sh, pic_order_cnt_type);
  if (!open_[l]) {
    open_[l] = true;
    prev_[l] = cur;
    return {0};
  }
  if (nal.has_svc_extension && nal.svc.quality_id > 0) {
    return {};
  }
  std::vector<uint8_t> rules = picture_rules(prev_[l], cur);
  prev_[l] = cur;
  return rules;
}

}  // namespace ovt::index::h264
