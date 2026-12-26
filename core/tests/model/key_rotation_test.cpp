// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the key-rotation summary (chapter 08 §8.4.4 rule 7, WI-4.212b, #1309). Moved from
// core/tests/container/cenc_report_test.cpp (WI-4.212a) with the assertions unchanged; the helper now reads the
// FlatBuffer, so the EncryptionInfoT built here is packed first.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "ovt/cxx/model/key_rotation.hpp"
#include "ovt_container_generated.h"

namespace {

using Bytes = std::vector<uint8_t>;

// Packs `info` and runs key_rotation() over the finished buffer.
std::vector<ovt::model::KeyRun> runs_of(const ovt::fb::EncryptionInfoT& info) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::EncryptionInfo::Pack(fbb, &info));
  flatbuffers::Verifier v(fbb.GetBufferPointer(), fbb.GetSize());
  REQUIRE(v.VerifyBuffer<ovt::fb::EncryptionInfo>(nullptr));
  return ovt::model::key_rotation(*flatbuffers::GetRoot<ovt::fb::EncryptionInfo>(fbb.GetBufferPointer()));
}

bool rotates(const ovt::fb::EncryptionInfoT& info) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::EncryptionInfo::Pack(fbb, &info));
  const auto* fb = flatbuffers::GetRoot<ovt::fb::EncryptionInfo>(fbb.GetBufferPointer());
  return ovt::model::rotates_keys(*fb, ovt::model::key_rotation(*fb));
}

void add(ovt::fb::EncryptionInfoT& info, uint64_t index, bool prot, const Bytes& kid) {
  auto s = std::make_unique<ovt::fb::SampleEncryptionT>();
  s->sample_index = index;
  s->is_protected = prot;
  s->kid = kid;
  info.samples.push_back(std::move(s));
}

}  // namespace

TEST_CASE("cenc report: key_rotation lists the runs of one KID", "[model][cenc][report][fast]") {
  ovt::fb::EncryptionInfoT info;
  const Bytes a(16, 1);
  const Bytes b(16, 2);
  add(info, 0, true, a);
  add(info, 1, true, a);
  add(info, 2, true, b);
  add(info, 3, false, b);
  add(info, 4, true, a);
  const auto runs = runs_of(info);
  REQUIRE(runs.size() == 4);
  CHECK(runs[0].kid == a);
  CHECK(runs[0].first_sample == 0);
  CHECK(runs[0].last_sample == 1);
  CHECK(runs[1].kid == b);
  CHECK(runs[1].first_sample == 2);
  CHECK(runs[1].last_sample == 2);
  CHECK(runs[2].kid.empty());  // the unprotected sample
  CHECK(runs[2].first_sample == 3);
  CHECK(runs[3].kid == a);
  CHECK(runs[3].first_sample == 4);
  CHECK(runs_of(ovt::fb::EncryptionInfoT{}).empty());
}

TEST_CASE("key_rotation: a gap in sample_index ends a run", "[model][cenc][report][fast]") {
  ovt::fb::EncryptionInfoT info;
  const Bytes a(16, 1);
  add(info, 0, true, a);
  add(info, 1, true, a);
  add(info, 3, true, a);  // sample 2 was not requested
  const auto runs = runs_of(info);
  REQUIRE(runs.size() == 2);
  CHECK(runs[0].last_sample == 1);
  CHECK(runs[1].first_sample == 3);
  CHECK(runs[1].last_sample == 3);
}

TEST_CASE("rotates_keys: more than one run, or one run off the default KID", "[model][cenc][report][fast]") {
  const Bytes a(16, 1);
  const Bytes b(16, 2);
  ovt::fb::EncryptionInfoT info;
  info.default_kid = a;
  CHECK_FALSE(rotates(info));  // no samples
  add(info, 0, true, a);
  add(info, 1, true, a);
  CHECK_FALSE(rotates(info));  // one run, the default KID
  add(info, 2, true, b);
  CHECK(rotates(info));  // two runs
  ovt::fb::EncryptionInfoT other;
  other.default_kid = a;
  add(other, 0, true, b);
  CHECK(rotates(other));  // one run, not the default KID
  ovt::fb::EncryptionInfoT clear;
  clear.default_kid = a;
  add(clear, 0, false, {});
  CHECK(rotates(clear));  // one unprotected run while the track declares a default KID
  ovt::fb::EncryptionInfoT no_default;
  add(no_default, 0, true, a);
  CHECK(rotates(no_default));  // a KID while the track declares none
}
