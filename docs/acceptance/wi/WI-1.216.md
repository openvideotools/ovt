# WI-1.216 acceptance record

## Owed real-file runs

AT2 (Pixel Motion Photo) and AT3 (iPhone `.mov`) have synthetic in-memory tests that run on every CI platform. Their
real-file halves are `[needs-corpus][slow]` tests (`misc_pixel_motion_photo: ...`, `misc_iphone_hevc_mov: ...` in
`core/tests/container/decoders_uuid_qt_test.cpp`). Both corpus entries are `manual_download` maintainer captures with no
files in the manifest yet, so the tests skip everywhere (checked 2026-11-29 on the Mac Mini: not present).

Owed once the captures are placed in the corpus cache: run
`ovt_tests_container "[needs-corpus][uuid],[needs-corpus][qt]"` and record the command, output, date and machine here.
