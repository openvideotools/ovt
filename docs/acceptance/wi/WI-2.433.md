# WI-2.433 acceptance record

Machine: cloud container, Ubuntu 24.04 x86_64 (Intel Xeon @ 2.30 GHz, 4 cores), GCC 13.3.0, Mesa lavapipe (llvmpipe).
Date: 2026-12-04, at main c3d0350. Spec version: 1.0-rc73. Spec question: #648 (label level, decimal-only sample
values, atlas 1024 × 368), accepted as proposed; `SPEC-ASSUMPTION(#648)` stays until a later follow-up drops it.

WI-2.433 was split for size (§16.2.6): part a, #653 (atlas, generator, label strings), and part b, #978 (overlay pass
11, sample-value text, goldens). Every acceptance test is automated in `render/tests/test_labels.cpp` and runs on every
CI platform (Linux lavapipe, macOS MoltenVK):

| AT | Given / When / Then | Test | Tags |
|---|---|---|---|
| 1 | `label_zoom_threshold = 24`, zoom 5 → zero glyphs | `render_test_labels: zoom threshold and layout (§10.5.5)` | `[fast]` |
| 2 | zoom 8, `LabelContent::QP` → one string per block, golden | `render_test_labels: label strings (§10.5.5)`, `render_test_labels_qp_zoom8 golden (§10.5.5)` | `[fast]`, `[fast][vulkan]` |
| 3 | zoom 32 on an 8-bit frame → `labels_zoom32.png` | `render_test_labels_zoom32 sample values golden (R-ZOOM-3)` | `[fast][vulkan]` |
| — | zoom ≥ 48, plane mode 0 → three lines Y/U/V; 10-bit planes | `render_test_labels sample values: Y/U/V lines at zoom 48 and 10-bit planes (R-ZOOM-3)` | `[fast][vulkan]` |
| — | atlas layout (101 glyphs, 48 px, 8 px spread, empty space glyph) | `render_test_labels: atlas layout (§10.5.1)` | `[fast]` |

Each golden test renders twice and requires identical bytes (§0.7.5).

```console
$ ./render/tests/ovt_tests_render "render_test_labels*"
All tests passed (123 assertions in 6 test cases)
```

## Generator determinism

`tools/gen_sdf_atlas.py` reads the system DejaVu Sans Mono 2.37 (fonts-dejavu-core, SHA-256
c805f9436dbc268644c1d9584f01a601a653e028e08fd74b9b949f6cf8304d88; Pillow 12.3.0, FreeType 2.14.3). Two runs give the
same bytes, which equal the committed header:

```console
$ python3 tools/gen_sdf_atlas.py -o /tmp/a1.h && python3 tools/gen_sdf_atlas.py -o /tmp/a2.h && cmp /tmp/a1.h /tmp/a2.h
$ sha256sum /tmp/a1.h render/fonts/dejavu_sans_mono_sdf.h
d7ff66a326a518fe2e750d2df6959b62338d8cde5d6ed223fdba58ffa5cca272  /tmp/a1.h
d7ff66a326a518fe2e750d2df6959b62338d8cde5d6ed223fdba58ffa5cca272  render/fonts/dejavu_sans_mono_sdf.h
$ python3 tools/gen_sdf_atlas.py --check; echo $?
0
$ python3 -m pytest -q tools/tests/test_gen_sdf_atlas.py
5 passed
```

## Notes

- Licence: the atlas derives from DejaVu Sans Mono (Bitstream Vera licence; DejaVu changes public domain). Karl
  approved the new `Bitstream-Vera` licence type on 2026-12-03. Notices: `render/fonts/LICENSE.DejaVu`,
  `LICENSES/Bitstream-Vera.txt`, and the `tools/derived_files.toml` row (tag `version_2_37`, commit
  0eda8a319c08835009849583cd090bb5b141ce25).
- Cross-driver goldens: the fragment shader filters the atlas with `texelFetch` and positions from `gl_FragCoord`,
  because the sampler's bilinear weights differed between lavapipe and MoltenVK by more than the §10.9.2 tolerance.
