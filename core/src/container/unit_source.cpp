// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// unit_source_policy() (chapter 08 §8.1.1 rule 4). WI-1.131 delivers it for the container-backed ovt_Stream; WI-1.233
// names the same file for the plugin host's codec_private path.

#include "container/unit_source.h"

namespace ovt::container {

UnitSourcePolicy unit_source_policy(Format format) noexcept {
  switch (format) {
    case Format::Isobmff:
    case Format::Ivf:
    case Format::AnnexB:
    case Format::Obu:
    case Format::Ebml:  // WI-4.215b (#1358): Matroska and MPEG-TS read their units through their own readers
    case Format::Mpegts:
      return UnitSourcePolicy::OwnReader;
    case Format::Mxf:
      return UnitSourcePolicy::Libavformat;
    default:
      return UnitSourcePolicy::None;
  }
}

std::string_view policy_name(UnitSourcePolicy policy) noexcept {
  switch (policy) {
    case UnitSourcePolicy::OwnReader:
      return "own reader";
    case UnitSourcePolicy::Libavformat:
      return "libavformat";
    default:
      return "none";
  }
}

}  // namespace ovt::container
