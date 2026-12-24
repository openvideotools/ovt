// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Key-rotation summary over EncryptionInfo.samples[] (chapter 08 §8.4.4 rule 7, WI-4.212b, #1309). Re-homed from
// the container module's internal cenc_report.h (WI-4.212a) over the FlatBuffer instead of the object API.

#include "ovt/cxx/model/key_rotation.hpp"

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace ovt::model {

namespace {

std::vector<std::uint8_t> bytes_of(const flatbuffers::Vector<std::uint8_t>* v) {
  return v == nullptr ? std::vector<std::uint8_t>{} : std::vector<std::uint8_t>(v->begin(), v->end());
}

}  // namespace

std::vector<KeyRun> key_rotation(const fb::EncryptionInfo& info) {
  std::vector<KeyRun> runs;
  if (info.samples() == nullptr) {
    return runs;
  }
  for (const fb::SampleEncryption* s : *info.samples()) {
    if (s == nullptr) {
      continue;
    }
    std::vector<std::uint8_t> kid = s->is_protected() ? bytes_of(s->kid()) : std::vector<std::uint8_t>{};
    if (!runs.empty() && runs.back().kid == kid && runs.back().last_sample + 1U == s->sample_index()) {
      runs.back().last_sample = s->sample_index();
    } else {
      runs.push_back({std::move(kid), s->sample_index(), s->sample_index()});
    }
  }
  return runs;
}

bool rotates_keys(const fb::EncryptionInfo& info, std::span<const KeyRun> runs) {
  if (runs.size() != 1) {
    return !runs.empty();
  }
  const flatbuffers::Vector<std::uint8_t>* d = info.default_kid();
  const std::vector<std::uint8_t>& kid = runs.front().kid;
  if (d == nullptr || d->size() == 0) {
    return !kid.empty();
  }
  return !std::equal(kid.begin(), kid.end(), d->begin(), d->end());
}

}  // namespace ovt::model
