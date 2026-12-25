// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand decoders, group M: QuickTime-specific track and media boxes (chapter 08 §8.3.10, WI-1.216), from the public
// QuickTime File Format documentation and the CoreAudio `AudioChannelLayout` header documentation: `tapt/clef`,
// `prof`, `enof`; `gmhd/gmin` and `gmhd/text`; `wave` (`mp4a` placeholder, `enda`) and `chan`. The terminator box of
// `wave` (type 0x00000000, size 8) is recognised by the walker. `tcmi`, `load`, `clip`/`crgn`, `matt`/`kmat` and
// `glbl` are phase 4.
//
// Contract as in movie.cpp: the walker has read FullBox version/flags and `br` starts at the first field.

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "container/diagnostics.h"
#include "container/isobmff/box_context.h"
#include "container/isobmff/box_registry.h"
#include "container/isobmff/field_builder.h"
#include "ovt/cxx/bitreader.hpp"

namespace ovt::container::isobmff {

namespace {

constexpr std::string_view kQtff = "QTFF";

void stamp_spec_ref(FieldBuilder& fb, std::string_view ref, size_t first) {
  auto& fields = fb.node().fields;
  for (size_t i = first; i < fields.size(); ++i) {
    if (fields[i] && fields[i]->spec_ref.empty()) {
      fields[i]->spec_ref = std::string(ref);
    }
  }
}

bool known_version(FieldBuilder& fb, uint8_t max_version) {
  const int v = fb.node().version;
  if (v <= static_cast<int>(max_version)) {
    return true;
  }
  fb.diag(Severity::Warning, "CNT-1003",
          "unknown " + fb.node().fourcc + " version " + std::to_string(v) + "; fields not decoded");
  return false;
}

void check_trailing(FieldBuilder& fb) {
  if (const uint64_t extra = fb.reader().bits_left() / 8U; extra > 0) {
    fb.diag(Severity::Info, "CNT-1005", std::to_string(extra) + " unparsed trailing bytes in " + fb.node().fourcc);
  }
}

// ---- tapt children: clef, prof, enof ("Track Aperture Mode Dimensions") ---------------------------------------

uint64_t decode_aperture(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const size_t first = fb.node().fields.size();
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.fixed16_16("width", false);
  fb.fixed16_16("height", false);
  check_trailing(fb);
  stamp_spec_ref(fb, kQtff, first);
  return 0;
}

// ---- gmhd/gmin ("Base Media Info Atom") and gmhd/text ("Text Media Information") ------------------------------

std::string_view graphics_mode_name(uint32_t mode) {
  switch (mode) {
    case 0x00:
      return "copy";
    case 0x20:
      return "blend";
    case 0x24:
      return "transparent";
    case 0x40:
      return "dither copy";
    case 0x100:
      return "straight alpha";
    case 0x101:
      return "premul white alpha";
    case 0x102:
      return "premul black alpha";
    case 0x103:
      return "composition (dither copy)";
    case 0x104:
      return "straight alpha blend";
    default:
      return "";
  }
}

uint64_t decode_gmin(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const size_t first = fb.node().fields.size();
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint16_t mode = fb.u16("graphics_mode");
  if (const std::string_view name = graphics_mode_name(mode); !name.empty()) {
    fb.derived(name);
  }
  fb.array("opcolor", 3);
  for (uint32_t i = 0; i < 3; ++i) {
    fb.u16("opcolor[" + std::to_string(i) + "]");
  }
  fb.end();
  fb.i16("balance");
  fb.u16("reserved");
  check_trailing(fb);
  stamp_spec_ref(fb, kQtff, first);
  return 0;
}

uint64_t decode_gmhd_text(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const size_t first = fb.node().fields.size();
  fb.matrix("matrix");
  check_trailing(fb);
  stamp_spec_ref(fb, kQtff, first);
  return 0;
}

// ---- wave ("siDecompressionParam") children --------------------------------------------------------------------

// Children of `wave` without a registry row of their own: the `mp4a` (or other format) box is a placeholder of four
// zero bytes, not a sample entry. Other unlisted children get no fields.
uint64_t decode_wave_child(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  if (fb.node().fourcc != "mp4a") {
    return 0;
  }
  const size_t first = fb.node().fields.size();
  fb.reserved(32);
  check_trailing(fb);
  stamp_spec_ref(fb, kQtff, first);
  return 0;
}

uint64_t decode_enda(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const size_t first = fb.node().fields.size();
  const int16_t v = fb.i16("littleEndian");
  fb.derived(v != 0 ? "little-endian samples" : "big-endian samples");
  check_trailing(fb);
  stamp_spec_ref(fb, kQtff, first);
  return 0;
}

// ---- chan: CoreAudio AudioChannelLayout -------------------------------------------------------------------------

struct LayoutTag {
  uint32_t tag;  // (high 16 bits << 16) | channel count
  std::string_view name;
};

// kAudioChannelLayoutTag_*: the high 16 bits identify the layout, the low 16 bits the channel count.
constexpr auto kLayoutTags = std::to_array<LayoutTag>({
    {0x00000000, "UseChannelDescriptions"},
    {0x00010000, "UseChannelBitmap"},
    {(100U << 16U) | 1U, "Mono"},
    {(101U << 16U) | 2U, "Stereo"},
    {(102U << 16U) | 2U, "StereoHeadphones"},
    {(103U << 16U) | 2U, "MatrixStereo"},
    {(104U << 16U) | 2U, "MidSide"},
    {(105U << 16U) | 2U, "XY"},
    {(106U << 16U) | 2U, "Binaural"},
    {(107U << 16U) | 4U, "Ambisonic B-format"},
    {(108U << 16U) | 4U, "Quadraphonic"},
    {(109U << 16U) | 5U, "Pentagonal"},
    {(110U << 16U) | 6U, "Hexagonal"},
    {(111U << 16U) | 8U, "Octagonal"},
    {(112U << 16U) | 8U, "Cube"},
    {(113U << 16U) | 3U, "MPEG 3.0 A"},
    {(114U << 16U) | 3U, "MPEG 3.0 B"},
    {(115U << 16U) | 4U, "MPEG 4.0 A"},
    {(116U << 16U) | 4U, "MPEG 4.0 B"},
    {(117U << 16U) | 5U, "MPEG 5.0 A"},
    {(118U << 16U) | 5U, "MPEG 5.0 B"},
    {(119U << 16U) | 5U, "MPEG 5.0 C"},
    {(120U << 16U) | 5U, "MPEG 5.0 D"},
    {(121U << 16U) | 6U, "MPEG 5.1 A"},
    {(122U << 16U) | 6U, "MPEG 5.1 B"},
    {(123U << 16U) | 6U, "MPEG 5.1 C"},
    {(124U << 16U) | 6U, "MPEG 5.1 D"},
    {(125U << 16U) | 7U, "MPEG 6.1 A"},
    {(126U << 16U) | 8U, "MPEG 7.1 A"},
    {(127U << 16U) | 8U, "MPEG 7.1 B"},
    {(128U << 16U) | 8U, "MPEG 7.1 C"},
    {(129U << 16U) | 8U, "Emagic default 7.1"},
    {(130U << 16U) | 8U, "SMPTE DTV"},
    {(131U << 16U) | 3U, "ITU 2.1"},
    {(132U << 16U) | 4U, "ITU 2.2"},
    {(141U << 16U) | 6U, "AAC 6.0"},
    {(142U << 16U) | 7U, "AAC 6.1"},
    {(143U << 16U) | 7U, "AAC 7.0"},
    {(144U << 16U) | 8U, "AAC octagonal"},
});

struct ChannelLabel {
  uint32_t id;
  std::string_view name;
};

// kAudioChannelLabel_*.
constexpr auto kChannelLabels = std::to_array<ChannelLabel>({
    {0, "Unused"},
    {1, "Left"},
    {2, "Right"},
    {3, "Center"},
    {4, "LFE screen"},
    {5, "Left surround"},
    {6, "Right surround"},
    {7, "Left center"},
    {8, "Right center"},
    {9, "Center surround"},
    {10, "Left surround direct"},
    {11, "Right surround direct"},
    {12, "Top center surround"},
    {13, "Vertical height left"},
    {14, "Vertical height center"},
    {15, "Vertical height right"},
    {16, "Top back left"},
    {17, "Top back center"},
    {18, "Top back right"},
    {33, "Rear surround left"},
    {34, "Rear surround right"},
    {35, "Left wide"},
    {36, "Right wide"},
    {37, "LFE 2"},
    {38, "Left total"},
    {39, "Right total"},
    {40, "Hearing impaired"},
    {41, "Narration"},
    {42, "Mono"},
    {43, "Dialog-centric mix"},
    {44, "Center surround direct"},
    {45, "Haptic"},
    {0xFFFFFFFFU, "Unknown"},
});

std::string layout_tag_text(uint32_t tag) {
  for (const LayoutTag& t : kLayoutTags) {
    if (t.tag == tag) {
      return std::string(t.name) + ", " + std::to_string(tag & 0xFFFFU) + " channels";
    }
  }
  for (const LayoutTag& t : kLayoutTags) {
    if ((t.tag >> 16U) == (tag >> 16U)) {  // a known layout with another channel count
      return std::string(t.name) + ", " + std::to_string(tag & 0xFFFFU) + " channels";
    }
  }
  return "layout " + std::to_string(tag >> 16U) + ", " + std::to_string(tag & 0xFFFFU) + " channels";
}

std::string_view channel_label_name(uint32_t id) {
  for (const ChannelLabel& l : kChannelLabels) {
    if (l.id == id) {
      return l.name;
    }
  }
  if (id >= 200 && id <= 207) {
    return "Ambisonic or discrete channel";
  }
  if (id >= 0x10000U) {
    return "Discrete channel";
  }
  return "";
}

std::string float_text(uint32_t bits) {
  std::string s = std::to_string(std::bit_cast<float>(bits));
  while (s.size() > 3 && s.back() == '0' && s[s.size() - 2] != '.') {
    s.pop_back();
  }
  return s;
}

uint64_t decode_chan(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const size_t first = fb.node().fields.size();
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint32_t tag = fb.u32("mChannelLayoutTag");
  fb.derived(layout_tag_text(tag));
  fb.u32("mChannelBitmap");
  const uint32_t count = fb.u32("mNumberChannelDescriptions");
  fb.array("channel_descriptions", count);
  for (uint32_t i = 0; i < count; ++i) {
    const bool shown = FieldBuilder::materialise(i, count);
    if (shown) {
      fb.array_element("channel_description", i);
    }
    BitReader& r = fb.reader();
    if (shown) {
      const uint32_t label = fb.u32("mChannelLabel");
      if (const std::string_view name = channel_label_name(label); !name.empty()) {
        fb.derived(name);
      }
      fb.u32("mChannelFlags");
      for (const char* axis : {"mCoordinates[0]", "mCoordinates[1]", "mCoordinates[2]"}) {
        const uint32_t bits = fb.u32(axis);
        fb.derived(float_text(bits));
      }
      fb.end();
    } else {
      r.skip_bytes(20);
    }
  }
  fb.end();
  check_trailing(fb);
  stamp_spec_ref(fb, "CoreAudio AudioChannelLayout", first);
  return 0;
}

}  // namespace

OVT_BOX_DECODER("clef", "*/tapt", &decode_aperture)
OVT_BOX_DECODER("prof", "*/tapt", &decode_aperture)
OVT_BOX_DECODER("enof", "*/tapt", &decode_aperture)
OVT_BOX_DECODER("gmin", "*/gmhd", &decode_gmin)
OVT_BOX_DECODER("text", "*/gmhd", &decode_gmhd_text)
OVT_BOX_DECODER("wave/*", "*", &decode_wave_child)
OVT_BOX_DECODER("enda", "*/wave", &decode_enda)
OVT_BOX_DECODER("chan", "*", &decode_chan)

}  // namespace ovt::container::isobmff
