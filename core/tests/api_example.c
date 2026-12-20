/* SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * The minimal C example of chapter 12 §12.3.15 (WI-1.511): opens a file, indexes its first track and prints the
 * frame count. Compiled as C11 with -Wall -Werror -pedantic against the installed-style public headers and linked
 * against libovt_core alone, so it also proves that every symbol the example needs is exported. The one addition to
 * the spec text is the argument check, which -Wextra (ovt::flags) requires to use argc. */
#include <ovt/ovt.h>
#include <stdio.h>

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <video file>\n", argv[0]);
    return 2;
  }
  if (ovt_check_version(OVT_API_VERSION) != OVT_OK) return 1;
  ovt_File* f;
  ovt_Container* c;
  ovt_Stream* s;
  ovt_Buffer idx = {0};
  if (ovt_file_open(argv[1], &f) != OVT_OK) {
    fprintf(stderr, "%s\n", ovt_last_error_json());
    return 3;
  }
  ovt_container_open(f, &c);
  ovt_stream_open(c, 0, &s);
  ovt_Job* job;
  ovt_job_create(&job);
  ovt_status st = ovt_stream_build_index(s, job, &idx);
  if (st == OVT_OK) {
    printf("frames: %d\n", ovt_stream_frame_count(s));
    ovt_buffer_free(&idx);
  }
  ovt_job_free(job);
  ovt_stream_close(s);
  ovt_container_close(c);
  ovt_file_close(f);
  return st == OVT_OK ? 0 : 5;
}
