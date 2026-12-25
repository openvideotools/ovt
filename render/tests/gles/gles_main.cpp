// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-A.408a: the GLES build of the render tests runs (and lists) only the cases tagged [gles], unless told otherwise.

#include <catch2/catch_session.hpp>

int main(int argc, char** argv) {  // NOLINT(bugprone-exception-escape): Catch2 reports and exits
  Catch::Session session;
  const int rc = session.applyCommandLine(argc, argv);
  if (rc != 0) {
    return rc;
  }
  if (session.configData().testsOrTags.empty()) {
    session.configData().testsOrTags.emplace_back("[gles]");
  }
  return session.run();
}
