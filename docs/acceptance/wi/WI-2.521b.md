<!-- SPDX-FileCopyrightText: 2026 The Open Video Tools contributors -->
<!-- SPDX-License-Identifier: CC-BY-SA-4.0 -->
# WI-2.521b: `ovt analyze` yuview / aom-inspect / `--validate` acceptance record

Date: 2026-12-23. Machine: Linux cloud container (Ubuntu 24.04, GCC 13, debug build without the codec plugins).

| AT | How it is checked | State |
|---|---|---|
| 1. AV1 `--frame 0 --format aom-inspect`, every `blockSize` equals libaom `inspect` | `ovt_tests_cli_analyze_aom` "WI-2.521b AT1: …" (corpus `fast` set, ovt-plugin-aom, oracle `tests/golden/av1/<id>.aom-inspect.json.gz`) | automated; runs in CI where the plugin and the corpus exist (skipped locally: no bundled libaom in the container) |
| 2. `--format yuview` opens in YUView 2.14; `tools/yuview_csv_lint.py` passes | manual, below | **owed**: the linter is WI-2.584 (not merged); the YUView 2.14 check needs a desktop with YUView |
| 3. WI-0.086 AT1 in its CLI form | `ovt_tests_cli_analyze` "WI-0.086 AT1 (CLI form): …" | automated |

## AT2, owed run (Mac Mini or any desktop with YUView 2.14, after WI-2.584 merges)

```sh
ovt analyze corpus/syn_h265_gop60_1080p.bit --frames 0-7 --format yuview -o stats.csv
python3 -I tools/yuview_csv_lint.py stats.csv          # expect 0 errors
# YUView 2.14: open the decoded YUV of the same frames, then File > Open statistics: stats.csv;
# expect no warning dialog and the OVT_PredMode / OVT_QP overlays on the right blocks. Record a screenshot here.
```

The CSV bytes come from `ovt::model::write_yuview_csv` (chapter 06 §6.8.2, WI-0.089) with its default options;
`cli/tests/golden/analyze/tiny16_hevc.yuview.csv` pins the CLI hand-off and equals the chapter 06 golden
`core/tests/golden/tiny16_hevc.csv` apart from its `seq-specs` line.
