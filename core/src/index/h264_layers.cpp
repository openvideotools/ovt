// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// H.264 pictures of SVC enhancement layers and MVC non-base views (chapter 7 §7.3.9, §7.3.4 row 1), WI-4.111: the
// view order index of an MVC view_id, and the picture detection within one layer; 3D-AVC view components and their
// predicted slice headers (J.7.4.3.4 Tables J-1, J-2), WI-4.111b.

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

std::vector<uint8_t> LayerPictures::on_slice(uint32_t layer, bool depth, const syntax::h264::NalHeader& nal,
                                             const syntax::h264::SliceHeader& sh, uint32_t pic_order_cnt_type) {
  const size_t l = layer & 0xFFU;
  const size_t d = depth ? 1 : 0;
  note(layer, depth, sh);
  const PictureKey cur = PictureKey::of(nal, sh, pic_order_cnt_type);
  if (!open_[d][l]) {
    open_[d][l] = true;
    prev_[d][l] = cur;
    if (open_[1 - d][l]) {
      return {};  // the other view component of the view
    }
    return {0};
  }
  if ((nal.has_svc_extension && nal.svc.quality_id > 0) || (sh.avc_3d && sh.avc_3d_ext.predicted)) {
    return {};
  }
  std::vector<uint8_t> rules = picture_rules(prev_[d][l], cur);
  prev_[d][l] = cur;
  return rules;
}

void LayerPictures::note(uint32_t layer, bool depth, const syntax::h264::SliceHeader& sh) noexcept {
  Source s;
  s.valid = true;
  s.layer = layer;
  s.frame_num = sh.frame_num;
  s.field_pic_flag = sh.field_pic_flag;
  s.bottom_field_flag = sh.bottom_field_flag;
  s.idr_pic_id = sh.idr_pic_id;
  s.pic_order_cnt_lsb = sh.pic_order_cnt_lsb;
  s.delta_pic_order_cnt_bottom = sh.delta_pic_order_cnt_bottom;
  s.delta_pic_order_cnt = sh.delta_pic_order_cnt;
  s.structure = sh.structure;
  const size_t d = depth ? 1 : 0;
  last_[d] = s;
  if (layer == 0 && !voidx0_[d].valid) {
    voidx0_[d] = s;
  }
}

bool LayerPictures::fill_predicted(uint32_t layer, bool depth, syntax::h264::SliceHeader& sh) const noexcept {
  const size_t d = depth ? 1 : 0;
  const Source* src = nullptr;
  switch (sh.avc_3d_ext.pre_slice_header_src) {
    case 1:  // the previous view component with the same DepthFlag
      src = &last_[d];
      break;
    case 2:  // the view component of the same view with the other DepthFlag
      src = last_[1 - d].layer == layer ? &last_[1 - d] : nullptr;
      break;
    case 3:  // view order index 0 with the same DepthFlag
      src = &voidx0_[d];
      break;
    default:
      break;
  }
  if (src == nullptr || !src->valid) {
    return false;
  }
  sh.frame_num = src->frame_num;
  sh.field_pic_flag = src->field_pic_flag;
  sh.bottom_field_flag = src->bottom_field_flag;
  sh.idr_pic_id = src->idr_pic_id;
  sh.pic_order_cnt_lsb = src->pic_order_cnt_lsb;
  sh.delta_pic_order_cnt_bottom = src->delta_pic_order_cnt_bottom;
  sh.delta_pic_order_cnt = src->delta_pic_order_cnt;
  sh.structure = src->structure;
  return true;
}

}  // namespace ovt::index::h264
