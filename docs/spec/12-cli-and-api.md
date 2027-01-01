# 12 — CLI, C API and Python API

> **Status:** normative chapter of the OVT Requirements & Architecture Specification. Conforms to `00-backbone.md` (ADR-001 C++20 / C ABI, ADR-002 licensing split, ADR-003 layers, ADR-010 FlatBuffers, ADR-013 process model, ADR-015 decoder plugins). Where this chapter names a FlatBuffers table it means the table of that exact name in `core/schema/*.fbs` (chapter 06). Licence of everything under `cli/` and `python/` is GPL-3.0-or-later; `core/include/ovt/*.h` is LGPL-2.1-or-later; `core/include/ovt/abi/*.h` is BSD-2-Clause (ADR-002).

This chapter is written for implementers who will build the `ovt` command-line tool, the public C API of `libovt-core` and the Python package `ovt` without having used a commercial analyzer. Everything a front-end can show MUST be reachable through these three surfaces (ADR-003). The GUI (chapter 11) is a *client* of the same C API; a feature that exists only in the GUI is a specification bug.

---

## 12.1 Principles

### 12.1.1 Requirements realised by this chapter

Requirement ids are defined only in chapter 04; this table copies chapter 04's sentences and names what realises them here. Ids in the `FR-<AREA>-1nn` range were added to chapter 04 from this chapter's review. FR-CLI-003 uses the exit-code table of §12.1.3 (D3) and FR-API-002 the ownership rule of §12.3.1 rule 3 (D4).

| ID | Requirement (chapter 04 text) | Realised by | Acceptance test (chapter 04 text) |
|---|---|---|---|
| FR-API-001 | The C API in `core/include/ovt/*.h` MUST be the only public interface of `libovt-core`, MUST compile as C11 and C++20, MUST use only the types declared in chapter 0 §0.6.1 (`ovt_status`, `ovt_Buffer`, opaque handles, `ovt_ColorDescription`, `ovt_PlaneView`, `ovt_FrameId`), and every function MUST be documented with Doxygen including ownership of every pointer. | §12.3.1 (header set, C11 conventions, Doxygen ownership rule 8), WI-1.511 | Given the headers, when `core/tests/c_api_compile.c` is compiled with `clang -std=c11 -Wall -Werror -fsyntax-only` and `doxygen -q` runs with `WARN_AS_ERROR = YES`, then both exit 0. |
| FR-API-002 | Ownership MUST follow D4 and chapter 12 §12.3.1 rule 3: a FlatBuffer or buffer returned through an out-parameter is owned by the caller and released with `ovt_buffer_free` (or the type-specific `ovt_<type>_release`, e.g. `ovt_picture_release` for the ref-counted `ovt_Picture`); a pointer returned by value (`ovt_container_tree`, `ovt_stream_index`, `ovt_file_display_name`) stays owned by the handle and is valid until that handle's `*_close`; every ABI struct starts with `uint32_t struct_size`; all entry points are `noexcept`; and the API MUST never require the caller to free memory with `free()`. | §12.3.1 rule 3 as decided in D4 (out-parameters are caller-owned and released with `ovt_buffer_free`/`ovt_<type>_release`; nothing is ever freed with `free()`) | Given `test:ApiOwnership` runs under ASan and LeakSanitizer, when it opens, indexes, analyses one frame and closes `corpus/h265/gop.hevc` 100 times, then zero leaks and zero use-after-free reports occur. |
| FR-API-003 | The C API MUST be versioned with `OVT_API_VERSION_MAJOR/MINOR`, exported symbols MUST be limited to `ovt_*` via a version script / `-fvisibility=hidden`, and a minor version increase MUST NOT remove or change the signature of any function. | §12.3.2 (`OVT_API_VERSION*`, version script, ABI policy), WI-1.511 step 6 | Given two consecutive releases, when `abi-compliance-checker` (Linux) compares `libovt-core.so`, then it reports no removed symbols and no changed signatures for a minor bump. |
| FR-API-004 | Cancellation and progress MUST be exposed through `ovt_Job` (`ovt_job_create`, `ovt_job_cancel`, `ovt_job_progress` filling an `ovt_JobProgress` whose `fraction` is 0.0–1.0, `ovt_job_set_progress_callback`), and every API function that can run longer than 100 ms MUST accept a nullable `ovt_Job*`. | §12.3.5 (`ovt_Job`; `ovt_job_set_progress_callback` is the spelling of `ovt_job_set_progress_callback`), WI-1.512 | Given `test:ApiJobCancel`, when `ovt_stream_build_index` on `corpus/perf/1h_1080p_h264.mp4` is cancelled from another thread after 200 ms, then it returns `OVT_E_CANCELLED` within 250 ms and `ovt_job_progress` was observed strictly increasing. |
| FR-API-005 | Core objects MUST document thread-safety per chapter 0 §0.7.2: an `ovt_File` and `ovt_Container` MAY be shared read-only across threads; `ovt_Stream`, `ovt_Analysis`, `ovt_Decoder` MUST be used by one thread at a time; violations MUST be detected in debug builds with an assertion naming the object. | §12.3.1 rule 4 (threading), WI-1.511 | Given `test:ApiThreadMisuse` (debug build), when two threads call `ovt_analysis_frame` on one `ovt_Analysis` concurrently, then the process aborts with the message `ovt_Analysis used from two threads`. |
| FR-API-006 | Logging MUST be routed through `ovt_set_logger`; when no logger is set the library MUST be silent on stdout and stderr. | §12.3.4 (`ovt_set_logger`; default logger is silent until a level is set — see §12.3.4), WI-1.512 | Given `test:ApiSilentDefault`, when the full open/index/analyze sequence runs with no logger set, then captured stdout and stderr are empty. |
| FR-API-007 | The Python package `ovt` (pybind11, `python/`) MUST expose `ovt.open(path) → Stream`, `Stream.index() → StreamIndex`, `Stream.container → ContainerTree`, `Stream.analyze(decode_index, planes=…) → FrameAnalysis`, `Stream.decode(display_index) → Picture` (NumPy views of planes, zero-copy), `ovt.metrics(ref, dist, metrics=[…], **normalisation) → MetricsResult`, `ovt.bdrate(...)`, with FlatBuffer-backed objects offering attribute access and `.to_json()`, and NumPy arrays for every `CellGrid` vector (`grid.qp` shape `(cells_h, cells_w)`); wheels are per interpreter (`cp311`, `cp312`, `cp313`; pybind11 has no stable-ABI build). | §12.4.2 object model (`ovt.open`, `Stream.index/analyze/decode`, `ovt.metrics.run`, `ovt.bdrate`, NumPy `CellGrid` views), WI-4.540–WI-4.542 | Given `pip install ./python`, when `python -c "import ovt, numpy; s=ovt.open('corpus/h265/gop.hevc'); fa=s.analyze(2); assert fa.grid.qp.shape==(fa.grid.cells_h, fa.grid.cells_w); print(fa.to_json()[:1])"` runs, then it prints `{` and exits 0, and `python/tests/test_parity.py` shows `fa.to_json()` equal to `ovt analyze --frames 2 --format json --compact`. |
| FR-API-008 | The Python package MUST ship wheels for macOS arm64/x86_64 and Linux x86_64/arm64 (manylinux_2_28) via `cibuildwheel`, bundling `libovt-core` and the AV1/libvmaf components, with AVC/HEVC decoder plugins loaded from the system `ovt` installation when present (ADR-015). | §12.4.1 (wheels, cibuildwheel, bundled components, codec pack), WI-4.540, chapter 13 §13.7.1 | Given the CI release job, when it finishes, then one wheel per platform and supported interpreter (`cp311`, `cp312`, `cp313`) exists and `pip install ovt-*.whl && python -c "import ovt; print(ovt.__version__)"` succeeds on each platform runner. |
| FR-API-009 | The plugin ABI headers (`core/include/ovt/abi/*.h`) MUST be self-contained (no includes other than `<stdint.h>` and `<stddef.h>`), BSD-2-Clause licensed, and a third-party plugin compiled against them MUST load in `ovt` without any OVT source other than those headers. | §12.3.1 header table (`ovt/abi/*.h`, BSD-2-Clause, self-contained), §12.3.11 loading rules, WI-1.511, WI-2.520 | Given `tests/abi/external_plugin/` (built with only the two ABI headers on the include path), when `ovt plugins --plugin-dir tests/abi/external_plugin/build` runs, then the plugin is listed with its `id`. |
| FR-API-010 | The Python module and every API consumer MUST never evaluate input content as code; `options_json` passed to metric plugins MUST be parsed with a strict JSON parser and rejected on unknown keys. | §12.4.2 "Security", §12.3.13 (`config_json` parsed strictly), WI-4.540 | Given `test:MetricOptionsStrict`, when `create("{\"__import__\":1}")` is called on the `psnr` plugin, then it returns `OVT_E_INVALID_ARG`. |
| FR-CLI-001 | The `ovt` executable MUST implement exactly the subcommands of chapter 12 §12.2.0: `info`, `probe`, `syntax`, `index`, `frames`, `dump`, `extract`, `cache`, `completion` in phase 1; `analyze`, `plugins`, `stats` in phase 2; `metrics`, `bdrate`, `hdr`, `compare`, `scenes`, `models` in phase 3; `verify`, `doctor`, `hrd`, `render` (WI-4.457, #1369) in phase 4 (aliases `decode` = `dump`, `units` = `syntax --list`), with kebab-case flags and `--help` for each subcommand generated from one declarative table per command in `cli/src/cmd/<name>.cpp`. | §12.2.0 (subcommand list and phases; `decode` is an alias of `dump`, `measure` is `hdr --measure`, `--help` per subcommand), WI-1.500 | Given a build, when `ovt --help` runs, then it lists exactly the subcommands of the current phase and `ovt <sub> --help` exits 0 for each. |
| FR-CLI-002 | Every subcommand MUST support `--format {text,json,fb,csv,…}` (chapter 12 §12.1.2; `--format json`, `--text` and `--flatbuffers` are aliases; `--pretty`/`--compact` select JSON layout), and `--output <path>` (`-o`, default stdout), and the JSON MUST validate against the published JSON Schemas in `docs/spec/schemas/*.schema.json`, which are generated from the FlatBuffers schemas by `tools/fbs_to_jsonschema.py`. | §12.1.2 (`--json`, `--compact`, `--flatbuffers`, `-o`), §12.1.4, WI-1.501 (schemas `docs/spec/schemas/*.schema.json` from `tools/fbs_to_jsonschema.py`) | Given `corpus/{h264,h265,av1}/gop.*`, when `ovt index --format json` runs, then `check-jsonschema --schemafile docs/spec/schemas/StreamIndex.schema.json` passes for each output. |
| FR-CLI-003 | Exit codes MUST be those of chapter 12 §12.1.3: 0 OK, 1 ERROR (internal), 2 USAGE, 3 IO (`OVT_E_IO`), 4 UNSUPPORTED (`OVT_E_UNSUPPORTED`), 5 CORRUPT (`OVT_E_CORRUPT`, output still produced when partial results exist and `--partial-ok` is set), 6 PLUGIN, 7 CANCELLED (SIGINT), 8 MISMATCH (verify/compare), 9 PARTIAL; diagnostics MUST go to stderr as JSON Lines when `--format json` is in effect and as human text otherwise. | §12.1.3 (canonical exit-code table, D3; chapter 04 uses the same numbering), §12.1.2 `--log-level`/stderr JSON Lines | Given `corpus/broken/h265_truncated_sps.hevc`, when `ovt syntax --format json --partial-ok <file> > out.json 2> err.jsonl` runs, then `$? == 5`, `out.json` is valid JSON and `err.jsonl` contains a line with `"code":"SYN-H265-0003"`. |
| FR-CLI-004 | `ovt probe <file>` MUST output the `ContainerTree` (with `--tree` for all boxes, default: tracks and top-level boxes), `TrackInfo` list, `ovt_ColorDescription` per track, `bitrate_bps`, duration, frame count and the sniffed `format`, within 300 ms for a 1-hour MP4 (FR-CNT-018). | §12.2.2 `ovt probe` (`--tree` alias, `--tracks`, `--hdr`, `--bitrate`), WI-1.503 | Given `corpus/mp4/hdr10_hevc.mp4`, when `ovt probe --format json` runs, then the output contains `format`, `tracks[0].codec == "H265"`, `tracks[0].color.transfer == 16`, `tracks[0].bitrate_bps` within 1 % of `ffprobe -show_format` `bit_rate`. |
| FR-CLI-005 | `ovt syntax <file>` MUST output the `SyntaxNode` trees of all units (`--unit a-b`, `--frame N`, `--type SPS,PPS,SEI` filters; `--filter "<expr>"` per FR-SYN-015), and `ovt syntax --format text` MUST output an indented text form `name = value (descriptor) [derived] @bit_offset+len` compatible in spirit with `trace_headers`. | §12.2.3 `ovt syntax` (`--unit`/`--units`, `--frame`, `--type`/`--types`, `--filter`, `--text`/`--trace`), WI-1.504 | Given `corpus/h265/basic.hevc`, when `ovt syntax --type SPS --text` runs, then the output contains the line `sps_temporal_mvp_enabled_flag = 1 (u(1)) @…` with the bit offset equal to the JSON `span.bit_offset`. |
| FR-CLI-006 | `ovt index <file>` MUST output the `StreamIndex` (with `--summary` for a one-screen table: codec, profile/level, resolution, frame count, GOP lengths min/avg/max, frame type counts, average bit rate, RAP count) and MUST write/read the on-disk cache under the cache root of chapter 6 §6.7 (D32: `$XDG_CACHE_HOME/ovt/` on Linux, `~/Library/Caches/org.openvideotools.ovt/` on macOS, the app cache dir on Android) keyed by `source_hash` unless `--no-cache`. | §12.2.4 `ovt index` (`--summary`, cache via §12.1.2 `--cache-dir`/`--no-cache`), WI-1.505 | Given `corpus/perf/1h_1080p_h264.mp4`, when `ovt index --summary` runs twice, then the second run reports `cache: hit` and completes in ≤ 200 ms. |
| FR-CLI-007 | `ovt dump <file>` MUST write decoded frames as raw planar YUV (`--raw`), Y4M (`--y4m`), PNG (`--png`, 8-bit tone-mapped as rendered or `--png16`), or per-frame MD5 (`--md5`, hex per plane and combined, matching the HM/libaom `--md5` convention), honouring `--frames a-b`, `--display-order\|--decode-order`, `--sw\|--hw`, `--nocrop`, `--plane-stage <stage>` (phase 2), `--pixel x,y` and `--histogram y\|u\|v`. | §12.2.6 `ovt dump` (alias `ovt decode`; `--raw`, `--y4m`, `--png`, `--png16`, `--md5`, `--frames`, `--order`/`--display-order`/`--decode-order`, `--sw`/`--hw`, `--no-crop`/`--nocrop`, `--stage`/`--plane-stage`, `--pixel`, `--histogram`), WI-1.507, WI-2.521 | Given `corpus/h265/jct-vc/WPP_A_ericsson_MAIN_2.bit`, when `ovt dump --sw --md5 --frames 0-9` runs, then the ten MD5 lines equal the first ten lines of the conformance `.md5` file. |
| FR-CLI-008 | `ovt analyze <file> --frame N \| --frames a-b` MUST output `FrameAnalysis` as `--format json`, `--flatbuffers`, `--format yuview`, `--format mv-csv` or `--format aom-inspect` (subset of libaom `inspect` JSON: `frame`, `blockSize`, `mode`, `skip`, `motionVectors`, `referenceFrame`, `transformSize`, `transformType`, `cdef`, `qindex`), with `--plugin <id>` selection and `--planes <stages>` to dump plane stages as raw files. | §12.2.8 `ovt analyze` (`--frame`, `--frames`/`--range`, `--format yuview|mv-csv|aom-inspect`, `--plugin`, `--planes`), WI-2.521 | Given `corpus/av1/gop.ivf`, when `ovt analyze --frames 0 --format aom-inspect` runs and `aomdec … \| inspect` is run for the same frame, then the `blockSize`, `mode` and `qindex` arrays are equal. |
| FR-CLI-009 | `ovt metrics [--reference R] --distorted D [--distorted D2 …] --metric m1,m2,…` MUST run the metrics for each distorted file against the reference (`--reference` is optional for no-reference metrics such as `uvq`, `cambi` and `si_ti`) with the normalisation options `--scale-kernel`, `--offset`, `--crop`, `--roi`, `--domain`, `--display`, `--fps-policy`, `--chroma-policy`, `--threads`, `--map N\|codec`, `--pool`, `--model`, output `--format json\|csv\|vmaf-json\|fb`, and `--quick` (every 5th frame, `n_subsample` for VMAF). | §12.2.9 `ovt metrics` (canonical flags plus the chapter-04 spellings listed in the alias table of §12.2.9), WI-3.530 | Given `syn_metrics_1080p_pair` (chapter 14 recipe 25; reference `ref.y4m`, distorted `dist.mp4`), when `ovt metrics --reference ref.y4m --distorted dist.mp4 --metric psnr,ssim,vmaf --format csv` runs, then the CSV header is `frame,display_index,psnr_y,psnr_u,psnr_v,ssim_y,ssim_u,ssim_v,vmaf` and the row count equals the aligned frame count. |
| FR-CLI-010 | All numeric output MUST use `.` as decimal separator and no thousands separator regardless of `LANG`/`LC_ALL`, and the CLI MUST set `LC_NUMERIC=C` internally before any formatting. | §12.1.4 (number formatting; `LC_NUMERIC=C`), WI-1.500 step 6 | Given `LC_ALL=de_DE.UTF-8`, when `ovt probe --format json corpus/h264/gop.mp4 \| jq .tracks[0].duration_s` runs, then it prints a number with a `.` decimal point. |
| FR-CLI-011 | The CLI MUST handle SIGINT by cancelling the running `ovt_Job`, flushing partial output when `--partial-ok` is set, and exiting with code 7 (CANCELLED) within 200 ms. | §12.1.3 (signals; code 7 `CANCELLED` per D3), §12.1.2 `--partial-ok`, WI-1.500 step 3, WI-1.512 | Given `ovt index corpus/perf/1h_1080p_h264.mp4 --format json -o out.json`, when SIGINT is sent after 500 ms, then the process exits with 7 within 200 ms and `out.json` is absent (or valid partial JSON with `--partial-ok`). |
| FR-CLI-012 | Reading from stdin (`ovt probe -`, `ovt index -`) MUST be supported for Annex B, OBU, IVF and Y4M inputs: `-` as an input is always copied to a private temporary file under `<cache-dir>/spool` (the system temporary directory when that cannot be created); the copy is removed when the command ends, the analysis cache is not used for it (as with `--no-cache`), and output names the input `-` (WI-1.516, #1369). `--raw-format WxH:pix_fmt[:fps]` (chapter 12 §12.1.5, D21) MUST be accepted for headerless YUV, from a file and from stdin (WI-1.516b). | §12.1.5 (`-` input, spooling, `--raw-format WxH:pix_fmt[:fps]`), WI-1.500 | Given `cat corpus/h265/basic.hevc \| ovt index - --summary`, when it runs, then the summary equals `ovt index corpus/h265/basic.hevc --summary`. |
| FR-CLI-013 | `ovt extract <file>` MUST implement FR-SYN-018 with the options of chapter 12 §12.2.7: `--units <sel>` (exactly these units), `--frames <sel>` (these frames plus, with `--min-cvs`, default on, the parameter sets and decode chain from the preceding RAP; `--no-min-cvs` copies only the frames' own units), `--raps` (every RAP picture with its parameter sets), `--to annexb\|obu\|ivf` (output framing) and `-o <path>`; the selector grammar is that of chapter 12 §12.1.2 `--frames`. (The earlier spellings `--unit` and `--frame` survive only as aliases in chapter 12 §12.2.0; `--format <annexb|obu|ivf>` does not, #1215.) | §12.2.7 `ovt extract` (`--units`, `--frames`, `--min-cvs`, `--raps`, `--to`), WI-1.508 | Given `corpus/h264/gop.mp4`, when `ovt extract --raps --to annexb -o raps.264` runs, then `ffprobe -show_frames raps.264` lists only `pict_type=I` frames and the count equals the RAP count in `ovt index --summary`. |
| FR-CLI-014 | `ovt verify <file>` MUST run FR-SYN-019 (`--hash-sei`; D21), FR-SYN-020 (`--levels`), plugin cross-check (`--plugin a --against b`; `--plugin-compare a,b` is an alias, chapter 12 §12.2.0) and syntax range checks, MUST output a report JSON with `pass\|fail` per check and all `Diagnostic`s, and MUST exit 0 only when every requested check passes. | §12.2.12 `ovt verify` (`--hash-sei`, `--levels`, `--plugin`+`--against`; aliases `--hash`, `--plugin-compare` in §12.2.0), WI-4.543 | Given `corpus/jctvc_*`, when `ovt verify --hash-sei --levels <file>` runs for each, then every exit code is 0; given `corpus/syn_broken_h265_hash_mismatch`, then exit code is 8 (MISMATCH) and `checks.hash == "fail"`. |
| FR-CLI-015 | The CLI MUST support `--log-level trace\|debug\|info\|warn\|error` and `--log-file`, MUST default to `warn`, and MUST never print to stdout anything other than the requested output so that `ovt … --format json \| jq` always succeeds. | §12.1.2 (`--log-level`, `--log-file`, default `warn`), §12.1.4 (stdout carries only the result), WI-1.500 | Given `ovt index corpus/broken/h265_truncated_sps.hevc --format json --log-level trace 2>/dev/null \| jq .`, when it runs, then `jq` exits 0. |
| FR-CLI-016 | `ovt compare A B` MUST implement the first-mismatch finder (FR-PLN-009, `--first-diff`), a frame-by-frame identity report (`--identity`), and a difference image export (`--diff-image --frame N --gain G -o diff.png`). | §12.2.19 `ovt compare` (`--first-diff`, `--identity`, `--diff-image --frame N --gain G -o`), WI-3.530 | Given `syn_metrics_1080p_pair`'s reference (A) and `syn_metrics_1080p_bitflip_f37` (B, chapter 14 recipe 52), when `ovt compare --identity A B --format json` runs, then `frames[37].differing_samples == [1,0,0]`. |
| FR-CLI-101 | Every capability of `ovt-studio` MUST be available as an `ovt` subcommand that reads the same inputs and emits the same FlatBuffers records as the GUI consumes (chapter 12 §12.2). | §12.2 (whole grammar), chapter 11 feature matrix | Given the feature matrix of chapter 11, when each row is checked against chapter 12 §12.2, then every row names a subcommand and flag (phase-4 audit WI-4.599). |
| FR-CLI-102 | `ovt` MUST emit machine-readable output by default when stdout is not a TTY (`--format json`) and human text when it is (`--format text`). | §12.1.2 `--format`, WI-1.500 step 2 | Given `ovt info a.mp4 \| cat`, when it runs, then stdout parses as JSON; given an interactive terminal, then a human table is printed. |
| FR-CLI-103 | `ovt` MUST support the formats `json`, `fb`, `csv`, `yuview`, `text` (and `aom-inspect`, `mv-csv` for `analyze`, `vmaf-json` for `metrics`); a format that a subcommand does not support MUST produce exit code 2 (USAGE) and a message naming the supported formats. | §12.1.4, §12.2.0 table, WI-1.500 | Given `ovt info a.mp4 --format yuview`, when it runs, then the exit code is 2 and stderr contains `supported: json, fb, text`. |
| FR-CLI-104 | CLI output MUST be deterministic: two runs on the same input with the same flags MUST produce byte-identical stdout (chapter 0 §0.7 rule 5); no timestamps, hostnames, thread ids, absolute cache paths or pointer values may appear in the output, except the cache directory that `ovt cache path` prints and `ovt cache stats` reports in `CacheReport.dir` (§12.2.13), whose purpose is to name it; the WI-1.510 harness masks that directory as `@CACHE_DIR@` before its byte-identity check (#1292). | §12.1.4, WI-1.510 | Given any corpus file, when `ovt syntax f --format fb` runs twice, then `cmp` of the two outputs succeeds. |
| FR-CLI-105 | All logs and progress MUST go to stderr; stdout carries only the result. | §12.1.2 `--progress`, `--log-level`, WI-1.500 step 8 | Given `ovt index f --log-level trace --progress 2>/dev/null`, when it runs, then stdout is valid JSON. |
| FR-CLI-106 | `ovt` MUST accept `-` as an input path meaning stdin for every format it reads (Annex B, OBU, IVF, Y4M, ISOBMFF and the other containers); the input is always spooled to a private temporary file under `<cache-dir>/spool` and the command continues on the copy; the input is never cached, as if `--no-cache` were given (WI-1.516, #1369, PR #1371). | §12.1.5, WI-1.500 | Given `cat a.h264 \| ovt syntax -`, when it runs, then the output equals `ovt syntax a.h264`. |
| FR-CLI-107 | `ovt` MUST be usable without a display server, GPU or Qt (no Qt dependency in `cli/`; `OVT_BUILD_CLI` independent of `OVT_BUILD_GUI`, chapter 13 §13.2.2). | §12.2.16 (`--no-gpu`), chapter 13 §13.2.2 (`OVT_BUILD_CLI` independent of `OVT_BUILD_GUI`), WI-1.500 | Given a Linux container without `libQt6*`, when `ovt --version` runs, then it succeeds. |
| FR-CLI-108 | The same `ovt` binary MUST run on macOS, Linux and (as a test-only binary pushed with `adb`) Android; the Android APK does not ship the CLI. | chapter 13 §13.4, WI-1.500 | Given the `android-arm64` preset, when it is built, then `cli/ovt` exists and `adb shell /data/local/tmp/ovt --version` prints the version. |
| FR-CLI-109 | `ovt --help` and `ovt <sub> --help` MUST print within 50 ms and MUST NOT load any plugin or open any file. | §12.1.2, WI-1.500 notes | Given `time ovt analyze --help`, when it runs on the M1 reference, then wall time is ≤ 50 ms. |
| FR-API-101 | `pip install ovt` on a supported platform MUST import without any system dependency other than libc (glibc ≥ 2.28 on `manylinux_2_28`; libstdc++ linked statically into the extension) or macOS 13. | §12.4.1, WI-4.540 step 8 | Given a fresh `python:3.12` manylinux container, when `pip install ovt && python -c "import ovt; ovt.doctor()"` runs, then it exits 0. |
| FR-API-102 | `fa.grid.*`, `pic.y/u/v` and the `plane()` method of the Python `FrameAnalysis` wrapper MUST be zero-copy (no allocation proportional to the data size). | §12.4.2 "Zero-copy rule", WI-4.541 | Given a 4K frame, when `tracemalloc` wraps `fa.grid.qp`, then the peak allocation is < 4 KiB. |
| FR-API-103 | Every `ovt_status` ≠ `OVT_OK` MUST raise the corresponding `OvtError` subclass with the `Diagnostic` attached (chapter 12 §12.4.2). | §12.4.2 exception classes, WI-4.540 step 3 | Given a truncated file, when `ovt.open(f).video.index()` runs, then `ovt.Corrupt` is raised with `.diagnostic["code"]` set. |
| FR-API-104 | `ovt.metrics.run(...)` with `metrics=["vmaf"]` MUST give pooled values equal to the `vmaf` CLI output within 1e-4. | §12.4.2 metrics, WI-4.542 | Given the Netflix test vectors (chapter 14), when both run, then `abs(diff) < 1e-4` for every frame. |
| FR-API-105 | The Python stubs MUST describe every public symbol and `mypy --strict` on `python/examples/` MUST pass. | §12.4.1 "Typing", WI-4.545 | Given the CI job `python-typecheck`, when it runs on `python/`, then it exits 0. |
| FR-API-106 | `import ovt` MUST take ≤ 300 ms (no plugin scan at import; scan on first use). | §12.4.2 `ovt.plugins`, WI-4.540 | Given `python -X importtime -c "import ovt"`, when it runs on the M1 reference, then the cumulative import time is ≤ 300 ms. |

### 12.1.2 Global options (accepted before or after the subcommand)

| Flag | Type | Default | Description |
|---|---|---|---|
| `--format <f>`, `-f` | enum `json\|fb\|csv\|yuview\|text` plus the subcommand-specific `aom-inspect`, `mv-csv` (`analyze`) and `vmaf-json` (`metrics`) | `json` if stdout is not a TTY, else `text` | Output encoding. See §12.1.4. |
| `--json` | flag | | Alias of `--format json` (D3; chapters 04, 09, 11 and 14 use this spelling). JSON is pretty-printed on a TTY and compact otherwise; `--pretty`/`--compact` override. |
| `--text` | flag | | Alias of `--format text`. |
| `--flatbuffers` | flag | | Alias of `--format fb` (chapter 04 FR-CLI-002 spelling). |
| `--pretty` / `--compact` | flag | by TTY | Force 2-space-indented or single-line JSON regardless of the TTY test. Mutually exclusive (exit 2). |
| `--output <path>`, `-o` | path | `-` (stdout) | Write the result to a file instead of stdout. Required for `fb` when stdout is a TTY (refuses to print binary to a terminal; exit 2). |
| `--cache-dir <dir>` | path | `$OVT_CACHE_DIR` else the platform cache root of chapter 06 §6.7 (D32): `~/Library/Caches/org.openvideotools.ovt/` (macOS), `$XDG_CACHE_HOME/ovt/` (Linux; `~/.cache/ovt/` when unset), `Context.getCacheDir()/ovt/` (Android) | Location of the on-disk index/analysis cache (chapter 06 §6.7). |
| `--no-cache` | flag | off | Neither read nor write the cache. |
| `--plugin-dir <dir>` | path, repeatable | `$OVT_PLUGIN_PATH` (colon-separated) plus built-in search paths (§12.3.11) | Directories searched for `libovt_plugin_*.{so,dylib}`; given, they **replace** `OVT_PLUGIN_PATH`, and the plugin host always appends the built-in search paths of §12.3.11. The CLI does this with the nine functions as they are: it hands each `--plugin-dir` to `ovt_plugins_add_search_path()` and removes `OVT_PLUGIN_PATH` from its own process environment before the first scan, so the §12.3.11 order yields the flag's directories followed by the platform defaults; a library embedder that wants the same leaves the variable unset (#1043). |
| `--threads <n>` | int ≥ 0 | 0 (= hardware concurrency, capped at 16) | Worker threads for `ovt::jobs::Pool`; decoders receive `min(n, 8)`. |
| `--log-level <l>` | enum `trace\|debug\|info\|warn\|error\|fatal\|off` | `warn` | Log threshold for stderr. Maps to `ovt_log_fn` levels 0..5 (`off` = 6, §12.3.4). An explicit `--log-level` wins over `--quiet`, which wins over `OVT_LOG_LEVEL`. JSON log lines (`--format json`) use these lower-case names (`{"level":"warn","module":"cli","msg":"…"}`); text log lines use the chapter 07 §7.1.6 line format. |
| `--log-file <path>` | path | | Append log lines to this file instead of stderr (same threshold). Diagnostics still go into the result's `diagnostics[]`; with `--format json` the log lines written to the file (or stderr) are JSON Lines `{"level","module","msg"}`, otherwise human text (chapter 04 FR-CLI-003/FR-CLI-015). |
| `--partial-ok` | flag | off | On exit 7 (`CANCELLED`) or 5 (`CORRUPT`) keep the partial `--output` file instead of deleting it; stdout output is always flushed as far as it was produced (§12.1.3). Without the flag a partial `-o` file is removed so that scripts never consume a truncated result silently. |
| `--progress` | flag | off | Emit progress to stderr. If stderr is a TTY: a single rewriting line `[####      ] 42% frames 1200/2850 ETA 00:12`. If not a TTY: one JSON Lines record per ≥ 1 % step `{"progress":0.42,"done":1200,"total":2850,"stage":"index"}` (`progress` is the reached 1 % step, not the raw fraction). |
| `--time` | flag | off | Append a `timing` object to the envelope (`--format json`) or print it as a `timing:` footer on stderr (`text`, `csv` and `fb`: the v1 `fb` stream carries no timing): `{container_ms, index_ms, analysis_ms, seek_ms, decode_ms_per_frame, first_frame_ms, metrics_fps, wall_ms, cache_hit}`. Each subcommand fills the members it measured and omits the others (`cache_hit` is a boolean; `metrics_fps` = scored frames / scoring wall time). Chapter 04 performance acceptance tests (NFR-001…NFR-006, FR-DEC, FR-VQ) read these members; `dump --time` adds its per-frame members (§12.2.6). (OI-13.) |
| `--quiet`, `-q` | flag | off | Equivalent to `--log-level error`, suppresses the `text` format footer. |
| `--color <m>` | enum `auto\|always\|never` | `auto` | ANSI colour in `text` output. |
| `--version`, `-V` | flag | | Prints `ovt <semver> (core <semver>, api <OVT_API_VERSION>)` as line 1, then (WI-1.515, #1369, FR-GEN-010) a `third-party:` heading with one indented line per third-party library the binary was built against (`ffmpeg`, `aom`, `dav1d`, `de265`, `vmaf`, `placebo`: bundled libraries show the pinned version, system libraries the found version followed by `(system)`, libraries not built into the binary are left out; the list is the build's own, not the libraries a loaded plugin uses) and a `plugins:` heading with one indented line per loaded plugin (`id version (license)`), and exits 0 (`text` and `json` only; `fb`/`csv` are `CLI-0002`). With `--format json`: `{"ovt":"1.2.0","core":"1.2.0","api":"1.2.0","build":{"commit":"<sha>","profile":"release","platform":"macos-arm64"},"features":["aom","de265","vmaf","uvq"],"third_party":[{"name":"ffmpeg","version":"7.1.1"}],"plugins":[{"id":"ffmpeg","version":"1.0.0","license":"LGPL-2.1-or-later"}]}` (seven keys; `third_party` is the array of `ovt_build_info_json`, §12.3.3). Qt appears only in the GUI's report: `ovt-studio --version` keeps WI-1.450's `core <v>` and `Qt <v> (built with <v>)` lines before the same two sections, and Help ▸ About shows the same data (#1369, PR #1370). |
| `--help`, `-h` | flag | | Help for the tool or the subcommand. |

Precedence: command-line flag > environment variable (`OVT_CACHE_DIR`, `OVT_PLUGIN_PATH`, `OVT_THREADS`, `OVT_LOG_LEVEL`, `OVT_FORMAT`) > built-in default. The alias flags (`--json`, `--text`, `--flatbuffers`, and the per-subcommand aliases listed in §12.2.0) are ordinary CLI11 flags that set the same variable as the canonical option (an agreeing pair such as `--json --format json` is accepted; a disagreeing pair such as `--json --format csv` or `--json --text` is `CLI-0006`); `--help` lists them under an "Aliases" heading and the GUI's "Copy as command" (§12.5) always emits the canonical spelling. `--threads` and `--log-level` MUST be honoured identically by the GUI (chapter 11 settings dialog).

The parser is **CLI11** (vcpkg port `cli11`, BSD-3-Clause). Subcommands and flags are `kebab-case` (§0.4). Unknown flags are an error (exit 2), never ignored. Every flag has a long form; only `-f`, `-o`, `-q`, `-h`, `-V`, `-t` (track), `-n` (frame count), `-r`/`-d`/`-m` (`metrics`) have short forms.

### 12.1.3 Exit codes

| Code | Name | When | Maps from `ovt_status` |
|---|---|---|---|
| 0 | `OK` | Result produced. Diagnostics of severity Info/Warning may be present. | `OVT_OK` |
| 1 | `ERROR` | Unclassified failure (internal error, assertion). A bug; always logs a stack trace at `--log-level debug`. | `OVT_E_INTERNAL`, `OVT_E_NOMEM` |
| 2 | `USAGE` | Bad flag, missing argument, unsupported format for the subcommand, mutually exclusive flags, invalid environment variable value. The message is always one human line ending with `See 'ovt <sub> --help'.`, also under `--format json` (chapter 04 FR-CLI-003); every other diagnostic and every log line follows `--format json`. | `OVT_E_INVALID_ARG` |
| 3 | `IO` | File not found, permission denied, read error, cannot write `--output`. | `OVT_E_IO` |
| 4 | `UNSUPPORTED` | Format/codec/feature recognised but not implemented (e.g. MXF in phase 1, a plugin missing for the codec). | `OVT_E_UNSUPPORTED` |
| 5 | `CORRUPT` | Input violates its specification badly enough that the requested result is incomplete. Partial output IS still written (as much as could be produced) together with `diagnostics[]`. | `OVT_E_CORRUPT` |
| 6 | `PLUGIN` | A plugin failed to load, has the wrong ABI version, or returned an error. | `OVT_E_PLUGIN` |
| 7 | `CANCELLED` | SIGINT/SIGTERM received, or `--timeout` elapsed. Partial output is written and flushed. | `OVT_E_CANCELLED` |
| 8 | `MISMATCH` | Only `ovt verify`, `ovt metrics --fail-below` and `ovt analyze --verify-with` (§12.2.8): the check ran and found a difference / threshold violation. | n/a |
| 9 | `PARTIAL` | Multi-input commands (`metrics` with several `--distorted`, `bdrate` with several files) where some inputs succeeded and others failed; per-input status is in the output. | n/a |

Rules: codes 3–7 are chosen from the *first* error that aborted the command. When an input failed (exit 9 `PARTIAL`) and a successful input also misses a `--fail-below` threshold, the exit code is 9, because the result is incomplete; the `CLI-0015` diagnostics are still written (#2110). Signals: `SIGINT` cancels the current `ovt_Job`, waits ≤ 2 s for workers, writes partial output (to stdout always; to `-o` only with `--partial-ok`, §12.1.2), exits 7 within 200 ms of the signal for index/probe/syntax commands (decoders may need the full 2 s drain); a second `SIGINT` exits immediately with 130. This table is the only exit-code table of the specification (D3): chapter 04 FR-CLI-003, chapter 08 WI-1.235 and chapter 14 use these numbers. Diagnostics of severity `Error` in `diagnostics[]` do not by themselves change the exit code unless the requested result is incomplete (then 5); `--strict` (accepted by every subcommand that can emit diagnostics) turns any `Error`-severity diagnostic into exit 5.

**Diagnostic registry (`CLI-*`, D2; owned by this chapter).** Codes raised by the command-line layer itself (argument parsing, output writing); every other code comes from the library and is passed through unchanged. Each is written to stderr as `error: <code> <message>` and, when an envelope can still be produced, into `diagnostics[]`.

| Code | Severity | Message template | When raised | Exit |
|---|---|---|---|---|
| `CLI-0001` | Error | `unknown option '{opt}' for '{subcommand}'` (or `unknown subcommand '{name}'`) | every CLI11 parse failure, also `a subcommand is required` (bare `ovt`), `unexpected argument '{arg}' for '{subcommand}'`, a bad value (also `ovt dump --pixel` out of the coded picture and a PNG `-o` without `{display_index}` for more than one frame, §12.2.6, #1223; `--format aom-inspect` on a non-AV1 stream or stored record, `format aom-inspect is only for AV1; the stream is H264`, and an unknown `--yuview-types` name, §12.2.8, #1401) and a missing positional; the message appends `--help` guidance and, within edit distance 2 of a long option or subcommand, `(did you mean '--json'?)` | 2 |
| `CLI-0002` | Error | `format '{fmt}' is not supported by '{subcommand}'` | `--format` value outside the subcommand's set (§12.2.0 table) | 2 |
| `CLI-0003` | Error | `bad selector '{sel}': {reason}` | frame/sample/track selector (§12.1.5 grammar) does not parse, or an index exceeds the stream (`{reason}` = `index 500 > last frame 299`) | 2 |
| `CLI-0004` | Error | `cannot write '{path}': {errno text}` | `-o`/`--planes-dir` target not creatable or not writable | 3 |
| `CLI-0005` | Warning | `partial result: {n} of {m} items failed` | `--partial-ok` set and at least one item failed (§12.1.3 rules) | 9 |
| `CLI-0006` | Error | `options {a} and {b} are mutually exclusive` | e.g. `--frame` with `--all`, `--hull` without `--anchor`, `--json` with `--format csv`, `ovt probe --bytes` or `--list-diagnostics` with a view flag (#829), `ovt index --summary`, `--gop` or `--refgraph` with `-f fb` and `--summary` with `--with-units` or `--with-headers` (#1174), `ovt syntax --list` with a selector or shortcut (#823), `ovt syntax --hex` with `--format csv` or `fb` (#824), `ovt dump` with none of `--md5`, `-o`, `--info`, `--pixel`, `--histogram` (`options --md5, -o, --info, --pixel and --histogram: one is required`, #1223) or `--format fb` with `-o -` (§12.2.6, #1189), `ovt dump --range` with a non-PNG container and, with a PNG container, `--plane` other than `all`, `--bitdepth` other than `native` or `-o -` (§12.2.6, #1223), `ovt dump --diff` with `--format fb` and `--order decode` on the playback path (§12.2.6, #1199), `ovt frames --columns` or `--stats` with `-f json` or `fb` (§12.2.5, #1212), `ovt analyze --all` with `--frame`/`--range`/`--frames`, `--fields` or `--no-*` with `--format yuview`/`aom-inspect`, `--planes` ≠ `none` with neither `-o` nor `--planes-dir` (`option --planes needs -o or --planes-dir`), and none of `--frame`/`--range`/`--frames`/`--all` (`one of --frame, --range, --frames or --all is required`) (§12.2.8, #1289), a selector, `--all` or `--plugin` with a stored `--validate` input, `--format yuview` with a stored input that is not a cache entry, and `--yuview-types`/`--yuview-poc-column` with a format other than `yuview` (§12.2.8, #1401), `ovt hdr --format csv` without `--measure` (`option --format csv needs --measure`, §12.2.11, #1295), `ovt hdr --compare-declared` without `--measure` (`option --compare-declared needs --measure`, §12.2.11, #1295, PR #1323), `ovt metrics -f vmaf-json` or `--vmaf-json` without a libvmaf metric in `-m` (`option --format vmaf-json needs a libvmaf metric`, §12.2.9, #2107) | 2 |
| `CLI-0007` | Error | `stdin ('-') may be used for one input only and must be a regular file or pipe` | `-` given twice, or the input needs seeking and stdin is not seekable (§12.1.5) | 2 |
| `CLI-0008` | Error | `plugin '{id}' not found; installed: {list}` | `--plugin <id>` / `--verify-with <id>` names an unloaded plugin (`ovt plugins` lists them), or, for either flag, a loaded plugin that does not analyse the stream's codec; in both cases `{list}` names only the installed analysis plugins that take the stream's codec, never every plugin and never a status string (Reviewer C on PR #1573, comments 8062879203 and 8063103995). An `ovt analyze --verify-with` run that finds both a verify mismatch and a `--validate` Error exits 8, not 5: the user asked for the comparison explicitly, both record sets are still written and both kinds of diagnostic are present (the §12.1.3 "first error" rule covers only the aborting codes 3–7) | 6 |
| `CLI-0009` | Error | `input '{path}': {reason}` | file missing, unreadable or not sniffable as any supported format (wraps `IO-*`/`CNT-*` library diagnostics for the top-level message); also an input recognised as a JSON export or a stored record that does not parse or fails verification (`ovt cache import` §12.2.13, `ovt dump --diff` §12.2.6; `ovt analyze --validate` stored input §12.2.8, #1401: `no records`, a non-record `*.fa` member, a duplicate `decode_index`, mixed codecs or broken `fb` framing are exit 4), which is the exit-5 row's "input violates its specification" | 3 (missing/unreadable), 4 (not recognised), 5 (recognised but does not parse or verify) |
| `CLI-0010` | Error | `refusing to write binary to a terminal; use -o` | `--format fb` with stdout a TTY and no `-o` (WI-1.500 step 4) | 2 |
| `CLI-0011` | Error | `invalid value '{value}' in {variable}` | `OVT_FORMAT`, `OVT_THREADS` or `OVT_LOG_LEVEL` holds a value the matching option would reject | 2 |
| `CLI-0012` | Info | `{view} is not available: {reason}` | a subcommand asked for a derived view the core cannot produce yet: `ovt info` when `ovt_container_hdr_metadata`/`ovt_stream_color` or `ovt_stream_index_summary` returns `OVT_E_UNSUPPORTED`, or `ovt_stream_color` returns `OVT_E_INVALID_ARG` because the index is not built (`{view}` is `tracks[n].color` or `index_summary`; for the index case the text is `'tracks[n].color' omitted: the stream colour needs the index (run with --full)`, §12.2.1, #783, #1554); `ovt probe` when a view flag's core call returns `OVT_E_UNSUPPORTED` or has no entry point yet (`{view}` is the flag's result key, e.g. `encryption`, `edit_lists`, `diagnostics` for `--validate`/`--demux-check`, §12.2.2, #829); `ovt doctor` for a capability that is not available (`{view}` is the probe name, Info when absent, Warning when the probe failed or crashed, §12.2.16, #1128); **Error** when the unavailable view is the command's whole result and the command exits 4: `ovt dump --stage <s>` for a stage the plugin does not provide (`stage <s> is not available: {reason}`, §12.2.6, #1189, #1935), `ovt dump --order decode` at a hidden AV1 frame whose planes the plugin cannot deliver (`stage <stage> is not available for decode index <d>: plugin <id> delivered no luma plane for it`, §12.2.6, #1946) and `ovt dump --no-film-grain` on a playback table without the capability flag (`film-grain control is not available: <decoder id> cannot disable film grain`, WI-1.507d, #1199), `ovt dump --histogram u|v` on a 4:0:0 stream (`histogram of plane u is not available: 4:0:0 stream`) and `ovt dump --png/--png16` when the renderer fails to initialise or the CLI was built without `libovt-render` (`png output is not available: <reason>`, WI-1.507c, #1223), and `ovt hdr --measure` on a matrix or sample layout `ovt_hdr_measure` does not convert (`measure is not available: matrix <n> (<H.273 name>) is not converted`, §12.2.11, #1295). One Info per missing view | unchanged (4 for the Error case) |
| `CLI-0013` | Info | `validated {n} record(s) from {path}` | `ovt analyze --validate` on a stored input, always, after validating (a cache entry may hold only some of the stream's frames, so exit 0 means those records are valid, not the stream; §12.2.8, #1401) | unchanged |
| `CLI-0014` | Info | `source hash not checked: no StreamIndex for a stored input` | `ovt analyze --validate` on a stored input with neither a cache entry's hash nor an `index.fb` (a lone `.fa` file, an arbitrary directory, an `fb` stream): V-023 checks only the grammar (§12.2.8, #1401) | unchanged |
| `CLI-0015` | Error | `threshold not met: {metric} pooled mean {value} < {threshold} for '{distorted}'` | `ovt metrics --fail-below`: one diagnostic per (distorted, threshold) that fails, in command-line order of `--distorted`, then of `--fail-below`; `{value}` printed with `%.6f`, `{distorted}` the path as given; in JSON it goes in the envelope's `diagnostics[]`, never inside `report` (§12.2.9; Reviewer C ruling on `spec-question` #2110) | 8 |
| `CLI-0016` | Error | `metric registry unavailable: {reason}` | `ovt metrics` (with or without `--list`) when `ovt_metrics_list_descriptors` fails; `{reason}` is the library's `ovt_last_error_json` code and message when there is one, otherwise `ovt_status_string`. Only `ovt metrics` uses the code for now; a later subcommand that needs the registry (`ovt models`, WI-3.530e) reuses it. The first WI-3.530 PR that opens after this row merges switches the CLI from `CLI-0009` to this code (accepted `spec-question` #2165) | status-to-exit mapping (`from_status`): 4 for an unsupported call, 1 otherwise |

### 12.1.4 Output formats

**`json`.** UTF-8, one JSON document, 2-space indentation when stdout is a TTY, compact otherwise (`--pretty` forces indentation). Every document is an *envelope*:

```json
{
  "$schema": "https://ovt.dev/schema/ovt-cli-1.json",
  "ovt_version": "1.2.0",
  "schema_version": 1,
  "command": "probe",
  "input": { "path": "a.mp4", "size_bytes": 1234567, "source_hash": "<hex sha-256 as in StreamIndex.source_hash>" },
  "result": { },
  "diagnostics": [ { "severity": "Warning", "code": "CNT-2001", "message": "stts.sample_delta == 0 for a non-last sample", "span": {"bit_offset": 0, "bit_length": 0}, "spec_ref": "ISO/IEC 14496-12 §8.6.1.2" } ],
  "status": "OK"
}
```

`input.path` is the path exactly as given on the command line (so output is deterministic for the same invocation). `diagnostics[].code` follows backbone rule 6 / D2 (`<FAMILY>(-<QUALIFIER>)*-<nnnn>`); the generated `schemas/ovt-cli-1.schema.json` constrains it with `^[A-Z][A-Z0-9]*(-[A-Z0-9]+)*-[0-9]{4}$` (#1128: the earlier pattern rejected qualified codes such as `DEC-PLUGIN-0001`). `result` is the JSON mapping of the FlatBuffers root table named by the subcommand (table 12.2.0), produced by OVT's own reflection-based printer (`ovt_fb_to_json`, §12.3.8; chapter 06 §6.8.1 is the normative field-for-field rule set). The printer follows `flatc --json` where flatc has a rule and adds the rules flatc lacks: field names as in the schema (`snake_case`), enums as their *names* (`"PredKind": "Inter"` → `"pred": "Inter"`), structs as objects, vectors as arrays, absent fields omitted, `ulong`/`long` as JSON numbers when |v| ≤ 2^53 and as decimal **strings** otherwise (flatc prints them as numbers, which loses precision in JavaScript consumers), `[ubyte]` vectors as arrays of numbers (as flatc prints them) **except** the hash-like fields `source_hash`, `reference_source_hash`, `distorted_source_hash`, `default_kid`, `system_id`, `uuid`, `iv`, `kid`, `kids`, `default_constant_iv` and `bytes`, which are lowercase hex strings (chapter 06 §6.8.1), and `float`/`double` printed as the shortest round-trip decimal in the ECMAScript `Number.prototype.toString` layout (chapter 06 §6.8.1; floating-point `std::to_chars` needs macOS 13.3, above the 13.0 deployment target, so the printer uses fmt), `NaN`/`±Inf` as the strings `"nan"`, `"inf"`, `"-inf"`. All numbers use `.` as decimal separator and no thousands separator regardless of `LANG`/`LC_ALL`; the CLI calls `setlocale(LC_NUMERIC, "C")` before any formatting and the printer never uses locale-dependent functions (chapter 04 FR-CLI-010). The nested FlatBuffers `Block.ext`, `FrameAnalysis.filter_params`, `FrameInfo.ref_state`, `HevcCu.palette` and `Av1Block.palette` are **replaced in place** by the decoded object under the same key (the sibling `*_type` field is kept; chapter 06 §6.8.1); there are no `*_decoded` keys. JSON Schema files for the envelope and for every root table are generated at build time by `tools/fbs_to_jsonschema.py` from the `.fbs` files into `docs/spec/schemas/<Table>.schema.json` (chapter 04 FR-CLI-002; WI-1.501) and the `json` output of every subcommand MUST validate against them.

**JSON compatibility policy (normative; the CI-consumer guarantee).** `schema_version` in the envelope is an integer that is bumped only on a breaking change of the envelope or of a root table's JSON mapping. Within one `schema_version` changes are **additive only**: new fields, new enum names and new diagnostic codes may appear; existing field names, types, units, enum names, the envelope keys and the exit-code table never change or disappear. A consumer MUST ignore unknown fields. A breaking change bumps `schema_version`, bumps `OVT_API_VERSION_MAJOR` (§12.3.2) in the same release, is listed in `CHANGELOG.md` under `changed`, and the previous layout stays readable by `ovt cache import` (§12.2.13) for one major version. The generated JSON Schemas (`docs/spec/schemas/`, WI-1.501) are versioned by the same integer (`ovt-cli-<schema_version>.schema.json`) and `tools/check_schema_compat.py` (chapter 13 WI-0.003) fails a PR that removes or retypes a field without a bump. This paragraph is the policy chapter 17 OI-14 referred to; it is owned here.

**`fb`.** Binary FlatBuffers. Framing: the output is an **OVT FlatBuffer stream** = the 8-byte magic `OVTFBS\x01\x00` followed by zero or more *size-prefixed* FlatBuffers (`flatbuffers::FinishSizePrefixed`), each carrying its 4-byte `file_identifier`. Identifiers are fixed in the schemas (chapter 06 §6.1.1 is the authoritative list): `ContainerRoot` (the `OVTC` root; `ContainerTree` is its `tree`, #829) = `OVTC`, `StreamIndex` = `OVTI`, `SyntaxNode` (root for `syntax`) = `OVTS`, standalone `FrameInfo` (`ovt frames` records, #1212) = `OVTF`, `FrameAnalysis` = `OVTA`, `MetricsReport` = `OVTR`, `PluginList` = `OVTP`, `CliEnvelope` = `OVTE`. `MetricsResult` is not a root table: `ovt metrics` emits one `MetricsReport` record per successful `--distorted`, in command-line order, and `record_count` counts them (accepted `spec-question` #2110); a failed input has no record, its `CLI-0009` diagnostic names the path (`input '<path>': …`) and each record carries `distorted_name`, so an `fb` reader can still tell which input failed. `ovt dump --diff` accepts an `fb` stream with exactly one record, so a single-distorted run still diffs; a multi-distorted stream is "more than one record", exit 4. The first record of every stream is a `CliEnvelope` (schema below) and the remaining records are the results; a consumer reads the identifier to know the root type. Planes (`ovt dump`) are never inside the fb stream; they go to a separate file.

The envelope table is `ovt.fb.CliEnvelope` (`core/schema/ovt_model.fbs`, chapter 06 §6.3 "CLI / API report tables", `file_identifier "OVTE"`): fields `ovt_version`, `schema_version`, `command`, `input_path`, `input_size`, `source_hash`, `record_count` (number of result records that follow), `diagnostics`, `status`. Chapter 06 is the only place the schema text lives; this chapter never redefines tables.

**`csv`.** RFC 4180, comma separator, `\n` line ending, header row first, UTF-8, no BOM, numbers with `.` decimal separator and at most 6 fractional digits (trailing zeros dropped, `-0` printed as `0`, NaN/±Inf as `nan`, `inf`, `-inf`), booleans as `0`/`1`, enums as names. Column sets are fixed per subcommand (§12.2). A `csv` request on a tree-shaped result (`probe`, `syntax`) flattens the tree with the columns `depth,path,name,descriptor,value,bit_offset,bit_length,spec_ref` where `path` is `/`-joined names with `[i]` for array elements. The CSV mirrors the JSON values: a container row (a `BoxNode` of `probe`, a `Unit` of `syntax`) carries its `file_span` in bits, absolute in the file (`bit_offset = offset × 8`, `bit_length = length × 8`; `descriptor` is `box` or `unit`, `value` the length in bytes), while a field row carries `Field.span`/`SyntaxNode.span` exactly as the JSON does, relative to the owning box (chapter 06 §6.2.7) or unit (chapter 07 §7.2); the absolute bit position of a field is the nearest ancestor container row's `bit_offset` plus its own (#835).

**`yuview`.** YUView statistics CSV ("Statistics Extension Syntax", semicolon-separated, `%;syntax-version;v1.2` header). Exact mapping of `CellGrid`/`Block`/`MotionVector` to YUView types is normative in chapter 06 §6.8.2; `analyze --format yuview` MUST produce a file that YUView 2.14 opens over the matching decoded YUV without warnings.

**`vmaf-json`.** Only for `metrics`: the libvmaf `--json` layout, one chapter 09 §9.5.8 document per successful `--distorted`, in `-d` order, each on one line ending in `\n` (JSON Lines; with one `-d` exactly one document); a failed input writes no line (exit 9); `--pretty` does not apply (accepted `spec-question` #2150; chapter 09 §9.9 key mapping; also available as a side file through `--vmaf-json <path>`, §12.2.9).

**`mv-csv`.** Only for `analyze`: one row per `MotionVector` (`--csv-rows mv`, §12.2.8).

**`aom-inspect`.** Only for `analyze` on AV1: the JSON emitted by libaom `examples/inspect.c` (per-frame object with `frame`, `frameType`, `baseQIndex`, `tileCols`, `tileRows`, and the `--combined`-style arrays `blockSize`, `transformSize`, `transformType`, `mode`, `uv_mode`, `skip`, `filter`, `cdef_level`, `cdef_strength`, `motionVectors`, `referenceFrame`, `segment_id`, `qindex`), one object per line. Fields OVT cannot derive for other codecs are omitted (`aom-inspect` for H.264/HEVC is `CLI-0001` `format aom-inspect is only for AV1; the stream is H264`, exit 2, checked before any decoding and, for a stored `--validate` input, on every record as it is read; a record the writer still rejects with `std::invalid_argument` is a logged Error, exit 1; §12.2.8, #1401).

**`text`.** Human-readable; never parsed by tools; may change between versions. Tables use fixed-width columns; sizes use SI suffixes with one decimal (`12.3 MB`); times as `HH:MM:SS.mmm`.

### 12.1.5 Input selection conventions (shared by all subcommands)

| Flag | Type | Default | Description |
|---|---|---|---|
| `<input>` | positional path or `-` | required | Container or elementary stream. Format sniffed by `ovt::container` (chapter 08); `--input-format <isobmff\|ivf\|annexb\|obu\|y4m\|raw>` overrides sniffing. `-` as an input is always copied to a private temporary file under `<cache-dir>/spool` (the system temporary directory when that cannot be created); the copy is removed when the command ends, an input read from stdin (`-`) is never cached and the run behaves as if `--no-cache` were given (a repeat run never hits the cache; Reviewer C on PR #1371), and output names the input `-`. The spool stops with `CLI-0004` before the filesystem's free space falls below min(1 GiB, 5 % of its size); a second `-` is `CLI-0007` (WI-1.516, #1369). |
| `--track <n>`, `-t` | int | first video track | Container track index as listed by `ovt info`. For elementary streams only `0` is valid. |
| `--codec <c>` | enum `h264\|h265\|av1` | from container / sniffed | Force the codec for Annex B / raw inputs whose sniffing is ambiguous. |
| `--raw-format <WxH:pix_fmt[:fps_num/fps_den]>` | string | | Geometry for headerless `.yuv` inputs, e.g. `1920x1080:yuv420p10le:30000/1001` (D21; the bare `--raw` is the `dump` output shorthand of §12.2.6 and is **not** accepted as an input-geometry flag). `pix_fmt` is an FFmpeg pixel-format name (`gray`, `gray10le`, `yuv420p`, `yuv420p10le`, `yuv422p`, `yuv444p12le`, …; chapter 08 §8.6.6 lists the accepted set); the frame rate part is optional and defaults to `25/1` (`--raw-fps <num/den>` overrides it). The same string is the `raw_format` argument of `ovt_container_open_format` (§12.3.7) and the `raw=` argument of `ovt.open` (§12.4.2); chapter 04 FR-CLI-012 and FR-CNT-014, chapter 08 §8.6.6 and chapter 14 use this flag with the shortened spelling `--raw-format WxH:fmt`. |
| `--raw-candidates` | flag | off | For a `.yuv` input without `--raw-format`: print the candidate geometries chapter 08 §8.6.6 proposes from the file size (as `diagnostics[]` of code `CNT-RAW-0002`) and exit 4 instead of guessing. |
| `--frames <sel>` | selector | all | Frame selection: `N`, `A-B` (inclusive), `A-` (open-ended), `A-B/S` (step), `A,B,C`, `rap` (RAPs only), `every:N`, `all`; indices are **display indices** unless `--order decode`. Multiple selectors are unioned. This **selector grammar** is the only one in the CLI: `--units`, `--samples`, `--range`, `--boxes` and every other range-valued option use it. |
| `--order <o>` | enum `display\|decode` | `display` | Interpretation of frame indices in flags and ordering of per-frame output. |
| `--timeout <s>` | float seconds | 0 (none) | Cancel the job after this wall time; exit 7. |

---

## 12.2 The `ovt` command-line grammar

### 12.2.0 Overview

```
ovt [global options] <subcommand> [subcommand options] [<input> ...]

Subcommands (phase in brackets):
  info        (1) one-screen summary of a file: format, tracks, codec, duration, HDR
  probe       (1) container tree (boxes/fields with byte offsets), tracks, samples, fragments, HDR metadata
  syntax      (1) NAL/OBU unit list and header syntax tree with bit offsets; --trace text
  index       (1) build/print the StreamIndex (frames, RAPs, sizes, refs); warms the cache
  frames      (1) per-frame table (type, size, QP, POC, pts, refs)
  dump        (1) decoded pictures per stage as YUV/Y4M; MD5
  extract     (1) write unit/sample/frame ranges to a new elementary stream or Y4M
  analyze     (2) block-level FrameAnalysis export (fb/json/yuview/aom-inspect)
  plugins     (2) list analysis/metric plugins with capabilities and licences
  metrics     (3) full/no-reference quality metrics with normalisation and pooling
  bdrate      (3) Bjøntegaard-delta between RD curves
  hdr         (3) HDR metadata and per-frame light-level measurements
  verify      (4) decoded-picture-hash SEI check; plugin-vs-oracle picture compare
  doctor      (4) environment report: plugins, HW decoders, GPU/HDR, cache
  cache       (1) list / clear / stats / import of the on-disk cache
  completion  (1) shell completion scripts (bash, zsh, fish)
  render      (1) offscreen render of one frame to PNG (SDR/HDR targets, overlays)   §12.2.18
  compare     (3) pixel-level A/B comparison: first difference, identity, diff image §12.2.19
  stats       (2) aggregate block statistics / coding-tool usage over a range        §12.2.20
  hrd         (4) HRD / decoder-model buffer trace                                    §12.2.21
  scenes      (3) shot-boundary detection -> SceneSegment list                        §12.2.22
  models      (3) list / fetch / verify downloadable metric models                    §12.2.23

Aliases accepted for compatibility with other chapters (same grammar, same output): `decode` = `dump` (chapter 04 FR-CLI-007),
`units` = `syntax --list` (WI-1.504; chapter 07 WI-1.128 is superseded, chapter 16 §16.3). `hdr-scan`, `measure`, `render-frame`, `validate`,
`import` and `fbdiff` are NOT subcommands (use `hdr --measure`, `render`, `index --validate` / `analyze --validate`, `cache import`, `dump --diff`; D3).
```

**Alias spellings.** Chapters 04, 07, 09 and 14 use older spellings for some options. The following aliases are accepted by the parser as flags that set the same variable as the canonical option; everything else about them (type, default, output) is the canonical option's. New text MUST use the canonical spelling.

| Alias (where) | Canonical |
|---|---|
| `--json`, `--text`, `--flatbuffers` (global) | `--format json`, `--format text`, `--format fb` (§12.1.2) |
| `--tree` (`probe`) | `--boxes --expand all` |
| `--units <sel>`, `--types <list>`, `--text` (`syntax`) | `--unit <sel>`, `--type <list>` (comma list = repeated flag), `--format text` |
| `--nocrop`, `--display-order`, `--decode-order`, `--plane-stage <s>` (`dump`/`decode`) | `--no-crop`, `--order display`, `--order decode`, `--stage <s>` |
| `--unit <sel>`, `--frame <sel>` (`extract`; the former `--format <annexb\|obu\|ivf>` alias is dropped: it collided with the global `-f/--format`, #1215) | `--units <sel>`, `--frames <sel>` (`--to <fmt>` has no alias) |
| `--frames <sel>`, `--grid <list>`, `--include-hidden` (`analyze`) | `--range <sel>`, `--fields <list>`, `--order decode` |
| `--blocks`, `--mvs`, `--symbols`, `--ext` (`analyze`) | accepted no-ops (these parts are included by default; `--no-blocks` etc. drop them) |
| `--ref`, `--dist`, `--metrics <list>`, `--vmaf-model <m>`, `--no-align`, `--no-scale`, `--offset <n>`, `--quick`, `--map <n>`, `--display <m>`, `--interp <i>` (`metrics`, `bdrate`) | see the alias table of §12.2.9 and §12.2.10 |
| `--hash`, `--picture-hash`, `--plugin-compare <a>,<b>` (`verify`) | `--hash-sei`, `--hash-sei`, `--plugin <a> --against <b>` |
| `--format yuview-csv` (older spelling, accepted as an alias) | `--format yuview` |
| `--raw <WxH:pix_fmt[:fps]>` (older spelling of the input geometry) | **not an alias**: `--raw` is the `dump` output shorthand (§12.2.6); the input geometry is `--raw-format <WxH:pix_fmt[:fps]>` (§12.1.5). A `--raw` followed by a geometry string is rejected with exit 2 and the hint `use --raw-format`. |

| Subcommand | Root FlatBuffers table(s) in `fb`/`json` | `csv` | `yuview` | `text` |
|---|---|---|---|---|
| `info` | `ContainerTree` (tracks only, `root` empty) + `StreamIndex` summary (`frames` empty) | no | no | yes |
| `probe` | `ContainerTree`; `ContainerRoot` (+ `bitrate`) with view flags; `DiagnosticRegistry` / byte dump for `--list-diagnostics` / `--bytes` (§12.2.2, #829) | flattened | no | yes |
| `syntax` | `StreamIndex` with `units` (headers) or one `SyntaxNode` with `--unit` | flattened | no | yes (`--trace`) |
| `index` | `StreamIndex` | no | no | yes (summary) |
| `frames` | `StreamIndex.frames` as `[FrameInfo]` records | yes | no | yes |
| `dump` | `CliEnvelope` + `DumpManifest`; with `--diff` the CLI-only `DumpDiff` result shape in `json` only (`fb` is `CLI-0006`, #1199) | yes (md5 table) | no | yes |
| `extract` | `CliEnvelope` + `ExtractManifest` | no | no | yes |
| `analyze` | `[FrameAnalysis]` | per-cell | yes | yes (summary) |
| `plugins` | `PluginList` | yes | no | yes |
| `metrics` | array, one entry per `--distorted`: `{distorted, status, report}` with `report` = the chapter 09 §9.9.2 `ovt_metrics_export_json` document of that input's `MetricsReport`, present exactly when `status == "OK"` (a CLI-only shape in `ovt-cli-1.schema.json` produced by `tools/fbs_to_jsonschema.py` like `DumpDiff`, #1199; the type change to the `schema_version` 1 mapping is accepted only because `ovt metrics` had never shipped, so `schema_version` is not bumped; accepted `spec-question` #2110) | per-frame | no | yes |
| `bdrate` | `BdRateResult` | yes | no | yes |
| `hdr` | `HdrReport` | per-frame | no | yes |
| `verify` | `VerifyReport` | per-frame | no | yes |
| `doctor` | `DoctorReport` | no | no | yes |
| `cache` | `CacheReport` (`import`: `CliEnvelope` only) | yes | no | yes |
| `render` | `DumpManifest` (one `DumpOutput`, `container = "png"`) | no | no | yes |
| `compare` | JSON object per mode (§12.2.19; CLI-only `CompareFirstDiff` \| `CompareIdentical` \| `CompareIdentity` \| `CompareDiffImage` in `ovt-cli-1.schema.json`, #2128; no `fb`) | `--identity` only | no | yes |
| `stats` | JSON object (§12.2.20; no `fb`) | yes | no | yes |
| `hrd` | JSON object (§12.2.21; no `fb`) | yes | no | yes |
| `scenes` | `[SceneSegment]` records | yes | no | yes |
| `models` | JSON list (§12.2.23; no `fb`) | yes | no | yes |

`CliEnvelope`, `DumpManifest`, `ExtractManifest`, `PluginList`, `HdrReport`, `VerifyReport`, `DoctorReport`, `CacheReport` (and their nested tables) are defined in chapter 06 §6.3 (`core/schema/ovt_model.fbs`, block "CLI / API report tables"); `BdRateResult` and `RdPoint` are defined in chapter 06 §6.5 (`ovt_metrics.fbs`). §12.2.17 is only an index into those definitions. There is no separate `cli/schema/ovt_cli.fbs`.

### 12.2.1 `ovt info`

**Purpose.** The "what is this file" answer in one screen. Reads container headers and the first parameter sets only; never decodes pixels; MUST finish in ≤ 200 ms for any file on an M1 (NFR). Does not build the index unless `--full`. **Elementary streams and MPEG-TS (#1554, WI-1.240c):** `tracks[]` lists the records `ovt_container_track_info` returns (chapter 8 §8.5: one record for Annex B, OBU, IVF, Y4M and raw; one per PES PID for MPEG-TS, video PIDs by default and audio/data with `--all-tracks`), never an empty list for a file with a video stream; for a track whose `TrackInfo.timescale == 0` (an elementary stream) the fields it cannot fill are omitted: `codec_string`, `coded_size`, `crop`, `fps`, `sample_count`, `bitrate_bps`, `language`; every other rendering (ISOBMFF, Matroska, IVF, MPEG-TS) is byte-identical. With `--full`, after the index is built, `tracks[n].color` comes from `ovt_stream_color` for every reported video track whose container HDR view is absent (a container view wins where it exists); without `--full` it is omitted with one Info `CLI-0012` `'tracks[n].color' omitted: the stream colour needs the index (run with --full)`.

| Flag | Type | Default | Description |
|---|---|---|---|
| `--full` | flag | off | Also build the StreamIndex of the first video track in process (the cache belongs to `ovt index`; #1364) to report exact frame counts, GOP statistics and per-type sizes. |
| `--all-tracks` | flag | off | Include non-video tracks (audio, subtitles, metadata) in `tracks`. |

**Output (`result`).**

```json
"result": {
  "format": "isobmff", "brands": ["isom","iso6","mp41"], "duration_s": 60.027, "size_bytes": 23456789,
  "fragmented": true, "encrypted": false, "fast_start": true,
  "tracks": [ { "index": 0, "handler": "vide", "codec": "H265", "codec_string": "hvc1.2.4.L153.B0",
                "coded_size": {"x":0,"y":0,"w":3840,"h":2160}, "crop": {"x":0,"y":0,"w":3840,"h":2160},
                "chroma_format": 1, "bit_depth_luma": 10, "bit_depth_chroma": 10, "fps": "60000/1001",
                "sample_count": 3600, "bitrate_bps": 12345678, "language": "und",
                "color": { "primaries": 9, "transfer": 16, "matrix": 9, "full_range": 0, "max_cll": 1000, "max_fall": 400,
                           "mdcv_max_luminance": 10000000, "has_hdr10plus": false, "has_dolby_vision": false } } ],
  "index_summary": { "frames": 3600, "raps": 60, "gop_len_max": 60, "frame_types": {"I":60,"P":1200,"B":2340},
                     "avg_frame_bytes": {"I": 240000, "P": 60000, "B": 20000} }
}
```

`tracks[].color` is the JSON image of `ovt_ColorDescription` (§0.5.6); `index_summary` present only with `--full`. Until `ovt_container_hdr_metadata` (WI-1.240a, #1356, #1554)/`ovt_stream_color` (WI-1.240a) and `ovt_stream_index_summary` (WI-1.125c, #1361) return data, `ovt info` omits `tracks[].color` (respectively `index_summary`) when the call returns `OVT_E_UNSUPPORTED` (no view) or, from `ovt_stream_color`, `OVT_E_INVALID_ARG` (index not built, plain `ovt info`) and emits one `CLI-0012` (Info, `{view} is not available: {reason}`) per missing view; the exit code stays 0. `chroma_format`, `bit_depth_luma` and `bit_depth_chroma` are not in `TrackInfo` (chapter 08 §8.1.3) and are omitted until the index provides them; `input.source_hash` is the empty string until a public C API accessor for the source hash exists (it is module-internal today) (#783).

**Examples.**

```
ovt info bbb_4k_hdr.mp4                          # text table on a terminal
ovt info --full --format json clip.mp4 | jq .result.index_summary
ovt info --all-tracks movie.mp4 -f csv            # exit 2: csv unsupported; use probe --tracks -f csv
```

### 12.2.2 `ovt probe`

**Purpose.** Container inspection (core capability 5). Emits the `ContainerTree` (§0.5.5) with every box, every decoded field and its `BitSpan`, plus the derived views of chapter 08 (`TrackInfo`, `SampleTable`, `EditList`, `FragmentTimeline`, `EncryptionInfo`, `HdrMetadata`). Lazy expansion (`ovt_container_expand`) is driven by `--expand`.

| Flag | Type | Default | Description |
|---|---|---|---|
| `--expand <sel>` | `all\|none\|<depth N>\|<fourcc list>` | `all` | Which boxes to expand into fields and children. `all` expands everything except `mdat` payloads (never read). `<depth N>`: a top-level box is depth 1; boxes at depth ≤ N carry `fields` and `children`, deeper boxes are listed without `fields` (`2` expands two levels); `none` lists the top level only. `moov,trak,stsd` expands only those box types (and their ancestors) (#829). With `--offset`, the selected box is depth 1 and `N` counts from it (`none` prints the selected box alone); the expansion driver expands the ancestor chain down to the selected box and then `N` levels below it (#835). |
| `--boxes` | flag | on unless another view flag is given | Include the box tree (`root`). |
| `--tracks` | flag | off | Include `tracks[]` (`TrackInfo`). With `-f csv`: one row per track, columns `index,handler,codec,codec_string,coded_w,coded_h,crop_w,crop_h,chroma_format,bit_depth_luma,bit_depth_chroma,fps,sample_count,bitrate_bps,language,encrypted`, derived from `TrackInfo` (chapter 06 §6.4) as follows (#837): `crop_w`/`crop_h` are `clean_aperture` width and height (`N/D` in the §12.1.4 number format, e.g. `959.5`) when `clap` is present, else `coded_width`/`coded_height`; `fps` is `sample_count × timescale / duration` in the §12.1.4 number format, empty when `duration` is 0 or unknown (fragmented files with an empty `mdhd`); `bitrate_bps` is `bitrate_avg_bps`, empty when 0; `chroma_format`, `bit_depth_luma` and `bit_depth_chroma` are empty until a codec-configuration decoder fills them (they are bitstream facts, not container facts; `ovt info` is the view that reports them, #783). The column set does not change when a value is unavailable. |
| `--samples [<sel>]` | optional frame selector | off | Include the sample table for `--track`: `index,offset,size,dts,pts,duration,sync,chunk,sample_group_flags`. Default selector `all`; large tables (> 100k rows) print a warning on stderr. |
| `--fragments` | flag | off | Include `FragmentTimeline` (one row per `moof`: sequence number, base data offset, decode start, duration, sample count, byte range). With `-f csv`: `sequence_number,moof_offset,moof_size,base_data_offset,earliest_dts,duration,sample_count,data_offset,data_size`, where `earliest_dts` is the first `traf`'s decode start (`tfdt` when `has_tfdt`, else `computed_dts_start`, chapter 06 §6.4 `FragmentInfo`) in the track timescale; the presentation start, which needs the `trun` composition offsets and the edit list, is the `--edits` view's job, so the column is named for what it holds (#837). |
| `--hdr` | flag | off | Include `HdrMetadata` derived from `colr`, `mdcv`, `clli`, `dvcC/dvvC`, `st2086`-type boxes plus the SPS VUI / sequence header colour fields; where container and bitstream disagree, `hdr[].box_vs_bitstream_mismatch` is true and `hdr[].diagnostics` carries the `CNT-50xx` rows of chapter 08 §8.4.6 rule 4 (there is no `conflicts` field on `HdrMetadata`, #829). |
| `--edits` | flag | off | Include `EditList` with the resolved presentation timeline for `--track` (`ovt_container_edit_list`, §12.3.7; WI-4.216b, #1304). With `-f csv`: one row per `segments[]`, `index,kind,segment_duration,media_time,media_rate,presentation_start,presentation_end,first_sample,last_sample` (`media_rate` in the §12.1.4 number format); `text`: one line per segment. |
| `--enc` | flag | off | Include `EncryptionInfo` (`pssh` systems, `tenc` default KID/IV size, `senc` per-sample subsample map; never attempts decryption). With `-f csv` (WI-4.216 part a, #1304): one row per `EncryptionInfo.samples[]` of `--track` (default first video track), all samples, columns `sample_index,is_protected,kid,iv,scheme,crypt_byte_block,skip_byte_block,subsample_count,clear_bytes,protected_bytes,senc_entry_offset` — `kid` and `iv` lowercase hex without separators (empty when absent), `is_protected` `0`/`1`, `subsample_count` the length of `subsamples[]`, `clear_bytes`/`protected_bytes` its sums; track-level fields (`scheme_type`, `default_kid`, `pssh`) stay in the JSON view. `json` adds the CLI-only root key `key_rotation` (`[{track_id, kid, first_sample, last_sample, sample_count}]`, `kid` hex and `""` for unprotected runs: the maximal runs of consecutive samples with one KID, computed from `samples[]` by `ovt/cxx/model/key_rotation.hpp`, not a table field); `text` prints `key_rotation: kid=<hex> samples <first>..<last> (<n>)` per run after the track's encryption block, or `key_rotation: none (single KID = default_KID)` when there is exactly one run and its KID equals `default_kid` (WI-4.212b, #1309); an unprotected run prints `kid=clear` (the JSON entry keeps `"kid": ""`); a track with no per-sample map (a clear track, or a request that returned none, `samples[]` empty and `key_rotation` `[]` in JSON) prints `key_rotation: none (no samples)` (#1453). |
| `--offset <n>` | int | | Print only the box whose `file_span.offset == n` (and its subtree); `--expand N` then counts depth from that box (#835). Used by the GUI's "copy as command". |
| `--raw-fields` | flag | off | Add `payload_span` hex (first 64 bytes, base64 in JSON) for undecoded boxes. |
| `--brands` | flag | off | Include `brands` (`ftyp`/`styp` major and compatible brands) and the brand-rule findings of chapter 08 §8.3.1 as `diagnostics[]`; with `-f csv`: one row per brand (`position,brand,known`). |
| `--bitrate <window>` | duration (`100ms`, `1s`) | | Add `bitrate[]`: one `{t_ms, bps}` row per window over the track's sample sizes and decode times (chapter 04 FR-CNT-004 `ovt probe --bitrate 100ms`); needs `--track`. |
| `--bytes <offset>:<len>` | `uint64:uint32` | | Print `len` bytes at `offset` as a hex dump (text) / base64 (json) through the container byte service (`ovt_container_bytes`, §12.3.7); `len` ≤ 1 MiB. Used by the GUI hex view's "copy as command". |
| `--demux-check` | flag | off | Also open the file through the libavformat demuxer (chapter 08 §8.7) via `ovt_container_demux_check` (§12.3.7, WI-1.232b) and report the track ↔ stream matching findings of chapter 08 §8.1.4 (`CNT-0901` mismatches, `CNT-0902` order fallback, `CNT-0903` unmatched stream, `CNT-0904` unmapped packets) in `diagnostics` (WI-1.232b; a format without a libavformat demuxer yields one `CLI-0012` naming it, #894). |
| `--list-diagnostics` | flag | off | Print the container diagnostic registry (chapter 08 §8.5: code, severity, message template, spec reference) as the result (`DiagnosticRegistry`) and exit 0; no input file is required. Until `ovt_container_list_diagnostics` returns the `DiagnosticRegistry` table (WI-1.235 part b, PR #772) the CLI compiles the registry source and prints `all_diagnostics()` with the same rows (#829). |
| `--validate` | flag | off | Run the chapter 08 validation rules and populate `diagnostics[]` (exit 5 on Error severity). The findings are `ovt_container_validate`'s list (§12.3.7, #1485, WI-1.224g; the tree-scan fallback is dropped with it, and the ISOBMFF goldens stay byte-identical); a `CNT-0112` truncation marker is printed as a finding; a format without §8.5 rows gives the `CLI-0012` Info as today. |
| `--validate-level <l>` | enum `quick\|standard\|deep` | `standard` | Depth of `--validate`: `quick` = structural rules only (chapter 08 §8.5 group 0/1), `standard` = all rules that need no sample reads, `deep` = also reads the first and last sample of every chunk and every `sidx` target (chapter 08 WI-1.224). The level maps directly onto `ovt_container_validate_ex`'s `ovt_ValidationLevel` (§12.3.7, WI-1.224h, #1719): `quick` is a cheaper run by the reader, `deep` runs the Deep rows and an Error among them gives exit 5 like any other. Until WI-1.224h lands (WI-1.224g), the CLI filters `ovt_container_validate`'s Standard list for `quick` and emits one `CLI-0012` Info for `deep` ("`deep` rules are not available: `ovt_container_validate` takes no level (#829)"); WI-1.224h drops both. |
| `--representation <n>` | int | first video | Phase 4, DASH/HLS manifests only (`ovt_container_open_manifest`, chapter 08 §8.6.7): which Representation/variant to open. |
| `--tr101290` | flag | off | Phase 4, MPEG-TS only: run the ETSI TR 101 290 priority-1/2 checks and add `ts_report` (chapter 08 WI-4.207). |

**Output.** `result` = `ContainerTree` when no view flag is given. With any view flag (`--tracks`, `--samples`, `--fragments`, `--hdr`, `--edits`, `--enc`, `--brands`, `--bitrate`, `--validate`, `--demux-check`), `result` is the JSON image of the chapter 06 root table `ContainerRoot`: `tree` is always present with `format` filled (FR-CLI-004), `tree.root` only with `--boxes` and `tree.tracks` only with `--tracks`; `sample_tables`, `edit_lists`, `fragment_timelines`, `encryption`, `hdr`, `brands` and `diagnostics` are filled only for the flags given (`--hdr` conflicts are `hdr[].box_vs_bitstream_mismatch` plus the `CNT-50xx` rows in `hdr[].diagnostics`, chapter 08 §8.4.6 rule 4 — `HdrMetadata` has no `conflicts` field, that is `HdrReport` of `ovt hdr`; `--validate` and `--demux-check` findings go to `diagnostics`). `--bitrate` and `--enc` add the CLI-only keys `bitrate` (`[{t_ms, bps}]`) and `key_rotation` (#1309) to that image. `--bytes` (`{offset, length, data}`, `data` base64) and `--list-diagnostics` (`DiagnosticRegistry`) are standalone results and `CLI-0006` with any view flag. `tools/fbs_to_jsonschema.py` maps `probe` to `anyOf` of these shapes (#829, Fable-reviewed; no FlatBuffers change). `-f csv` is defined for the table views `--tracks`, `--samples`, `--fragments`, `--edits`, `--enc` and `--brands` with the column sets of their rows; `--hdr -f csv` is `CLI-0006` (nested tables; #1304). In `text`, the tree is printed with indentation, `fourcc [offset+size] version/flags` per line and `  name = value (bits o..o+l)` per field, e.g.

```
ftyp   @0 +24
  major_brand = "isom" (bits 64..96, ISO/IEC 14496-12 §4.3)
  minor_version = 512 (bits 96..128)
  compatible_brands[0] = "isom" …
moov   @24 +34567
  mvhd   @32 +108  v1 f=0
    creation_time = 3786096823 ("2023-12-25T10:13:43Z")
```

**Core functions behind the flags (chapter 08 WI-1.235).** `--expand all` is `ovt_container_expand_all` (a depth-first walk that expands every box carrying `CNT-0007` except `mdat`, checking its `ovt_Job` before each box). `--bytes OFFSET:LEN` prints the bytes returned by `ovt_container_bytes` in the layout of the internal `ovt::container::format_hex_dump`: 16 bytes per row, rows starting at `OFFSET` (not aligned), the offset in hex (at least 8 digits), two groups of 8 bytes, then the ASCII column between `|` with `.` for bytes outside `0x20..0x7e`, e.g. `00000000  66 74 79 70 69 73 6f 6d  00 00 02 00 69 73 6f 6d  |ftypisom....isom|`. `--list-diagnostics` is `ovt_container_list_diagnostics`: a `DiagnosticRegistry` buffer (chapter 06 §6.4; `family` `"CNT"`, one `Diagnostic` per `diag_codes.inc` row in file order with the message template as `message`, the spec reference as `spec_ref` and no `span`; not size-prefixed, no file identifier) built from `ovt::container::all_diagnostics()`.

**Examples.**

```
ovt probe clip.mp4                                   # full tree, text or json
ovt probe clip.mp4 --expand moov,trak,stsd,hvcC --format json | jq '.result.root[]'
ovt probe frag.cmfv --fragments --samples 0-99 -t 0 -f csv -o samples.csv
ovt probe hdr.mp4 --hdr --validate --validate-level deep
ovt probe --list-diagnostics -f csv
ovt probe clip.mp4 --bytes 0:64
```

### 12.2.3 `ovt syntax`

**Purpose.** Bitstream syntax inspection (core capability 1). Lists units (NAL/OBU, §0.5.3 `Unit`) and prints the parsed header `SyntaxNode` tree with bit spans, or an FFmpeg-`trace_headers`-like text.

| Flag | Type | Default | Description |
|---|---|---|---|
| `--unit <n>` | int, repeatable | | Print only `Unit.index == n` (full `SyntaxNode` tree as the root record). |
| `--frame <n>` | int, repeatable | | Print all units of frame `n` (display index; `--order decode` for decode index). |
| `--type <t>` | string, repeatable | | Filter by `Unit.type_name` (e.g. `SPS`, `PPS`, `IDR_W_RADL`, `SEI_PREFIX`, `OBU_SEQUENCE_HEADER`, `OBU_FRAME`) or by number (`--type 33`). Case-insensitive. A value matches the unit's `type_name` as the parser writes it (H.265 Table 7-1 `_NUT` names, H.264 RBSP names, AV1 OBU names), its number, or a short alias: the H.265 names without `_NUT` plus `SEI_PREFIX`/`SEI_SUFFIX` for `PREFIX_SEI_NUT`/`SUFFIX_SEI_NUT`; the H.264 Table 7-1 short names `SLICE, DPA, DPB, DPC, IDR, SEI, SPS, PPS, AUD, EOSEQ, EOSTREAM, FILLER, SPS_EXT, PREFIX, SUBSET_SPS, DPS, AUX_SLICE, SLICE_EXT, SLICE_EXT_3D`, with `SEI_PREFIX` also naming the H.264 SEI so that `--sei` works for all three codecs; AV1 names are used as they are (#823). |
| `--list` | flag | default when no `--unit/--frame/--type` | Unit list only: `index,type,type_name,layer_id,temporal_id,offset,length,prefix_length,frame_decode_index,sample_index`; `header` omitted. An explicit `--list` with any selector or shortcut (`--unit`, `--frame`, `--type`, `--sei`, `--parameter-sets`, `--all-units`, `--trace`) is `CLI-0006` (#823). |
| `--depth <n>` | int | unlimited | Limit the syntax tree depth. |
| `--hex` | flag | off | Attach `raw_hex` (the unit's `file_span` bytes) and `rbsp_hex` (EPB removed) to every printed unit (base64 in JSON, hex dump in text). Also prints `epb_positions`. In JSON the three members `epb_positions` (always present, possibly empty), `raw_hex` and `rbsp_hex` are CLI-only additions to each `Unit` record, and to the top level of the single-`--unit` `SyntaxNode` result; without `--hex` the output is unchanged. For AV1 there is no emulation prevention, so `rbsp_hex` equals `raw_hex` and `epb_positions` is empty. `--hex` with `--format csv` or `fb` is `CLI-0006` (#824). |
| `--trace` | flag | off | Text mode: emit the trace format of §12.2.3.1 (implies `--format text`). |
| `--sei` | flag | off | Shortcut for `--type SEI_PREFIX --type SEI_SUFFIX --type OBU_METADATA` with decoded SEI payloads (chapter 07 lists the decoded SEI types: pic_timing, buffering_period, decoded_picture_hash, mastering_display_colour_volume, content_light_level_info, user_data_unregistered, HDR10+ ITU-T T.35, alternative_transfer_characteristics). |
| `--parameter-sets` | flag | off | Shortcut: all VPS/SPS/PPS/sequence headers (`StreamIndex.parameter_sets`). |
| `--diagnostics-only` | flag | off | Print only units that carry `Diagnostic`s. |
| `--filter <expr>` | string | | Keep only units whose header tree satisfies the expression (chapter 04 FR-SYN-015; §12.2.3.2 defines the grammar and semantics (#826): `name op literal` with `op` ∈ `== != < <= > >=`, `&&`, `\|\|`, `!`, parentheses; names resolve against the unit's `SyntaxNode` tree, e.g. `--filter "slice_qp_delta > 10"`). `--filter` alone keeps list mode (headers are parsed for the test, not printed). |
| `--fields <list>` | comma list of `name,descriptor,value,enum_name,span,spec_ref,children,diagnostics` | all | Restrict the `SyntaxNode` members printed per node (smaller JSON for oracle diffs, chapter 14 §14.4). |
| `--all-units` | flag | off | Print the full header tree of every unit (`--list` off, no type filter), i.e. the whole `units[]` with `header` populated. |

**Output.** `result` = `StreamIndex` with `frames` empty and `units` filtered, or a single `SyntaxNode` with `--unit`. The selectors combine as follows (#823): repeats of one flag unite (`--type SPS --type PPS`), different flags intersect (`--frame 0 --type PPS` is the PPS of frame 0); `--frame n` matches `Unit.frame.display_index` (`decode_index` with `--order decode`), which the index also sets on the parameter sets and SEI of that access unit; the result is the bare `SyntaxNode` only for exactly one `--unit` with no other selector, shortcut or `--filter` and without `--trace`, otherwise it is the `StreamIndex`. `csv` flattens as in §12.1.4.

**Alias.** `ovt units <file> [--track N]` (WI-1.504; chapter 7 WI-1.128 is superseded) is accepted and is exactly `ovt syntax <file> --list`, with the global `--format` values of §12.1.2 (`text` is the table; there is no `table` format, #845).

**12.2.3.1 Trace text format (`--trace`).** One line per syntax element, modelled on FFmpeg's `-bsf trace_headers` so that existing diff scripts work:

```
[ovt] Unit 12  type 34 (PPS)  offset 0x000003F2  length 7  temporal_id 0
[ovt] ---- Picture Parameter Set ----  (H.265 7.3.2.3.1)
[ovt]        0  pps_pic_parameter_set_id                           1 = 0
[ovt]        1  pps_seq_parameter_set_id                           1 = 0
[ovt]        2  dependent_slice_segments_enabled_flag              0 = 0
[ovt]        3  output_flag_present_flag                           0 = 0
[ovt]        4  num_extra_slice_header_bits                      000 = 0
```

Columns: `[ovt]`, bit offset (6 wide, right-aligned, decimal, from RBSP start), name (padded to 50), bit string as read (right-aligned to 16; for `ue(v)`/`se(v)` the full code word; for bytes `--`), `=`, value, and when `enum_name` or `derived` is set: ` (PART_2NxN)` / ` -> CtbSizeY = 64`. Arrays print `name[i]`. Diagnostics print as `[ovt] !! WARN SYN-H265-0007 ...` immediately after the offending element. Chapter 14 §14.4.1 uses this format as the diff target against FFmpeg `trace_headers` output: `tools/trace_diff.py` (chapter 07 WI-1.126) normalises it into the `syntax-elements` family (#842).

**12.2.3.2 Filter expressions (`--filter`).** Grammar (#826):

```
expr    := and ('||' and)*
and     := unary ('&&' unary)*
unary   := '!' unary | '(' expr ')' | compare
compare := name [op literal]            op := '==' | '!=' | '<' | '<=' | '>' | '>='
name    := identifier ['[' integer ']']
literal := integer (decimal or 0x hex, optional sign) | true | false | identifier | "string" | 'string'
```

Semantics: `name` resolves against every node of the unit's `SyntaxNode` tree with that `name` (`name[i]` additionally requires `array_index == i`); a comparison holds when **any** such node satisfies it; an absent name makes the comparison false (so its negation is true). An integer literal compares with the numeric value of `UInt`, `Int`, `Bool`, `Enum` and `Fixed` nodes; `true`/`false` are 1/0; an identifier or quoted literal compares only with `==`/`!=`, against `enum_name` when the node has one, else `svalue` (`slice_type == P`); an ordering operator (`<`, `<=`, `>`, `>=`) with a text literal is a parse error. A bare `name` holds when such a node exists with a non-zero value. A parse error is exit 2 with `CLI-0001` `bad --filter expression: <reason> at column <n>`.

**Examples.**

```
ovt syntax clip.h265 --list                       # unit table
ovt syntax clip.mp4 -t 0 --type SPS --type PPS --format json
ovt syntax clip.obu --unit 7 --hex                # one OBU with hex + tree
ovt syntax clip.264 --frame 0 --trace > frame0.trace
ovt syntax clip.hevc --filter "slice_qp_delta > 10" --json
```

### 12.2.4 `ovt index`

**Purpose.** Build the `StreamIndex` (§0.5.3) for a track, store it in the cache, print it or a summary. Header-only pass; MUST meet the §0.7 budget (1-hour 1080p H.264 ≤ 3 s on an M1). When the selected track is encrypted (chapter 08 `CNT-0040`, `TrackInfo.is_encrypted`) the command exits **4** (`OVT_E_UNSUPPORTED`) with an Error diagnostic and builds nothing; only the selected track counts, so a clear track of a file with another encrypted track still indexes (chapter 04 FR-CNT-008; WI-1.224f, #1471).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--rebuild` | flag | off | Ignore a cached index and rebuild. |
| `--summary` | flag | off (`text` default prints summary) | Print only counts: frames, RAPs, GOP lengths (min/avg/max), frame-type histogram, bytes per type, temporal layers, diagnostics count — the `result.summary` object below; `result` then carries no `units`, `frames`, `display_order`, `parameter_sets`, `sei` or `diagnostics`. `CLI-0006` with `-f fb`, `--with-units` or `--with-headers` (#1174). |
| `--with-units` | flag | on for `fb`, off for `json` | Include `units[]` (can be millions of entries; JSON gets big). |
| `--with-headers` | flag | off | Include `Unit.header` trees in every `Unit` record of the result: `units[]`, `parameter_sets[]` and `sei[]` (#1174). |
| `--gop` | flag | off | Add `gops[]` derived view: one record per RAP-to-RAP span in decode order, `{start_decode_index, length, bytes, types: {<FrameType name>: count}}`; frames before the first RAP belong to no gop. `CLI-0006` with `-f fb` (#1174). |
| `--refgraph` | flag | off | Add `refgraph[]`: one `{decode_index, refs:[decode_index]}` edge list per frame built from `FrameInfo.declared_refs` (chapter 04 FR-SYN-017 `ovt index --refgraph --json`); `text` prints a DOT digraph; `refgraph[]` entries are `{decode_index, refs: [int]}`, one per frame. `CLI-0006` with `-f fb` (#1174). |
| `--validate` | flag | off | Run the `StreamIndex` validation rules of chapter 06 §6.9 (`validate_stream_index`, WI-0.086) on the built or cached index and append every violation to `diagnostics[]` as `{code:"MDL-VAL-0nnn", severity, message /* begins with V-nnn */, path}`. Exit 0 when no violation, **5** (`CORRUPT`) when at least one Error-severity violation is reported (the index is still written), 3 for unreadable input (§12.1.3). `text` prints one line per violation. |

**Output.** `result` is the `StreamIndex` JSON image (filtered per flags) plus CLI-only members, in the pattern of `bitrate` of `ovt probe` (#829): `summary` (with `--summary`) = `{codec, profile?, level?, width?, height?, frames, shown, raps, gop_length?: {min, avg, max}, types: [{type, count, bytes}], bytes, avg_frame_bytes, bitrate_bps?, temporal_layers, max_temporal_id, fields, diagnostics}`, where `frames` counts every decoded frame (hidden AV1 frames included) and `shown` the shown ones; `gops[]` (with `--gop`) and `refgraph[]` (with `--refgraph`) as in the flag table. When the index has the frame-count time base (`timebase 1/1` with `SYN-GEN-0104`, chapter 6 §6.2.6) the summary's rate is the assumed 25 fps with the additive member `"frame_rate_assumed": true` beside it, the text output prints `25 fps (assumed)`, and `bitrate_bps` is computed at that rate and marked "(at the assumed rate)" in text output (#1539; the generated envelope schema is strict, so the member is regenerated and reviewed in the implementing PR). The generated envelope schema gives `index` its own `IndexStreamIndex` shape with these members (additive within `schema_version` 1; `tools/fbs_to_jsonschema.py`, PR #1176); no FlatBuffers schema change (#1174). **Cache scope:** only the FR-GEN-005 default track (no `--track`) is read from and written to the cache; an explicit `--track` always builds and stores nothing (a track-aware cache key would be a chapter 6 §6.7 / §6.2.8 change, not part of WI-1.505). The CLI computes the §6.2.8 source hash itself for the lookup and adds the `OVTI` file identifier before `ovt_cache_put_index`; `cache hit` is an Info log line of module `index` (shown with `--log-level info`) and `--time` reports `cache_hit` (#1174). `text --summary` prints:

```
codec H265  frames 3600 (I 60 / P 1200 / B 2340)  shown 3600  RAPs 60  GOP 60/60/60
bytes  I 14.4 MB (26%)  P 72.0 MB (54%)  B 46.8 MB (20%)  total 133.2 MB  avg 37.0 kB/frame
temporal layers 3  max temporal_id 2  fields no  diagnostics 0
```

**Examples.**

```
ovt index clip.mp4 --summary
ovt index clip.mp4 --rebuild --format fb -o clip.index.fb
ovt index clip.ivf --gop -f json | jq '.result.gops | length'
ovt index clip.mp4 --validate -f json | jq '.diagnostics[] | select(.code|startswith("MDL-VAL-"))'
```

### 12.2.5 `ovt frames`

**Purpose.** The per-frame table shown in the GUI timeline, as CSV/JSON. Reads the index (builds it if absent).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--columns <list>` | comma list | all | Subset and order of columns (names below); CSV/text only, `CLI-0006` with `--format json` or `fb` (`options --columns and --format json are mutually exclusive`); an unknown name is `CLI-0001` (exit 2) and the message names the column (#1212). |
| `--stats` | flag | off | Append running statistics columns: `cum_bytes`, `bitrate_window_bps` (definitions below); CSV/text only, `CLI-0006` with `--format json` or `fb` (#1212). |
| `--refs` | flag | off | Include `declared_refs` and `dpb_after` in every format: present in the `json`/`fb` `FrameInfo` records only with `--refs`, otherwise the fields are omitted (absent, not an empty vector); in CSV `|`-joined (#1212). |

**Columns (CSV header, in this order).** `display_index,decode_index,type,shown,is_rap,structure,temporal_id,layer_id,poc,pts,dts,time_s,size_bytes,unit_count,qp_base,coded_w,coded_h,crop_w,crop_h,bit_depth,chroma_format,first_unit_offset`. With `--refs`: `declared_refs,dpb_after`. With `--stats`: `cum_bytes,bitrate_window_bps`. Column semantics (#1212): `bit_depth` = `bit_depth_luma`; `chroma_format` = the `FrameInfo` code (0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4); `first_unit_offset` = `Unit.file_span.offset` of the frame's first listed unit (`units[0]`), empty when the frame has no units. `cum_bytes` = the running sum of `size_bytes` in **decode order** over the whole stream (`Σ size_bytes` of every frame with `decode_index ≤` this frame's), independent of `--order` and `--frames`, monotonic, hidden AV1 frames included. `bitrate_window_bps` = for a frame with a time base and `pts ≥ 0`, `8 × Σ size_bytes` of every frame of the whole stream (not only `--frames`; hidden AV1 frames at their own `pts`) whose `pts` lies in `(pts − W, pts]`, `W` = one second in the stream's time base (`timebase_den / timebase_num` ticks), so the value is an integer bit rate; a frame without a time base or a valid `pts` takes no part in any window sum and its own cell is empty.

**Output.** `fb`/`json`: `[FrameInfo]` records (one per selected frame) in `--order`. In `fb` the stream is the `OVTE` envelope record (`record_count` = number of selected frames) followed by one size-prefixed `FrameInfo` record per selected frame, identifier `"OVTF"` (chapter 06 §6.1.1; no schema change: a non-root table identifier passed to `FinishSizePrefixed()`, as `OVTS`/`OVTM`); each record is a standalone copy of the index's `FrameInfo` (object API `Pack`, canonical form, nested `ref_state` kept) with `declared_refs`/`dpb_after` only under `--refs` (#1212). Hidden AV1 frames (`shown=false`) have `display_index=-1` and are listed only with `--order decode`.

**Examples.**

```
ovt frames clip.mp4 -f csv -o frames.csv
ovt frames clip.mp4 --frames 0-299 --columns display_index,type,size_bytes,qp_base --stats
ovt frames clip.obu --order decode --refs -f json
```

### 12.2.6 `ovt dump`

**Purpose.** Decoded pictures to disk. Stage `recon` uses the playback path (ADR-009, software decoder forced for determinism unless `--hw`); every other stage requires an analysis plugin supporting that `PlaneStage` and is served through `ovt_analysis_plane` (WI-2.521c, #1935); `--stage` accepts the full enum, and a stage the plugin does not provide exits 4 (`UNSUPPORTED`) with one **Error** `CLI-0012` `stage <s> is not available: {reason}`; `--plugin` is accepted and ignored for `recon` (#1189). Flags marked *WI-1.507b*, *WI-1.507c* or *WI-1.507d* below are registered by that part only; until it lands they are unknown options (`CLI-0001`, exit 2; §16.2.6 split, #1189, #1199).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--stage <s>` | enum `recon\|pred\|residual\|predeblock\|presao\|precdef\|prelr\|coeffs`, repeatable | `recon` | Which `PlaneStage` to dump (`presao`/`precdef` both map to `PreSaoOrCdef`; `prelr` = `PreLoopRestoration`; `coeffs` = `Coefficients`, written as signed 16/32-bit). One output file per stage; `-o` is then a pattern with `{stage}`. |
| `--plugin <id>` | string | default for codec | Analysis plugin id (see `ovt plugins`) for non-`recon` stages. |
| `--container <c>` | enum `y4m\|yuv\|png\|png16` | `y4m` | Y4M writes a header (`YUV4MPEG2 W H F C420p10 ...`); `yuv` is headerless planar; `png` and `png16` are one PNG per frame through `libovt-render` (*WI-1.507c*, #1223; see the shorthand row). |
| `--bitdepth <n>` | int 8..16 or `native` | `native` | Output sample depth. Promotion is left shift; reduction is rounding right shift (no dithering). `coeffs` ignores it. |
| `--order <o>` | `display\|decode` | `display` | Output order. `decode` includes AV1 hidden frames, which only an analysis-plugin stage can yield: `ovt_decoder_next()` returns shown pictures in display order and never hidden frames, so `--order decode` requires `--stage` other than `recon`, or `recon` with an explicit `--plugin` (served by the plugin's `Reconstruction` stage), and is `CLI-0006` on the playback path (`options --order decode and --sw/--hw playback are mutually exclusive`) (WI-2.521c, #1199). When a frame selected under `--order decode` has no planes of the requested stage (a hidden AV1 frame from a plugin without hidden-frame reconstruction, chapter 07 §7.6.1), `ovt dump` stops at that frame with one **Error** `CLI-0012` `stage <stage> is not available for decode index <d>: plugin <id> delivered no luma plane for it` and exit 4; the `-o` file is removed, as for every exit other than 5 and 7 (§12.1.2 `--partial-ok`), and no `--md5` file is written. The frame is never skipped (a decode-order raw file whose frame k is not decode index k would mislead every consumer); the frames before it are dumped with a `--frames` range that ends before the hidden frame. The full hidden-frame dump needs the reconstruction snapshot of WI-2.159b (accepted `spec-question` #1946). |
| `--crop` / `--no-crop` | flag | `--crop` | Apply the conformance window / render size. |
| `--md5` | flag | off | Compute per-frame MD5 over the bytes written for the frame (the cropped planes at native depth by default: Y, U, V concatenated, little-endian 16-bit for > 8 bit, exactly as `ffmpeg -f framemd5` does; after `--no-crop`/`--coded-size`, `--bitdepth` and `--plane` the hashed bytes follow those flags, #1189); written to `--md5-file` (default `<output>.md5` for a file `-o`) as `display_index,decode_index,md5` plus the final `sequence,<md5>` line, and to the manifest. |
| `--hw` | flag | off | Allow hardware decoding for `recon` (output may then differ between devices; a warning is logged). |
| `--plane <p>` | enum `y\|u\|v\|all` | `all` | Write only one plane (headerless `yuv` only). |
| `--sw` | flag | default | Force the software playback decoder (explicit spelling of the default; mutually exclusive with `--hw`). |
| `--seek <n>` | int | | Shorthand for `--frames n-n` plus `--time` (chapter 4 FR-DEC acceptance tests); with `--frames` it sets the start of the range instead. |
| `--raw`, `--y4m`, `--png`, `--png16` | flag | | Shorthands for `--container yuv`, `--container y4m`, `--container png` (8-bit, tone-mapped as rendered: `ExportKind::SdrPng8` with a `ViewState` of the §12.2.18 `ovt render` defaults — `tone_map BT2390`, `gamut_map Perceptual`, `dither false`, `downscale Bilinear`, `plane_mode 0`, `rotation 0`, `show_cropped true`, every other member at its default, native crop size), `--container png16` (16-bit code values = `ExportKind::HdrPng16` exactly as chapter 10 §10.8 defines it: a PQ/HLG source keeps its transfer and static metadata with BT.2020 primaries, `cICP` 9,16\|18,0,1 plus `mDCV`/`cLLi`; any other source is BT.709 + sRGB at 16 bits). `--png`/`--png16` link `libovt-render` into the CLI and are *WI-1.507c* (#1223). `--raw` here is the raw-plane **output** flag (D21); the headerless-YUV **input** geometry is `--raw-format` (§12.1.5). One PNG per frame: `-o` is a pattern with `{display_index}` (and `{stage}`); without `{display_index}` it is accepted only for a single-frame selection, else `CLI-0001` `-o '<p>': png output of more than one frame needs {display_index}`. With a PNG container `--plane` other than `all`, `--bitdepth` other than `native` and `-o -` are `CLI-0006`. `DumpOutput`: `path` = the pattern as given, `container` `png`/`png16`, `width`/`height` = crop size, `bit_depth` 8/16, `chroma_format` = the source's; `--md5` hashes the PNG file bytes written for the frame and `--md5-file` defaults to `<pattern>.md5`. One renderer per run: `init` failure, or a CLI built without `libovt-render` (the `OVT_CLI_WITH_RENDER_PROBE` option gates PNG too), is exit 4 with one **Error** `CLI-0012` `png output is not available: <renderer error \| built without libovt-render>` before anything is written; a per-frame `export_png` failure is `CLI-0004`, exit 3; headless CI uses `OVT_RENDER_SOFTWARE=1` (§12.2.18). |
| `--range <r>` | enum `auto\|full\|limited` | `auto` | Override the signalled video range for `png`/`png16` output (chapter 4 FR-HDR-005; *WI-1.507c*): `full`/`limited` replaces `full_range` of the picture handed to the renderer; `--range` with a non-PNG container is `CLI-0006` (#1223). |
| `--info` | flag | off | Add `info:[DumpFrameInfo]` per frame to the manifest: `coded_size` (x = y = 0), `crop`, `chroma_format`, `bit_depth_luma`, `bit_depth_chroma` (= `planes[1].bit_depth`, 0 for 4:0:0), `color` (the `ovt_ColorDescription` JSON object, table `ColorDescription` of §6.3: the signalled description after the host's container merge, never the `--range` override); with no `-o` nothing is written to disk (*WI-1.507c*, #1223). |
| `--pixel <x>,<y>` | int pair, repeatable | | Add `pixels:[DumpPixel {display_index,x,y,y_value,u,v}]` to the manifest: coded coordinates whatever `--crop` says, read at native depth, chroma at `(x >> sub_x, y >> sub_y)`, `u = v = -1` for 4:0:0; one record per selected frame per `--pixel`, frame order then option order. An out-of-range coordinate is `CLI-0001` (a bad value) `option '--pixel': x 100 past the last column 95`, exit 2, checked against the first decoded picture's coded size before anything is written; no picture output unless `-o` (*WI-1.507c*, #1223). |
| `--histogram <p>` | enum `y\|u\|v` | | Add `histograms:[DumpHistogram {frame, plane, bins}]`: `2^(plane bit depth)` bins over the cropped frame (`--no-crop`: the coded frame), one record per selected frame, a single plane per run. `u`/`v` on a 4:0:0 stream is `CLI-0012` at **Error** severity, exit 4, `histogram of plane u is not available: 4:0:0 stream`, decided at the first picture before anything is written (*WI-1.507c*, #1223). |
| `--time` | flag | off | The global `--time` of §12.1.2; for `dump` the `timing` object carries `seek_ms`, `decode_ms_per_frame`, `first_frame_ms` and `wall_ms`, and the same members are repeated in the manifest (chapter 4 NFR acceptance tests). |
| `--no-film-grain` | flag | off | AV1: skip film-grain synthesis (hashes then match grain-less references; default applies grain, matching libaom test vectors — chapter 14 §14.3). *WI-1.507d* (#1199 constraints, shape ruled in #1207): the CLI calls `ovt_decoder_open_ex` (§12.3.9) with `film_grain = OVT_FILM_GRAIN_SKIP`; the playback table must carry `OVT_PLAYBACK_CAP_NO_FILM_GRAIN` (chapter 07 §7.6.3), else `DEC-PLAY-0003` → exit 4 with one Error `CLI-0012` `film-grain control is not available: <decoder id> cannot disable film grain`. With `--hw` the AV1 path is software (the "hardware output may differ" warning is not printed for it). No `DumpManifest` change. |
| `--coded-size` | flag | off | Dump/hash coded (uncropped) planes; equals `--no-crop`. |
| `--diff <A> <B>` | two paths | | Structural FlatBuffers diff (chapter 06 WI-0.085 canonical builder) of two stored records (`.fa`, `.fa.zst`, `.index.fb`, `.fb` streams or `.json` exports of the same root type): `result` = `{root_type, differences:[{path, a, b}]}` with FlatBuffers-style paths (`grid.qp[5]`), `text` prints one line per difference. No input stream is opened; `-o` is the report. Exit 0 when identical, 8 (`MISMATCH`) otherwise. This is the facility chapters 06 and 14 call `fbdiff` (D3). *WI-1.507b*: the CLI links the shared `libovt_core`, which exports the C API only, so the diff runs through `ovt_fb_structural_diff` (§12.3.8); `.json` → FlatBuffers (`ovt_json_to_fb`) and zstd decompression stay in the CLI (#1189). **Inputs** (#1199): each path is detected in this order — first non-blank byte `{` or `[` → JSON (one record, or a §12.2.0 envelope whose `result` is one record; root type by the key test `ovt cache import` uses, §12.2.13); else zstd magic → inflated; then the `OVTFBS\x01\x00` stream magic → exactly one size-prefixed record after the envelope; a bare size-prefixed or plain record → root type from its `file_identifier` (`OVTA` FrameAnalysis, `OVTI` StreamIndex, `OVTC` ContainerRoot, `OVTR` MetricsReport). A missing or unreadable file is `CLI-0009` `input '<path>': <errno text>`, exit 3; anything not recognised, or a JSON/stream holding more than one record, is `CLI-0009` `input '<path>': not a recognised record`, exit 4. Two records of different root types: exit 8 with the single difference `{path: "root_type", a: "ovt.fb.FrameAnalysis", b: "ovt.fb.StreamIndex"}` (`text` `root_type: ovt.fb.FrameAnalysis != ovt.fb.StreamIndex`), decided by the CLI before the entry point is called; root type names carry the `ovt.fb.` prefix. **Formats**: `-f fb` is `CLI-0006` (`options --diff and --format fb are mutually exclusive`; no FlatBuffers table has the result shape); `json` writes the object as `result` and the generated envelope schema gives `dump` an `anyOf` of the `DumpManifest` image and a CLI-only `DumpDiff` shape (`tools/fbs_to_jsonschema.py`, the `probe --bytes` pattern of #829, additive within `schema_version` 1). `a`/`b` are the value renderings of `ovt::model::structural_diff()`, so `text` = `path + ": " + a + " != " + b` equals the WI-0.085 line byte for byte. |

**Alias.** `ovt decode …` is accepted with exactly this grammar (chapter 4 FR-CLI-007 and the FR-DEC/FR-PLN acceptance tests use that spelling). **MD5 format.** `--md5` without `-o` prints one line per frame `<display_index>,<decode_index>,<md5>` to stdout in `text` format (the `--md5-file` layout above; chapter 14 §14.3 normalises `ffmpeg -f framemd5` output to it), and the **sequence MD5** as the last line `sequence,<md5>`: the MD5 over the concatenation of all per-frame hashed bytes in output order, which is what `aomdec --md5` and `dav1d --muxer md5` print (both tools print only this single sequence digest, not per-frame lines; `dav1d --muxer md5` hashes the cropped planes in 8/16-bit little-endian like OVT). In `json`/`fb` the same values are in `DumpManifest.outputs[].md5[]` and `DumpManifest.outputs[].sequence_md5`.

**Output.** `result` = `DumpManifest` (chapter 06 §6.3, index in §12.2.17): output paths, frames written, geometry, bit depth, md5 list, decoder/plugin id and version. Routing (#1189): with `-o <file>` the pictures go to the file and the manifest to stdout in `--format` (`text`: the md5 lines when `--md5`, else one line `wrote <n> frames to <path>`); with an explicit `-o -` the pictures go to stdout and the manifest to stderr as a single JSON line (`--format fb` with `-o -` is `CLI-0006`); with no `-o` and `--md5` nothing is written to disk and stdout carries the md5 lines (`text`) or the manifest (`json`/`fb`), and `DumpOutput.path` and `container` are `""`; with none of `-o`, `--md5`, `--info`, `--pixel` and `--histogram` the command fails with `CLI-0006` `options --md5, -o, --info, --pixel and --histogram: one is required` (dumping Y4M to stdout needs an explicit `-o -`). **Views** (#1223): with only views and no `-o` nothing is written to disk; with `-o` the views join the picture dump's manifest. `-f text` prints the views as comma-separated lines in the md5-line style, after the md5 lines when `--md5` is given: `--pixel` one line `<display_index>,<x>,<y>,<y_value>,<u>,<v>` per record; `--info` one line `<display_index>,<coded w>x<h>,<crop x>,<crop y>,<crop w>,<crop h>,<chroma_format>,<bit_depth_luma>,<bit_depth_chroma>,<primaries>,<transfer>,<matrix>,<full_range>` per frame; `--histogram` one line `<display_index>,<plane>,<bin0>,<bin1>,…` per record; `json`/`fb` carry the manifest. PNG containers route like Y4M, one file per frame from the `-o` pattern (see the `--png` row). `--md5-file` defaults to `<output>.md5` only for a file `-o` and carries the same lines as the text output, including the final `sequence,<md5>` line. `sequence_md5` is the MD5 over the per-frame hashed bytes of all frames in output order. **`--frames`.** All §12.1.5 selector forms are accepted (`rap` = frames with `ovt_stream_rap_before(d) == d`); the decoder seeks to the first selected display index and stops after the last bounded one; an index past the last frame is `CLI-0003`. **Y4M header.** Chroma tags as FFmpeg's `yuv4mpeg` muxer writes them (`C420jpeg`, `C422`, `C444`, `Cmono` for 8-bit; `C420p10`, `C422p12`, `C444p16`, `Cmono10`, … for deeper), `Ip`, `A0:0`, `XCOLORRANGE=LIMITED|FULL`, `XCSITING=LEFT|CENTER|TOPLEFT` (omitted when unknown); `F` is the rate from the first two pictures' pts and time base, else `25:1` (`ovt_picture_export_plane` always writes `25:1`: one picture carries no rate, #1315). When luma and chroma bit depths differ every plane is written at the luma depth unless `--bitdepth` is given. A geometry, chroma-format or bit-depth change mid-stream ends a Y4M dump with exit 4 and one `CLI-0009` `input '<path>': picture format changes at display index <n>`; headerless `yuv` and `--md5` continue, and the manifest records the geometry of the first frame per output (#1189).

**Examples.**

```
ovt dump clip.mp4 -o clip.y4m --md5
ovt dump clip.hevc --stage recon --stage pred --stage residual --plugin de265 -o clip_{stage}.y4m --frames 0-59
ovt dump clip.obu --stage precdef --bitdepth 8 --container yuv -o precdef.yuv --order decode
ovt dump --diff golden/tiny16_hevc.fa out/tiny16_hevc.fa        # exit 8 and `grid.qp[5]: 26 != 27` on a difference
```

### 12.2.7 `ovt extract`

**Purpose.** Write parts of a stream to a new file: unit ranges, sample ranges, frames (with the minimum set of units needed to decode them: all active parameter sets + the preceding RAP and every frame up to the target, "min-CVS"), or a whole track as an elementary stream.

| Flag | Type | Default | Description |
|---|---|---|---|
| `--units <sel>` | selector over `Unit.index` | | Copy exactly these units. |
| `--samples <sel>` | selector over sample index | | Copy these container samples (all their units). |
| `--frames <sel>` | frame selector | | Copy these frames **plus** what is needed to decode them (`--min-cvs`, default on). |
| `--raps` | flag | off | Shorthand for `--frames rap --no-min-cvs --with-sei`: every RAP picture with its parameter sets (chapter 04 FR-CLI-013); the output decodes as an all-intra stream. |
| `--min-cvs` / `--no-min-cvs` | flag | on | With `--frames`: include parameter sets and the decode chain from the preceding RAP. `--no-min-cvs` copies only the frames' own units. |
| `--to <fmt>` | enum `annexb\|obu\|ivf\|mp4` | `annexb` for H.26x, `obu` for AV1 | Output format. `mp4` (phase 4) writes an un-fragmented single-track MP4 with the original `stsd`. `ivf` adds the 32-byte IVF header. |
| `--decode` | flag | off | Instead of bitstream units, decode and write the selected frames as Y4M (shortcut for `dump --frames`). |
| `--with-sei` / `--no-sei` | flag | with | Keep SEI / metadata OBUs belonging to selected frames. |
| `--temporal-id <n>` | int | | Keep only units with `temporal_id ≤ n` (sub-stream extraction). |

**Output.** `result` = `ExtractManifest` (chapter 06 §6.3, index in §12.2.17): unit indices written, byte count, frames covered, decode-chain length.

**Examples.**

```
ovt extract clip.mp4 -t 0 --to annexb -o clip.h265             # whole track
ovt extract clip.mp4 --frames 1234 -o frame1234.h265            # min-CVS to picture 1234
ovt extract clip.obu --units 0-20 --to ivf -o head.ivf
ovt extract clip.h264 --temporal-id 0 -o base_layer.h264
```

### 12.2.8 `ovt analyze`

**Purpose.** Block-level analysis export (core capabilities 3 and 4): runs the analysis path (ADR-009) and writes `FrameAnalysis` records (§0.5.4).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--frame <n>` | int, repeatable | | Analyse this frame (display index; decode index with `--order decode`). Frames between the preceding RAP and `n` are decoded but not emitted. |
| `--range <A-B>` | selector | | Analyse and emit a range. `--frame`, `--range` and `--frames` are unioned (§12.1.5); the §12.1.5 words `rap`, `every:N` and `all` are accepted (`--range all` ≡ `--all`); an index past the last frame → `CLI-0003` (`index 500 > last frame 299`), exit 2, as `dump` (#1289). |
| `--frames <sel>` | selector | | Alias of `--range` (§12.1.5 alias table; chapter 04 FR-CLI-008). |
| `--all` | flag | | Every frame of the stream. Mutually exclusive with `--frame`/`--range`/`--frames` (`CLI-0006 options --all and --frame are mutually exclusive`, naming the one given); none of the four → `CLI-0006 one of --frame, --range, --frames or --all is required`, exit 2 — no implicit whole-stream default (#1289). |
| `--plugin <id>` | string | default for codec (§12.3.11) | Analysis plugin id, e.g. `aom`, `de265`, `ffmpeg`, `hm`. With a stored `--validate` input → `CLI-0006` (nothing is decoded, #1401). |
| `--planes <stages>` | comma list of `PlaneStage` names (as in `dump --stage`) or `none` | `none` | Also export planes for each emitted frame to `--planes-dir` as `{decode_index:06}_{stage}_{plane}.raw` (tightly packed, little-endian, coded size) + a JSON sidecar `{decode_index:06}_{stage}_{plane}.json` with `{decode_index, display_index, stage, plane, width, height, bit_depth, sample_bytes, signed, chroma_format}` (`chroma_format` the 0..3 code `ovt frames` prints, #1212; `stage`/`plane` the short names of `dump --stage` and `y`/`u`/`v` as strings, for example `pred`; when a stage is given under two spellings, `presao` and `precdef`, its files take the spelling given first, #1935); `planes[]` `blob_id`s in the output are the raw file names only. `--planes` ≠ `none` with neither `-o` nor `--planes-dir` → `CLI-0006` (`option --planes needs -o or --planes-dir`) (#1289, WI-2.521c). |
| `--planes-dir <dir>` | path | `<output>.planes/` | Target directory for planes. |
| `--fields <list>` | comma list of `CellGrid` vector names | all | Restrict exported grid vectors to shrink output. Names: `block_id, partition_id, pred, qp, intra_mode_y, intra_mode_c, mv0_x, mv0_y, mv1_x, mv1_y, ref0, ref1, tx_log2_w, tx_log2_h, tx_type, cbf, bits_x8, deblock_bs_v, deblock_bs_h, filter_idx`; `cells_w`/`cells_h` are always kept; an unknown name → `CLI-0001` (bad value), exit 2. The record is rebuilt without the dropped vectors; in `csv` the column set stays fixed and dropped vectors are empty cells. `fb`/`json`/`csv` only: with `--format yuview` or `aom-inspect` → `CLI-0006` (`options --fields and --format yuview are mutually exclusive`), because those writers select their content through `--yuview-types` and their own options (#1289). |
| `--no-blocks`, `--no-mvs`, `--no-symbols`, `--no-ext` | flags | off | Drop `blocks[]`, `mvs[]`, `symbols[]`, or the nested `ext` tables respectively (`--no-ext` drops `Block.ext`/`ext_type`, `FrameAnalysis.filter_params` and `FrameInfo.ref_state`; `--no-blocks` with `csv` keeps `block_id` from the grid). `fb`/`json`/`csv` only, `CLI-0006` with `yuview`/`aom-inspect` as for `--fields` (#1289). |
| `--yuview-types <list>` | comma list | all | For `--format yuview`: which statistics types to write: §6.8.2 type names, case-insensitive, with or without the `OVT_` prefix (`QP`, `OVT_MV0`, `OVT_BlockGrid_CU`), or numeric ids, as `ovt.export_yuview_csv(types=…)` in `python/ovt/_analysis.py` accepts; an unknown name → `CLI-0001`, exit 2; with a format other than `yuview` → `CLI-0006` (#1401). |
| `--yuview-poc-column <c>` | enum `display_index\|poc` | `display_index` | For `--format yuview`: value written in the POC column (chapter 06 §6.8.2 "POC column"; maps to `YuviewOptions.poc_column_is_poc`). With a format other than `yuview` → `CLI-0006` (#1401). |
| `--threads` | (global) | | Passed to the plugin as `threads` in `create()`. |
| `--csv-rows <r>` | enum `cell\|mv` | `cell` | Row kind for `--format csv`: `cell` (below) or `mv` = one row per `MotionVector`: `decode_index,display_index,x,y,w,h,list,ref,mv_x,mv_y,mvd_x,mvd_y,predictor,flags` (`--format mv-csv` is the alias of `--format csv --csv-rows mv`; chapter 04 FR-CLI-008). |
| `--verify-with <id>` | plugin id | | Decode every emitted frame a second time with plugin `id` (typically `hm`) and compare per chapter 07 §7.6.4 "Verify mode" (WI-4.106) through `ovt_verify_*` (§12.3.10; WI-2.521d, #1289): the oracle handle is `ovt_analysis_open(stream, id)` (not available → exit 6), the verify handle is opened with defaults, and for every emitted frame `ovt_verify_frame` runs **before** `ovt_analysis_frame(primary, idx)` fetches the record to emit (a grid-cache hit; frames are driven through `ovt_analysis_frame`, not `ovt_analysis_range`, since the range callback may not call back into the handle). The frame's `VER-*` Diagnostics are appended to the emitted record's `diagnostics[]` (the channel `--validate` uses), so every output format carries them; the `VerifyReport` itself is `ovt verify`'s output (WI-4.543). The CLI's job and `--threads` are honoured (§7.6.4: explicit user action with progress and cancellation). Exit 8 when any `VerifyFrame.ok` is false, else the run's normal exit. |
| `--validate` | flag | off | Run the `FrameAnalysis` validation rules V-001…V-032 of chapter 06 §6.9 (`validate_frame_analysis`, WI-0.086) on every emitted record and append violations to `diagnostics[]` as `{code:"MDL-VAL-0nnn", severity, message /* begins with V-nnn */, path}` (`path` is the FlatBuffers-style locator, e.g. `grid.qp[1234]`). Exit 0 when no violation, **5** (`CORRUPT`) when any Error-severity violation is reported (records are still written), 6 when the plugin itself fails (§12.1.3). Also accepts a stored `.fa`/`.fa.zst` file, an `fb` stream or a cache directory instead of a stream (`ovt analyze --validate out.fa`), in which case nothing is decoded; the rules for stored input are the paragraph **Stored input** below (#1401). |

**Output.** `fb`: one `FrameAnalysis` record per emitted frame in `--order`. `json`: `result` = array of `FrameAnalysis`; `CellGrid` vectors are JSON arrays. `csv`: one row per **cell**: `decode_index,display_index,cx,cy,block_id,partition_id,pred,qp,intra_mode_y,intra_mode_c,mv0_x,mv0_y,mv1_x,mv1_y,ref0,ref1,tx_log2_w,tx_log2_h,tx_type,cbf,bits_x8,deblock_bs_v,deblock_bs_h,filter_idx` (missing vectors → empty cells). `yuview`: §12.1.4. `aom-inspect`: §12.1.4. Determinism: `FrameAnalysis.plugin_version` is a fixed string per build, so output is byte-stable. **Order and streaming (#1289).** Analysis without `--planes` or `--verify-with` runs over `ovt_analysis_range` on decode-index spans that cover the selection (from the preceding RAP; those frames are decoded but not emitted); with `--planes` it goes frame by frame through `ovt_analysis_frame` in ascending decode order and reads each frame's planes right after its call, as `--verify-with` does (WI-2.521d), because the range callback may not call back into the handle and only the last 4 frames of a range (2 on Android) keep their planes (`ovt/analysis.h`; accepted `spec-question` #1935, WI-2.521c); the ascending order takes the warm path of chapter 07 §7.5.3, so each GOP is decoded once under either drive, peak memory does not grow with the file's length, and the output bytes are the same; records are emitted in `--order`; for `display` order the CLI holds only the reorder window (records whose display index is above a not-yet-arrived one); `fb`, `json` (one `result` array written element by element) and `csv` stream to the output. `yuview` and `aom-inspect` hold the selected records until the end because `write_yuview_csv` and `write_aom_inspect_json` take the whole set; `--order` does not affect them: the CLI hands `write_yuview_csv` the records in display order and `write_aom_inspect_json` the records in decode order, with the writers' own `YuviewOptions`/aom options (all types, `display_index` POC column unless `--yuview-types`/`--yuview-poc-column` say otherwise; `YuviewOptions` keeps its other defaults, empty `basename` and `fps` 0, and `AomJsonOptions` is default-constructed, `decode_index_offset` 0 and the product version, #1401), exactly as WI-2.492's Export ▸ FrameAnalysis must call them, so WI-2.492 AT2's byte identity holds for the same frame set and defaults.

**Stored input (`--validate`, WI-2.521b, #1401).** With `--validate` the positional may be a stored record set instead of a stream; nothing is decoded. *Recognition:* a directory, or a file whose bytes (after zstd inflation) start with the `OVTFBS\x01\x00` stream magic or are a `FrameAnalysis` record (`OVTA` identifier, plain or size-prefixed); anything else is opened as a stream as today. A directory is a cache entry (`<hash>/frames/*.fa.zst`), its `frames/` directory, or any directory holding `*.fa`/`*.fa.zst` files; an `fb` stream yields every record after its envelope. *Loader rules* (the `dump --diff` loader's, §12.2.6, #1199, tightened so that `--validate` can never exit 0 on something it did not check): a file that is neither → `CLI-0009` `input '<path>': not a recognised record`, exit 4; unreadable → `CLI-0009`, exit 3; a stored input that yields zero records (an empty directory, a cache entry whose `frames/` is empty, an `fb` stream holding only its envelope) → `CLI-0009` `input '<path>': no records`, exit 4, never exit 0; every `*.fa`/`*.fa.zst` member of a directory must be a record — a member that is not one, or will not inflate, is `CLI-0009` naming that member and the run exits 4 after validating the rest, while other files (`meta.json`, `index.fb`, `planes/`, …) are ignored; broken envelope framing in an `fb` stream is `CLI-0009`, exit 4, whereas a complete but invalid record is reported by the validator (V-001) and exits 5. *Order:* in a cache entry file-name order is decode order (the names are 8-digit zero-padded); in any other directory the records are ordered by their own `FrameInfo.decode_index`, and two records with the same `decode_index` are `CLI-0009`, exit 4, so `aom-inspect` stays in decode order and `yuview` in display order for hand-made directories. *Other flags:* no selector is needed, every stored record is validated and emitted in that order; `--frame`/`--range`/`--frames`/`--all` and `--plugin` with a stored input are `CLI-0006` (`options --frame and a stored input are mutually exclusive`, naming the one given), because there is no `StreamIndex` to resolve a selector against and nothing is decoded; `--fields`/`--no-*` still shape `fb`/`json`/`csv`. *Formats:* `yuview` needs the `StreamIndex` (`write_yuview_csv` takes it for the codec), read from the cache entry's `index.fb`; for any other stored input `--format yuview` is `CLI-0006` (`option --format yuview needs a cache entry (index.fb) for a stored input`). `aom-inspect` needs no index and is allowed, but is `CLI-0001` (`format aom-inspect is only for AV1; the stream is H264`), exit 2, when any record's codec is not AV1, checked on the first record before any output is written and on every later record as it is read; a directory that mixes codecs is `CLI-0009`, exit 4. *Source hash:* `expected_source_hash` is the cache entry's directory name only when it is 64 lowercase hex characters and equals `meta.json`'s `source_hash`, else `index.fb`'s `StreamIndex.source_hash`; a stored input with neither (a lone `.fa` file, an arbitrary directory, an `fb` stream) uses the no-hash overload, where V-023 checks only the grammar, and the CLI writes the Info run diagnostic `CLI-0014` `source hash not checked: no StreamIndex for a stored input`, so that a clean result cannot be read as a source-hash match; for a stream the hash is the opened stream's `StreamIndex.source_hash`. *Result line:* after validating a stored input the CLI always writes one Info run diagnostic `CLI-0013` `validated N record(s) from <path>` on stderr; a cache entry is lazy and may hold only some of the stream's frames, so exit 0 on a stored input means "the N stored records are valid", not "the stream is valid". *Where violations go* (stream or stored input): they are appended to each record's `diagnostics[]`, validated before `--fields`/`--no-*` drop anything; for `yuview`, `aom-inspect` and `text`, whose output does not carry record diagnostics, each violation is also reported as a run diagnostic on stderr, so a CSV/JSON consumer is never left with exit 5 and no message; exit 5 when any Error-severity violation was found and nothing else failed. Because `yuview`/`aom-inspect` violations go to stderr only, `--validate` leaves those bytes unchanged, while it changes `fb`/`json`/`csv` bytes (`diagnostics[]`); WI-2.492 AT2 therefore compares against a run without `--validate`.

**Examples.**

```
ovt analyze clip.obu --frame 30 --format json | jq '.result[0].grid.qp | length'
ovt analyze clip.hevc --range 0-59 --plugin de265 --planes recon,pred --format fb -o gop0.fb
ovt analyze clip.ivf --all --format yuview -o clip_stats.csv
ovt analyze clip.obu --frame 0 --format aom-inspect
ovt analyze clip.hevc --range 0-59 --plugin de265 --validate -f json | jq '[.diagnostics[] | select(.code|startswith("MDL-VAL-"))] | length'
```

### 12.2.9 `ovt metrics`

**Purpose.** Quality metrics (core capability 2) through the chapter 09 pipeline: decode reference and distorted streams (playback path, software), temporal alignment, normalisation into each metric's `WorkingDomain`, scoring, pooling, export. Bit-exact with the `vmaf` CLI for VMAF models (phase 3 exit criterion).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--reference <path>`, `-r` | path | required for full-reference metrics | Reference stream (any supported input, incl. headerless YUV with `--raw-format`). `--reference-raw <WxH:pix_fmt[:fps]>` (grammar of §12.1.5) for a headerless YUV reference. |
| `--distorted <path>`, `-d` | path, **repeatable** | required | One or more distorted streams; each produces its own `MetricsResult` set inside the single `MetricsReport`. `--distorted-raw <WxH:pix_fmt[:fps]>` as above (applies to all). |
| `--metric <id>`, `-m` | string, repeatable | `psnr,ssim` | Metric ids from `ovt plugins --metrics` (`psnr`, `psnr_hvs`, `ssim`, `ssim_x264`, `ms_ssim`, `vmaf`, `vmaf_neg`, `cambi`, `ciede2000`, `uvq`, `xpsnr`, …). `--metric all-fr` = every full-reference metric available. |
| `--model <spec>` | string, repeatable | `vmaf_v0.6.1` | libvmaf model spec, e.g. `version=vmaf_v0.6.1neg` or `path=/m/vmaf_4k_v0.6.1.json`; may repeat (one `MetricsResult` per model). Also `--uvq-model <dir>` for the ONNX files. |
| `--normalize <json>` | JSON string or `@file.json` | `{}` | `NormalizationConfig` JSON (chapter 09 §9.2.4, schema `core/schema/normalization_config.schema.json`): top-level objects `crop` (`auto_detect`, `auto_apply`, explicit rectangles), `scale` (`to`, `kernel`), `chroma_upsample`, `bit_depth`, `range` (`reference|limited|full`), `colour`, `display_model`, `frame_rate`, `temporal` (alignment), `spatial`; unknown keys are a usage error (exit 2). `--align`, `--roi`, `--scale-kernel`, `--fps-policy` and `--chroma-policy` are shorthands that set the corresponding keys. The resolved config is echoed in `MetricsResult.normalization`. |
| `--align <m>` | `auto\|N\|none` | `auto` | Temporal alignment (chapter 09 §9.3, D9): `auto` searches the offset over ±30 frames by normalised cross-correlation of downscaled luma and reports `confidence = S(o*) − S(o2)` ∈ [0, 2] (below `min_confidence` 0.05 → Warning `VQ-ALIGN-0001` (chapter 09 §9.11.4 registry) and offset 0); `N` forces the offset; `none` assumes aligned. Sign convention: offset `o` means distorted frame `i` corresponds to reference frame `i + o`. Result in `alignment_offset_frames` / `alignment_confidence`. |
| `--maps` | flag | off | Export per-frame quality maps (`FrameScore.map_blob_id`) to `--maps-dir` as 16-bit PGM, one file per frame at `<maps-dir>/<metric>/<display_index:06>.pgm` (e.g. `out/psnr/000010.pgm`; chapter 4 FR-VQ-011), block size `map_block_size`. The cache keeps the binary `.ovtmap` form of chapter 9 §9.9.4. |
| `--maps-dir <dir>` | path | `<output>.maps/` | |
| `--pool <list>` | comma list of `mean,harmonic_mean,min,max,p5,p95,median,all` (chapter 09 §9.5.5; `harmonic` is accepted as an alias of `harmonic_mean`) | `mean,harmonic_mean,min` | Which pooled values to print (all are stored in `MetricsResult`; this only affects `text`/`csv`). |
| `--vmaf-json <path>` | path | | Additionally write a **libvmaf-compatible JSON** (`vmaf --json` layout: `version`, `fps`, `frames[].frameNum`, `frames[].metrics.{vmaf,psnr_y,...}`, `pooled_metrics`, `aggregate_metrics`) so existing dashboards consume it unchanged; `--format vmaf-json` writes the same document as the main output. Chapter 09 §9.9 gives the key mapping. (Not `--json <path>`: `--json` is the global alias of `--format json`, §12.1.2.) With one `-d` the file holds that document; with several `-d` the path must contain `{distorted}` (one libvmaf document per file), otherwise `CLI-0001` `--vmaf-json with several --distorted needs {distorted} in the path` (exit 2) before anything runs (accepted `spec-question` #2150). |
| `--csv <path>` | path | | Additionally write the per-frame CSV regardless of `--format`. |
| `--fail-below <metric>=<value>` | repeatable | | Exit 8 if the pooled mean of `metric` is below `value` (e.g. `vmaf=93`), with one `CLI-0015` diagnostic per (distorted, threshold) that fails in the envelope's `diagnostics[]` (§12.1.3); a metric named here that the run did not compute is `CLI-0001`, exit 2, decided before scoring; when an input failed, exit 9 wins (#2110). |
| `--subsample <n>` | int | 1 | Score every n-th frame (libvmaf `--subsample` semantics). |
| `--opt <id>.<key>=<json>` | repeatable | | Per-metric option (chapter 09 §9.5 option tables), e.g. `--opt uvq.fps=2`, `--opt uvq.version="1.0"`, `--opt cambi.window_size=63`, `--opt vmaf.features='["float_ssim","cambi"]'`, `--opt vmaf.phone=true`, `--opt scdet.threshold=0.3`; the value is JSON (strings need quotes). Unknown key → exit 2. |
| `--group-by <list>` | comma list of `type,tid,scene` | none | Additional pooled rows per frame type / temporal layer / scene (chapter 09 §9.8, `MetricsReport.groups[]`), passed to the job as the JobSpec `group_by` array (§12.3.13, #1621); `type`/`tid` need a `StreamIndex` of the distorted stream and are omitted (with a warning) without one, `scene` rows never need it. |
| `--display-model <m>` | enum `pq_1000\|pq_4000\|pq_10000\|hlg_1000\|bt1886_100` | from `ovt_ColorDescription` | Display model for HDR-aware metrics (`cvvdp`, `de_itp`; chapter 09 §9.6). |
| `--frames <sel>` | selector | all | Score only the selected display indices of the *reference* (selector grammar of §12.1.5, e.g. `0-299`). |
| `--roi <x>,<y>,<w>,<h>` | 4 ints | full frame | Score only this region (luma coordinates after normalisation; chroma scaled accordingly). Shorthand for `--normalize '{"crop":{...}}'`. |
| `--domain <d>` | enum `code_value\|linear_light\|pu21\|ictcp` | metric default | Force the `WorkingDomain` the frames are converted into before scoring (chapter 09 §9.4); metrics that cannot operate in it → exit 2. |
| `--max-frames <n>` | int | 0 | Stop after n scored frames. |

**Alias spellings (chapter 04 FR-CLI-009, chapter 14 §14.5).** `--ref` = `-r`; `--dist` = `-d`; `--metrics <a,b,c>` = `-m a -m b -m c`; `--vmaf-model <name>` = `--model version=<name>`; `--no-align` = `--align none`; `--offset <n>` = `--align <n>`; `--no-scale` = `--normalize '{"scale":"none"}'`; `--scale-kernel <k>` = `--normalize '{"filter":"<k>"}'`; `--crop <x,y,w,h>` = `--roi`; `--display <m>` = `--display-model <m>`; `--quick` = `--subsample 5`; `--map <n>` = `--maps` with `map_block_size n`; `--fps-policy <p>`, `--chroma-policy <p>` = `--normalize '{"fps":"<p>"}'` / `'{"chroma":"<p>"}'`; `--vmaf-features <list>` = `--opt vmaf.features=["..."]`; `--uvq-version <v>`, `--uvq-fps <n>` = `--opt uvq.version="<v>"`, `--opt uvq.fps=<n>`; `--pool` and `--threads` are canonical already.

**Output (accepted `spec-question` #2110).** `json`: the §12.1.4 envelope (`command: "metrics"`, `input.path` = `-r` exactly as given, top-level `status` `PARTIAL` on exit 9); `result` is an **array with one entry per `--distorted`**, in command-line order: `{"distorted": "<path as given>", "status": "<§12.1.3 name>", "report": <the ovt_metrics_export_json document of chapter 09 §9.9.2 for that input's MetricsReport, including its ovt_metrics, engine_versions, spec and normalization keys; the CLI adds nothing inside it>}`; `report` is present exactly when `status == "OK"`, and a failed input's `CLI-0009` diagnostic (`input '<path>': …`) is in the envelope `diagnostics[]`. Since #1621 each distorted stream has its own job and its own `MetricsReport` (one `MetricsResult` per metric × model, chapter 06 §6.5), and `MetricsReport` has no status field, so the array carries the per-input status that §12.1.3 code 9 asks for without a schema change. `fb`: the `OVTE` envelope record, then one size-prefixed `OVTR` record per successful distorted (`ovt_metrics_export_fb`, zstd 0), in command-line order; a failed input has no record. `csv` (chapter 12 wins over the two-file layout of chapter 09 §9.9.1, which stays the C exporter's): one file holding every distorted, header `distorted,metric,model,display_index,plane,value`; `distorted` is the path as given, `model` the libvmaf model version for libvmaf results and empty otherwise, `plane` the descriptor's value name for the entry (`y`, `u`, `v`, `all`, `jvet`, `ffmpeg_avg`, `mse_y`, `vmaf`, …, not only plane names); each result writes one row per frame and per `values[k]` entry with `display_index` the integer index, then the pooled rows (`display_index` = `pooled_<method>` for each `--pool` method), then the `finish` values (for example APSNR) with `display_index` = `sequence`; order is distorted in command-line order, then `results[]` order, then `display_index`, then `k`; an absent value (NaN) is an empty field; `--csv <path>` writes the same table. `text` prints a table per distorted file:

```
distorted: enc_q30.mp4   aligned +0 frames (confidence 1.00)   normalisation: scale=ref bicubic, range=limited
metric       mean     harmonic   min      p5       frames  engine
psnr_y      42.113    41.902    36.550   38.812    3600    ovt-kernels 1.0
ssim         0.9812    0.9808    0.9411   0.9601   3600    ovt-kernels 1.0
vmaf        94.21     94.02     81.70    88.90     3600    libvmaf 3.0.0 (vmaf_v0.6.1)
```

**Examples.**

```
ovt metrics -r src.y4m -d enc_q24.mp4 -d enc_q30.mp4 -m psnr -m ssim -m vmaf --vmaf-json out/{distorted}.json
ovt metrics -r src.mp4 -d enc.mp4 -m vmaf --model version=vmaf_v0.6.1neg --normalize '{"scale":"ref","filter":"bicubic"}' --maps
ovt metrics -d ugc.mp4 -m uvq --uvq-model models/uvq/ -f csv -o uvq.csv
ovt metrics -r a.y4m -d b.mp4 -m vmaf --fail-below vmaf=93 --align 2
```

`{distorted}` in `--vmaf-json`/`--csv`/`-o` paths expands to the distorted file's basename without extension; `{metric}` and `{model}` likewise.

### 12.2.10 `ovt bdrate`

**Purpose.** Bjøntegaard-delta rate and quality between an anchor and one or more test RD curves (chapter 09 §9.10).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--anchor <src>` | path or `--rd` list | required | Anchor RD points. A `.csv`/`.json` written by `ovt metrics`/`ovt bdrate --collect`, or inline `--rd "bitrate_kbps:score,bitrate_kbps:score,..."`. |
| `--test <src>` | path or `--rd` list, repeatable | required | Test curve(s). |
| `--metric <id[/component]>` | string | `vmaf` if present else `psnr_y` | Which pooled metric column to use when reading metrics files; `/component` selects a plane or sub-score (`psnr/y`, `vmaf/vmaf_neg`). `--interp <i>` is accepted as an alias of `--interpolator` (chapter 04 FR-VQ, chapter 14); a comma list (`--interp cubic,pchip`) emits one `BdRateResult` per interpolator. |
| `--hull` | flag | off | Convex-hull mode (chapter 09 §9.10): build the Pareto hull over all anchor and test points (several resolutions/encoders per curve) before interpolating; adds `hull[]` points to the result. |
| `--targets <kbps,…>` | comma list | | With `--hull`: also report the hull quality at these bitrates (`targets[]`). |
| `--pool <p>` | `mean\|harmonic_mean` | `mean` | Which pooled value of the metrics files to use as the RD quality. |
| `--interpolator <i>` | enum `pchip\|cubic\|akima` (= `ovt.fb.Interpolator`, chapter 06 §6.5) | `pchip` | Interpolation of log(rate) vs quality. `pchip` is the default of libaom's `tools/` and of the Netflix/AOM CTC; `cubic` is the classic 3rd-order polynomial fit of VCEG-M33 (JVET CTC). |
| `--range <mode>` | `overlap\|anchor` | `overlap` | Integration interval: quality overlap of both curves (standard) or the anchor's range (extrapolating the test). |
| `--collect <files...>` | paths | | Helper: read several `ovt metrics` outputs plus their file sizes/durations to build RD points (`bitrate = size_bytes*8/duration_s`); write a `.json` RD file. |
| `--min-points <n>` | int | 4 | Fail (exit 2 `USAGE`, `VQ-BD-0002`) with fewer points per curve; `--interpolator cubic` requires ≥ 4 points per curve (least-squares cubic fit, chapter 09 §9.8.4); with fewer the cubic interpolator is unavailable (`VQ-BD-0002`, exit 2). Non-overlapping quality ranges with `--range overlap` → `VQ-BD-0001`, exit 8 `MISMATCH` (chapter 09 §9.10 owns the `VQ-BD-*` codes). |

**Output.** `result` = one `BdRateResult` record per `--test` curve (`ovt_metrics.fbs`, chapter 06 §6.5): `anchor_name`, `test_name`, `metric_id`, `plane`, `pooling`, `anchor:[RdPoint]`, `test:[RdPoint]`, `interpolator`, `range_mode`, `bd_rate_percent`, `bd_quality`, `overlap_low`, `overlap_high`, `overlap_fraction`, and `diagnostics[]` (`VQ-BD-0001` non-overlapping ranges, `VQ-BD-0002` fewer than `--min-points` points, `VQ-BD-0003` cubic fit with ≠ 4 points or non-monotonic curve; chapter 09 §9.10). `csv`: `test_name,metric_id,bd_rate_percent,bd_quality,points_anchor,points_test,overlap_low,overlap_high,interpolator` (point counts = `anchor.length`, `test.length`).

**Examples.**

```
ovt bdrate --anchor x265_medium.json --test x265_slow.json --metric vmaf
ovt bdrate --anchor --rd "1000:35.1,2000:38.2,4000:41.0,8000:43.5" --test --rd "900:35.3,1800:38.6,3700:41.4,7500:43.9"
ovt bdrate --collect enc_q*.metrics.json -o rd_x265.json
```

### 12.2.11 `ovt hdr`

**Purpose.** HDR/colour report: declared metadata (container, VUI/sequence header, SEI, HDR10+ / Dolby Vision RPU presence) and measured per-frame light levels (CPU implementation of chapter 10 §10.2.6 `Measurements`, so the CLI result equals the GUI's).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--metadata` | flag | default | Report declared metadata and conflicts (`ovt_ColorDescription` + dynamic metadata list per frame when present). |
| `--measure` | flag | off | Decode (software, in the coded bit depth, AV1 film grain applied) and compute per frame: `max_nits`, `fall_nits` (frame average light level), `p99_nits` (nearest-rank 99th percentile of per-pixel max(R,G,B) in cd/m², rank `ceil(0.99 × n)` over the conformance window, read from a 65 536-bin log10 histogram over [0.0001, 10 000) cd/m² as the upper edge of the smallest bin reaching the rank, clamped to `max_nits`; the GUI's `max_cll_p9999_nits` of chapter 10 §10.7.3 is the same method with rank 99.99 % on the 1024-bin PQ grid, #1295), `min_nits`, luminance histogram (64 equal log-width bins, 8 per decade, 0.0001 to 10 000 cd/m², end bins open), percentage of pixels above `--threshold` nits; sequence MaxCLL/MaxFALL by the CTA-861.3 method (max over frames; no percentile variant, #1295). |
| `--threshold <nits>` | float | 1000 | For the "above threshold" percentage. |
| `--dynamic` | flag | off | Print per-frame HDR10+ (ST 2094-40) / DV RPU (presence + profile/level only; no RPU parsing in phase 3) records. |
| `--compare-declared` | flag | off | Compare `declared` (`max_cll`/`max_fall` of the `ovt_ColorDescription` image) with `max_cll_measured`/`max_fall_measured`, both already in the report (`HdrReport` has no `declared_vs_measured` member), and append `VQ-HDR-0002` (chapter 09 §9.11.4 template: once per quantity when measured > declared × 1.05, never when the declared value is 0) to `HdrReport.conflicts` and to the envelope `diagnostics`. A Warning: exit 0 (§12.1.3). With `-f csv` the diagnostics go where csv diagnostics go (§12.1.4, stderr); the rows are unchanged (#1295). |

**Output.** `result` = `HdrReport` (chapter 06 §6.3, index in §12.2.17). `csv`: `display_index,max_nits,fall_nits,p99_nits,min_nits,pct_above_threshold`; `csv` needs `--measure` (`CLI-0006`, `option --format csv needs --measure`, exit 2: the rows are per-frame measurements and `--metadata` alone has none). A picture whose matrix `ovt_hdr_measure` does not convert (constant luminance 10, Y'D'zD'x 11, chromaticity-derived 12/13, ICtCp 14, reserved) or whose sample layout it does not read (bit depth outside 8..16, mixed luma/chroma depth) returns `OVT_E_UNSUPPORTED`, reported as `CLI-0012` at Error severity, exit 4, `measure is not available: matrix <n> (<H.273 name>) is not converted` (the §12.2.17 CLI-0012 Error rule); the `--metadata` output of the same run is still written (#1295). A stream without a container HDR view (an elementary stream, or a container for which `ovt_container_hdr_metadata` has nothing) takes `declared` from the decoder's merged colour description (WI-2.172) of the first decoded picture when `--measure` runs, with `sources` = [`decoder`]; without `--measure` the command reports one `CLI-0012` Info (`declared is not available: <reason>`) and leaves `declared` empty (#1295, PR #1323). `--compare-declared` needs `--measure` (`CLI-0006`, `option --compare-declared needs --measure`, exit 2). Conventions (chapter 14 §14.4.15 oracle, gate row 8): HLG is linearised with the BT.2100 inverse OETF and OOTF at `Lw = mdcv_max_luminance` (0.0001 cd/m² units) when present, else 1000 cd/m², system gamma `1.2 + 0.42·log10(Lw/1000)` (FR-HDR-003); every SDR transfer is scaled so that reference white is 203 cd/m² (chapter 10 §10.7.1; BT.1886 for the BT.709/601/2020 codes, sRGB for 13, 2.2/2.8/linear for 4/5/8); chroma is repeated over its luma block, as `nits_reference.py` does.

**Examples.**

```
ovt hdr clip.mp4
ovt hdr clip.mp4 --measure --compare-declared --frames every:10 -f csv -o light.csv
ovt hdr clip.mp4 --dynamic -f json | jq '.result.dynamic[0]'
```

### 12.2.12 `ovt verify`

**Purpose.** Conformance checks on decoded pictures: (a) decoded picture hash SEI (H.265 D.3.19 / H.264 none / AV1 none — for AV1 and H.264 only mode (b) exists) against the software decode; (b) plugin-vs-oracle comparison (e.g. `de265` vs `hm`, `ffmpeg` vs `de265`, `aom` vs `dav1d` playback decoder).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--hash-sei` | flag | default for HEVC | Compare MD5/CRC/checksum from `decoded_picture_hash` SEI with the decoded planes (per plane). Aliases: `--hash` (chapter 04 FR-CLI-014), `--picture-hash` (chapter 14). |
| `--levels` | flag | off | Check the stream against its signalled profile/tier/level limits (chapter 04 FR-SYN-020: picture size, sample rate, bit rate/CPB from the HRD when present, DPB size, tiles/slices per picture); each violation is a `VER-LVL-nnnn` Error diagnostic and `checks.levels = "fail"`. Needs no decoding. |
| `--against <id>` | string | | Oracle decoder/plugin id (`hm`, `dav1d`, `ffmpeg`, `de265`, `aom`) to compare with `--plugin`. `--plugin-compare <a>,<b>` (chapter 04) = `--plugin <a> --against <b>`. |
| `--plugin <id>` | string | default for codec | Decoder under test. |
| `--tolerance <n>` | int | 0 | Maximum absolute sample difference accepted (0 = bit-exact). |
| `--stop-on-first` | flag | off | Exit at the first mismatching frame. |
| `--report-planes` | flag | off | Write the first mismatching frame's planes from both decoders to `--planes-dir`. |

**Output.** `result` = `VerifyReport` (chapter 06 §6.3, index in §12.2.17): `checks` (`hash`, `levels`, `against`: `pass|fail|skipped`) and per frame `ok`, `plane_mismatch_mask`, `max_abs_diff`, `first_mismatch_xy`, `declared_hash`, `computed_hash`, `diagnostics` (the frame's `VER-*` Diagnostics), `mismatch_map_blob` with `mismatch_cells_w`/`mismatch_cells_h` (chapter 7 §7.6.4), plus the run-level `diagnostics` (issue #606). Exit 0 only when every requested check passes; 8 if any frame mismatches or a level limit is violated; exit 4 if the stream has no hash SEI and neither `--against` nor `--levels` was given.

**Examples.**

```
ovt verify conformance/WPP_A_ericsson_MAIN_2.bit --hash-sei
ovt verify clip.hevc --plugin de265 --against hm --frames 0-59
ovt verify clip.obu --plugin aom --against dav1d --tolerance 0 --stop-on-first
```

### 12.2.13 `ovt cache`

| Form | Description |
|---|---|
| `ovt cache list` | One row per (entry, kind present): `key,kind (index\|analysis\|metrics),source_path_basename,size_bytes,created (ISO 8601),last_used` with that kind's bytes; the kinds map to entry files as chapter 06 WI-0.092 states (`index` = `index.fb`, `container.fb.zst`; `analysis` = `frames/`, `planes/`, `reports/*` except `metrics`; `metrics` = `maps/`, `metrics/`, `reports/metrics.fb.zst`; `meta.json` belongs to no kind). Timestamps live in cache metadata only (§0.7 rule 5) — therefore `cache list` output is exempt from FR-CLI-004 and says so in `--help`. |
| `ovt cache stats` | Totals, entry count, limit (`--max-size` setting), hit/miss counters since the process started (`CacheReport.hits`/`misses` are process-lifetime lookup counters; `cache.json` persists none). |
| `ovt cache clear [--kind k] [--older-than <days>] [--source <path>]` | Delete entries. Every `clear`, with or without filters, needs `--yes` or a TTY answer `y`; without a TTY and without `--yes` it exits 2 (`CLI-0001`, "clear needs --yes when stdin is not a terminal") (#673). Without filters: everything. `--kind k` deletes only that kind's files from matching closed entries and updates `meta.json` (`index_complete=false`, or `plugins=[]`/`planes_cached=false`); an entry left with only `meta.json` is removed whole. Entries open through any handle of this process are skipped and reported. `--source <path>` is `OVT_E_UNSUPPORTED` (exit 4) until the §6.2.8 source hasher exists (WI-1.121). |
| `ovt cache path` | Print the resolved cache directory. |
| `ovt cache import <path>` | Import stored records into the cache for their `source_hash`: `path` is a `.json` export (reverse of the JSON exporter, chapter 06 §6.8.1 and WI-0.088 — the round-trip MUST be byte-identical), a `.fa`/`.fa.zst` `FrameAnalysis`, an `.index.fb` `StreamIndex` or a directory of them. A `.json` file is either the §12.2.0 envelope (the entry is named by `input.source_hash`, the record is `result`) or a bare root-table export. A `StreamIndex` always uses its own `source_hash`; a bare `FrameAnalysis` (JSON or `.fa`) takes it from the first `PlaneRef.blob_id` prefix, else exit 2 (`CLI-0001`, "FrameAnalysis has no source_hash; import the `ovt analyze -f json` envelope") (#673). Records whose `schema_version` or `source_hash` do not match an existing entry create a new entry. `result` = `CacheReport` restricted to the touched entries. Exit 5 when a record fails `ovt_validate_*` (§12.3.8). |
| `ovt cache stats --max-size` | (setting) `--max-size <GiB>` on `stats`/`clear` sets the cap persistently in `cache.json` (default 20 GiB desktop, 2 GiB Android; chapter 06 §6.7.4). |

**Output.** `result` = `CacheReport`.

### 12.2.14 `ovt plugins`

| Flag | Description |
|---|---|
| `--analysis` / `--metrics` / `--decoders` | Restrict to analysis decoders / metric plugins / playback decoders (default: all). Until a playback-decoder registry exists (WI-2.171, the playback side of `ovt-plugin-ffmpeg`), `--decoders` yields an empty list with one Info `CLI-0012` (`decoders` omitted), like the other views the core cannot produce yet (#829, #1043). |
| `--verbose` | Include `notes`, `grid_fields` names, `plane_stages` names, library path and SHA-256 of the plugin file. |
| `--check` | Load every `libovt_plugin_*` / `libovt_metric_*` file of the search path through `ovt_plugins_load_file()` and call `caps()`/`descriptor()`; exit 6 if any fails. A rejection with an Error code (`ANA-PLG-0001`, `VQ-PLUG-0001`, a `dlopen` or entry-point failure) is a failure; an `ANA-PLG-0002` duplicate (chapter 07 §7.9, Warning, first path wins) is reported and is not (#1043). |

**Output.** `result` = `PluginList` (chapter 06 §6.3, index in §12.2.17). `text`:

```
id       kind      codec  version    licence                 abi  path
aom      analysis  AV1    3.12.1+ovt BSD-2-Clause+AOM-Patent 1    /Applications/OVT.app/Contents/PlugIns/libovt_plugin_aom.dylib
de265    analysis  H265   1.1.3+p1   LGPL-3.0-or-later       1    ~/Library/Application Support/ovt/plugins/libovt_plugin_de265.dylib
ffmpeg   analysis  H264   7.1        LGPL-2.1-or-later       1    (built-in)
vmaf     metric    -      3.2.1      BSD-2-Clause-Patent     1    (built-in)
```

### 12.2.15 `ovt completion`

`ovt completion <bash|zsh|fish>` always prints the completion script to stdout (the TTY default and `OVT_FORMAT` are ignored so that `ovt completion zsh > _ovt` works; only an explicit non-`text` `--format` flag is `CLI-0002`). CLI11 (2.4.x) has no completion generator of its own; `cli/tools/gen_completions.cpp` (WI-1.500 step 7) walks the `CLI::App` tree (subcommands, options, enum choices from `CLI::IsMember` validators) at build time and writes the three scripts into `build/<preset>/generated/completions/`, which are embedded as string constants. Installed by the Homebrew cask, the `.deb`/`.rpm` and Flatpak (chapter 13 §13.6).

### 12.2.16 `ovt doctor`

**Purpose.** Environment report for bug reports and first-run checks: build info, plugin search paths and what was found, hardware decoders available (VideoToolbox / MediaCodec / VA-API probe per codec at 1080p and 4K), GPU and display HDR capability (Vulkan device list via libplacebo; per display: `hdr_capable`, `max_nits`, `headroom`, colour space), cache state, CPU features (NEON/AVX2/AVX-512 as reported by Highway), `OVT_*` environment variables. `--format json` only (and `text`). Never fails except with exit 1; findings are `diagnostics[]`: `DEC-PLUGIN-0001` (chapter 07 §7.9) as a Warning for a missing H.264/H.265 analysis plugin, and `CLI-0012` for a capability that is not available — Info when it is simply absent (no GPU, no HDR display, no hardware decoder), Warning when the probe itself failed or crashed (its `fail` row) (#1128).

| Flag | Description |
|---|---|
| `--no-gpu` | Skip the Vulkan/libplacebo probe (headless CI). |
| `--decode-test <path>` | Decode the first 10 frames of `path` with every available playback decoder and report success/fps as extra lines of `hw_decoders` (`decode-test ffmpeg:av1: ok 10 frames, 212.4 fps`); no schema change (#1128). |
| `--strict` | Exit 1 when any probe failed or crashed; the default is exit 0 with the `fail` row and its `CLI-0012` Warning (#1128). |

**Output.** `result` = `DoctorReport` (chapter 06 §6.3, index in §12.2.17). `ovt_render_probe_json()` returns one document `{"gpu": {...}, "displays": [...]}`, which the CLI splits into `gpu_json` / `displays_json`; `--no-gpu` gives `"{}"` / `"[]"` (#1128).

### 12.2.17 Result tables used by the CLI (index into chapter 06)

All result tables are FlatBuffers tables owned by chapter 06; the CLI adds **no** schema file of its own. Field-level text, defaults and evolution rules are in chapter 06 only.

| Table (namespace `ovt.fb`) | Schema file / section | Used by |
|---|---|---|
| `CliEnvelope` (`"OVTE"`) | `ovt_model.fbs`, chapter 06 §6.3 "CLI / API report tables" | every `fb`/`json` stream (§12.1.4) |
| `DumpManifest`, `DumpOutput`, `FrameHash`, `DumpFrameInfo`, `DumpPixel`, `DumpHistogram`, `ColorDescription` | same | `ovt dump` (§12.2.6; the last four are the `--info`/`--pixel`/`--histogram` views, WI-1.507c, #1223) |
| `ExtractManifest` | same | `ovt extract` (§12.2.7) |
| `PluginInfo`, `PluginList` (`"OVTP"`) | same | `ovt plugins` (§12.2.14), `ovt doctor` |
| `HdrReport`, `HdrFrameMeasure`, `HdrDynamicRecord` | same | `ovt hdr` (§12.2.11) |
| `VerifyReport`, `VerifyFrame` | same | `ovt verify` (§12.2.12) |
| `CacheReport`, `CacheEntry` | same | `ovt cache` (§12.2.13), `ovt doctor` |
| `DoctorReport` | same | `ovt doctor` (§12.2.16) |
| `RdPoint`, `BdRateResult` | `ovt_metrics.fbs`, chapter 06 §6.5 | `ovt bdrate` (§12.2.10) |
| `StreamIndex`, `FrameInfo`, `SyntaxNode`, `FrameAnalysis` | `ovt_model.fbs`, chapter 06 §6.3 | `syntax`, `index`, `frames`, `analyze` |
| `ContainerTree` / `ContainerRoot` | `ovt_container.fbs`, chapter 06 §6.4 (single normative schema; derivation rules in chapter 08 §8.1.3/§8.4) | `info`, `probe` |
| `MetricsReport` (`"OVTR"`), `MetricsResult`, `SceneSegment` | `ovt_metrics.fbs`, chapter 06 §6.5 | `metrics`, `scenes` |
| `HrdTrace`, `HrdPoint` | `ovt_model.fbs`, chapter 06 §6.3 | `hrd` (§12.2.21) |

### 12.2.18 `ovt render`

**Purpose.** Headless rendering of one frame through an offscreen `VideoSurface` (`DisplayTarget::OffscreenTexture`, chapter 10 §10.2) to PNG, so that GUI output can be regression-tested (chapter 14 §14.6) and HDR/SDR grabs can be scripted (chapter 10 WI-4.457). Requires `libovt-render`; builds without `OVT_BUILD_GUI` still have it when `OVT_BUILD_RENDER` is on, otherwise exit 4.

| Flag | Type | Default | Description |
|---|---|---|---|
| `--frame <n>` | int | required | Display index (`--order decode` for decode index). |
| `--target <t>` | enum `sdr-bt1886-203\|sdr-srgb-203\|pq-bt2020-1000\|pq-bt2020-10000\|hlg-bt2020-1000\|view` | `sdr-bt1886-203` | Output colour target (`view` = the GUI's current defaults: SDR 8-bit tone-mapped). `pq-*` and `hlg-*` write 16-bit PNG with the content's primaries; `sdr-*` write 8-bit PNG. |
| `--kind <k>` | enum `sdr8\|hdr16\|view` | derived from `--target` | Legacy spelling used by chapter 10 WI-4.457: `sdr8` = `--target sdr-bt1886-203`, `hdr16` = `--target pq-bt2020-10000`. |
| `--tone-map <m>` | enum `auto\|bt2390\|bt2446a\|spline\|clip\|none` | `bt2390` | `ovt::render::ToneMap` (chapter 10 §10.3.4). |
| `--gamut <g>` | enum `perceptual\|relative\|clip\|none` | `perceptual` | Gamut mapping mode (chapter 10 §10.3.4). |
| `--dither <d>` | enum `on\|off` | `off` | Dithering (off for reproducible goldens). |
| `--scale <s>` | enum `bilinear\|bicubic\|lanczos\|ewa-lanczos\|nearest` | `bilinear` | Up/downscaler when `--size` differs from the crop size. |
| `--size <WxH>` | string | crop size | Output size in pixels. |
| `--plane <p>` | enum `yuv\|y\|u\|v\|gray` | `yuv` | `ViewState.plane_mode` (chapter 10 §10.2.3). |
| `--overlays <preset>` | string | none | Overlay preset `F1`..`F12` (chapter 11 §11.4.2) drawn from the frame's `FrameAnalysis` (requires a plugin; chapter 10 §10.5). |
| `--out <path>` | path | required | PNG file. |

**Output.** `result` = `DumpManifest` with one `DumpOutput` (`container = "png"`, `md5` of the PNG's decoded RGB(A) bytes; `ovt dump --png` hashes the PNG file bytes instead (§12.2.6, #1223), so WI-4.457 should adopt the file-bytes rule here so that `DumpOutput.md5` means one thing, D2). Exit codes: 0; 2 bad flag; 3 cannot write; 4 renderer not built / no GPU or software Vulkan device (`OVT_RENDER_SOFTWARE=1` forces lavapipe on Linux CI, chapter 14 §14.6); 5 corrupt input. **Determinism:** with `--dither off` and `--scale bilinear`, two runs on the same GPU driver are byte-identical; across drivers the tolerance of chapter 14 §14.6 applies.

**Examples.**

```
ovt render clip.mp4 --frame 12 --target sdr-bt1886-203 --tone-map bt2390 --gamut perceptual --dither off --scale bilinear --out f12_sdr.png
ovt render clip.mp4 --frame 12 --target pq-bt2020-1000 --tone-map clip --out f12_hdr.png
ovt render clip.hevc --frame 0 --overlays F4 --plane y --out mv_overlay.png
```

*WI note:* delivered as part of chapter 10 WI-4.457 (`cli/src/cmd/render.cpp`) on top of WI-1.500/WI-1.507; the `render-frame` spelling (older, chapter 14) is **not** accepted.

### 12.2.19 `ovt compare`

**Purpose.** Pixel-level comparison of two decodable inputs or raw/Y4M files, without a metrics job; the identity report carries per-plane PSNR computed from the compared planes (accepted `spec-question` #2108) (chapter 4 FR-PLN-009, FR-CLI-016). Inputs: `ovt compare [options] A B` (two positional inputs; `-t`/`--frames` apply to both; raw inputs need `--raw-format <WxH:pix_fmt[:fps]>` per §12.1.5).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--first-diff` | flag | default | Stop at the first differing sample; `result` = `{identical: false, frame, plane, x, y, a, b}` (display index, plane 0/1/2, coded coordinates, code values), exit 8. No difference: `result` = `{"identical": true, "frames": <n>}`, exit 0, and `text` prints `identical (<n> frames)`. A not-comparable frame (below) stops the run with `{identical: false, frame, plane: null, x: null, y: null, a: null, b: null, reason: "frame_count" \| "format"}`, exit 8 (accepted `spec-question` #2128). |
| `--identity` | flag | off | Per-frame report `frames[i].differing_samples = [Y, U, V]` counts and `identical:bool`; sequence `identical_frames`, `total_frames`. Also `frames[i].psnr = [Y, U, V]` (dB, chapter 09 §9.4 formula and `psnr_max` clip; `null` for an absent plane) and sequence `apsnr = [Y, U, V]` (chapter 09 APSNR, clipped at `psnr_max`), computed in the CLI from the compared planes with `peak = 2^bd − 1` of the input's bit depth; `--tolerance` does not affect PSNR and `--coded-size` selects the same planes for PSNR as for the counts (accepted `spec-question` #2108). A not-comparable frame is written with `differing_samples: null`, `identical: false` and `psnr: null`, counted in `total_frames` (the larger frame count) and left out of `apsnr`, and the run exits 8; for 4:0:0 `differing_samples` is `[Y, null, null]`, the same null rule as `psnr` (#2128). |
| `--diff-image` | flag | off | Write the luma plane's `clamp(round(\|A − B\| × gain), 0, 255)` (with `--signed`: `clamp(round(128 + (A − B) × gain), 0, 255)`), computed on native code values at any bit depth and cropped to the conformance window unless `--coded-size`, of frame `--frame N` as an 8-bit grey PNG to `-o`. Here `-o <path>` is the image, not the report, and is required (`CLI-0001` without it); the report goes to stdout with `result` = `{frame, path, width, height, max_abs_diff}`, and the run exits 0 once the image is written, whatever the differences. `--tolerance` does not affect the image, which always shows the raw differences (accepted `spec-question` #2128). |
| `--frame <n>` | int | the first index of `--frames`, else 0 | Frame of `--diff-image` (display index). A `--frames` that selects exactly one index means the same thing (FR-PLN-009's spelling); `--frame` together with a multi-index `--frames` is `CLI-0006`; a frame beyond either input is `CLI-0003`, exit 2 (#2128). |
| `--gain <g>` | float | 1 | Multiplier for `--diff-image`; must be finite and > 0, else `CLI-0001` (#2128). |
| `--signed` | flag | off | Signed difference image (128 = equal). |
| `--tolerance <n>` | int | 0 | Samples differing by ≤ n are counted as equal; affects only the counts and `--first-diff`, never PSNR or the difference image; < 0 is `CLI-0001` (#2128). |
| `--coded-size` | flag | off | Compare coded (uncropped) planes. |

**Output.** `result` = the JSON object described per flag (no FlatBuffers table; `fb` is refused with exit 2); the generated `ovt-cli-1.schema.json` types it as the CLI-only `anyOf` `CompareFirstDiff` | `CompareIdentical` | `CompareIdentity` | `CompareDiffImage` in the `DumpDiff` pattern (#1199), regenerated by WI-3.530 part c (#2128). **Modes (#2128).** `--first-diff`, `--identity` and `--diff-image` are mutually exclusive (two or more is `CLI-0006`, exit 2); no mode flag means `--first-diff`. `-f csv` without `--identity` is `CLI-0006`. **Comparable frames (#2128).** Frames are paired by display index; a frame present in only one input, or a pair whose chroma format, bit depth or compared plane sizes differ (the coded sizes under `--coded-size`), is not comparable and is reported as the mode rows say. `csv` for `--identity`: `display_index,diff_y,diff_u,diff_v,identical,psnr_y,psnr_u,psnr_v` (an absent plane's PSNR and count cells are empty, never `nan`; #2108, #2128). Exit codes: 0 identical (or `--diff-image` written); 8 (`MISMATCH`) when any sample differs beyond tolerance (`--first-diff`/`--identity`); 2/3/4/5 as §12.1.3. Performance (NFR): 300 1080p 8-bit frames in ≤ 1 s on the reference machine (FR-PLN-009).

*WI note:* delivered as part of WI-3.530 (metrics CLI, shares the normalisation front-end of chapter 09 §9.3 with `--no-normalize`).

### 12.2.20 `ovt stats`

**Purpose.** Aggregate block statistics over a frame range from `FrameAnalysis` records (what the GUI Statistics panel shows, chapter 11 §11.3; chapter 4 FR-BLK-0xx; owned by WI-2.524 together with the core statistics CSV writer — until then the panel's CSV is the YUView CSV of WI-0.089, #1238): histograms of block sizes, prediction modes, QP, MV magnitude, transform sizes and types, reference usage and partition types, plus the AV1/HEVC coding-tool usage table (`--toolset`). The panel's bits normalisation ("Bits per class") is panel-only: the CSV shape below has no bits column (#1288).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--frames <r>` | range | all | Display-index range (§12.1.5). |
| `--plugin <id>` | string | default for codec | Analysis plugin. |
| `--by <g>` | enum `frame\|type\|tid\|all` | `all` | Aggregation grouping (`type` = `FrameType`, `tid` = temporal id). JSON only: with `--format csv` or `--format text` a value other than `all` is `CLI-0006 options --by and --format <fmt> are mutually exclusive` (exit 2), as `ovt frames --columns`/`--stats` with json (#1212; accepted `spec-question` #1300). |
| `--toolset` | flag | off | Adds `toolset.<tool>.{blocks,frames,area_pct}` for every codec tool the plugin reports, in the fixed order `intrabc`, `pcm`, `palette`, `transform_skip`, `warped_motion`, `obmc`, `sao`, `cdef`, `loop_restoration`, `superres` (a tool the plugin never reports is omitted). `blocks` counts the leaf blocks that use the tool (a frame-level tool — `sao`, `cdef`, `loop_restoration`, `superres` — counts every block of a frame that enables it), `frames` the frames with at least one such block, `area_pct` their share of the analysed area. Sources: `PredKind` IntraBC/PCM/Palette, `MotionVector.flags` bit2 (global or warped) / bit3 (sub-block, OBMC), `HevcTu.transform_skip_flag` (any component), `HevcFilterParams` for SAO (`sample_adaptive_offset_enabled_flag` with any `slice_sao_luma_flag`/`slice_sao_chroma_flag` set), `Av1FilterParams` for CDEF, loop restoration and superres (`enable_cdef`, `enable_restoration`, `use_superres`) (#1288; #1300: the frame's filter params, not `CellGrid.filter_idx`, which says where the filter was applied rather than whether the frame enables the tool). A tool is **reported** when the stream's codec has it (`intrabc`, `palette`: HEVC and AV1; `pcm`: H.264 and HEVC; `transform_skip`, `sao`: HEVC; `warped_motion`, `obmc`, `cdef`, `loop_restoration`, `superres`: AV1) and its source field is present in at least one analysed frame; its `blocks` may then be 0. Pred-based tools count leaf blocks by `block_id`; MV and TU tools count distinct blocks and their rectangles' area; frame-level tools count every leaf block of an enabling frame and all of its area (one block per cell when the grid has no `block_id`); `area_pct` is the tool's area over the analysed area (4×4 cells) of the group. Two documented coarsenesses, no schema change: `warped_motion` includes AV1 global motion (bit2 is "global/warped") and `obmc` counts every sub-block prediction (bit3 is "sub-block (affine/OBMC)") (accepted `spec-question` #1300). |

**Output.** `result` = JSON object `{range, frames, histograms:{<name>:{bins:[...], counts:[...], area_pct:[...]}}, toolset:{...}}`; every non-empty `area_pct` vector sums to 100 ± 0.01. `range` = `{order: "display"|"decode", first, last}` with the smallest and largest selected index in that order (`null` when the selection is empty); `frames` is the number of analysed frames; `toolset` is present only with `--toolset`. **Groups (#1300).** `result` always carries the `all` aggregate; with `--by frame|type|tid` it also carries `groups: [{key, frames, histograms, toolset}]`, each group shaped like the top level (`toolset` present in a group exactly when it is present at the top level), only groups with at least one frame, in this order: `frame` by display index (decode index under `--order decode`), `key` a JSON number; `type` in `FrameType` enum order (`I, P, B, Key, Inter, IntraOnly, Switch, Unknown`), `key` the `FrameType` name as a JSON string; `tid` by `temporal_id` in numeric order, `key` a JSON number. Group counts, `blocks` and `frames` sum to the top-level values (WI-2.524b AT2). `csv`: a header row `histogram,bin,count,area_pct`, then one row per `(histogram, bin)`, `\n` line ends, §12.1.4 numbers (at most 6 fractional digits, trailing zeros dropped), no BOM, written locale-independently (`std::to_chars` or the §12.1.4 formatter, never `printf("%f")` or `QString::number`). The GUI's Statistics-panel CSV export (chapter 11) MUST produce identical rows for the same range: both call the one writer in `core/src/analysis/stats_csv.{h,cpp}` (the Qt-free `StatsAggregator` of WI-2.485 moved there, compiled into `ovt` and `ovt-studio` the way `model/yuview_csv.cpp` is; no `core/include` header, no export-map entry). Exit codes as §12.1.3: no plugin for the stream's codec is exit 4 `UNSUPPORTED` with `DEC-PLUGIN-0001 decoder plugin not installed (<codec>)` on stderr and nothing on stdout (`ovt_analysis_open` returns `OVT_E_UNSUPPORTED`, as `ovt analyze` and `ovt dump`); an explicit `--plugin <id>` that is unknown or serves another codec is exit 6 as in `ovt analyze` (`OVT_E_INVALID_ARG` from `ovt_analysis_open`, #1289), and exit 6 also covers a plugin that loads but returns an error or a record that fails §6.9 (`ANA-0009`) (accepted `spec-question` #1300). **Histograms (#1288).** Names and order (§11.3.12's chart order without the scatter): `block_size`, `pred_kind`, `intra_mode_y`, `intra_mode_c`, `qp`, `tx_size`, `tx_type`, `ref_index`, `partition_type`, `mv_magnitude`; a histogram with no data in any frame of the range is omitted in CSV and JSON. `count` is the leaf-block count, `area_pct` the share of 4×4 cells in percent; a histogram without area (a frame's `qp_hist` when the grid has no QP) writes an empty `area_pct` field in CSV (`qp,27,153,`) and `[]` in JSON. **Bins.** The class key in plain text: block size `W×H` in luma samples as `16x8`; `pred_kind` by `PredKind` name (`Intra`/`Inter`/`Skip`/`IntraBC`/`PCM`/`Palette`/`None`); the mode number (`intra_mode_c` after the H.265 Table 8-3 remap as stored, #1244); the QP value; transform size as `8x4`; the transform type number; the reference index; the partition type number; `mv_magnitude` = `floor(|mv| / 16)` in whole luma samples for 0…63 then `>=64`, |mv| the Euclidean length of (mv_x, mv_y) in stored 1/16-sample units, each MV of a block counted once with L0 and L1 as separate entries. Rows inside a histogram are in ascending key order: numeric for numeric keys, area then width for block and transform sizes (`4x4, 4x8, 8x4, 8x8, …`), enum order for `pred_kind`, `>=64` last. **`--toolset` in CSV:** rows `toolset,<tool>,<blocks>,<area_pct>` after the histograms (four columns kept; `frames` is JSON-only).

*WI note:* delivered by WI-2.524 (part a) and WI-2.524b (#1238, #1288, #1300).

### 12.2.21 `ovt hrd`

**Purpose.** Hypothetical reference decoder CPB trace (H.264 Annex C / H.265 Annex C) from the parsed headers and unit sizes (FR-DEC-013; model and equations in chapter 7 §7.4.8, built by WI-4.112). AV1 is not modelled: exit 4 with `DEC-HRD-0001`. Phase 4.

| Flag | Type | Default | Description |
|---|---|---|---|
| `--sched-sel-idx <n>` | int | 0 | HRD schedule / operating point. |
| `--type <t>` | enum `nal\|vcl` | `nal` | `nal` = type II conformance with the NAL HRD parameters; `vcl` = type I with the VCL HRD parameters (chapter 7 §7.4.8 item 7). |
| `--initial-removal-delay <n>` | int (90 kHz ticks) | from buffering period SEI | Overrides `initial_cpb_removal_delay` of every buffering period (chapter 7 §7.4.8 item 8). |

**Output.** `result` = `HrdTrace` (chapter 06 §6.3: `bit_rate_bps`, `cpb_size_bits`, `sched_sel_idx`, `nal_hrd`, `cbr`, `low_delay_hrd`, `conformance_type`, `underflow_count`, `overflow_count`, `frame:[HrdPoint{decode_index, init_arrival_time_90k, final_arrival_time_90k, removal_time_90k, cpb_fullness_bits, overflow, underflow}]`, `diagnostics`); `csv`: `decode_index,init_arrival_time_90k,final_arrival_time_90k,removal_time_90k,cpb_fullness_bits,overflow,underflow`. Exit 4 when the stream carries no HRD parameters (`SYN-HRD-0001`) or is AV1 (`DEC-HRD-0001`); 5 on corrupt timing SEI (`DEC-HRD-0002`) or when any overflow/underflow is reported (the trace is still written).

*WI note:* the subcommand is delivered as part of WI-4.543 (phase-4 CLI commands); the model implementation and the `HrdTrace` builder are chapter 7 WI-4.112 (`core/src/index/hrd.cpp`, C API `ovt_index_hrd_trace`).

### 12.2.22 `ovt scenes`

**Purpose.** Shot-boundary detection producing `SceneSegment`s (chapter 06 §6.5) for per-scene pooling and the GUI timeline (chapter 4 FR-VQ-0xx; chapter 09 §9.8.3).

| Flag | Type | Default | Description |
|---|---|---|---|
| `--method <m>` | enum `ffmpeg-scdet\|hist-diff` | `hist-diff` | Detector (`ffmpeg-scdet` needs the ffmpeg plugin). |
| `--threshold <t>` | float | method default (`hist-diff` 0.4, `scdet` 10) | Cut threshold. |
| `--min-length <n>` | int | 12 | Minimum segment length in frames. |

**Output.** `result` = `[SceneSegment]` records; `csv`: `index,first_display_index,last_display_index,boundary_score,method`. Exit codes as §12.1.3.

*WI note:* delivered by WI-3.530e (accepted `spec-question` #2130; WI-3.530 never listed this subcommand).

### 12.2.23 `ovt models`

**Purpose.** Manage downloadable metric model files (UVQ ONNX models, VMAF model variants not bundled; chapter 09 §9.6.5 manifest). Sub-verbs: `ovt models list`, `ovt models fetch <id>` (e.g. `uvq`, `vmaf_4k`), `ovt models verify <id>`, `ovt models path <id>`, `ovt models remove <id>`.

| Flag | Type | Default | Description |
|---|---|---|---|
| `--models-dir <dir>` | path | `$OVT_MODELS_DIR` else `<cache-dir>/models` | Where models live (chapter 09 §9.6.5 directory rules). |
| `--offline` | flag | off | Never download; exit 3 if missing. |
| `--force` | flag | off | Re-download even if present and verified. |

**Output.** `result` = `[{id, version, path, sha256, size_bytes, present:bool, verified:bool, license, url}]`; `csv` with the same columns. Exit 3 on download or checksum failure (`VQ-MODEL-0001`, chapter 09 §9.11.4 registry), 0 otherwise.

*WI note:* delivered by WI-3.530e over the model manager of the UVQ host WI-3.315 (chapter 09 §9.6.5; accepted `spec-question` #2130).

---

## 12.3 The C API (`core/include/ovt/*.h`)

### 12.3.1 Header set and conventions

| Header | Contents | Umbrella |
|---|---|---|
| `ovt/ovt.h` | includes every header below; nothing else | — |
| `ovt/version.h` | `OVT_API_VERSION*`, `ovt_version*` | |
| `ovt/status.h` | `ovt_status`, `ovt_status_string`, `ovt_Buffer`, `ovt_buffer_free` | |
| `ovt/log.h` | `ovt_log_fn`, `ovt_set_logger`, `ovt_set_log_level`, `ovt_log_write` (WI-1.513) | |
| `ovt/jobs.h` | `ovt_Job` | |
| `ovt/io.h` | `ovt_File` | |
| `ovt/container.h` | `ovt_Container` | |
| `ovt/syntax.h` | `ovt_syntax_*` stateless parsing / trace; `ovt_fb_to_json`, `ovt_json_to_fb` (§12.3.8; the two JSON functions landed first, #674); `ovt_fb_structural_diff` (WI-1.507b, #1189) | |
| `ovt/index.h` | `ovt_Stream` | |
| `ovt/validate.h` | `ovt_validate_frame_analysis`, `ovt_validate_stream_index` (chapter 06 §6.9 rules) | |
| `ovt/hrd.h` | `ovt_HrdOptions`, `ovt_index_hrd_trace` (chapter 07 §7.4.8) | |
| `ovt/decode.h` | `ovt_Decoder`, `ovt_Picture` (reference counted: `ovt_picture_ref`/`ovt_picture_release`), `ovt_PlaneView`, `ovt_picture_export_plane`; `ovt_DecoderOptions`, `OVT_FILM_GRAIN_*`, `ovt_decoder_open_ex` (WI-1.507d, #1207) | |
| `ovt/analysis.h` | `ovt_Analysis`, `ovt_Verify`, `ovt_VerifyOptions`, `OVT_VERIFY_*` (#1289) | |
| `ovt/color.h` | `ovt_ColorDescription` (§0.5.6), `ovt_hdr_measure`, `ovt_HdrKind`, `ovt_color_hdr_kind` (WI-1.240d) | created by WI-0.087 (chapter 06) with the struct only; the functions are added by their WIs |
| `ovt/metrics.h` | `ovt_MetricsJob` (chapter 09 §9.10 job API), `ovt_metrics_push`/`ovt_metrics_finish`, `ovt_bdrate` | |
| `ovt/cache.h` | process-wide cache control; `ovt_Cache`/`ovt_CacheEntry` object API (chapter 06 §6.7) | |
| `ovt/plugins.h` | plugin search path, dynamic loading, static registration, listing | |
| `ovt/abi/analysis_decoder_v1.h`, `ovt/abi/metric_v1.h` | plugin ABIs (§0.6.2, §0.6.3) — BSD-2-Clause | included by `ovt.h` |

Conventions (normative, in addition to §0.4 naming):

1. All headers `core/include/ovt/*.h` (and `ovt/abi/*.h`) are C11 (`extern "C"` guarded), include only `<stdint.h>`, `<stddef.h>` and each other; no C++ types, no FlatBuffers headers. The **C++ helper headers** of the tree (`ovt::Result<T>`, `ovt::jobs::{Pool,Cancel,JobHandle}`, `ovt::Cancelled`, the C++ logging front-end; chapter 07 §7.1.6, chapter 05) live in `core/include/ovt/cxx/*.hpp` (`ovt/cxx/result.hpp`, `ovt/cxx/jobs.hpp`, `ovt/cxx/log.hpp`; D22). They are **not** part of the C API: `ovt/ovt.h` never includes them, they are excluded from the install of chapter 13 §13.2.6, and the C11 compile test of WI-1.511 covers `ovt/*.h` only.
2. Every function returns `ovt_status` except pure getters that cannot fail (documented individually) and `*_free/*_close` which return `void`. Output parameters are last and named `out*`.
3. **Ownership (D4).** (a) Every `ovt_Buffer` or pointer returned through an **out-parameter** (`ovt_Buffer* out`, `ovt_Picture** out`, `ovt_X** out`) is **owned by the caller** and released with exactly one function: `ovt_buffer_free(&buf)` for buffers (no-op on a zeroed buffer), or the type-specific `ovt_<type>_release`/`*_close` for handles (`ovt_picture_release`, `ovt_container_close`, …). The library never requires `free()` and the caller never calls `free()` on API memory. (b) The few functions that return `ovt_Buffer` or `const char*` **by value** (`ovt_container_tree`, `ovt_last_error`, `ovt_version_string`, `ovt_file_display_name`, `ovt_decoder_id`, …) hand out memory **owned by the library or handle**; it stays valid until the next non-const call on that handle (for `ovt_last_error`: until the next API call on the calling thread) or until the handle is closed, and MUST NOT be freed. Chapter 04 FR-API-002 and chapter 0 §0.6.1 state the same rule: a FlatBuffer is handle-owned only when returned by value.
4. **Threading.** Handles (`ovt_File`, `ovt_Container`, `ovt_Stream`, `ovt_Analysis`, `ovt_Decoder`, `ovt_MetricsJob`) are **not thread-safe**: concurrent calls on the same handle are undefined behaviour, with one documented exception — the container **byte service** (`ovt_container_bytes`, `ovt_container_box_at`, `ovt_container_segment_for_offset`, `ovt_container_size`, `ovt_container_stats_json`, chapter 08 §8.8) MAY be called concurrently with each other and with reads on `ovt_Stream`s of the same container (they only read the immutable top-level tree and the file). Different handles may be used from different threads concurrently, including two `ovt_Stream` handles on the same `ovt_Container` (the container serialises its own file reads). Debug builds detect a violation with an assertion naming the object (`ovt_Analysis used from two threads`, chapter 04 FR-API-005). `ovt_Job` functions are thread-safe. The logger callback MAY be invoked from any thread and MUST be reentrant with respect to the API (it must not call back into OVT). `ovt_set_logger` MUST be called before any other API call from any thread.
5. Strings are UTF-8, NUL-terminated, owned by the callee unless an `out` parameter says otherwise; strings returned by value are valid for the life of the handle.
6. No function blocks on a GUI event loop; long operations take an `ovt_Job*` (nullable) and check cancellation ≥ every 50 ms (§0.7 rule 2).
7. **Public-layout structs begin with `uint32_t struct_size` (D4 d).** Every struct with public layout that is passed by pointer across the ABI (`ovt_PlaneView`, `ovt_Picture`, `ovt_ColorDescription`, `ovt_HdrMeasurement`, `ovt_JobProgress`, `ovt_HrdOptions`, `ovt_DecoderOptions` (WI-1.507d, #1207), `ovt_VerifyOptions` (#1289, #1631), `ovt_BdResult`, `ovt_MapView`, `ovt_PlanePair`, and the plugin ABI structs `ovt_AnalysisCaps`, `ovt_AnalysisDecoderApi`, `ovt_MetricApi`) has `uint32_t struct_size` as its first member (the one exception is `ovt_MapBlobHeader`, a 32-byte file header versioned by its `magic` and never grown, chapter 09 §9.4.7, #2032); the caller sets it to `sizeof(struct)` on input structs and the library sets it on output structs. New fields are only appended; a reader compares `struct_size` before touching an appended field, so a minor version may extend a struct without renaming it. A struct's minimum accepted `struct_size` is its **first published size**, never the current `sizeof`: a reader rejects `struct_size` below the v1 size with `OVT_E_INVALID_ARG`, reads an appended member only when `struct_size` covers it (`offsetof(member) + sizeof(member)`) and otherwise takes the member's default (first applied to `ovt_VerifyOptions.md5_path`, #1631, Fable reviewer; the same pattern applies to `ovt_DecoderOptions` when it first grows, so this is not re-decided per struct). The two value-type pairs `ovt_Buffer {data,size}` and `ovt_FrameId {decode_index, display_index}` are exempt (they are never extended; `sizeof(ovt_Buffer) == 16` is asserted in `test_c_api_abi.cpp`). Chapter 0 §0.5.6 (`ovt_ColorDescription`) and §0.6.2/§0.6.3 (plugin ABI structs) follow the same rule. A struct embedded **by value** in another ABI struct (`ovt_ColorDescription` and `ovt_PlaneView` inside `ovt_Picture`, `ovt_ColorDescription` inside `ovt_MetricPlanes`) is frozen: it cannot grow, and an extension goes as a new trailing member of the outer struct.
8. **No exceptions cross the C ABI (D4 c).** Every exported function is implemented as `noexcept` in `core/src/api/*.cpp` (every `OVT_API` declaration ends with `OVT_NOEXCEPT`, §12.3.3, so the compiler enforces matching exception specifications; WI-1.511b, #882); the implementation catches `ovt::ParseError`, `std::bad_alloc` and every other exception at the boundary and converts it into `OVT_E_CORRUPT`, `OVT_E_NOMEM` or `OVT_E_INTERNAL` with the thread-local last-error `Diagnostic` set (§12.3.3). An `ovt::ParseError` keeps its own code (`BR-*`/`SYN-*`, chapter 07 §7.2.4) and its bit offset as the Diagnostic's `span`; every other converted exception carries an `API-*` code of the §12.3.3 registry (#881). Callbacks supplied by the caller (`ovt_log_fn`, `ovt_progress_fn`, `ovt_analysis_frame_fn`, `ovt_MetricsEventFn`) MUST NOT throw into the library; the C++ side invokes them inside a `noexcept` wrapper that terminates on a throw.
9. **Documentation.** Every function carries a Doxygen comment that states the ownership of every pointer parameter and return value in the words of rule 3 (chapter 04 FR-API-001; `doxygen -q` with `WARN_AS_ERROR = YES` is a CI gate, WI-1.511).

### 12.3.2 `ovt/version.h`

```c
#define OVT_API_VERSION_MAJOR 1
#define OVT_API_VERSION_MINOR 0
#define OVT_API_VERSION_PATCH 0
#define OVT_API_VERSION ((OVT_API_VERSION_MAJOR << 16) | (OVT_API_VERSION_MINOR << 8) | OVT_API_VERSION_PATCH)
/* Runtime values of the loaded library (may be newer than the headers compiled against). These are the
 * PRODUCT version from the repository's VERSION file (0.1.0 at WI-0.000; FR-GEN-010), not OVT_API_VERSION. */
void        ovt_version(int* out_major, int* out_minor, int* out_patch);       /* never fails */
const char* ovt_version_string(void);                                           /* product version, e.g. "0.1.0" */
const char* ovt_build_info_json(void);  /* a JSON object with at least these keys: {"commit":"<sha>","profile":"<debug|release|...>","platform":"<os>-<arch>","features":[...],"third_party":[{"name":"<dep>","version":"<v>"},...]}; third_party lists the libraries this build carries (a system library's version ends in " (system)"; a library the build lacks is absent); keys are only added, never removed or retyped, readers ignore keys they do not know (WI-1.515, #1369, Fable reviewer on PR #1370) */
/* Returns OVT_OK if the running library is ABI-compatible with the given header version (same major, minor >= requested). */
ovt_status  ovt_check_version(uint32_t header_api_version);
```

**ABI stability policy.** The C API follows semantic versioning on `OVT_API_VERSION` independently of the product version printed by `ovt --version`. The two differ until the product reaches 1.0: the product version is `0.1.0` (the `VERSION` file, chapter 13 WI-0.000) while `OVT_API_VERSION_*` is `1.0.0` as defined above. `ovt_version()` / `ovt_version_string()` return the **product** version; `ovt_check_version(OVT_API_VERSION)` compares only the API version; the SONAME follows the API major (`libovt_core.so.1`); and `ovt --version` prints `ovt 0.1.0+<sha> (core 0.1.0, api 1.0.0)` per §12.2 (issue #4). *Patch*: no header change. *Minor*: new functions, new enum values at the end, new structs; existing symbols and struct layouts unchanged; new FlatBuffers fields only appended (FlatBuffers forward/backward compatibility). *Major*: anything else. The shared library SONAME is `libovt_core.so.<major>` / `libovt_core.<major>.dylib`; all symbols are exported via a version script `core/ovt_core.map` (Linux) / exported-symbols list (macOS) and `OVT_API` visibility macro; nothing not in these headers is exported. Plugin ABIs (`abi/*.h`) are versioned separately by `OVT_ANALYSIS_ABI_VERSION` / `OVT_METRIC_ABI_VERSION` and are never modified: a change produces `analysis_decoder_v2.h` with a new entry point `ovt_analysis_decoder_v2()`; the host keeps loading v1 plugins for at least two product major versions. Deprecations are marked with `OVT_DEPRECATED("use ovt_x")` and kept for one major version.

### 12.3.3 `ovt/status.h`

```c
#ifdef __cplusplus
#define OVT_NOEXCEPT noexcept                          /* every OVT_API declaration ends with it (rule 8); empty in C, so C11 callers see no exception specification (#882, WI-1.511b) */
#else
#define OVT_NOEXCEPT
#endif
typedef enum ovt_status { OVT_OK = 0, OVT_E_INVALID_ARG, OVT_E_IO, OVT_E_UNSUPPORTED, OVT_E_CORRUPT,
                          OVT_E_NOMEM, OVT_E_CANCELLED, OVT_E_PLUGIN, OVT_E_INTERNAL } ovt_status;
const char* ovt_status_string(ovt_status);             /* "OVT_E_CORRUPT" */
typedef struct ovt_Buffer { const uint8_t* data; size_t size; } ovt_Buffer;
void ovt_buffer_free(ovt_Buffer* buf);                 /* only for caller-owned buffers (rule 12.3.1.3b); zeroes *buf */
/* Last error detail for the calling thread: a Diagnostic FlatBuffer (JSON via ovt_last_error_json), cleared on entry by every API call except the trivial ones that return no ovt_status (rule 8, WI-1.511b step 2, #989). */
ovt_Buffer  ovt_last_error(void);                      /* by-value return: owned by the library (rule 3b), valid until the next API call on this thread */
const char* ovt_last_error_json(void);
```

**Diagnostic registry (API-*, owned here; backbone D2).** The codes the thread-local last error carries when an exception is converted at the C boundary (§12.3.1 rule 8; `core/src/api/last_error.cpp`, WI-1.511). An `ovt::ParseError` keeps its parser code and is not listed here.

| Code | Severity | Message template | When raised | Spec reference |
|---|---|---|---|---|
| `API-0001` | Error | `{what}` (the exception text, or `unknown exception at the C API boundary`) | any exception other than the ones below reaches an entry point; the call returns `OVT_E_INTERNAL` | §12.3.1 rule 8 |
| `API-0002` | Error | `out of memory` | `std::bad_alloc` at the boundary; the call returns `OVT_E_NOMEM` | §12.3.1 rule 8 |
| `API-0003` | Error | `corrupt input: {what}` | a corrupt-input failure that carries no parser code: `ovt_json_to_fb` / `ovt_fb_to_json` when the chapter 06 §6.8.1 helpers reject the text or buffer (`std::invalid_argument`); the call returns `OVT_E_CORRUPT` | §12.3.1 rule 8 |
| `API-0004` | Error | `{what}` | a library error type that carries its own `ovt_status` (`ovt::io::IoError`, `ovt::cache::CacheError`, `ovt::index::UnsupportedCodec`); the call returns that status | §12.3.1 rule 8 |

### 12.3.4 `ovt/log.h`

```c
#define OVT_LOG_TRACE 0
#define OVT_LOG_DEBUG 1
#define OVT_LOG_INFO  2
#define OVT_LOG_WARN  3
#define OVT_LOG_ERROR 4
#define OVT_LOG_FATAL 5
#define OVT_LOG_OFF   6                                   /* threshold only */
typedef void (*ovt_log_fn)(int level /*0 trace,1 debug,2 info,3 warn,4 error,5 fatal*/, const char* module, const char* msg /* starts with "[CODE] " when the line carries a diagnostic code */, void* user);
void ovt_set_logger(ovt_log_fn, void* user);           /* §0.6.1 signature; NULL restores the default (silent) logger, chapter 04 FR-API-006 */
void ovt_set_log_level(int level);                      /* clamped to 0..6; default OVT_LOG_WARN; messages below are not formatted at all (cheap) */
void ovt_log_write(int level, const char* module, const char* code /*nullable*/, const char* msg);   /* additive (issue #209 item 4, ruling 2026-11-13; WI-1.513, #1362): emits through the installed logger exactly as the core's own lines (§7.1.6 format); for separate shared libraries (libovt-render, WI-1.400b) and plugins that cannot call the hidden C++ ovt::log; level clamped to 0..6; dropped unformatted below ovt_set_log_level; module and msg required (NULL → ignored, no crash); thread-safe; silent with no logger installed (FR-API-006) */
```

### 12.3.5 `ovt/jobs.h`

```c
typedef struct ovt_Job ovt_Job;
typedef struct ovt_JobProgress { uint32_t struct_size; double fraction /*0..1 or -1 unknown*/; uint64_t done; uint64_t total; const char* stage; } ovt_JobProgress;
typedef void (*ovt_progress_fn)(const ovt_JobProgress* p, void* user);   /* called from a worker thread, at most every 100 ms */

ovt_status ovt_job_create(ovt_Job** out);
void       ovt_job_set_progress_callback(ovt_Job*, ovt_progress_fn fn, void* user);   /* chapter 04 FR-API-004 */
void       ovt_job_cancel(ovt_Job*);                    /* thread-safe; idempotent; the running call returns OVT_E_CANCELLED within 50 ms of work */
int        ovt_job_is_cancelled(const ovt_Job*);        /* thread-safe */
void       ovt_job_progress(const ovt_Job*, ovt_JobProgress* out);   /* thread-safe snapshot; out->stage valid until job freed */
void       ovt_job_reset(ovt_Job*);                     /* clears cancelled flag and progress; only when no call is using the job */
void       ovt_job_free(ovt_Job*);                      /* must not be running */
/* Global worker pool used by all handles in this process. 0 = hardware concurrency capped at 16. Call before creating handles. */
ovt_status ovt_set_thread_count(int threads);
int        ovt_thread_count(void);
```

A job is passed to one blocking call at a time; passing the same job to two concurrent calls is undefined. Cancellation is cooperative: a call that returns `OVT_E_CANCELLED` leaves its handle in a valid state (the stream can be re-used; partial results are discarded except where documented, e.g. `ovt_stream_build_index` keeps the partial index in the cache marked incomplete).

### 12.3.6 `ovt/io.h`

```c
typedef struct ovt_File ovt_File;
ovt_status ovt_file_open(const char* path, ovt_File** out);                   /* UTF-8 path; read-only; pread()-based with a 64 KiB-page read cache (chapter 08 §8.1 rule 5: no mmap, so bytes_read statistics stay exact); returns IoError::code (chapter 07 §7.1.3), not a flat OVT_E_IO */
/* take_ownership=1: the ovt_File owns fd and closes it, on failure too (except EBADF) — Android: pass the result of ParcelFileDescriptor.detachFd(), never getFd(); take_ownership=0: the library dup()s fd (F_DUPFD_CLOEXEC) and adopts the copy. display_name (nullable) is what ovt_file_display_name returns, else "fd:<n>" with the caller's fd number. FIFOs and sockets are rejected (OVT_E_INVALID_ARG). Mirrors chapter 07 §7.1.2 open_fd() (issue #110). */
ovt_status ovt_file_open_fd(int fd, uint64_t size /*0 or UINT64_MAX = unknown, fstat()*/, int take_ownership, const char* display_name, ovt_File** out);
ovt_status ovt_file_open_memory(const uint8_t* data, size_t size, int copy, ovt_File** out);   /* WI-1.513 (#1362): copy=1 copies, copy=0 borrows (caller keeps data alive until ovt_file_close); size 0 is a valid empty file */
uint64_t   ovt_file_size(const ovt_File*);
ovt_status ovt_file_read(ovt_File*, uint64_t offset, uint8_t* dst, size_t len, size_t* out_read);
const char* ovt_file_display_name(const ovt_File*);     /* path, "fd:<n>" or "memory:<size>" */
void       ovt_file_close(ovt_File*);                   /* only after all containers on it are closed */
```

Reserved, not declared (#1362): an opt-in mmap opener `ovt_file_open_mapped(path, out)` for bulk readers (metrics, Python) that disables `bytes_read` accounting and is never used by the container module (chapter 08 §8.1 rule 5). It is reserved for a phase-3 metrics item, which opens a `spec-question` with the signature before declaring it; until then no header, map or lint entry exists for it.

### 12.3.7 `ovt/container.h`

```c
typedef struct ovt_Container ovt_Container;
ovt_status ovt_container_open(ovt_File*, ovt_Container** out);                 /* sniffs format; builds top-level tree lazily */
ovt_status ovt_container_open_format(ovt_File*, const char* format /*"isobmff","ivf","annexb","obu","y4m","raw"; phase 4: "ts","mkv"*/,
                                     const char* raw_format /*nullable; "1920x1080:yuv420p10le:30000/1001" (§12.1.5 grammar); for "raw" NULL runs the sidecar/heuristics resolution of chapter 08 §8.6.6 (OVT_E_INVALID_ARG + CNT-RAW-0002 when not exactly one candidate)*/,
                                     const char* codec_hint /*nullable "h264","h265","av1"*/, ovt_Container** out);
ovt_status ovt_container_open_manifest(const char* url_or_path, const char* variant_selector /*nullable: NULL/empty = first video Representation; else a DASH Representation id or a zero-based index (chapter 08 §8.6.7, #629)*/, ovt_Container** out);   /* phase 4, DASH MPD / HLS playlist (chapter 08 §8.6.9, WI-4.210) */
const char* ovt_container_format(const ovt_Container*);
ovt_Buffer ovt_container_tree(ovt_Container*);                                  /* ContainerTree; by-value → handle-owned (rule 3b); boxes not yet expanded have fields == [] and children == [] and carry Diagnostic CNT-0007 (lazy, chapter 08 §8.5) */
ovt_status ovt_container_expand(ovt_Container*, uint64_t box_offset);           /* decodes fields/children of that box; tree buffer invalidated */
ovt_status ovt_container_expand_all(ovt_Container*, ovt_Job* job);              /* everything except mdat payloads */
int        ovt_container_track_count(const ovt_Container*);
ovt_status ovt_container_track_info(ovt_Container*, int track_index, ovt_Buffer* out /* TrackInfo */);
ovt_status ovt_container_sample_table(ovt_Container*, int track_index, uint32_t first, uint32_t count /*0 = all*/, ovt_Buffer* out /* SampleTable */);   /* track_index out of range: OVT_E_INVALID_ARG; the format has no sample table: OVT_E_UNSUPPORTED (its only meaning here); first > TrackInfo.sample_count: OVT_E_INVALID_ARG with ovt_last_error "first <first> is past the track's <sample_count> samples"; first == sample_count: OVT_OK with an empty SampleTable; count past the end (and count == 0) is clamped to the end, OVT_OK; checked once in the entry point, after the reader has answered, so that OVT_E_UNSUPPORTED comes first for a format without the view (#1671, PR #1683) */
ovt_status ovt_container_fragments(ovt_Container*, int track_index, ovt_Job* job, ovt_Buffer* out /* FragmentTimeline */);
ovt_status ovt_container_encryption(ovt_Container*, int track_index, uint64_t first, uint64_t count /*0 = all*/, ovt_Buffer* out /* EncryptionInfo */);   /* same words as ovt_container_sample_table: track_index out of range: OVT_E_INVALID_ARG; the format has no encryption view: OVT_E_UNSUPPORTED (its only meaning here); first > TrackInfo.sample_count: OVT_E_INVALID_ARG with ovt_last_error "first <first> is past the track's <sample_count> samples"; first == sample_count: OVT_OK with an empty EncryptionInfo; count past the end (and count == 0) is clamped to the end, OVT_OK; checked once in the entry point, after the reader has answered, so that OVT_E_UNSUPPORTED comes first for a format without the view (#1671, PR #1683) */
ovt_status ovt_container_hdr_metadata(ovt_Container*, int track_index, ovt_Job* job, ovt_Buffer* out /* HdrMetadata */, ovt_ColorDescription* out_color /*nullable*/);
/* EditList of one track (chapter 08 §8.4.2): the resolved presentation timeline with per-segment sample ranges.
   OVT_OK for a track without `elst`: `segments` holds the one implicit `normal` segment of chapter 08 §8.4.2 step 1
   (`media_time` 0, `media_rate` 1, `implied_start_offset` 0) (#1304 comment 7983315422). Needs the sample table, so it
   takes a job like ovt_container_fragments(). OVT_E_INVALID_ARG for NULL or a bad track; OVT_E_UNSUPPORTED for a format
   without edit lists; OVT_E_CANCELLED, OVT_E_NOMEM, OVT_E_IO as the siblings. (WI-4.216b, #1304) */
ovt_status ovt_container_edit_list(ovt_Container* container, int track_index, ovt_Job* job, ovt_Buffer* out /* EditList */);
/* TsTiming (chapter 06 §6.4; MPEG-TS only): PCR points of pcr_pid, one TsPtsPoint per PES, bitrate_per_pid.
   OVT_E_UNSUPPORTED for every other format; job nullable. (WI-4.216b, #1304) */
ovt_status ovt_container_ts_timing(ovt_Container* container, ovt_Job* job, ovt_Buffer* out /* TsTiming */);
ovt_status ovt_container_items(ovt_Container*, ovt_Buffer* out /* a ContainerRoot (identifier OVTC) carrying only items:[ItemInfo]; empty for an ISOBMFF file without HEIF items, OVT_E_UNSUPPORTED for other formats (#930) */);           /* phase 4, HEIF/AVIF (WI-4.213) */
ovt_status ovt_container_item_bytes(ovt_Container*, uint32_t item_id, ovt_Buffer* out /* the item's bytes; OVT_E_INVALID_ARG for a NULL arg or an item_id not in iinf; OVT_E_UNSUPPORTED for construction_method 2, an extent whose data_reference_index is not the self-contained url entry, or more than 1 GiB in total; OVT_E_CORRUPT (last-error Diagnostic CNT-8003 with the item id) for an extent outside the file or idat; OVT_E_IO for a read error inside a valid extent; a zero-length item is OVT_OK with an empty buffer (#930) */);   /* phase 4 (WI-4.213) */
ovt_status ovt_container_validate(ovt_Container*, ovt_Buffer* out /* [Diagnostic] as DiagnosticList; = ovt_container_validate_ex(c, OVT_VALIDATION_STANDARD, NULL, out) */);
typedef enum ovt_ValidationLevel {
  OVT_VALIDATION_QUICK = 0,    /* §8.5 groups 0 and 1 only (CNT-0xxx, CNT-1xxx) */
  OVT_VALIDATION_STANDARD = 1, /* every rule that needs no sample reads; what ovt_container_validate returns */
  OVT_VALIDATION_DEEP = 2      /* Standard plus the §8.5 Deep rows (sample and sidx target reads) */
} ovt_ValidationLevel;   /* WI-1.224h, #1719 */
ovt_status ovt_container_validate_ex(ovt_Container*, ovt_ValidationLevel level, ovt_Job* job /* nullable */, ovt_Buffer* out /* DiagnosticList; see the contract below (WI-1.224h, #1719) */);
ovt_status ovt_container_demux_check(ovt_Container*, ovt_Buffer* out /* DiagnosticList: the CNT-0901..0904 findings of the track ↔ stream matching, chapter 08 §8.1.4; opens the libavformat Demuxer over the container's file (chapter 08 §8.7) and runs match_tracks; `ovt probe --demux-check` (WI-1.232b) */);
ovt_status ovt_container_list_diagnostics(ovt_Buffer* out /* DiagnosticRegistry: the CNT-* table of chapter 08 §8.5 */);   /* no handle; `ovt probe --list-diagnostics` */
/* Byte service (chapter 08 §8.8): the only functions that may be called concurrently on one handle (rule 4). */
ovt_status ovt_container_bytes(ovt_Container*, uint64_t offset, uint32_t len /*≤ 1 MiB*/, ovt_Buffer* out);
ovt_status ovt_container_box_at(ovt_Container*, uint64_t offset, uint64_t* out_box_offset, int* out_depth);   /* innermost box containing offset */
ovt_status ovt_container_segment_for_offset(ovt_Container*, uint64_t offset, ovt_Buffer* out_json);          /* virtual file (chapter 08 §8.6.7, #629): {"kind":"segment","segment_index":n,"is_init":b,"url":s,"logical_offset":n,"length":n,"offset_in_segment":n,"byte_range":{...},"period_id":s,"discontinuity_sequence":n}; other containers OVT_E_UNSUPPORTED */
uint64_t   ovt_container_size(const ovt_Container*);                                                         /* file size in bytes */
ovt_status ovt_container_stats_json(ovt_Container*, ovt_Buffer* out_json);                                   /* {"bytes_read":n,"boxes_parsed":n,"expanded":n,...} */
void       ovt_container_close(ovt_Container*);                                 /* only after all streams on it are closed */
```
**`ovt_container_validate` contract (#1485, WI-1.224g).** Runs the chapter 08 validation rules of the container's format at the `Standard` level (§8.5) and returns every finding as a `DiagnosticList` (`OVTD`), the open-time diagnostics of the format's reader included, in file order (offset, then code), deterministic (§0.7.5). `OVT_OK` with a possibly empty list for a format that has §8.5 rows; `OVT_E_UNSUPPORTED` only for a format with none (today `annexb`, `ivf`, `y4m`, `raw`; Matroska, HLS and DASH until WI-4.202e, WI-4.209 and WI-4.208 add their case); `OVT_E_INVALID_ARG` for a NULL argument; `OVT_E_NOMEM`/`OVT_E_IO` as usual. A format joins the first list by a switch case in `core/src/container/validate_list.cpp` (PR #1722) when its rows exist, with no spec change per format. ISOBMFF (incl. HEIF: `validate(top_level, Standard)` over the fully expanded tree plus the node diagnostics flattened), OBU (the §8.6.4 walk with a `FindingSink`) and MPEG-TS (pass-through of the reader's open-time list) go live together in WI-1.224g. The list holds at most 10 000 findings and ends in `CNT-0112` when truncated (§8.5). The function takes no level; it is `ovt_container_validate_ex(c, OVT_VALIDATION_STANDARD, NULL, out)` (ABI and source compatible), and the header comment states this list of statuses.

**`ovt_container_validate_ex` contract (accepted `spec-question` #1719, Fable reviewer; WI-1.224h).** The levelled, cancellable variant. `level`: `OVT_VALIDATION_QUICK` runs §8.5 groups 0 and 1 only (a cheaper run by the reader, `Reader::run_rules(level)`, not a filter of the Standard list); `OVT_VALIDATION_STANDARD` every rule that needs no sample reads, byte-identical to `ovt_container_validate`'s list (test); `OVT_VALIDATION_DEEP` Standard plus the §8.5 Deep rows (sample and `sidx` target reads). For formats without level-specific rows (OBU, MPEG-TS) every level returns the Standard list; that is not an error. `job` may be NULL; cancellation is observed between boxes (ISOBMFF) and between OBUs and returns `OVT_E_CANCELLED` with `*out` left `{NULL, 0}`; progress: ISOBMFF reports expanded boxes over the box count, then rule passes, OBU reports walked bytes over the file size. The 10 000-finding cap and the `CNT-0112` marker apply at every level (§8.5). The rule findings are returned in the list and are not added to the handle's `ContainerTree`; the tree keeps only the reader's open-time diagnostics (WI-1.224h, PR #1734 runs the rules on a copy of the tree, so a list never depends on an earlier call's level). A `level` outside 0..2 is `OVT_E_INVALID_ARG`; a format without rules is `OVT_E_UNSUPPORTED` as today. `ovt probe --validate-level` maps directly onto `level` (§12.2.2) and Studio passes its Validate job (chapter 11 WI-1.460f); the Python `Container.validate(level="standard")` binds it (§12.4). One new public enum and function in `ovt/container.h` (minor ABI addition; `ovt_core.map`/`.exports` gain one symbol): Fable implementer and Fable review for WI-1.224h's PR, check-in item.


Every out-buffer above is caller-owned (rule 3a); `ovt_container_tree` is the single by-value return (rule 3b). Signatures are identical to chapter 08 §8.8 and its work items; chapter 08 states the semantics, this list is the exported symbol set (`core/ovt_core.map`, WI-1.511).

### 12.3.8 `ovt/syntax.h` and `ovt/index.h`

```c
/* Stateless parsing of one unit (for tools and tests; the stream API below does this for you). `context` holds the units the
   target depends on, replayed in order before it with the same engine as ovt_stream_unit_syntax(): H.264/H.265 an Annex B byte
   stream (start codes; the active VPS/SPS/PPS, optionally earlier units of the picture), AV1 Section 5 OBUs with obu_size (the
   sequence header, optionally every OBU since the nearest coded key frame). Its framing is fixed by the codec; has_prefix describes
   `unit` only. A later set with the same id replaces an earlier one. NULL context for a slice / frame header: OVT_E_INVALID_ARG; a
   named parameter set the context lacks: OVT_E_CORRUPT (SYN code in ovt_last_error). context_len and len at most 64 MiB, at most
   4 096 context units. WI-1.513, #1362, #1615. */
ovt_status ovt_syntax_parse_unit(uint8_t codec /*ovt.fb.Codec*/, const uint8_t* unit, size_t len, int has_prefix /*start code or OBU size field present*/,
                                 const uint8_t* context /*nullable: Annex B (H.26x) or Section 5 OBUs (AV1), see above*/, size_t context_len,
                                 ovt_Buffer* out /* SyntaxNode */);
ovt_status ovt_syntax_trace(const uint8_t* syntax_node_fb, size_t len, ovt_Buffer* out_text);   /* §12.2.3.1 text */
/* There is no ovt_syntax_to_json: use ovt_fb_to_json with root_type "SyntaxNode" (WI-0.088; removed #1362). */
ovt_status ovt_fb_to_json(const uint8_t* fb, size_t len, const char* root_type, int pretty, ovt_Buffer* out_text);        /* generic: any root table */
ovt_status ovt_json_to_fb(const char* json, const char* root_type, ovt_Buffer* out_fb);
ovt_status ovt_fb_structural_diff(const uint8_t* a, size_t a_len, const uint8_t* b, size_t b_len, const char* root_type, ovt_Buffer* out_json);
/* ovt_fb_structural_diff (WI-1.507b, #1189): canonicalises a and b (chapter 06 WI-0.085) and diffs them structurally. out_json is one compact
   JSON document {"root_type":"…","differences":[{"path":"…","a":"…","b":"…"}]}, differences empty when the canonical forms are identical;
   path uses the §12.2.6 FlatBuffers-style paths (grid.qp[5]); a and b are exactly the value renderings of ovt::model::structural_diff()
   (WI-0.085: enum names, quoted strings, true/false, <absent>/<present>, .length lines), so path + ": " + a + " != " + b is the WI-0.085
   line byte for byte and a string value carries its quotes inside the JSON string (#1199, amending #1189); deterministic for the same
   inputs (§0.7.5). Errors as the two JSON functions: OVT_E_INVALID_ARG for a null pointer, an unknown root_type or a buffer whose
   file_identifier (when the root type has one) disagrees with root_type; OVT_E_CORRUPT with API-0003 when either buffer fails the FlatBuffers
   verifier. Takes verified binary buffers only (JSON conversion and zstd stay in the caller). Exported through core/ovt_core.map like the
   post-#674 additions (additive, no major bump); OVT_NOEXCEPT applies as everywhere (rule 8). */
/* root_type is a table name with or without the "ovt.fb." prefix, looked up in the model, container and metrics schemas in that order; unknown →
   OVT_E_INVALID_ARG, text the importer rejects → OVT_E_CORRUPT (reason in the debug log until ovt_last_error carries a Diagnostic). out_fb is the
   canonical, not size-prefixed buffer of ovt::model::from_json. ovt_fb_to_json writes RFC 8259 text (strict_numbers = true) with a NUL past size.
   Both are declared in ovt/syntax.h, created with these two functions only; ovt_syntax_* arrive with their WIs (#674). */

typedef struct ovt_Stream ovt_Stream;
ovt_status ovt_stream_open(ovt_Container*, int track_index, ovt_Stream** out);   /* annexb/obu/ivf: WI-1.121; ISOBMFF and Role B formats: WI-1.131 (#942); track_index −1 = FR-GEN-005 default;
                                                                                     y4m/raw containers: track 0 or −1 opens with codec Unknown and no unit map, track 1+ OVT_E_INVALID_ARG,
                                                                                     build_index stays OVT_E_UNSUPPORTED (chapter 07 §7.6.3 step 0, #1930, WI-1.132) */
uint8_t    ovt_stream_codec(const ovt_Stream*);                                  /* ovt.fb.Codec; 0 (Unknown) before build_index and for a y4m/raw stream (#1930) */
typedef enum ovt_IndexFlags { OVT_INDEX_ALLOW_PARTIAL = 1 } ovt_IndexFlags;    /* stream options for build_index (#710) */
ovt_status ovt_stream_set_index_flags(ovt_Stream*, uint32_t flags);              /* ovt_IndexFlags bits; applies to the next build_index; chapter 07 §7.4.6 */
ovt_status ovt_stream_build_index(ovt_Stream*, ovt_Job* job, ovt_Buffer* out_index /* StreamIndex, caller-owned; may be NULL: the index is then kept only on the handle for ovt_stream_index() and no copy is made; stream == NULL stays OVT_E_INVALID_ARG; the partial-index and error paths are unchanged (#2072) */);  /* uses/updates cache */
ovt_Buffer ovt_stream_index(ovt_Stream*);                                        /* last built StreamIndex; by-value → handle-owned (rule 3b, D4); .data == NULL before build_index */
ovt_status ovt_stream_index_summary(ovt_Stream*, ovt_Buffer* out /* IndexSummary (chapter 06 §6.3, added by WI-1.125c); OVT_E_INVALID_ARG "build the index first" before build_index (#1361) */);
ovt_status ovt_stream_unit_bytes(ovt_Stream*, uint32_t unit_index, ovt_Buffer* out_raw, ovt_Buffer* out_rbsp);  /* either may be NULL */
ovt_status ovt_stream_unit_syntax(ovt_Stream*, uint32_t unit_index, ovt_Buffer* out /* SyntaxNode; re-parses lazy trees, chapter 07 §7.4.5 */);
ovt_status ovt_stream_frame_info(ovt_Stream*, int decode_index, ovt_Buffer* out /* FrameInfo: frames[decode_index] serialised alone, canonical (§0.7.5); OVT_E_INVALID_ARG before build_index or out of range (WI-1.125c, #1361) */);
int        ovt_stream_frame_count(const ovt_Stream*);                            /* -1 before build_index; a partial index counts the frames it holds */
int        ovt_stream_display_to_decode(const ovt_Stream*, int display_index);   /* -1 if invalid or before build_index; display_to_decode(decode_to_display(d)) == d for every shown frame */
int        ovt_stream_decode_to_display(const ovt_Stream*, int decode_index);    /* -1 if hidden, invalid or before build_index */
int        ovt_stream_rap_before(const ovt_Stream*, int decode_index);           /* decode_index of nearest RAP <= given */
ovt_status ovt_stream_color(ovt_Stream*, ovt_ColorDescription* out);             /* merged container + bitstream description; conflicts logged. OVT_E_INVALID_ARG before ovt_stream_build_index (the ovt_stream_rap_before -1 convention); unspecified codes come back as H.273 code 2 (WI-1.240a, #1356) */
ovt_status ovt_stream_extract(ovt_Stream*, const uint32_t* unit_indices, size_t count, const char* to_format /*"annexb","obu","ivf"*/, ovt_Buffer* out_bytes);
ovt_status ovt_stream_min_cvs_units(ovt_Stream*, int decode_index, int with_sei, ovt_Buffer* out /* UIntList of unit indices */);
void       ovt_stream_close(ovt_Stream*);

/* ovt/validate.h — chapter 06 §6.9 rules (WI-0.086 implements; this is the exported signature). Violations come back as a
   DiagnosticList (ovt_model.fbs, identifier "OVTD", chapter 06 §6.1.1; not size-prefixed) with code "MDL-VAL-0nnn" (the three digits of V-nnn), severity as the validator reports it, message "V-nnn: <rule message>" followed
   by " (at <path>)" when the path is not empty (FlatBuffers locator syntax, "grid.qp[1234]"), spec_ref "chapter 06 §6.9", no span. Both return
   OVT_OK whenever the arguments are valid; the findings, V-001 included, are the list (empty = valid). OVT_E_INVALID_ARG only for a NULL pointer,
   a codec_override outside -1..ovt.fb.Codec or out == NULL (#674). */
ovt_status ovt_validate_frame_analysis(const uint8_t* fb, size_t len, const uint8_t* expected_source_hash /*nullable, 32 bytes*/, int codec_override /*-1 none, else ovt.fb.Codec*/, ovt_Buffer* out /* DiagnosticList */);
ovt_status ovt_validate_stream_index(const uint8_t* fb, size_t len, ovt_Buffer* out /* DiagnosticList */);

/* ovt/hrd.h — chapter 07 §7.4.8 (WI-4.112 implements; phase 4). The index must have been built. */
typedef struct ovt_HrdOptions { uint32_t struct_size; int sched_sel_idx; int nal_hrd /*1 = type II (NAL HRD), 0 = type I (VCL HRD)*/; int64_t initial_removal_delay_override /*90 kHz ticks; -1 = none*/; } ovt_HrdOptions;
ovt_status ovt_index_hrd_trace(ovt_Stream*, const ovt_HrdOptions* opts /*nullable = defaults*/, ovt_Buffer* out /* HrdTrace */);   /* OVT_E_UNSUPPORTED for AV1 (DEC-HRD-0001). Thread-safe against concurrent decode and analysis calls on the same built stream; not against index (re)building (ovt_index_build*, the WI-1.125 partial-index resume) or ovt_stream_close; OVT_E_INVALID_ARG before the index is built (#1148, §0.7 rule 2 exception) */
```

### 12.3.9 `ovt/decode.h`

```c
typedef struct ovt_PlaneView {
  uint32_t struct_size;       /* = sizeof(ovt_PlaneView) (rule 7) */
  const uint8_t* data;        /* first sample of row 0 */
  uint32_t width, height;     /* in samples of this plane */
  uint32_t stride_bytes;
  uint8_t  bit_depth;         /* 8..16 */
  uint8_t  sample_bytes;      /* 1 or 2 (little-endian), 4 for Coefficients (int32) */
  uint8_t  is_signed;         /* 1 for Residual / Coefficients */
  uint8_t  plane;             /* 0 Y, 1 U, 2 V */
  uint8_t  stage;             /* ovt.fb.PlaneStage */
  uint8_t  reserved[3];
} ovt_PlaneView;

typedef struct ovt_FrameId { int32_t decode_index; int32_t display_index; } ovt_FrameId;

typedef struct ovt_Picture {
  uint32_t struct_size;       /* = sizeof(ovt_Picture) (rule 7) */
  ovt_PlaneView planes[3];    /* planes[1..2] zero for 4:0:0 */
  uint8_t chroma_format;      /* 0=400 1=420 2=422 3=444 */
  ovt_ColorDescription color;
  ovt_FrameId id;
  int64_t pts; int32_t timebase_num, timebase_den;
  int32_t crop_x, crop_y, crop_w, crop_h;   /* conformance window in luma samples; planes[] are the coded (uncropped) picture */
  uint8_t hw_decoded;         /* 1 if produced by a hardware decoder (not bit-exact across devices) */
  void* opaque;               /* library private: owner of the plane memory and the reference count */
} ovt_Picture;
/* Pictures are reference counted (D4 b). ovt_decoder_next/ovt_decoder_frame hand the caller ONE reference; the picture and its
   planes stay valid across any further decoder calls (including close) until that reference is released. */
void ovt_picture_ref(ovt_Picture*);           /* +1; thread-safe */
void ovt_picture_release(ovt_Picture*);       /* -1; frees planes and the struct when it reaches 0; NULL is a no-op */
/* These two functions are produced by the first decoder WI that hands out an ovt_Picture (chapter 07 decoder wrapper); WI-0.087 produces
   the types only. `opaque` holds a library-private box carrying the atomic count and the std::shared_ptr owner (chapter 06 §6.6.1 Picture.owner).
   The layouts in this section are authoritative; chapter 0 §0.6.1 abbreviates them. */
/* Per-plane export on CPU planes (chapter 10 §10.8; WI-2.488b, #1238): format "pgm" (P5, maxval 2^bd−1, 16-bit big-endian when bd > 8) or "y4m"
   (single-frame Y4M whose header follows the `ovt dump` rules of §12.2.6: FFmpeg yuv4mpeg chroma tags, XCOLORRANGE=, XCSITING=; the same core builder
   the CLI uses, so the bytes equal `ovt dump --container y4m` of that frame). plane < 0 exports all planes (y4m only). */
ovt_status ovt_picture_export_plane(const ovt_Picture*, int plane, const char* format, const char* path);
/* format is "pgm" (plane 0..2, present) or "y4m" (plane < 0, every plane). PGM: the plane's conformance window (chroma
   rectangle as §12.2.6 --crop) at the plane's own depth, "P5\n<w> <h>\n<maxval>\n", maxval = 2^bd - 1, two bytes big-endian
   above 8 bits. Y4M: the one-frame stream of §12.2.6 written by the same builder, F25:1 (a picture has no rate).
   OVT_E_INVALID_ARG for NULL arguments, an unknown format, a pgm plane outside 0..2 or absent, a y4m plane >= 0;
   OVT_E_UNSUPPORTED for signed or 32-bit planes; OVT_E_IO with API-0004 detail when the file cannot be written (partial
   file removed). (#1315) */

typedef struct ovt_Decoder ovt_Decoder;
ovt_status ovt_decoder_open(ovt_Stream*, int prefer_hw /*0 software, 1 hw if available, 2 hw required*/, ovt_Decoder** out);
ovt_status ovt_decoder_open_with(ovt_Stream*, const char* decoder_id /*"ffmpeg:hevc_videotoolbox","dav1d","ffmpeg:hevc"; "raw" for a y4m/raw stream (WI-1.132, #1774): any other id there, or "raw" on a compressed stream, is OVT_E_UNSUPPORTED with DEC-PLAY-0003*/, ovt_Decoder** out);
#define OVT_FILM_GRAIN_APPLY 0        /* default: synthesise AV1 film grain (libaom test vectors, chapter 14 §14.3) */
#define OVT_FILM_GRAIN_SKIP  1        /* output the pictures without grain */
typedef struct ovt_DecoderOptions {   /* WI-1.507d, #1207; rule 7 */
  uint32_t    struct_size;            /* sizeof(ovt_DecoderOptions), set by the caller */
  uint8_t     prefer_hw;              /* 0 / 1 / 2 exactly as ovt_decoder_open() */
  uint8_t     film_grain;             /* OVT_FILM_GRAIN_* */
  uint8_t     reserved[2];            /* zero */
  const char* decoder_id;             /* NULL: chosen as by ovt_decoder_open(); else as ovt_decoder_open_with() (prefer_hw ignored); offset 8 on every ABI */
} ovt_DecoderOptions;
ovt_status ovt_decoder_open_ex(ovt_Stream*, const ovt_DecoderOptions* options, ovt_Decoder** out);
/* ovt_decoder_open_ex (WI-1.507d, #1207): OVT_E_INVALID_ARG for a NULL pointer, an unindexed stream (not for a y4m/raw stream: its SampleTable is the index, WI-1.132, #1774), struct_size below the v1 size, prefer_hw or
   film_grain out of range, or non-zero reserved bytes; a struct_size LARGER than the v1 size is accepted and only the known members are read
   (rule 7). Otherwise the statuses of ovt_decoder_open/_open_with. ovt_decoder_open(s, hw, out) ≡ open_ex with {prefer_hw = hw, film_grain =
   APPLY, decoder_id = NULL}; ovt_decoder_open_with(s, id, out) ≡ open_ex with {decoder_id = id, film_grain = APPLY}; both are implemented
   through open_ex (one open path). OVT_FILM_GRAIN_SKIP on a non-AV1 stream is accepted and a no-op (no H.26x decoder applies the film-grain
   SEI); on an AV1 stream the host requires a table whose caps carry OVT_PLAYBACK_CAP_NO_FILM_GRAIN (chapter 07 §7.6.3), else OVT_E_UNSUPPORTED
   with DEC-PLAY-0003 at open; with prefer_hw = 1 the AV1 path is software only, with prefer_hw = 2 → OVT_E_UNSUPPORTED (DEC-PLAY-0003).
   Exported through core/ovt_core.map and core/ovt_core.exports (tools/check_c_api.py --write), additive, no OVT_API_VERSION major bump. */
const char* ovt_decoder_id(const ovt_Decoder*);                         /* "raw" for the host raw path of a y4m/raw stream (is_hardware 0; WI-1.132, #1774); else the table's id */
ovt_status ovt_decoder_seek(ovt_Decoder*, int display_index);          /* seeks to the RAP <= target; subsequent next() returns from target; a display index no picture carries positions on the next output picture (§7.6.3 Seeking, #1066); y4m/raw: every frame is a RAP, direct lookup, outside 0..frame_count-1 = OVT_E_INVALID_ARG (WI-1.132, #1774) */
ovt_status ovt_decoder_next(ovt_Decoder*, ovt_Picture** out);          /* backbone §0.6.1 signature; OVT_OK with *out == NULL at end of stream; *out carries one reference owned by the caller (ovt_picture_release) */
ovt_status ovt_decoder_frame(ovt_Decoder*, int display_index, ovt_Picture** out);  /* seek + decode shortcut; same ownership as ovt_decoder_next */
void       ovt_decoder_close(ovt_Decoder*);   /* pictures still referenced by the caller remain valid (they own their planes) */
```

The decoder keeps at most `max(dpb_size, 4)` pictures of its own alive for reference; a caller that holds many references holds that memory (§0.7 rule 3 budgets apply to the caller). `ovt_Picture.planes[]` point into the picture's own buffers, never into decoder-internal reusable frames: hardware decoders copy out on `next()` (chapter 07 §7.5), software decoders hand over their reference-counted frame (`AVFrame`/`Dav1dPicture`) through `opaque`.

### 12.3.10 `ovt/analysis.h`

```c
typedef struct ovt_Analysis ovt_Analysis;
ovt_status ovt_analysis_open(ovt_Stream*, const char* plugin_id /*nullable = default for codec*/, ovt_Analysis** out);
const char* ovt_analysis_plugin_id(const ovt_Analysis*);
const ovt_AnalysisCaps* ovt_analysis_caps(const ovt_Analysis*);
/* Decodes from the nearest RAP up to decode_index (GOP-local, ADR-009), caches every FrameAnalysis on the way, returns the requested one. */
ovt_status ovt_analysis_frame(ovt_Analysis*, int decode_index, uint32_t plane_stage_mask /*bit per ovt.fb.PlaneStage*/, ovt_Job*, ovt_Buffer* out /* FrameAnalysis, caller-owned */);
/* Range variant: callback per frame in decode order; returning non-zero from cb stops with OVT_E_CANCELLED. */
typedef int (*ovt_analysis_frame_fn)(const ovt_Buffer* frame_analysis, void* user);
ovt_status ovt_analysis_range(ovt_Analysis*, int first_decode_index, int last_decode_index, uint32_t plane_stage_mask, ovt_Job*, ovt_analysis_frame_fn cb, void* user);
/* Planes referenced by FrameAnalysis.planes[].blob_id; valid until the next ovt_analysis_frame/range call or close (LRU of 4 frames, §0.7 rule 3). */
ovt_status ovt_analysis_plane(ovt_Analysis*, const char* blob_id, ovt_PlaneView* out);
ovt_status ovt_analysis_plane_copy(ovt_Analysis*, const char* blob_id, ovt_Buffer* out /* caller-owned tightly packed copy */);
void       ovt_analysis_close(ovt_Analysis*);

/* Verify mode (chapter 7 §7.6.4, WI-4.106; driver WI-2.521d, #1289; hash-only mode and md5_path WI-4.109c, #1631). */
typedef struct ovt_VerifyOptions {
  uint32_t struct_size;    /* sizeof(ovt_VerifyOptions), set by the caller; the minimum accepted is the v1 size (16 on every ABI = offsetof(checks) + sizeof(uint32_t)), never the current sizeof (§12.3.1 rule 7, #1631) */
  uint32_t tolerance;      /* max |a - b| per sample; 0 = bit-exact (§12.2.12 --tolerance) */
  uint32_t max_positions;  /* VER-0001 positions kept per frame; 0 = the §7.6.4 default 100 */
  uint32_t checks;         /* OVT_VERIFY_* bits; 0 = OVT_VERIFY_ALL */
  const char* md5_path;    /* nullable; appended (#1631, WI-4.109c): AV1 MD5 side file, one MD5 per shown frame in output order over the cropped output planes (WI-4.109 Notes). Read only when struct_size >= offsetof(ovt_VerifyOptions, md5_path) + sizeof(const char*), else NULL; read only for AV1 streams, ignored with a run-level diagnostic note for other codecs */
} ovt_VerifyOptions;
#define OVT_VERIFY_PLANES        0x01u  /* (1) reconstruction planes, VER-0001 + heat map */
#define OVT_VERIFY_GRIDS         0x02u  /* (2) CellGrid vectors, VER-0002 */
#define OVT_VERIFY_TREES         0x04u  /* (3) block trees, VER-0003 */
#define OVT_VERIFY_HASH_SEI      0x08u  /* (4) decoded_picture_hash SEI of the stream (or the AV1 side file of md5_path), VER-0004; the "hash" check is Skipped with a detail text ("no decoded_picture_hash SEI" / "no MD5 side file") when the stream has neither, never an error (#1631) */
#define OVT_VERIFY_ALL           0x0Fu
typedef struct ovt_Verify ovt_Verify;
/* primary and oracle are bound to the same ovt_Stream (else OVT_E_INVALID_ARG) and stay owned by the caller; the
   handle uses both only inside ovt_verify_* calls (rule 4: no other call on either handle during one).
   Hash-only mode (#1631, WI-4.109c): oracle may be NULL only when options != NULL and options->checks ==
   OVT_VERIFY_HASH_SEI exactly; any other checks value (including 0 = OVT_VERIFY_ALL) with a NULL oracle is
   OVT_E_INVALID_ARG. An unreadable or malformed md5_path is OVT_E_IO / OVT_E_CORRUPT with the thread-local last
   error naming the path. */
ovt_status ovt_verify_open(ovt_Analysis* primary, ovt_Analysis* oracle, const ovt_VerifyOptions* /*nullable = defaults*/, ovt_Verify** out);
/* Analyses decode_index on both handles (Reconstruction stage; in hash-only mode on the primary only, then runs the
   hash comparator), compares per §7.6.4 and appends a VerifyFrame to the
   run. out (nullable) receives a VerifyReport holding only this frame, caller-owned. OVT_OK whether or not the frame
   matches (read VerifyFrame.ok); OVT_E_CANCELLED when job is cancelled; plugin errors as ovt_analysis_frame(). */
ovt_status ovt_verify_frame(ovt_Verify*, int decode_index, ovt_Job*, ovt_Buffer* out /* VerifyReport, nullable */);
/* The mismatch heat map named by VerifyFrame.mismatch_map_blob (U8, mismatch_cells_w x mismatch_cells_h), resident
   for the last 4 verified frames (2 on Android; ANA-LRU-0001 after eviction, same rule as ovt_analysis_plane). */
ovt_status ovt_verify_map(ovt_Verify*, const char* blob_id, ovt_PlaneView* out);   /* OVT_E_INVALID_ARG for every id in hash-only mode: no planes are compared, so no map exists (#1631) */
/* VerifyReport of every frame verified so far (mode "against" or "hash_sei", plugin/oracle ids (oracle "" in hash-only mode), tolerance,
   frames_ok/failed, checks[] "against" and "hash" (hash-only mode: "hash" derived from the frames, "against" Skipped), run-level diagnostics), caller-owned. */
ovt_status ovt_verify_report(const ovt_Verify*, ovt_Buffer* out);
void       ovt_verify_close(ovt_Verify*);
```

**Verify handle rules (#1289, Fable reviewer).** The comparator stays internal (`core/src/analysis/verify_mode.hpp`); the handle drives it over two `ovt_Analysis` handles so the core resolves `blob_id`s itself and nothing of the comparator crosses the ABI; `ovt analyze --verify-with` (WI-2.521d), `ovt verify --against` (WI-4.543 step 4), the GUI "Verify" action and Python reuse it. `struct_size` smaller than the first version (16, the v1 size) → `OVT_E_INVALID_ARG`, larger accepted (the #1207 pattern); the appended `md5_path` is read only when `struct_size` covers it and is otherwise NULL, so a caller built against the v1 header keeps working (§12.3.1 rule 7, #1631; the conformance test holds three cases: the v1 size accepted with `md5_path` treated as NULL, the full size accepted, 15 or less rejected; no padding on either ABI: four `uint32_t` then a pointer); unknown `checks` bits → `OVT_E_INVALID_ARG`. **Hash-only mode (#1631, Fable reviewer; WI-4.109c):** `oracle == NULL` is accepted only with `checks == OVT_VERIFY_HASH_SEI` exactly; `ovt_verify_frame` analyses the primary only (Reconstruction stage, grid-cache hit for the caller as today) and runs the hash comparator; the `VerifyReport` has `mode = "hash_sei"`, `oracle = ""`, `checks[]` `"hash"` derived from the frames and `"against"` Skipped (chapter 6 §6.3 allows both; the report builder already takes the hash-only mode); `ovt_verify_map` is `OVT_E_INVALID_ARG` for every id. One route: the GUI setting `analysis.check_picture_hash` (chapter 11 §11.2.5), `ovt verify --hash-sei` (§12.2.12) and Python all open a hash-only verify handle next to the analysis handle and route the frames they analyse through `ovt_verify_frame`; the internal `SessionOptions::frame_check` hook of PR #594 is dropped unless the hash-only path is implemented through it, and there is no second internal route, hash routine, message template or SEI parser. The alternative of a new switch on the analysis handle (`ovt_analysis_set_checks`) was rejected: a second public way into the same comparator, with `VER-0004` in two report shapes. The handle holds the per-frame results only as the growing `VerifyReport` plus the bounded map LRU; the primary's and oracle's `FrameAnalysis` buffers are the handles' own caches. A frame's `VerifyFrame.diagnostics` carry its `VER-0001..0004`; `mismatch_map_blob` is `"verify/<decode_index>"`. Implementation in `core/src/api/verify_api.cpp` (§12.3.1 rule 8), exports appended to `core/ovt_core.map` under the existing version node; `api_example.c` is not extended; a short-struct conformance test and a `fuzz_c_api_model` extension (the `VerifyReport` out buffer) as for the other entry points. Public header change: Fable reviewer and the owner's approval at WI-2.521d's PR.

**Diagnostic registry (ANA-LRU, owned here; chapter 07 §7.9.5 points to this row).**

| Code | Severity | Message template | When raised | Spec reference |
|---|---|---|---|---|
| `ANA-LRU-0001` | Error | `plane blob '{blob_id}' is no longer resident (evicted from the {n}-frame plane LRU)` | `ovt_analysis_plane`/`ovt_analysis_plane_copy` called with a `blob_id` whose frame was evicted by a later `ovt_analysis_frame`/`ovt_analysis_range` call; returns `OVT_E_INVALID_ARG` and the diagnostic in `ovt_last_error_json` | §0.7.3 rule 3 (planes LRU of 4 frames on desktop, 2 on Android; grids LRU of 64 frames, 16 on Android; D5) |

### 12.3.11 `ovt/plugins.h`

```c
/* Search paths, in order (the one list of chapter 07 §7.5.1, issue #212): (1) paths added here, (2) $OVT_PLUGIN_PATH
   (if set and not ending in ':' it replaces the platform defaults; a trailing ':' appends them), (3) platform defaults:
   macOS   <bundle>/Contents/PlugIns/ovt, <bundle>/Contents/PlugIns, <exe>/../lib/ovt/plugins, ~/Library/Application Support/ovt/plugins, /usr/local/lib/ovt/plugins, /opt/homebrew/lib/ovt/plugins
   Linux   <exe>/../lib/ovt/plugins, $XDG_DATA_HOME/ovt/plugins, /usr/local/lib/ovt/plugins, /usr/lib/ovt/plugins, /usr/lib64/ovt/plugins, /usr/lib/<multiarch>/ovt/plugins, /app/lib/ovt/plugins (Flatpak), $APPDIR/usr/lib/ovt/plugins (AppImage)
   Android <nativeLibraryDir>, <filesDir>/plugins  (chapter 13 §13.4.6 rules) */
ovt_status ovt_plugins_add_search_path(const char* dir);
ovt_status ovt_plugins_scan(void);                                       /* dlopen()s every libovt_plugin_*.{so,dylib}; idempotent; thread-safe */
ovt_status ovt_analysis_rescan_plugins(void);                            /* chapter 07 §7.6 spelling: forgets the cached directory listing and calls ovt_plugins_scan() again (already-loaded plugins stay loaded) */
ovt_status ovt_plugins_load_file(const char* path, ovt_Buffer* out /* PluginInfo */);
/* Static registration for builds that link plugins directly (Android codec pack, python wheel, tests). Must be called before scan/first use. */
ovt_status ovt_plugins_register_analysis_decoder(const ovt_AnalysisDecoderApi* api, const char* origin /*"(built-in)"*/);
ovt_status ovt_plugins_register_metric(const ovt_MetricApi* api, const char* origin);
ovt_status ovt_plugins_list(ovt_Buffer* out /* PluginList */);
ovt_status ovt_plugins_set_default(uint8_t codec, const char* analysis_plugin_id);   /* default order otherwise: AV1 aom; H265 de265 > hm > ffmpeg; H264 ffmpeg; then the first registered plugin for the codec, never ffmpeg_hevc (opt-in only, chapter 07 §7.5.1; issues #212, #370) */
const char* ovt_plugins_default(uint8_t codec);
```

Loading rules: the file MUST export exactly one of `ovt_analysis_decoder_v1` / `ovt_metric_v1` (checked with `dlsym`); `abi_version` MUST equal the host's constant or the plugin is rejected with `OVT_E_PLUGIN` and Diagnostic `ANA-PLG-0001`; a second file with the same `<id>` (checked by file name before `dlopen`) loses to the earlier one (first path wins) with Diagnostic `ANA-PLG-0002`; several plugins for one codec may coexist (issue #212). The FFmpeg plugin may additionally export `const char* ovt_plugin_describe(void)` (chapter 07 §7.6.3), which the host may `dlsym` for `ovt plugins` and logs (issue #261). The plugin-host diagnostics `ANA-PLG-0001` (ABI version mismatch), `ANA-PLG-0002` (duplicate plugin id), `ANA-PLG-0003` (Android: codec-pack signature mismatch, chapter 13 §13.4.6) and `ANA-PLG-0004` (macOS/Linux: plugin file world-writable or not owned by the user, chapter 13 §13.5.3) are registered in chapter 07 §7.9 (D2 family `ANA`); a missing decoder plugin for a codec is `DEC-PLUGIN-0001` (chapter 07 §7.9). Plugins are never unloaded before process exit (decoders may keep static state).

### 12.3.12 `ovt/color.h`

```c
/* ovt_ColorDescription is defined in backbone §0.5.6 and lives here. */
typedef struct ovt_HdrMeasurement { uint32_t struct_size; float max_nits, fall_nits, p99_nits, min_nits, pct_above_threshold; uint32_t histogram[64]; /* 64 equal log-width bins (8 per decade) from 0.0001 to 10 000 nits; out-of-range samples in the end bins (#1295) */ } ovt_HdrMeasurement;
ovt_status ovt_hdr_measure(const ovt_Picture*, float threshold_nits, ovt_HdrMeasurement* out);   /* CPU twin of chapter 10 §10.7: PQ EOTF; HLG inverse OETF + OOTF at Lw = mdcv_max_luminance else 1000; SDR scaled to 203 nits; chroma repeated; max(R,G,B) basis; OVT_E_UNSUPPORTED for matrices 10–14 and reserved, depths outside 8..16 (#1295). p99_nits = 99th percentile of per-pixel max(R, G, B) in cd/m² (nearest rank, §12.2.11) */
typedef enum ovt_HdrKind { OVT_HDR_KIND_UNKNOWN = 0, OVT_HDR_KIND_SDR, OVT_HDR_KIND_HDR10, OVT_HDR_KIND_HDR10_PLUS, OVT_HDR_KIND_HLG, OVT_HDR_KIND_DOLBY_VISION, OVT_HDR_KIND_PQ_NO_STATIC } ovt_HdrKind;   /* the values of ovt.fb.HdrKind (chapter 06) */
ovt_HdrKind ovt_color_hdr_kind(const ovt_ColorDescription*);   /* chapter 08 §8.4.6 step 3 on the description: has_dolby_vision, then PQ with has_hdr10plus / any non-zero mdcv_* / neither, HLG, SDR, Unknown; NULL → Unknown; no allocation, clears the last error (WI-1.240d, #1577) */
ovt_status ovt_color_to_json(const ovt_ColorDescription*, ovt_Buffer* out_text);   /* WI-1.514 (#1362): the §0.5.6 image with exactly the key names and value shapes of tracks[].color (§12.2.1), compact, all 17 keys in declaration order, no struct_size key; mdcv_primaries is the flat six-value array Rx,Ry,Gx,Gy,Bx,By and mdcv_white_point the flat pair, both always written (the chapter 06 §6.3 ColorDescription shape; PR #1636 ruling) */
ovt_status ovt_color_from_json(const char* json, ovt_ColorDescription* out);      /* accepts that image: text over 1 MiB or more than 32 nesting levels is OVT_E_INVALID_ARG before parsing; missing keys = 0, unknown keys ignored; an empty mdcv_primaries / mdcv_white_point array reads as absent, any length other than 6 / 2 is OVT_E_INVALID_ARG; quoted integers are accepted as ovt_json_to_fb accepts them, booleans only as JSON booleans; wrong type or out of range → OVT_E_INVALID_ARG with "ovt_color_from_json: <key>: <what>" in last_error; *out is zeroed except struct_size (44) on every failure, NULL text included; round trip byte-exact (PR #1636 ruling) */
const char* ovt_color_primaries_name(uint8_t), *ovt_color_transfer_name(uint8_t), *ovt_color_matrix_name(uint8_t);   /* H.273 (07/2024) short names from the table of core/src/color/h273_names.cpp ("BT.709", "PQ", "BT.2020-NCL", "IPT-C2" for matrix 15, "YCgCo-Re" 16, "YCgCo-Ro" 17, ...; ovt info prints codes only, the long labels stay in core/src/syntax/common/h273_names.cpp); static NUL-terminated strings, "unspecified" for 2, "reserved" only for codes that edition leaves without a name, never NULL (PR #1636 ruling) */
```

### 12.3.13 `ovt/metrics.h`

The metrics C API is specified by chapter 09 §9.10 (the metrics module owns it); this block is the exported signature set and MUST stay identical to chapter 09's. `spec_json` is the chapter 09 `MetricsJobSpec` (`{"reference":..., "distorted":[...], "metrics":[{"id":"vmaf","options":{"model":"version=vmaf_v0.6.1"}}, {"id":"psnr"}], "normalize":{...NormalizationConfig...}, "align":"auto"|int|"none", "maps":true, "subsample":1, "max_frames":0, "frames":"0-299", "group_by":["type","tid","scene"]}`; `group_by` (#1621) is an array of those three names, any order, and selects the chapter 09 §9.8.3 rows of `MetricsReport.groups`), parsed strictly (unknown keys → `OVT_E_INVALID_ARG`; chapter 04 FR-API-010).

```c
typedef struct ovt_MetricsJob ovt_MetricsJob;                /* opaque; one job = one reference × one distorted × metrics × models (the CLI loops over distorted paths, WI-3.530; #1621) */
typedef struct ovt_MapView  { uint32_t struct_size; const struct ovt_MapBlobHeader* header; const float* values; } ovt_MapView;   /* MapBlobHeader: chapter 09 §9.4.7 (public 32-byte layout, no struct_size: rule-7 exception, versioned by magic); values: header->blocks_w * header->blocks_h, row-major (#2032) */
typedef struct ovt_PlanePair { uint32_t struct_size; uint8_t planes; /* 1 or 3 */ uint8_t reserved[3]; ovt_PlaneView ref[3]; ovt_PlaneView dist[3]; } ovt_PlanePair;   /* WI-3.316b (#2032): ref[1..2]/dist[1..2] have NULL data when planes == 1; all planes in out_storage */
typedef void (*ovt_MetricsEventFn)(const char* event_json, void* user);   /* JobEvent as JSON (state, frames_done/total, eta_seconds), ≤ 10 Hz, worker thread */

ovt_status ovt_metrics_list_descriptors(ovt_Buffer* out_descriptors_json);               /* JSON array of MetricDescriptor (built-in, plugin, sidecar) */
ovt_status ovt_metrics_job_create(const char* spec_json, ovt_MetricsEventFn on_event /*nullable*/, void* user, ovt_MetricsJob** out_job);
ovt_status ovt_metrics_job_run(ovt_MetricsJob* job, ovt_Job* cancel /*nullable*/);       /* blocking; call from a worker thread */
ovt_status ovt_metrics_job_results(const ovt_MetricsJob* job, ovt_Buffer* out_report_fb); /* MetricsReport, file_identifier "OVTR" */
ovt_status ovt_metrics_job_alignment(const ovt_MetricsJob* job, ovt_Buffer* out_alignment_json); /* {"status":s,"offset_frames":o,"confidence":c,"shift_x":0,"shift_y":0,"segments":[{"ref_frame":r,"offset_frames":o}]}; valid after the Aligning state; segments empty unless realign_per_gop (#2141) */
ovt_status ovt_metrics_job_set_alignment(ovt_MetricsJob* job, int offset_frames, int shift_x, int shift_y);   /* in Created or after run() returned (Done, Failed, Cancelled): records the override and re-arms the job, the next run() uses temporal.mode = fixed from Probing; never while run() is in flight (rule 4); WI-4.309, #2141 */
ovt_status ovt_metrics_job_planes(ovt_MetricsJob* job, uint32_t display_index, uint32_t domain /*ovt.fb.WorkingDomain*/, ovt_PlanePair* out, ovt_Buffer* out_storage);   /* normalised planes for the GUI compare view */
ovt_status ovt_metrics_map(const ovt_MetricsJob* job, const char* map_blob_id, ovt_MapView* out, ovt_Buffer* out_storage);   /* per-frame quality map (FrameScore.map_blob_id) */
void       ovt_metrics_job_release(ovt_MetricsJob* job);
/* In-memory path (Python score_frames, unit tests; WI-3.533): frames pushed in display order into a job created with "reference":"push","distorted":["push"]. */
ovt_status ovt_metrics_push(ovt_MetricsJob* job, const ovt_Picture* ref /*nullable for NR-only*/, const ovt_Picture* dist);
ovt_status ovt_metrics_finish(ovt_MetricsJob* job, ovt_Buffer* out_report_fb);          /* ends the push sequence; equivalent to run()+results() */
/* Exporters over a finished MetricsReport buffer (chapter 09 §9.9). */
ovt_status ovt_metrics_export_csv(const void* report_fb, size_t report_size, const char* base_path);
ovt_status ovt_metrics_export_json(const void* report_fb, size_t report_size, int pretty, ovt_Buffer* out);
ovt_status ovt_metrics_export_vmaf_json(const void* report_fb, size_t report_size, ovt_Buffer* out);   /* chapter 09 §9.5.8 layout, one line, no trailing newline; same input and errors as the other exporters; OVT_E_UNSUPPORTED when the report holds no libvmaf result; *out caller-owned (rule 3a), NUL-terminated after size bytes (WI-3.310a, #2107) */
ovt_status ovt_metrics_export_fb(const void* report_fb, size_t report_size, int zstd_level, ovt_Buffer* out);
/* BD-rate (chapter 09 §9.10, maths of WI-3.313). JSON form used by the GUI and Python; curves_json = [{"name":..,"points":[{"kbps":..,"q":..}]}, ...] (anchor first). */
ovt_status ovt_metrics_bd(const char* curves_json, const char* options_json /*{"interpolator":"pchip","range":"overlap","hull":false,"targets":[..]}*/, ovt_Buffer* out_bd_results_fb /* [BdRateResult] + hull */);

/* Plain-C convenience form of the same computation for two curves (WI-3.531). */
typedef struct ovt_BdResult {               /* plain-C mirror of BdRateResult (chapter 06 §6.5); same field names */
  uint32_t struct_size;
  double bd_rate_percent, bd_quality;
  double overlap_low, overlap_high, overlap_fraction;
  int interpolator;                          /* ovt.fb.Interpolator value */
  int log_base_bitrate;                      /* 1 = integrated over log10(bitrate) */
  const char* range_mode;                    /* "overlap" | "anchor"; static strings */
  const char* anchor_name; const char* test_name;   /* point into the caller's input strings */
  ovt_Buffer diagnostics;                    /* DiagnosticList FlatBuffer (VQ-BD-0002 fewer points than the interpolator needs, VQ-BD-0003 non-monotonic, VQ-BD-0004 extrapolated; registry chapter 09 §9.11.4); caller-owned (rule 3a): ovt_buffer_free */
} ovt_BdResult;
ovt_status ovt_bdrate(const double* anchor_kbps, const double* anchor_q, size_t n_anchor,
                      const double* test_kbps, const double* test_q, size_t n_test,
                      const char* interpolator /*"pchip","cubic","akima"*/, const char* range_mode /*"overlap","anchor"*/, ovt_BdResult* out /*struct_size set by caller*/);
```

### 12.3.14 `ovt/cache.h`

```c
ovt_status ovt_cache_set_dir(const char* dir);          /* before any stream is opened; NULL = platform default */
const char* ovt_cache_dir(void);
ovt_status ovt_cache_set_enabled(int enabled);
ovt_status ovt_cache_set_max_bytes(uint64_t max_bytes); /* default 20 GiB desktop, 2 GiB Android (chapter 06 §6.7.4, NFR-010); LRU eviction;
                                                           0 withdraws the process setting, and a default open then keeps the cap stored in cache.json */
int        ovt_cache_enabled(void);
uint64_t   ovt_cache_max_bytes(void);                   /* the effective cap (WI-0.091) */
ovt_status ovt_cache_report(ovt_Buffer* out /* CacheReport; hits/misses are process-lifetime lookup counters */);
ovt_status ovt_cache_clear(const char* kind /*nullable*/, const char* source_path /*nullable; non-NULL is OVT_E_UNSUPPORTED until the §6.2.8 hasher exists (WI-1.121)*/, int older_than_days /*0 = any*/);
                                                        /* entries open through any handle of this process are skipped (cache state is shared per root per process, chapter 06 §6.7.4) */

/* Object API over one cache root (chapter 06 §6.7; WI-0.091 implements). The process-wide functions above operate on the default cache;
   `ovt cache import` and tests use explicit handles. Files and names exactly as chapter 06 §6.7.1. */
typedef struct ovt_Cache ovt_Cache;
typedef struct ovt_CacheEntry ovt_CacheEntry;                 /* one source_hash directory */
ovt_status ovt_cache_open(const char* root /*nullable = default dir*/, const char* opts_json /*nullable: {"max_bytes":n,"read_only":false}*/, ovt_Cache** out);
ovt_status ovt_cache_entry(ovt_Cache*, const uint8_t source_hash[32], ovt_CacheEntry** out);      /* creates the entry directory if absent */
ovt_status ovt_cache_put_index(ovt_CacheEntry*, const uint8_t* stream_index_fb, size_t len);   /* stream_index_fb may carry the OVTI identifier or not; the cache verifies the buffer as it came and writes the size prefix and identifier itself, so the stored index.fb is byte-identical either way and the caller makes no copy (#2072 ruling 2) */
ovt_status ovt_cache_get_index(ovt_CacheEntry*, ovt_Buffer* out);                                /* OVT_E_IO when absent */
ovt_status ovt_cache_put_frame(ovt_CacheEntry*, uint32_t decode_index, const uint8_t* frame_analysis_fb, size_t len);
ovt_status ovt_cache_get_frame(ovt_CacheEntry*, uint32_t decode_index, ovt_Buffer* out);
ovt_status ovt_cache_put_plane(ovt_CacheEntry*, uint32_t decode_index, uint8_t stage /*ovt.fb.PlaneStage*/, uint8_t plane, const ovt_PlaneView* view);
ovt_status ovt_cache_get_plane(ovt_CacheEntry*, uint32_t decode_index, uint8_t stage, uint8_t plane, ovt_Buffer* out_storage, ovt_PlaneView* out_view);
ovt_status ovt_cache_put_report(ovt_CacheEntry*, const char* kind /*"metrics","hdr","verify"; stored as reports/<kind>.fb.zst, chapter 06 §6.7.1*/, const uint8_t* fb, size_t len);
ovt_status ovt_cache_get_report(ovt_CacheEntry*, const char* kind, ovt_Buffer* out);
void       ovt_cache_entry_release(ovt_CacheEntry*);
void       ovt_cache_close(ovt_Cache*);                      /* flushes meta.json; entries must be released first */
```

### 12.3.15 Minimal C example (compiled in CI as `core/tests/api_example.c`)

```c
#include <ovt/ovt.h>
#include <stdio.h>
int main(int argc, char** argv) {
  if (ovt_check_version(OVT_API_VERSION) != OVT_OK) return 1;
  ovt_File* f; ovt_Container* c; ovt_Stream* s; ovt_Buffer idx = {0};
  if (ovt_file_open(argv[1], &f) != OVT_OK) { fprintf(stderr, "%s\n", ovt_last_error_json()); return 3; }
  ovt_container_open(f, &c);
  ovt_stream_open(c, 0, &s);
  ovt_Job* job; ovt_job_create(&job);
  ovt_status st = ovt_stream_build_index(s, job, &idx);
  if (st == OVT_OK) { printf("frames: %d\n", ovt_stream_frame_count(s)); ovt_buffer_free(&idx); }
  ovt_job_free(job); ovt_stream_close(s); ovt_container_close(c); ovt_file_close(f);
  return st == OVT_OK ? 0 : 5;
}
```

---

## 12.4 Python package `ovt`

### 12.4.1 Scope and packaging

| Item | Decision |
|---|---|
| Binding technology | **pybind11** (header-only, BSD-3-Clause; taken from PyPI and pinned in `python/pyproject.toml` `build-system.requires` and in `tools/requirements-test.txt`, no vcpkg port — the vcpkg port would build its own CPython, which is not the interpreter the extension must match, #1133) over the **C API only** (no C++ internals), in `python/src/_core.cpp` → extension module `ovt._core`. Pure-Python layer `python/ovt/*.py` provides the object model. |
| Python versions | CPython 3.11, 3.12, 3.13 — **one wheel per interpreter version and platform** (`cibuildwheel` `CIBW_BUILD="cp311-* cp312-* cp313-*"`). pybind11 (verified 2.13) does not support the Limited API / abi3, so a single abi3 wheel is not possible; 3.11 is the oldest supported interpreter (D5). |
| Wheels | `macosx_13_0_arm64`, `macosx_13_0_x86_64` (`MACOSX_DEPLOYMENT_TARGET=13.0`, equal to the app's deployment target, chapter 13 §13.1), `manylinux_2_28_x86_64`, `manylinux_2_28_aarch64` — 12 files per release (3 interpreters × 4 platforms). manylinux_2_28 caps the system `libstdc++` at `GLIBCXX_3.4.25` (GCC 8), so the extension and the bundled `libovt_core` are built with `-static-libstdc++ -static-libgcc` and `auditwheel repair` is the gate. Built by **cibuildwheel** in CI (chapter 13 §13.7.1). **No Android wheel** (Android uses the Qt app; `ovt_py` is not built in android presets). Windows is a non-target. |
| Bundled native code | `libovt_core` (the shared library: `ovt_py` links `ovt::core` through the C API only, plus the self-contained model helpers `core/src/model/{yuview_csv,tree,grid}.cpp` compiled into the extension (#1239: they include only `ovt/cxx/model/*.hpp`, FlatBuffers and the standard library and read FrameAnalysis bytes obtained through the C API; `python/CMakeLists.txt` lists exactly those three sources, no glob and no `ovt_core_objects`; a helper that comes to need logging, `last_error` or any other core state is a new spec question); the wheel places it beside `ovt/_core*.so` with RPATH `$ORIGIN` / `@loader_path`, and `auditwheel` / `delocate` pull in its dependencies; there is no `ovt_core_static` link, #1133), the LGPL FFmpeg core flavour as the split build (`OVT_PATENT_CODECS_IN_CORE=OFF`): demux + AV1/VP9 playback, no AVC/HEVC decoder, until the owner's legal check of a wheel with pool-covered decoders (chapter 15 POL-PAT-2), `libovt_plugin_aom`, libvmaf, zimg, ONNX Runtime (x86_64/arm64 CPU EP). **No AVC/HEVC decoder plugins** (ADR-015): they are found via `OVT_PLUGIN_PATH` / `ovt.plugins.add_path()` or installed by the `ovt-codecs` optional extra that downloads the codec pack from the project's release page with SHA-256 verification (`pip install ovt[codecs]` runs nothing at install time; the download happens on first `ovt.plugins.install_codec_pack()` call and prints the patent notice). |
| Licence | `python/` is GPL-3.0-or-later (ADR-002); the wheel's `METADATA` `License-Expression: GPL-3.0-or-later`; `THIRD_PARTY_NOTICES.md` and AOM `PATENTS` in the wheel's `.dist-info/licenses/`. |
| Dependencies | `numpy >= 1.24` (required), `flatbuffers >= 24.3` (required, for generated readers), optional extras: `plot` (`matplotlib`), `pandas`, `codecs`. |
| Build | `pyproject.toml` with **scikit-build-core**; `cmake --preset <platform>-release -DOVT_BUILD_PYTHON=ON` builds `ovt_py` as target; `pip wheel python/` works from an already configured build tree when scikit-build-core's `build-dir` setting (environment variable `SKBUILD_BUILD_DIR`) points at it; otherwise scikit-build-core configures its own tree. |
| Typing | `python/ovt/py.typed` + stubs `python/ovt/_core.pyi` generated by `pybind11-stubgen` and checked into the repo; `mypy --strict python/` passes in CI. |
| Docs | Sphinx (`python/docs/`), `autodoc` + `napoleon`, published to `docs/python/`. Every public function has a docstring with an example. |

### 12.4.2 Object model (`python/ovt/__init__.py`)

```python
import ovt

ovt.__version__: str                      # == ovt_version_string()
ovt.api_version: tuple[int, int, int]

class OvtError(Exception):                # base; subclasses map 1:1 to ovt_status
    status: str                           # "OVT_E_CORRUPT"
    diagnostic: dict | None               # ovt_last_error_json()
class InvalidArgument(OvtError): ...
class IOError_(OvtError): ...             # exported as ovt.IOError
class Unsupported(OvtError): ...
class Corrupt(OvtError): ...
class Cancelled(OvtError): ...
class PluginError(OvtError): ...

def open(path: str | os.PathLike | int, *, format: str | None = None, raw: str | None = None, codec: str | None = None) -> "Container": ...
def export_yuview_csv(path: str, frames: Iterable["FrameAnalysis"], *, types: Iterable[str] | None = None) -> None: ...   # one exact YUView CSV: header from the first frame, rows of every frame (#1239)
# int = an already open file descriptor (ovt_file_open_fd). Container is a context manager.

class Container:
    format: str                           # "isobmff", ...
    path: str
    tracks: list["TrackInfo"]             # TrackInfo is a dataclass generated from the FlatBuffers table
    def tree(self, *, expand: str | int | list[str] = "all") -> "BoxNode": ...   # typed view over ContainerTree
    def tree_json(self, **kw) -> dict: ...
    def samples(self, track: int = 0, first: int = 0, count: int | None = None) -> "SampleTable": ...
    def fragments(self) -> "FragmentTimeline": ...
    def hdr_metadata(self, track: int = 0) -> "HdrMetadata": ...
    def encryption(self, track: int = 0, first: int = 0, count: int | None = None) -> "EncryptionInfo": ...   # WI-4.216 part a (#1304)
    def bytes(self, offset: int, length: int) -> bytes: ...
    def edit_list(self, track: int = 0) -> "EditList": ...        # ovt_container_edit_list, WI-4.216b
    def ts_timing(self) -> "TsTiming": ...                        # ovt_container_ts_timing; raises ovt.Unsupported on a non-TS container
    def validate(self, level: str = "standard") -> list["Diagnostic"]: ...   # ovt_container_validate_ex; "quick" | "standard" | "deep" (WI-1.224h, #1719)
    def stream(self, track: int = 0) -> "Stream": ...
    @property
    def video(self) -> "Stream": ...       # first video track
    def close(self) -> None: ...

class Stream:
    codec: str                             # "H264","H265","AV1"
    color: "ColorDescription"              # dataclass mirror of ovt_ColorDescription
    def index(self, *, rebuild: bool = False, progress: Callable[[Progress], None] | None = None) -> "StreamIndex": ...
    @property
    def frames(self) -> "FrameTable": ...   # lazily builds the index; sequence of FrameInfo, len(), [i] by display index, .decode(i), .to_pandas()
    def unit(self, index: int) -> "Unit": ...                 # .raw -> bytes, .rbsp -> bytes, .header -> SyntaxNode, .trace() -> str
    def units(self, *, type: str | None = None, frame: int | None = None) -> Iterator["Unit"]: ...
    def analyze(self, frame: int, *, plugin: str | None = None, planes: Iterable[str] = (), order: str = "display") -> "FrameAnalysis": ...
    def analyze_range(self, first: int, last: int, **kw) -> Iterator["FrameAnalysis"]: ...
    def decoder(self, *, hw: bool = False, id: str | None = None) -> "Decoder": ...
    def picture(self, frame: int, *, order: str = "display") -> "Picture": ...   # convenience: software decode of one frame
    def extract(self, *, units=None, frames=None, min_cvs: bool = True, to: str = "annexb") -> bytes: ...

class SyntaxNode:                          # tree with .name .descriptor .value .enum_name .derived .span (bit_offset, bit_length) .spec_ref .children .diagnostics
    def find(self, name: str) -> "SyntaxNode | None": ...
    def to_dict(self) -> dict: ...
    def trace(self) -> str: ...

class FrameAnalysis:
    frame: "FrameInfo"
    plugin_id: str; plugin_version: str
    grid: "CellGrid"                       # every vector is a numpy array of shape (cells_h, cells_w) with the FlatBuffers element dtype,
                                           # zero-copy over the FlatBuffer memory (read-only), or None when the plugin did not fill it
    blocks: "BlockTable"                   # columnar: .id .parent .kind .rect (N,4) .pred .qp .bits_x8 numpy arrays; .ext(i) -> dict (decoded nested table)
    mvs: "MotionVectorTable"               # .rect (N,4) .mv (N,2) .mvd (N,2) .ref .list .predictor (list[str]) .flags
    refs: list["RefSlot"]
    partitions: list["PartitionInfo"]
    symbols: "SymbolTable | None"
    qp_hist: np.ndarray                    # (256,) uint32
    diagnostics: list["Diagnostic"]
    def plane(self, stage: str = "recon", plane: int = 0) -> np.ndarray: ...   # 2-D view (H, W) uint8/uint16/int16/int32, zero-copy via buffer protocol
    def block_at(self, x: int, y: int, kind: str | None = None) -> "Block": ...
    def to_json(self) -> str: ...
    def to_yuview_csv(self, path: str, *, types: Iterable[str] | None = None, append: bool = False) -> None: ...
        # append=True writes only the data rows; before appending, the frame's statistic types (ids, names, value kinds) must match the header
        # already in the file, else ValueError naming ovt.export_yuview_csv; rows the header does not describe are never written (#1239)
    @property
    def raw(self) -> memoryview: ...       # the FlatBuffer bytes (for saving / sending)

class Picture:
    y: np.ndarray; u: np.ndarray | None; v: np.ndarray | None    # 2-D views, (H, W), dtype uint8 or uint16; zero-copy, read-only
    color: "ColorDescription"; id: tuple[int, int]; pts: int; crop: tuple[int, int, int, int]
    def cropped(self) -> "Picture": ...
    def to_rgb(self, *, tone_map: str = "bt2390", nits: float = 203.0) -> np.ndarray: ...   # CPU, uint8 (H,W,3) — for notebooks, not for display accuracy
    def measure_hdr(self, threshold_nits: float = 1000.0) -> "HdrMeasurement": ...

class Decoder:                             # iterator of Picture in display order
    def seek(self, display_index: int) -> None: ...
    def __iter__(self) -> Iterator[Picture]: ...
    def __next__(self) -> Picture: ...

# --- metrics ---
ovt.metrics.descriptors() -> list[MetricDescriptor]              # ovt_metrics_list_descriptors
ovt.metrics.run(reference: str | Stream | None, distorted: str | Stream | Sequence[str | Stream], *, metrics: Sequence[str] = ("psnr", "ssim"),
                models: Sequence[str] = ("version=vmaf_v0.6.1",), normalize: dict | None = None, align: str | int = "auto",
                maps: bool = False, subsample: int = 1, max_frames: int = 0, threads: int = 0,
                progress: Callable[[Progress], None] | None = None) -> list[MetricsResult]
ovt.metrics.score_frames(reference: np.ndarray | tuple[np.ndarray, ...], distorted: ..., *, metrics=("psnr",), bit_depth: int = 8, chroma: str = "420") -> dict[str, float]
#   in-memory single-frame scoring from numpy planes via ovt_metrics_push/finish
class MetricsResult:                       # .descriptor .frames (FrameScore list) .pooled -> dict{"mean":[...],"harmonic":[...],...}
    def to_pandas(self) -> "pandas.DataFrame": ...
    def to_vmaf_json(self, fps: float) -> str: ...
    def map(self, display_index: int) -> np.ndarray | None: ...

ovt.bdrate(anchor: Sequence[tuple[float, float]], test: Sequence[tuple[float, float]], *, interpolator: str = "pchip", range: str = "overlap") -> BdResult
#   BdResult is a NamedTuple(bd_rate_percent, bd_quality, overlap_low, overlap_high, overlap_fraction, interpolator: str, log_base_bitrate: bool, range_mode: str, anchor_name: str, test_name: str, diagnostics: list[Diagnostic])  — same names as BdRateResult (chapter 06 §6.5)

# --- plugins / environment ---
ovt.plugins.list() -> list[PluginInfo]; ovt.plugins.add_path(dir); ovt.plugins.set_default(codec, id); ovt.plugins.install_codec_pack(dest=None)
ovt.cache.dir() -> str; ovt.cache.set_dir(path); ovt.cache.clear(**filters); ovt.cache.report() -> dict
ovt.set_threads(n); ovt.set_log_level("warn"); ovt.set_logger(callable)
ovt.doctor() -> dict
```

**Zero-copy rule.** `CellGrid` vectors, `Picture` planes and analysis planes are exposed through the buffer protocol (`py::buffer_info`) on a holder object that keeps the owning `ovt_Buffer`/`ovt_Picture` alive as long as any numpy view references it (pybind11 `keep_alive` + `py::capsule` destructor calling `ovt_buffer_free` / `ovt_picture_release`; D4 b — the picture holds its own reference, so a view outlives any later `Decoder.__next__()` safely). Arrays are `writeable=False`. A copy is made only when the user calls `np.array(view)` or `.copy()`. Strided planes use `strides=(stride_bytes, sample_bytes)`. **Analysis planes** (`FrameAnalysis.plane()`, #1243) are the exception to "alive as long as any view references it": the C API keeps `ovt_analysis_plane()` memory only until the next `ovt_analysis_frame()`/`ovt_analysis_range()` call of the session and no C function pins it, so `plane()` stays zero-copy and the session's next analysis call **refuses** (raises) while any view of this session is alive. The live count sits on the view's base holder, so slices, `np.asarray`, `.T`, `memoryview` and `.view()` count until the last one dies and `.copy()` does not; `plane()` and every call that can reclaim planes are serialised on the session's busy flag and the live-view check runs after the flag is taken (so `plane()` raises "busy" inside a native `analyze_range` call); the error names the number of live views and the fixes (`del` the view, `.copy()`, clear IPython's output history or `gc.collect()` for a cycle; the check may run `gc.collect()` once before raising). `for fa in s.analyze_range(a, b): y = fa.plane()` therefore raises on the second iteration: write `y = fa.plane().copy()` or `del y` at the end of the body. Closing (`__exit__`, `__del__`, explicit `close`, `Stream`/`Container` close) never raises: with live views the native `ovt_analysis_close()` is deferred until the last holder releases the session. `fa.grid.*` views are unaffected (caller-owned FrameAnalysis buffer). A pinning C API (`ovt_analysis_plane_retain`/`_release`) that would lift the restriction is a future spec question for the Fable reviewer.

**Thread rule.** The GIL is released (`py::gil_scoped_release`) around every C call that takes an `ovt_Job*`; progress callbacks re-acquire it. A `Stream` MUST NOT be used from two Python threads concurrently (same as the C rule); the Python layer enforces this with a non-blocking lock and raises `RuntimeError("Stream is busy in another thread")`.

**Security (§0.7 rule 8).** The package never calls `eval`/`exec`/`pickle.loads` on data from files; `normalize` dictionaries are validated against the JSON Schema in `docs/schema/normalization.json` before being passed to C.

### 12.4.3 Example scripts (shipped in `python/examples/`, run by the `python-test` CI job against the `fast` corpus subset of chapter 14 §14.2.4)

**`plot_qp_map.py` — QP heat map of one frame with matplotlib**

```python
import sys, ovt, numpy as np, matplotlib.pyplot as plt
with ovt.open(sys.argv[1]) as c:
    s = c.video
    fa = s.analyze(int(sys.argv[2]), planes=["recon"])
    qp = fa.grid.qp                      # (cells_h, cells_w) int16 view; -1 = n/a
    luma = fa.plane("recon", 0)          # (H, W) uint8/uint16 view
fig, ax = plt.subplots(1, 2, figsize=(14, 5))
ax[0].imshow(luma, cmap="gray", vmin=0, vmax=(1 << fa.frame.bit_depth_luma) - 1); ax[0].set_title(f"frame {fa.frame.id.display_index} luma")
im = ax[1].imshow(np.ma.masked_less(qp, 0), cmap="viridis", interpolation="nearest", extent=(0, luma.shape[1], luma.shape[0], 0))
ax[1].set_title(f"QP ({fa.plugin_id})"); fig.colorbar(im, ax=ax[1]); plt.savefig("qp_map.png", dpi=150)
```

**`export_yuview.py` — YUView statistics CSV for a frame range**

```python
import sys, ovt
with ovt.open(sys.argv[1]) as c:
    s = c.video
    first, last = map(int, sys.argv[2].split("-"))
    ovt.export_yuview_csv(sys.argv[3], s.analyze_range(first, last))   # one exact file: header once, then rows grouped by POC (#1239)
print("open the decoded YUV in YUView and add", sys.argv[3], "as statistics file")
```

**`batch_vmaf.py` — batch VMAF/PSNR with pandas**

```python
import glob, sys, ovt, pandas as pd
ref = sys.argv[1]; dists = sorted(glob.glob(sys.argv[2]))
results = ovt.metrics.run(ref, dists, metrics=["psnr", "vmaf"], models=["version=vmaf_v0.6.1", "version=vmaf_v0.6.1neg"],
                          normalize={"scale": "ref", "filter": "bicubic"}, progress=lambda p: print(f"\r{p.stage} {p.fraction:.0%}", end="", file=sys.stderr))
rows = [{"distorted": r.distorted, "metric": r.descriptor.id, "model": r.model, **{k: v[0] for k, v in r.pooled.items()}} for r in results]
df = pd.DataFrame(rows); print(df.pivot(index="distorted", columns=["metric", "model"], values="mean").round(3))
for r in results:
    if r.descriptor.id == "vmaf": open(f"{r.distorted}.{r.model}.json", "w").write(r.to_vmaf_json(fps=r.fps))
```

### 12.4.4 Requirements

The Python package's requirements are rows FR-API-007, FR-API-008, FR-API-010 and FR-API-101 … FR-API-106 of the chapter table §12.1.1 (D1: requirement ids live only in chapter 04).

---

## 12.5 Scripting from the GUI (optional, phase 4)

These items are **optional** (MAY) and MUST NOT block any phase exit criterion.

1. **"Copy as command" (SHOULD, phase 2).** Every GUI panel that shows a result produced by a C API call offers a context-menu item that copies the equivalent `ovt` command line (e.g. selecting frame 1234 in the picture panel with the QP overlay active → `ovt analyze clip.mp4 -t 0 --frame 1234 --fields qp --format json`). This is cheap (the GUI already holds all parameters) and is the main bridge to scripting.
2. **"Open in terminal with this frame" (MAY, phase 4).** macOS: opens Terminal.app/iTerm via `open -a` with a shell script that `cd`s to the file's directory and pre-types the command; Linux: `$TERMINAL` or `x-terminal-emulator`; ChromeOS/Android: copies to clipboard instead (no terminal). Setting `gui.terminal_command` in chapter 11's settings.
3. **Python console panel (MAY, phase 4).** An embedded CPython (linked `libpython3`, same ABI as the wheel) running `ovt` *in-process* against the already open `Container`, exposing `app.container`, `app.stream`, `app.frame` (current display index), `app.selection` (block id) and `app.show(ndarray)` (displays a numpy plane in a picture panel). Runs on a dedicated thread; the console only touches core handles through the jobs pool (§0.7 rule 2). Requires `OVT_BUILD_GUI_PYTHON=ON`; **off by default** in official builds until the sandboxing of user scripts (§0.7 rule 8 — scripts are user code, so this is about not corrupting GUI state, not security) is specified in chapter 11. Not built on Android.

---

## 12.6 Work items

Phase numbering follows §0.8. "CLI skeleton" items are prerequisites for every `ovt` subcommand; each subcommand WI depends on the corresponding core module WI from chapters 07/08/09 (named there as WI-1.1xx container, WI-1.2xx syntax/index, WI-2.2xx plugins, WI-3.3xx metrics; the exact numbers are bound by the roadmap chapter 16).

### WI-1.500 — CLI skeleton with CLI11, global options, exit codes, envelope writers
**Goal:** Produce the `ovt` executable with all global options of §12.1.2, exit-code mapping of §12.1.3 and the `json`/`fb`/`csv`/`text` writers of §12.1.4, with no subcommands yet except `--version` and `completion`.
**Depends on:** WI-0.000 (repo skeleton), WI-0.083 (FlatBuffers schemas compiled).
**Produces:** `cli/CMakeLists.txt` (target `ovt_cli`, output name `ovt`), `cli/src/main.cpp`, `cli/src/app.h/.cpp` (global option struct `ovt::cli::Globals`), `cli/src/output/{json_writer,fb_writer,csv_writer,text_writer}.h/.cpp`, `cli/src/exit_codes.h`, `cli/tools/gen_completions.cpp` (build-time generator; it writes `ovt.bash`, `ovt.zsh` and `ovt.fish` into the build tree's generated-code root `build/<preset>/generated/completions/` (chapter 13 §13.2.3 generated-code rule), not into the repository, and they are embedded into the binary), `cli/tests/test_globals.cpp`. No schema file: `CliEnvelope` lives in `core/schema/ovt_model.fbs` (chapter 06 §6.3).
**Interface:** §12.1.2, §12.1.3, §12.1.4, `CliEnvelope` table.
**Steps:**
1. Add CLI11 to `vcpkg.json`; create `ovt_cli` target linking `ovt_core`, `fmt`, `flatbuffers`; set GPL-3.0-or-later SPDX headers.
2. Implement `Globals` parsing with env-var fallbacks and precedence rule; `--format` default by `isatty(STDOUT_FILENO)`.
3. Implement `ExitCode from_status(ovt_status)`; install a SIGINT/SIGTERM handler that sets an atomic flag and calls a registered cancel hook (`ovt::cli::set_cancel_hook(fn, arg)`; the first command that creates an `ovt_Job` registers `ovt_job_cancel` there — WI-1.502/WI-1.505, since `ovt_Job` is WI-1.512's); second signal → `_exit(130)`.
4. Implement the `fb` stream writer (magic + size-prefixed buffers with identifiers), refusing to write to a TTY without `-o`.
5. Implement the generic JSON envelope writer with a hand-written envelope whose `result` member is supplied as a callback that writes one JSON value (`JsonWriter::raw()` takes the text of `ovt_fb_to_json` once WI-0.088 exists); `--pretty`.
6. Implement CSV writer (RFC 4180 quoting) and text table helper (`ovt::cli::Table` with column alignment and SI formatting).
7. Implement `--version` (text and JSON) and `completion`: CLI11 has no completion generator, so `cli/tools/gen_completions.cpp` links the parsing library (`ovt_cli_lib`), walks the `CLI::App` tree (subcommands, options, `IsMember` choices, alias flags) and writes the three scripts; run as a CMake custom command, output embedded via `configure_file`/`xxd`-style string constants.
8. Wire the stderr logger (`ovt_set_logger`) honouring `--log-level` and `--color`; implement `--progress` TTY and JSON Lines modes as `ovt::cli::ProgressReporter`; the first command that runs a job connects it to `ovt_job_set_progress_callback` (WI-1.502/WI-1.505).
**Acceptance tests:**
1. Given no args, When `ovt`, Then exit 2 and stderr ends with `See 'ovt --help'.`.
2. Given `ovt --version --format json`, Then stdout is valid JSON with keys `ovt, core, api, build, features, third_party, plugins` (the last two added by WI-1.515, #1369).
3. Given `ovt --format fb --version` on a TTY, Then exit 2 with message `refusing to write binary to a terminal; use -o`.
4. Given `OVT_LOG_LEVEL=trace ovt --log-level error --version 2>err.txt`, Then `err.txt` is empty (flag wins over env).
5. Given `ovt completion zsh`, Then output begins with `#compdef ovt`.
**Size:** M.
**Notes / pitfalls:** Alias flags (`--json`, `--text`, …, §12.2.0) are registered as CLI11 options bound to the same variable with `->excludes()` against their canonical form only where the two could carry different values. CLI11 treats `-` as a positional, not a flag — register it explicitly. Never `exit()` from inside a signal handler; only set an atomic flag and call `ovt_job_cancel` (which is async-signal-safe by construction: it only stores an atomic). Disable CLI11's automatic `--help-all` to keep `--help` under 50 ms.
### WI-1.501 — JSON Schema generation from FlatBuffers schemas
**Goal:** Generate `docs/spec/schemas/*.schema.json` (JSON Schema draft 2020-12) for every root table and the CLI envelope so that consumers can validate `ovt` JSON output (chapter 04 FR-CLI-002).
**Depends on:** WI-1.500.
**Produces:** `tools/fbs_to_jsonschema.py`, `docs/spec/schemas/ovt-cli-1.schema.json`, `docs/spec/schemas/<Table>.schema.json`, CMake custom target `ovt_json_schema` (and `ovt_json_schema_check`), test `cli/tests/test_schema_validate.py`. Per-subcommand result rules that admit CLI-only members are added by the subcommand's WI in the same PR as the CLI change, with `docs/spec/schemas/` regenerated (`--check` clean): `probe` by WI-1.503 (#829) and `syntax` by WI-1.504 (`raw_hex`, `rbsp_hex` strings and `epb_positions` integer array on `Unit` and on the `SyntaxNode` result, #824).
**Interface:** §12.1.4 JSON mapping rules.
**Steps:** 1. Run `flatc --jsonschema` for each `.fbs`; 2. post-process: enums as string names, `ulong`/`long` as `oneOf[integer,string]`, `[ubyte]` as `array` of `integer` (the hash-like fields of §12.1.4 as hex `string`), floats allowing the strings `nan`/`inf`/`-inf`, each of the five nested fields as `anyOf` over its extension tables plus the plain byte-array form, pinned to the exact table by an `if`/`then`/`else` on the sibling `*_type` (the §12.1.4 printer rules; not `oneOf`, because extension tables without required fields let one object match several candidates, PR #668), a permissive `result` (`object` or `array`) for `info`, `stats`, `compare`, `hrd` and `models` until their chapters fix a table; 3. write the envelope schema referencing per-command result schemas; 4. add a Python test (`check-jsonschema` package) validating `ovt info/probe/syntax/frames/index` outputs for every mini-corpus file.
**Acceptance tests:** 1. Given every MP4 of the `fast` corpus subset (chapter 14 §14.2.4), When `ovt probe f -f json` is piped into `check-jsonschema` (pinned in `tools/requirements.txt`, which this WI extends) with the schema `docs/spec/schemas/ovt-cli-1.schema.json`, Then the output validates (the test `cli/tests/test_schema_validate.py::test_ovt_json_output_validates_over_fast_mp4_corpus` runs `probe`, `info`, `syntax`, `frames` and `index` over those files and skips a command that exits 2 with `CLI-0001` because its WI has not merged; each of WI-1.502 to WI-1.506 is covered by this test as soon as its command exists, with no new dependency edge). 2. Given a change to `ovt_model.fbs` without regenerating, When the CI target `ovt_json_schema_check` builds, Then CI target `ovt_json_schema_check` fails with a diff.
**Size:** S.
**Notes / pitfalls:** `flatc --jsonschema` emits `integer` for 64-bit; override. Keep the generated files committed so the docs site needs no build step. **Status:** landed in WI-1.501; regenerated for the settled JSON forms (#285, #493) in PR #668: `[ubyte]` as integer arrays, the hash-like fields as lowercase hex, nested tables in place under their own key (no `*_decoded`, no `null`), `bool` also accepting an integer 2 to 255, and `Block.ext` candidates `AvcSubMb` and `HevcCtu`.
### WI-1.502 — `ovt info`
**Goal:** Implement §12.2.1.
**Depends on:** WI-1.500, WI-1.217 (`TrackInfo`), WI-1.121 (index), WI-1.223 (HDR metadata view).
**Produces:** `cli/src/cmd/info.cpp`, `cli/tests/test_info.cpp`, golden files `cli/tests/golden/info/*.json`.
**Interface:** §12.2.1 output JSON; `ovt_container_track_info`, `ovt_stream_color`, `ovt_stream_index_summary`.
**Steps:** 1. Register subcommand and flags; 2. open file/container; collect tracks via `ovt_container_track_info`; 3. read `TrackInfo.codec_string` (rules: chapter 08 §8.1.3; e.g. `avc1.64001F`, `hvc1.2.4.L153.B0`, `av01.0.08M.10`); 4. with `--full`, build index via cache and attach summary (`ovt_stream_index_summary`, WI-1.125; `OVT_E_UNSUPPORTED` → omit `index_summary` and raise `CLI-0012`), and read `tracks[].color` through `ovt_stream_color` (`OVT_E_UNSUPPORTED` → omit `color` and raise `CLI-0012`, #783); 5. text renderer; 6. golden tests over the mini corpus.
**Acceptance tests:** 1. Given `syn_h265_main10_pq_hdr.mp4` (chapter 14 §14.3.3 recipe 10), When `ovt info -f json` runs, Then `result.tracks[0].color.transfer == 16` once `ovt_stream_color` returns data (the line is run and recorded by WI-1.240a, which implements `ovt_stream_color`, #1356; until then the WI-1.502 test asserts that `tracks[0]` has no `color` and stderr carries `CLI-0012`, #783). 2. Given any 1-hour file, When `time ovt info f`, Then ≤ 200 ms. 3. Given `-f csv`, When `ovt info` runs with it, Then exit 2.
**Size:** S.
**Notes / pitfalls:** Do not touch `mdat`; `bitrate_bps` for fragmented files comes from `sidx`/`trun` sums, not from `mdat` size. AT1 (`color`) and the `--full` `index_summary` are handed off to WI-1.223 part b (`ovt_container_hdr_metadata`) and WI-1.125 (`ovt_stream_index_summary`); WI-1.502 ships with the omit-plus-`CLI-0012` behaviour of §12.2.1 (coordinator ruling 2026-11-22, #783). AT1 is closed by WI-1.240a acceptance test 8 (#1356).
### WI-1.503 — `ovt probe`
**Goal:** Implement §12.2.2 including `--expand`, `--samples`, `--fragments`, `--hdr`, `--edits`, `--enc`, `--brands`, `--bytes`, `--validate`/`--validate-level`, `--list-diagnostics`, `--demux-check`, flattened CSV and text tree (phase-4 flags `--representation`, `--tr101290` are wired by WI-4.210/WI-4.207).
**Depends on:** WI-1.502, WI-1.204 (lazy expansion), WI-1.224 (validation driver), WI-1.235 (container probe hooks).
**Produces:** `cli/src/cmd/probe.cpp`, `cli/src/output/tree_flatten.cpp`, `cli/tests/test_probe.cpp`, golden `cli/tests/golden/probe/*.{json,txt,csv}`.
**Interface:** `ContainerTree`, `ovt_container_expand(_all)`, `ovt_container_sample_table`, `ovt_container_fragments`, `ovt_container_hdr_metadata`, `ovt_container_encryption`, `ovt_container_validate`, `ovt_container_list_diagnostics`, `ovt_container_bytes` (§12.3.7).
**Steps:** 1. Flags and `--expand` selector parser (`all|none|N|fourcc,...`); 2. expansion driver (depth-limited DFS calling `ovt_container_expand`); 3. derived-view flags; 4. text tree renderer with the exact line format of §12.2.2 (FullBox `vN f=0x…`, dates decoded for `creation_time`); 5. flattened CSV with `path`; 6. `--offset` subtree selection; 7. golden tests vs. MP4Box `-diso` oracle as described in chapter 14.
**Acceptance tests:** 1. Given corpus file `syn_mp4_frag` (chapter 14 §14.3.3; a DASH segment set, so the test runs on the init segment concatenated with the media segments in manifest order, as recipe 21 does, #829), When `--fragments -f csv`, Then row count equals number of `moof` boxes. 2. Given `--expand 1`, When `ovt probe` runs with it, Then no box deeper than level 1 has `fields`. 3. Given corpus file `syn_h265_main10_pq_hdr_mismatch` (`mdcv` ≠ SPS VUI), When `--hdr`, Then `hdr[0].box_vs_bitstream_mismatch == true` and `hdr[0].diagnostics` carries a `CNT-50xx` code (#829). 4. Given any corpus file run twice, When `ovt probe -f json` runs on it both times, Then identical bytes. 5. Given `ovt probe --list-diagnostics -f csv`, When it runs, Then one row per entry of the `DiagnosticRegistry` buffer of `ovt_container_list_diagnostics` (every `diag_codes.inc` code once, in file order, with severity, message template and spec reference; that the rows cover every `CNT-*` code of chapter 08 §8.5 is WI-1.234 AT1, #763) and exit 0 without an input file.
**Size:** M.
**Notes / pitfalls:** `--expand all` on a 4-hour fragmented file produces hundreds of thousands of `moof`/`trun` boxes; stream the JSON writer (do not build a DOM). Sample tables with `--samples` default `all` must warn above 100k rows. Split per §16.2.6 (#829): part a the box tree, `--expand` and `--offset` (AT2, AT4); part b `--tracks`, `--fragments`, `--list-diagnostics`, `--bytes` and the result-shape schema change (AT1, AT5); part c the remaining views, AT3 and the MP4Box `-diso` parity step. A view the core cannot produce yet is left out with a `CLI-0012` Info. `--validate`'s tree-scan fallback over the expanded tree is interim: WI-1.224g replaces it with `ovt_container_validate`'s list (#1485).
### WI-1.504 — `ovt syntax` with `--trace`
**Goal:** Implement §12.2.3 including the trace text format §12.2.3.1.
**Depends on:** WI-1.500, WI-1.106 (trace-line writer), WI-1.130 (`ovt_stream_unit_syntax`, `ovt_stream_unit_bytes`), WI-1.121.
**Produces:** `cli/src/cmd/syntax.cpp`, `core/src/syntax/trace_writer.cpp` (implements `ovt_syntax_trace`), `cli/tests/test_syntax.cpp` (the `--trace` vs `trace_headers` golden comparison and its normaliser are WI-1.126's, #842).
**Interface:** `ovt_stream_unit_syntax`, `ovt_stream_unit_bytes`, `ovt_syntax_trace`.
**Steps:** 1. Flags and filters (`--unit/--frame/--type/--sei/--parameter-sets/--diagnostics-only/--filter/--fields/--all-units`; the `--filter` expression evaluator over `SyntaxNode` trees lives in `cli/src/syntax_filter.cpp`); 2. list mode CSV/JSON; 3. tree mode; 4. `--hex` with hex dump (16 bytes/row, offset, ASCII column) and EPB markers (`*` after an EPB byte); 5. trace writer with the column spec. The golden comparison of `ovt syntax --trace` against the committed `trace_headers` goldens is WI-1.126 step 5 (#842); this WI's trace layout is covered by its unit tests (each rebuilt bit string against the unit's bits).
**Acceptance tests:** 1. Given HEVC conformance stream, When `--type SPS -f json`, Then `result.units[0].header` has a descendant node named `sps_video_parameter_set_id` (it is a grandchild: `header` is the `nal_unit` node whose children are `nal_unit_header` and `seq_parameter_set_rbsp`, WI-1.106 root rule, #825). 2. Given `--unit 3 --hex` on an H.26x stream and on the AV1 seed, When `ovt syntax` runs with it, Then `rbsp_hex` has fewer bytes than `raw_hex` iff `epb_positions` is non-empty (for AV1 the two are equal, #824). 3. Given `--trace`, When `ovt syntax` runs with it, Then every line starts with `[ovt]`.
**Size:** M.
**Notes / pitfalls:** Bit offsets in the trace are RBSP-relative (§0.1 rule 9); do not convert to file offsets. For slice headers the active SPS/PPS must be the one active *at that unit*, not the last one in the stream.
### WI-1.505 — `ovt index`
**Goal:** Implement §12.2.4 with cache integration and summary.
**Depends on:** WI-1.500, WI-1.121, WI-1.125 (index), WI-0.091 (cache).
**Produces:** `cli/src/cmd/index.cpp`, `cli/tests/test_index.cpp`, `cli/tests/perf/index_1h_1080p.sh`.
**Interface:** `ovt_stream_build_index`, `ovt_stream_index_summary`, `ovt_cache_*`.
**Steps:** 1. Flags; 2. cache control (`--rebuild`, global `--no-cache`); 3. summary derivation (`gops[]`, histograms); 4. `fb` output; 5. perf test script asserting ≤ 3 s on the reference machine (recorded, not gating in CI; chapter 14).
**Acceptance tests:** 1. Given a file indexed once, When run again, Then the second run reads the cache (log line `cache hit`) and is ≥ 5× faster. 2. Given `--summary -f json`, When `ovt index` runs with it, Then `result.frames` is absent and `result.summary.frames` equals `ovt frames f --order decode -f csv | wc -l` − 1 (every decoded frame, hidden AV1 frames included; the display-order count equals `result.summary.shown`; #1174).
**Size:** S.
**Notes / pitfalls:** `--with-units` JSON for a 1-hour stream is hundreds of MB: stream the writer; never build a DOM. `--validate` runs after the cache lookup so a cached index is validated too. #1174 (Reviewer D, 2026-12-21): result shape (`summary`, `gops[]`, `refgraph[]` as CLI-only members), default-track-only cache scope, `frames` vs `shown`, `CLI-0006` for the derived views with `-f fb`, and `--with-headers` over every `Unit` record are as §12.2.4 now says; the `IndexStreamIndex` envelope shape is generated by `tools/fbs_to_jsonschema.py` in PR #1176.
### WI-1.506 — `ovt frames`
**Goal:** Implement §12.2.5.
**Depends on:** WI-1.505.
**Produces:** `cli/src/cmd/frames.cpp`, `cli/tests/test_frames.cpp`, golden CSVs.
**Interface:** `FrameInfo`, column list §12.2.5.
**Steps:** 1. Column registry with names → extractor lambdas (`bit_depth` = luma, `chroma_format` = `FrameInfo` code, `first_unit_offset` = `units[0].file_span.offset`, #1212); 2. `--columns` ordering, unknown name `CLI-0001` naming the column; `--columns`/`--stats` with `-f json|fb` → `CLI-0006`; 3. `--refs` joins in CSV; in `json`/`fb` `declared_refs`/`dpb_after` present only with `--refs`, else absent; 4. `--stats` running columns per §12.2.5: `cum_bytes` = decode-order running sum over the whole stream (independent of `--order`/`--frames`), `bitrate_window_bps` = `8 × Σ size_bytes` over `(pts − W, pts]` of the whole stream, `W` = 1 s in `timebase`, empty cell without a time base or valid `pts`; `fb` output = `OVTE` envelope then standalone `FrameInfo` records with identifier `"OVTF"`; 5. decode/display order handling incl. hidden frames; 6. golden tests.
**Acceptance tests:** 1. Given AV1 stream with hidden frames, When `--order decode -f csv`, Then rows with `shown=0` have `display_index=-1`. 2. Given `--columns type,size_bytes`, When `ovt frames` runs with it, Then CSV header is exactly `type,size_bytes`.
**Size:** S.
**Notes / pitfalls:** Hidden AV1 frames have `display_index = -1`; sorting by display index must keep them stable at the end of decode order (`--order decode` is the only order that lists them). #1212 (Fable reviewer, 2026-12-22) settled `OVTF`, the `--stats` definitions (`cum_bytes` in decode order so both orders give the same value for a frame), the column semantics and the `--columns`/`--stats` exclusion with `json`/`fb`; no `.fbs` and no public C header change, WI-1.506 stays CLI-only. The `ovt dump --diff` loader (#1199) may map `OVTF → FrameInfo` when WI-1.507b wants it; not required.
### WI-1.507 — `ovt dump` (part a, §16.2.6, #1189)
**Goal:** Implement §12.2.6 for `--stage recon` (playback path) with the Y4M/YUV writers and MD5: `--container y4m|yuv` and the `--raw`/`--y4m` shorthands, `--bitdepth`, `--crop`/`--no-crop`/`--coded-size`, `--plane`, `--frames`/`--seek`, `--md5`/`--md5-file` with the sequence MD5, `DumpManifest` in text/json/fb, the `--time` members, the `decode` alias and the §12.2.0 alias spellings; `--sw` default, `--hw`. `--diff`, PNG output and the manifest-only views are WI-1.507b; non-recon stages are enabled by WI-2.521.
**Split (§16.2.6, #1189):** the full grammar is about 2 500 lines; part a (this block) is the recon dump path; part b (WI-1.507b, below) is `--diff` over a new C entry point, part c (WI-1.507c) the manifest-only views and PNG output, part d (WI-1.507d) `--no-film-grain` (#1199 split b/c/d; `--order decode` moved to WI-2.521). Flags of the other parts are not registered by part a (`CLI-0001`). WI-1.507 is Done only when parts a, b, c and d are.
**Depends on:** WI-1.505, WI-2.171 (playback decoder — a phase-1 deliverable, §16.3 of the roadmap (`16-roadmap-and-work-items.md`)).
**Produces:** `cli/src/cmd/dump.cpp`, `cli/src/output/y4m_writer.cpp`, `cli/src/output/framemd5.cpp`, `cli/tests/test_dump.cpp`.
**Interface:** `ovt_decoder_*`, `ovt_Picture` (`ovt_picture_release` after each frame), `DumpManifest`; §12.2.6 output routing, Y4M header and `--frames` rules (#1189). Part a does not touch `core/include`.
**Steps:** 1. Flags of part a; 2. software decoder forced unless `--hw`; `--stage` other than `recon` exits 4 with one Error `CLI-0012`, `--plugin` accepted and ignored; 3. Y4M header per §12.2.6 (FFmpeg `yuv4mpeg` chroma tags, `Ip`, `A0:0`, `XCOLORRANGE=`, `XCSITING=` when known, `F` from the first two pts else `25:1`; mixed depths written at the luma depth; mid-stream format change → exit 4, `CLI-0009`); 4. bit-depth conversion; 5. framemd5-compatible digest over the bytes written for the frame, sequence MD5 over all of them in output order; 6. manifest and output routing (`-o <file>`, `-o -`, `--md5` alone; neither → `CLI-0006`); 7. test: `ovt dump` MD5 equals `ffmpeg -f framemd5` for every mini-corpus file.
**Acceptance tests:** 1. Given `hevc_main10.mp4`, When `ovt dump --md5`, Then md5 list equals `ffmpeg -i f -f framemd5 -`. 2. Given `--bitdepth 8` on 10-bit, When `ovt dump` runs with it, Then Y4M header has `C420jpeg`/`C420` and file size halves.
**Size:** M.
**Notes / pitfalls:** ffmpeg framemd5 of >8-bit uses little-endian 16-bit samples and cropped planes; match exactly. Y4M has no chroma-siting field; write `XCSITING=` extension. With the defaults (`--crop`, native depth, all planes) the hashed bytes are the ffmpeg framemd5 layout, which is what acceptance test 1 compares; `DumpOutput.path`/`container` are `""` when no picture file is written (both strings in the schema, no schema change; #1189). Carries `SPEC-ASSUMPTION(#1189)` until spec-amendment pass 78 folded the ruling.
### WI-1.507b — `ovt dump --diff` (part b of WI-1.507, §16.2.6, #1189, #1199)
**Goal:** `--diff <A> <B>` of §12.2.6 over the new C entry point `ovt_fb_structural_diff` (§12.3.8) and the CLI record loader (`.fa`, `.fa.zst`, `.index.fb`, `.json` exports and envelopes, `fb` streams); `-f fb` excluded (`CLI-0006`). No schema change, no `libovt-render`. PNG output and the manifest-only views are WI-1.507c, `--no-film-grain` WI-1.507d, `--order decode` WI-2.521 (#1199).
**Depends on:** WI-1.507, WI-0.085 (canonical builder and `ovt::model::structural_diff()`).
**Produces:** `ovt_fb_structural_diff` in `core/include/ovt/syntax.h` and `core/src/model/canonical.cpp` (or a sibling), its `core/ovt_core.map` export, `core/tests/api/fb_structural_diff_test.cpp`; `--diff` and the record loader in `cli/src/cmd/dump.cpp`, `cli/tests/test_dump_diff.cpp`; the `DumpDiff` CLI-only shape in `tools/fbs_to_jsonschema.py`.
**Interface:** `ovt_fb_structural_diff` (§12.3.8; exact signature, error mapping and the `a`/`b` renderings there), `ovt_json_to_fb` (JSON exports), the §12.2.6 `--diff` input detection and exit codes.
**Steps:** 1. `ovt_fb_structural_diff`: verify both buffers (`OVT_E_CORRUPT`/`API-0003`), check `root_type` and `file_identifier` (`OVT_E_INVALID_ARG`), canonicalise, diff, write the compact JSON with `structural_diff()`'s own value renderings as `a`/`b` (a structured overload in `canonical.hpp` is internal, D22); export it, guard call first statement (`tools/check_c_api.py`), `api_example.c` untouched; 2. record loader per §12.2.6 (JSON/envelope, zstd, `fb` stream, bare record by identifier; `CLI-0009` exits 3/4; root-type mismatch → the single `root_type` difference, exit 8); 3. `--diff`: call the entry point, `text` one line per difference, exit 8 when non-empty; `-f fb` → `CLI-0006`; `DumpDiff` in the generated envelope schema; 4. tests, including the §12.2.6 `--diff` example (`grid.qp[5]: 26 != 27`).
**Acceptance tests:** 1. Given two edits of `core/tests/golden/tiny16_hevc.fa` setting `grid.qp[5]` to 26 and 27 (the fixture's own value is 32, WI-0.085 AT2), When `ovt dump --diff a b` runs, Then exit 8 and `text` prints exactly one line `grid.qp[5]: 26 != 27`; Given identical records, Then exit 0 and `result.differences` is empty. 2. Given a `FrameAnalysis` and a `StreamIndex` record, When `ovt dump --diff a b -f json` runs, Then exit 8 and `result.differences` is exactly `[{path: "root_type", a: "ovt.fb.FrameAnalysis", b: "ovt.fb.StreamIndex"}]`; Given `--diff a b -f fb`, Then `CLI-0006`, exit 2.
**Size:** M.
**Notes / pitfalls:** public C header change (`ovt/syntax.h`): Fable reviewer, additive (no `OVT_API_VERSION` major bump, §12.3.2). About 900 lines; the full former part b was past the §16.2 cap (#1199). Carries `SPEC-ASSUMPTION(#1199)` until spec-amendment pass 80 folded the ruling. A split, not a narrowing: WI-1.507 is Done only when parts a, b, c and d are (§16.2.6).
### WI-1.507c — `ovt dump` manifest-only views and PNG output (part c of WI-1.507, §16.2.6, #1199)
**Goal:** `--info`, `--pixel`, `--histogram` with the `DumpManifest`/`DumpOutput` members they need, and `--png`/`--png16`/`--range` with `libovt-render` linked into the CLI (§12.2.6).
**Depends on:** WI-1.507, WI-1.412 (PNG export, reused by the CLI writer).
**Produces:** the `--info`/`--pixel`/`--histogram` members in `core/schema/ovt_model.fbs` (`DumpManifest`/`DumpOutput`), their chapter 06 §6.3 mirror and the regenerated `docs/spec/schemas`; the part-c flags in `cli/src/cmd/dump.cpp`, `cli/src/output/png_writer.cpp`, `cli/tests/test_dump_views.cpp`.
**Interface:** `DumpManifest` members `info:[DumpFrameInfo]`, `pixels:[DumpPixel]`, `histograms:[DumpHistogram]` with the `ColorDescription` table (FlatBuffers schema change, additive within `schema_version` 1: owner approval per CLAUDE.md §2 rule 3, Fable reviewer; #1223 item 1 fixes the shapes), `ovt render` defaults for `--png` (§12.2.18), `ExportKind::SdrPng8`/`HdrPng16` of chapter 10 §10.8, `libovt-render` offscreen PNG.
**Steps:** 1. Schema members (ids appended), §6.3 mirror, §12.2.17 row, regenerated schema JSON; a unit test fills every `ovt_ColorDescription` member with a distinct value and reads each back from the table; 2. `--info`, `--pixel`, `--histogram` (manifest-only without `-o`; `text` lines, `CLI-0001`/`CLI-0012` cases of §12.2.6); 3. `--png`/`--png16`/`--range` through `libovt-render` (one renderer per run, exit-4 `CLI-0012` when unavailable, `OVT_CLI_WITH_RENDER_PROBE` gate, `-o` pattern rule, PNG file-bytes md5); 4. tests.
**Acceptance tests:** 1. Given `--info --frames 0-9` and no `-o`, When `ovt dump` runs, Then nothing is written to disk and the manifest carries ten `info` records. 2. Given a 10-bit PQ clip, When `ovt dump --png --frames 0 -o f_{display_index}.png` runs, Then the PNG equals, byte for byte, the `libovt-render` offscreen PNG of the same frame rendered from the test with the §12.2.18 `ovt render` defaults, and `--png16` writes the §10.8 `HdrPng16` export (the comparison against `ovt render` itself is an acceptance test of WI-4.457).
**Size:** M.
**Notes / pitfalls:** the schema change needs the owner's approval when the PR opens (#1199, check-in item). `DumpManifest` before this part has only `outputs`, `decoder_id`, `decoder_version`, `order`, `crop`. A split, not a narrowing (§16.2.6). #1223 (Fable reviewer, 2026-12-22) fixed the table shapes, the `CLI-0006` one-is-required wording, the `text` view lines, the `--pixel`/`--histogram` error codes and the PNG rules; its point 5c (chapter 17 Q17) was answered by the owner on 2026-12-22: the software-Vulkan driver requirement is fine, FR-LNX-007 now lists `dump --png`/`--png16` among the rendering subcommands (lavapipe via `OVT_RENDER_SOFTWARE=1` as the headless route) and there is no CPU-only PNG path; the `SPEC-ASSUMPTION(#1223)` marker at the exit-4 site drops with the fold.
### WI-1.507d — `ovt dump --no-film-grain` (part d of WI-1.507, §16.2.6, #1199)
**Goal:** `--no-film-grain` of §12.2.6 through a new playback-decoder options entry point and a playback ABI capability flag.
**Depends on:** WI-1.507, WI-2.171.
**Produces:** `ovt_DecoderOptions`, `OVT_FILM_GRAIN_APPLY`/`OVT_FILM_GRAIN_SKIP` and `ovt_decoder_open_ex` in `core/include/ovt/decode.h` (§12.3.9), with `ovt_decoder_open`/`ovt_decoder_open_with` re-implemented over `open_ex`; `ovt_PlaybackOpen.open_flags` (`OVT_PLAYBACK_OPEN_NO_FILM_GRAIN`) and `ovt_PlaybackDecoderApi.caps` (`OVT_PLAYBACK_CAP_NO_FILM_GRAIN`) appended in `core/include/ovt/abi/playback_decoder_v1.h` (`OVT_PLAYBACK_ABI_VERSION` stays 1); the host rule and `DEC-PLAY-0003` in `core/src/decode/playback_host.cpp`; `export_side_data |= AV_CODEC_EXPORT_DATA_FILM_GRAIN` in the builtin table and the `ffmpeg` plugin (`Dav1dSettings.apply_grain = 0` for a direct dav1d table), both setting the cap; `core/ovt_core.map`/`.exports` entries; `--no-film-grain` in `cli/src/cmd/dump.cpp`; tests (`core/tests/api`, the playback-table conformance tests with a short-`struct_size` case, `cli/tests`).
**Interface:** §12.3.9 `ovt_DecoderOptions`/`ovt_decoder_open_ex` (error rules there), §12.3.1 rule 7; chapter 07 §7.6.3 playback ABI `open_flags`/`caps` and host rule, §7.9.4 `DEC-PLAY-0003`; §12.2.6 `--no-film-grain` row; chapter 14 §14.5.3 (grain-less references). Ruled in #1207.
**Steps:** 1. `ovt_DecoderOptions`, the two defines and `ovt_decoder_open_ex`; route the two existing open functions through it; exports (`tools/check_c_api.py --write`), guard call first statement, `api_example.c` untouched; 2. ABI members `open_flags` and `caps` (appended, read only when the peer's `struct_size` covers them; header comment on the append-only rule and ignored flag bits); builtin and `ffmpeg` tables set the cap and the libavcodec side-data export; 3. host rule: on AV1 with `OVT_FILM_GRAIN_SKIP` require the cap, else `OVT_E_UNSUPPORTED` + `DEC-PLAY-0003` at open; `prefer_hw = 1` → software AV1 path with the level-2 fallback log, `prefer_hw = 2` → `DEC-PLAY-0003`; 4. `--no-film-grain` in `ovt dump`; 5. tests: AV1 film-grain stream hashes equal the grain-less reference, a table without the capability fails at open, conformance case with a short `struct_size`.
**Acceptance tests:** 1. Given an AV1 stream with film grain, When `ovt dump --md5 --no-film-grain` runs, Then the per-frame MD5s equal the grain-less reference list and without the flag they equal the libaom test-vector hashes. 2. Given a playback table without the capability flag, When `ovt dump --no-film-grain` runs, Then exit 4 with one Error `CLI-0012` `film-grain control is not available: <decoder id> cannot disable film grain`.
**Size:** M.
**Notes / pitfalls:** public C header plus playback ABI flag: Fable reviewer and the owner's approval (CLAUDE.md §2 rule 3). Never apply grain silently when it cannot be disabled: the cap is set only when the AV1 software decoder honours `AV_CODEC_EXPORT_DATA_FILM_GRAIN` (libdav1d, FFmpeg's native av1 decoder); the libaom-av1 wrapper always applies grain, so a libaom-only libavcodec carries no cap and reports `DEC-PLAY-0003` (#1254). WI-1.574b step 3 waits for this part. A split, not a narrowing (§16.2.6).
### WI-1.508 — `ovt extract` (part a, §16.2.6, #1215)
**Goal:** Implement the two C entry points of §12.3.8 behind §12.2.7: `ovt_stream_min_cvs_units` and `ovt_stream_extract` (already declared, exported and stubbed on `main`), with the `UIntList` table their result needs and the core API tests. The `ovt extract` subcommand is WI-1.508b.
**Split (§16.2.6, #1215):** the full item is about 2 300 changed lines; part a (this block, about 900 lines) is the core API, part b (WI-1.508b, below, about 1 400 lines) the CLI subcommand, its tests and the FFmpeg acceptance script. WI-1.508 is Done only when both parts are.
**Depends on:** WI-1.505.
**Produces:** `core/src/index/min_cvs.cpp` (`ovt_stream_min_cvs_units`), `core/src/index/extract.cpp` (`ovt_stream_extract`), `UIntList` in `core/schema/ovt_model.fbs` (§6.3), `core/tests/api/test_api_extract.cpp`.
**Interface:** `ovt_stream_extract`, `ovt_stream_min_cvs_units`, `UIntList`; no header change.
**Steps:** 1. min-CVS algorithm: active VPS/SPS/PPS (or sequence header) at the RAP ≤ target, all units from that RAP to target in decode order, SEI optional; 2. Annex B writer (4-byte start codes, AUD preserved), OBU writer (Section 5 with size fields), IVF writer (32-byte header, 12-byte frame headers) behind `ovt_stream_extract`; 3. API tests: chain start and parameter sets, HEVC RASL, AV1 key-frame chain, `with_sei = 0`, IVF `frame_count`, Annex B framing, invalid arguments and codec/format mismatches.
**Acceptance tests:** AT1 and AT2 of the item are CLI-level and run in WI-1.508b; part a covers them at the API level: 1. Given a frame `N` with a RAP before it, When `ovt_stream_min_cvs_units` runs, Then the unit list starts at that RAP (the RAP before the CRA for an HEVC RASL target) and carries the parameter sets. 2. Given units 0–20 of an AV1 stream, When `ovt_stream_extract(..., ivf)` runs, Then the IVF header `frame_count` equals the number of temporal units written.
**Size:** M.
**Notes / pitfalls:** For HEVC, CRA with leading RASL pictures: when the target lies in RASL frames after a CRA, use the previous RAP. AV1 `show_existing_frame` targets need the referenced frame's chain.
### WI-1.508b — `ovt extract` subcommand (part b of WI-1.508, §16.2.6, #1215)
**Goal:** Implement §12.2.7 as the CLI subcommand over the part-a entry points: selectors, `--to <fmt>`, `--temporal-id`, `ExtractManifest` output.
**Depends on:** WI-1.508.
**Produces:** `cli/src/cmd/extract.cpp`, `cli/tests/test_extract.cpp`, `cli/tests/extract_min_cvs_vs_ffmpeg.sh`.
**Interface:** §12.2.7 grammar, `ExtractManifest`.
**Steps:** 1. Selectors; 2. `--to` framing through `ovt_stream_extract`; 3. `--temporal-id` filter; 4. manifest; 5. tests: extracted min-CVS decodes with FFmpeg and the last frame's md5 equals the full-stream frame md5.
**Acceptance tests:** 1. Given `--frames 1234`, When extracted and decoded by `ffmpeg`, Then the last output frame md5 == frame 1234 md5 from `ovt dump --md5`. 2. Given `--units 0-20 --to ivf`, When `ovt extract` runs with it, Then the IVF header `frame_count` equals the number of temporal units written.
**Size:** M.
**Notes / pitfalls:** `--to <fmt>` is the only spelling of the output framing: the former `--format <annexb|obu|ivf>` alias collided with the global `-f/--format` (#1215 item 2); `--unit` stays as the alias of `--units`.
### WI-1.509 — `ovt cache`
**Goal:** Implement §12.2.13 including `ovt cache import`.
**Depends on:** WI-1.500, WI-0.091, WI-0.092 (cache), WI-0.088 (JSON importer), the C entry points `ovt_json_to_fb` / `ovt_validate_*` of #674 (`import` only).
**Produces:** `cli/src/cmd/cache.cpp`, tests.
**Interface:** `ovt_cache_*`, `CacheReport`.
**Steps:** 1. `list/stats/clear/path` subcommands; 2. confirmation prompt on TTY; 3. filters; 4. `import`: detect record kind by extension/magic, JSON → FlatBuffer via `ovt_json_to_fb`, validate with `ovt_validate_*`, write through `ovt_cache_entry`/`ovt_cache_put_*` (§12.3.14); the entry's `source_hash` comes from the envelope, the `StreamIndex` or the first `PlaneRef.blob_id` (#673). `list/stats/clear/path` ship complete; `import` sits behind the internal seam `cli/src/cmd/record_io.h` until the #674 C entry points land.
**Acceptance tests:** 1. Given an indexed file, When `ovt cache list -f csv`, Then one `index` row. 2. Given `ovt cache clear --yes`, When it runs, Then `stats` shows 0 entries. 3. Given `tiny16_hevc.fa` exported with `ovt analyze --validate -f json`, When `ovt cache import tiny16_hevc.json` runs and the frame is read back with `ovt_cache_get_frame`, Then the bytes equal the original `.fa` (round-trip byte-identical).
**Size:** S.
**Notes / pitfalls:** `import` must validate the JSON against the schema before writing into the cache (a bad import would poison every later read); `clear` requires `--yes` or a TTY confirmation. Report sizes in GiB consistently with the D5 caps (20 GiB desktop / 2 GiB Android).
### WI-1.510 — CLI golden-test harness and determinism check
**Goal:** A CTest harness that runs each CLI example of §12.2 over the `fast` corpus subset (chapter 14 §14.2.4), compares to golden files and runs each command twice for byte identity.
**Depends on:** WI-1.502–WI-1.509 (incl. WI-1.507b/c/d and WI-1.508b).
**Produces:** `cli/tests/golden_runner.py`, `cli/tests/cases.toml` (command, inputs, expected exit, golden path), `cli/tests/CMakeLists.txt`.
**Interface:** FR-CLI-004.
**Steps:** 1. Runner with `--update` mode; 2. determinism loop; 3. CTest registration per case; 4. document in `docs/dev/cli-testing.md`.
**Acceptance tests:** 1. Given all cases, When `ctest -R cli_golden`, Then pass. 2. Given a command whose output contains a timestamp, When the determinism test runs, Then the determinism test fails (verified with a deliberately broken fixture).
**Size:** S.
**Notes / pitfalls:** Golden JSON must be compared after `(u)long`-as-string and float shortest-round-trip normalisation (§12.1.4); the harness masks `elapsed_ms`, the timestamps of cases that declare them, and the release number: `"ovt_version":"<ovt -V>"` is stored and compared as `"ovt_version":"@OVT_VERSION@"` (only that exact value — the `ovt` member of `ovt -V` — so a missing or different version still fails), and one harness check asserts that `ovt -V` is a well-formed SemVer 2.0 string (`^\d+\.\d+\.\d+(-[0-9A-Za-z.-]+)?(\+[0-9A-Za-z.-]+)?$`); `-f fb` cases, whose envelope holds the version in binary, are determinism-only (`golden = false`); and, for `cache path`/`cache stats` only, the cache directory (`OVT_CACHE_DIR` fixed per case and replaced by `@CACHE_DIR@`; determinism-only cases, #1292). Nothing else is masked (#1290).
### WI-1.511 — C API headers, visibility, version script and `api_example.c`
**Goal:** Finalise `core/include/ovt/*.h` as specified in §12.3 with export macros, SONAME, symbol map and the compiled C example.
**Split (§16.2.6, #882):** part a (this block) ships the export lists, the symbol-set checker, the last-error mechanism wired into the existing boundary guards, `api_example.c` and `test_c_api_abi.cpp`; part b (WI-1.511b, below) adds `OVT_NOEXCEPT` to every declaration, sweeps every entry point through `ovt::api::guarded()` and adds the lint, on the same branch after part a and PR #691 merge. Until part b merges the per-call clearing of the last error is partial, as recorded in `ovt/status.h` and the part-a PR body.
**Depends on:** WI-1.130, WI-1.224, WI-1.234, WI-1.512 (the C++ modules whose C API this WI finalises).
**Produces:** all headers of §12.3.1, `core/ovt_core.map`, `core/ovt_core.exports`, `core/tests/api_example.c`, `core/tests/test_c_api_abi.cpp` (static asserts: `sizeof(ovt_Buffer)==16`, `offsetof(ovt_PlaneView, struct_size)==0` for every rule-7 struct, recorded sizes of `ovt_PlaneView`, `ovt_Picture`, `ovt_ColorDescription`), `cmake/OvtExport.cmake`.
**Interface:** §12.3.
**Steps:** 1. Write headers verbatim from §12.3 with `OVT_API` macro (`__attribute__((visibility("default")))`); 2. `-fvisibility=hidden` default for `ovt_core`; 3. version script listing all `ovt_*` symbols; 4. implement thread-local last-error; 5. compile `api_example.c` with `-std=c11 -Wall -Werror -pedantic` as a CTest; 6. ABI check test with `libabigail` (`abidiff --harmless` on a RelWithDebInfo build) against the previous tag in CI (chapter 13 §13.7.1); 7. every exported function body is a `noexcept` wrapper (rule 8) — the lint `tools/check_c_api.py --sources` (chapter 14 §14.8.2) enforces it from WI-1.511b on (#882).
**Acceptance tests:** 1. Given the build, When `nm -D libovt_core.so | grep ' T '`, Then every symbol begins with `ovt_`. 2. Given `api_example.c`, When compiled with a C11 compiler, Then no warnings. 3. Given headers, When included from C++ with `-Wall -Wextra -Werror`, Then no warnings.
**Size:** M.
**Notes / pitfalls:** `ovt_last_error` is thread-local; the GUI calls from many threads. Do not expose `ovt_Picture.opaque` type.
### WI-1.511b — `OVT_NOEXCEPT` on every C declaration, boundary-guard sweep and the `check_c_api.py --sources` lint (follow-up to WI-1.511, §16.2.6)
**Goal:** Make rule 8 compiler- and lint-enforced: every `OVT_API` declaration ends with `OVT_NOEXCEPT`, every definition is spelled `noexcept` and routes through the boundary guard, and `tools/check_c_api.py --sources` fails the build otherwise (#882).
**Depends on:** WI-1.511 (part a), PR #691 (`ovt_container_import_json`/`_validate_json`, which touches the same entry points).
**Produces:** `OVT_NOEXCEPT` in `core/include/ovt/status.h` (§12.3.3) and on every declaration of §12.3.1's headers; the `noexcept` + `ovt::api::guarded()` sweep over every `OVT_API` definition under `core/src/` (about 93 definitions in 11 files); the `--sources` mode of `tools/check_c_api.py`; its CI wiring in the `lint` job; `tools/tests/test_check_c_api.py`.
**Interface:** §12.3.1 rule 8, §12.3.3 (`OVT_NOEXCEPT`, `API-*` registry), `core/src/api/last_error.hpp` (`ovt::api::guarded()`: clears the thread-local last error, runs the body, converts exceptions per the `API-*` rows), chapter 14 §14.8.2.
**Steps:** 1. Add `OVT_NOEXCEPT` to every declaration (headers of §12.3.1) and `noexcept` to every definition; 2. route every non-trivial body through `ovt::api::guarded()`; the exempt set is defined by shape, not by name (#989): a definition is *trivial* when it returns no `ovt_status`, allocates nothing (`new`), throws nothing, has no `try`, and calls nothing but argument-less member functions of the handle and the `ovt::api::` last-error helpers (`delete` of a handle allowed; `ovt/status.h` lists the kinds: accessors, close and free functions that only delete the handle (`ovt_cache_close` and `ovt_cache_entry_release` flush, so they clear on entry; PR #994 review), `ovt_job_cancel`/`ovt_job_is_cancelled` for signal safety, version strings, `ovt_status_string`, the two last-error readers); it is *guarded* when its first statement enters the boundary guard — `return`/`(void)` of `ovt::api::guarded`, `ovt::api::guarded_or` or a file-local wrapper of them, or `ovt::api::clear_last_error();` followed by a trivial rest or by one exception-converting guard (`…guarded…(`, the WI-1.512 job boundary `jobs::run(`, or a `catch (...)` handler calling `record_current_exception`/`status_of_current_exception`); a trivial-shaped function that returns `ovt_status` (a stub, `ovt_check_version`) must still clear on entry, since a status may be paired with `ovt_last_error()`; 3. `tools/check_c_api.py --sources`: for every `OVT_API` definition under `core/src/`, fail unless it is `noexcept` and either trivial or guarded in the sense of step 2; 4. wire the lint into the `lint` job next to the symbol-set check; 5. tests for the lint on fixture sources (a missing `noexcept`, an unguarded body, a trivial getter).
**Acceptance tests:** 1. Given the headers, When `api_example.c` is compiled with `-std=c11 -Wall -Werror -pedantic`, Then no warnings (`OVT_NOEXCEPT` is empty in C). 2. Given the tree, When `tools/check_c_api.py --sources` runs, Then it exits 0, and Given a definition with `noexcept` removed, Then it exits 1 naming the file and line (`tools/tests/test_check_c_api.py`). 3. Given `ovt_file_open` called on a missing path, When `ovt_last_error_json()` is read, Then it carries code `API-0004` with the `IoError` text, and a following successful API call on the same thread clears it (`core/tests/api/last_error_test.cpp`).
**Size:** S.
**Notes / pitfalls:** public C headers under `core/include/` change by one macro per declaration (no ABI change): a Fable reviewer approve is sufficient (Karl's 2026-11-09 ruling). Merge main after #691 before starting the sweep; a definition spelled `noexcept` without the header macro does not compile ("declaration has a different exception specifier").
### WI-1.512 — `ovt_Job` implementation and cancellation plumbing
**Goal:** Implement `ovt/jobs.h` on top of `ovt::jobs::Pool`, with the cancellation-check helper that the later index-building, decoding and container-expansion loops call every ≤ 50 ms (NFR-007).
**Overlap:** this WI also implements `ovt::jobs::Pool` and the `log` module (`core/src/log/`, `ovt/log.h`, `ovt/status.h` strings) because no other WI owns them; scheduled in phase 0 (milestone M0.2). See chapter 16 §16.3.
**Depends on:** WI-0.000 (this WI also implements `ovt::jobs::Pool` and the `log` module; no other WI owns them).
**Produces:** C++ helper headers (D22, §12.3.1 rule 1): `core/include/ovt/cxx/result.hpp` (`ovt::Result<T>`), `core/include/ovt/cxx/jobs.hpp` (`ovt::jobs::{Pool,Cancel,JobHandle}`; `CancelToken` alias; includes `cancel.hpp`), `core/include/ovt/cxx/cancel.hpp` (`struct ovt::Cancelled : std::runtime_error` thrown by `Cancel::throw_if_requested()`, chapter 07 §7.1.6; `jobs.hpp` includes this header), `core/include/ovt/cxx/log.hpp`; C headers `core/include/ovt/jobs.h` and `core/include/ovt/log.h` (text of §12.3.4/§12.3.5); `core/src/jobs/pool.cpp`, `core/src/api/jobs_api.cpp` (§12.3.1 rule 8 location), `core/src/log/{log.cpp,status_strings.cpp}`, `core/tests/jobs/mock_job.{h,cpp}` (`MockJob`: a job function that sleeps in 10 ms slices, polls `is_cancelled()` and reports progress), `core/tests/jobs/test_jobs_cancel.cpp`, `core/tests/jobs/test_jobs_pool.cpp`.
**Interface:** §12.3.4, §12.3.5; chapter 07 §7.1.6 (`jobs::Pool`, `Cancel`, `Cancelled`).
**Steps:** 1. Job struct (atomics, progress snapshot under a mutex, callback throttling 100 ms); 2. `Cancel::check()`/`throw_if_requested()` helper that later WIs (WI-1.121 index builder, WI-1.204 container expansion, decode loops) insert into their loops — this WI inserts nothing into other modules; 3. `MockJob` test fixture; 4. tests: cancel the mock job after 50 ms and assert the return time (NFR-007) and the progress snapshot.
**Acceptance tests:** 1. Given a `MockJob` (`core/tests/jobs/mock_job.cpp`) submitted through `ovt_Job` that sleeps in 10 ms slices and polls `is_cancelled()`, When `ovt_job_cancel` is called from another thread after 50 ms, Then the blocking call returns `OVT_E_CANCELLED` within 50 ms of the cancel (NFR-007), `ovt_job_progress` reports `fraction < 1.0`, and `ovt_job_reset` followed by a second submission succeeds. 2. Given a progress callback and a `MockJob` reporting progress every 1 ms, When it runs for 2 s, Then the callback is invoked at most 21 times (≤ 1 per 100 ms, §12.3.5). 3. Given `Cancel::throw_if_requested()` on a cancelled job inside a `Pool` task, When the task throws `ovt::Cancelled`, Then `Pool` maps it to `OVT_E_CANCELLED` at the job boundary and no exception crosses the C ABI (§12.3.1 rule 8).
**Size:** S.
**Notes / pitfalls:** Cancellation checks every ≤ 50 ms must not take locks held by the worker (deadlock on cancel); `ovt_job_cancel` is callable from any thread and from signal handlers only sets an atomic flag. `Pool` threads are joined at process exit, never detached. The acceptance tests use the synthetic `MockJob`, not the index builder (WI-1.121, M1.2), so this WI is complete inside M0.2 (D25). Follow-up (#989), done by PR #1130 (ac82c54, 2026-12-20, WI-1.511b): an exception converted inside `ovt::jobs::run` used to yield a status without a last-error `Diagnostic` because the conversion may run on a pool thread; `jobs::run` now records it on the calling thread before returning.
### WI-1.513 — Remaining §12.3 entry points: `ovt_syntax_parse_unit`, `ovt_file_open_memory`, `ovt_log_write` (#1362)
**Goal:** Declare, export and implement the three §12.3 functions that no other item produces, with the semantics pinned in their §12.3.8, §12.3.6 and §12.3.4 comments, and add the `check_c_api.py --spec` lint that keeps §12.3 and the headers in step.
**Depends on:** WI-1.511b, WI-1.130, WI-1.100, WI-1.512, WI-0.088.
**Produces:** the declarations in `core/include/ovt/syntax.h`, `core/include/ovt/io.h` and `core/include/ovt/log.h` (Doxygen text from §12.3); their definitions under `core/src/api/`; the `core/ovt_core.map` and `core/ovt_core.exports` entries; `core/tests/fuzz/fuzz_syntax_parse_unit.cpp` and its row in `core/tests/fuzz/CMakeLists.txt`; the `--spec` mode of `tools/check_c_api.py` and its `lint` job step; `tools/tests/test_check_c_api.py` cases owned-missing, unowned-missing and reserved-in-prose; the owner names in the `ovt/syntax.h` and `ovt/color.h` file comments.
**Interface:** §12.3.4, §12.3.6, §12.3.8; chapter 07 §7.1.6 (log line format); §12.3.1 rules 8 and 9.
**Steps:** 1. `ovt_syntax_parse_unit` over the unit parsers of `ovt_stream_unit_syntax` (stateless; `has_prefix`; `context`/`context_len` per #1615: the **equivalence rule** is normative: for a unit `u` of an indexed stream, parsing `bytes(u)` with the context equal to the bytes of the units the index's lazy re-parse would replay for `u` returns the same `SyntaxNode` bytes as `ovt_stream_unit_syntax(stream, u)`, and a context holding only the parameter sets gives the same tree whenever the unit depends on nothing else, which is every parameter set, every H.26x slice header and every AV1 frame header whose fields do not read reference state; length-prefixed sets from `avcC`/`hvcC` become context by prepending `00 00 00 01` to each, `av1C.configOBUs` is passed as is; a context whose framing cannot be split is `OVT_E_INVALID_ARG` with `"context: not <Annex B|Section 5> framed"`, context units that fail to parse are skipped with their diagnostics attached to the result's root, never fatal; `context_len` and `len` above 64 MiB or more than 4 096 context units are `OVT_E_INVALID_ARG` (`"context too large"`); cost O(`context_len` + `len`), no allocation proportional to anything but the input). 2. `ovt_file_open_memory` (`copy` 1 copies, 0 borrows; `size` 0 valid; `ovt_file_display_name` returns `memory:<size>`). 3. `ovt_log_write` (clamp, threshold, required `module`/`msg`, nullable `code`, §7.1.6 format through the installed `ovt_log_fn`, thread-safe, silent without a logger). 4. Fuzz target. 5. `check_c_api.py --spec`: every `ovt_*(` declaration inside the §12.3 ```c blocks must be declared in `core/include/ovt/*.h`, or be named by a `### WI-` block (no Done lookup, #1615: a function whose work item is Done is declared in a header by then); reserved functions live in prose, not in the code blocks.
**Acceptance tests:** 1. Given one H.264 SPS NAL with start code and `has_prefix = 1`, When `ovt_syntax_parse_unit` runs with no context, Then the `SyntaxNode` equals `ovt_stream_unit_syntax` for the same unit of `syn_h264_gop60_1080p`; and Given a slice NAL with a NULL `context`, Then `OVT_E_INVALID_ARG`. 2. Given every unit of `core/tests/data/container_stream/hevc.265`, `core/tests/data/container_stream/h264_4gop.264` and the AV1 units of `core/tests/data/container_stream/av1.ivf`, When parsed with the context the index's lazy re-parse would replay, Then the `SyntaxNode` equals `ovt_stream_unit_syntax` byte for byte; Given a slice with a context of SPS+PPS only, Then the same tree; Given a slice naming a PPS the context lacks, Then `OVT_E_CORRUPT` with the SYN code in `ovt_last_error` (#1615). 3. Given a context of 64 MiB + 1 bytes, or of 4 097 units, When parsed, Then `OVT_E_INVALID_ARG` (`context too large`). 4. Given the bytes of `core/tests/data/container_stream/h264.mpegts` in memory with `copy = 0`, When opened with `ovt_file_open_memory` and indexed, Then the `StreamIndex` equals the file-backed one byte for byte. 5. Given a logger installed with `ovt_set_logger`, When `ovt_log_write(OVT_LOG_WARN, "render", "RND-0001", "x")` is called, Then the callback receives one line in the chapter 07 §7.1.6 format and nothing below `ovt_set_log_level`. 6. Given the fuzz build, When `fuzz_syntax_parse_unit` runs 60 s in CI (it takes `codec`, `has_prefix` and a split point from its input so that both buffers are fuzzed), Then no finding.
**Size:** S.
**Notes / pitfalls:** public header additions: Fable implementer and Fable review (check-in item). `ovt_syntax_parse_unit` is a new parser surface of untrusted bytes (DoD rule 3). The context argument was `active_param_sets_fb` in the #1362 ruling; #1615 renamed it before any header existed (parameter names are not ABI), because `StreamIndex.parameter_sets` holds offsets, not bytes. The code carries `SPEC-ASSUMPTION(#1615)` until this text lands.

### WI-1.514 — `ovt/color.h` helpers: JSON image and H.273 names (#1362)
**Goal:** Implement `ovt_color_to_json`, `ovt_color_from_json` and `ovt_color_primaries_name`/`ovt_color_transfer_name`/`ovt_color_matrix_name` as the §12.3.12 comments pin them. Not part of WI-1.240a.
**Depends on:** WI-0.087, WI-0.088, WI-1.511b.
**Produces:** the declarations in `core/include/ovt/color.h`; `core/src/color/color_json.cpp` and `core/src/color/h273_names.cpp` (or the existing name table of `ovt info` moved into the core); the `core/ovt_core.map`/`.exports` entries; `core/tests/color/test_color_json.cpp`; the fuzz target `fuzz_color_json` (or a case in the existing `fuzz_json_to_fb` if it can take this root; the PR names the choice); `ovt info` and the Studio HDR panel switched to the helpers where the change is a pure replacement (otherwise a one-line follow-up).
**Interface:** §12.3.12; §0.5.6; §12.2.1 `tracks[].color`.
**Steps:** 1. JSON writer and reader over `ovt_ColorDescription`. 2. Name tables. 3. Tests and fuzz target. 4. Consumer switch.
**Acceptance tests:** 1. Given the `core/tests/data/hdr/hdr_pq.265` description of WI-1.240a acceptance test 1 (#1356), When written with `ovt_color_to_json` and read back with `ovt_color_from_json`, Then the round trip is byte-exact. 2. Given a key of the wrong type, When `ovt_color_from_json` runs, Then `OVT_E_INVALID_ARG` and `ovt_last_error` names the key. 3. Given codes 1/9/12, 1/16/18, 1/9/14 (primaries/transfer/matrix), 2 and 200, When the three name functions run, Then "BT.709", "BT.2020", "PQ", "HLG", "BT.2020-NCL", "Chroma-derived NCL" from the `core/src/color/h273_names.cpp` table, "unspecified" for 2 and "reserved" for 200, never NULL; and Given matrix codes 15, 16 and 17 of H.273 (07/2024), Then "IPT-C2", "YCgCo-Re" and "YCgCo-Ro" (PR #1636 review). 4. Given `mdcv_primaries` with five values, or text of 1 MiB + 1 bytes or 33 nesting levels, When `ovt_color_from_json` runs, Then `OVT_E_INVALID_ARG` and the description is zeroed except `struct_size`; Given an empty `mdcv_white_point` array, Then it reads as absent.
**Size:** S.
**Notes / pitfalls:** public header additions: Fable implementer and Fable review (check-in item: five new public functions in `ovt/color.h`). `ovt_color_from_json` parses untrusted text (DoD rule 3). `ovt hdr`'s `declared_json` keeps its nested pairs and extra `*_name` keys: a different image, out of this WI; switching it (#1635) is its own spec question, never a silent shape change (PR #1636 ruling).

### WI-1.515 — Library versions, plugin list and About (#1369)
**Goal:** FR-GEN-010: `ovt --version` and `ovt-studio --version` print the same version string, the loaded plugins with `id`, `version` and `license`, and the versions of FFmpeg, libaom, dav1d, libde265, libvmaf, libplacebo and Qt they were built against; Help ▸ About shows the same (§11.2.3).
**Depends on:** WI-1.500, WI-1.450.
**Produces:** the version report in `cli/src/app.cpp` (`--version`, text and `--format json`) and `app/src/main.cpp` through `app/src/about_info.cpp` (`AboutInfo`, shared with the dialog); `app/qml/dialogs/AboutDialog.qml` (`ui-test:AboutDialog`) with the licences tab; the third-party version table written at configure time by `core/CMakeLists.txt` into the `third_party` array of `ovt_build_info_json` (`core/src/version.cpp`), plus the plugins' own version strings; tests in `cli/tests/test_globals.cpp`, `cli/tests/test_plugins_cmd.cpp`, `core/tests/test_version.cpp`, `app/tests/models/test_about_info.cpp` and `app/tests/qml/tst_about_dialog.qml` (as built by PR #1370).
**Interface:** §12.1.2 `--version`; §11.2.3 Help menu; `ovt_plugins_*` (§12.3.11); FR-GEN-010.
**Steps:** 1. One version-report builder shared by CLI and GUI. 2. Plugin list through `ovt_plugins_list`. 3. About dialog. 4. Tests.
**Acceptance tests:** 1. Given the built tree, When `ovt --version --format json` and `ovt-studio --version` run, Then both print the same `<major>.<minor>.<patch>+<git-sha>`, the same plugin list and the same `third_party` entries of the build (six libraries at most: `ffmpeg`, `aom`, `dav1d`, `de265`, `vmaf`, `placebo`), and only `ovt-studio` adds the Qt version (the CLI does not link Qt, FR-CLI-107; #1369). 2. Given the app, When Help ▸ About opens, Then it shows that report and the licences.
**Size:** M.
**Notes / pitfalls:** added by #1369. The core getter is the `third_party` array of `ovt_build_info_json` (§12.3.3): a bundled dependency reports its `third_party/VERSIONS.md` pin, a system dependency the pkg-config version followed by ` (system)`, a dependency the build does not contain is absent; the only header change was the comment on `ovt_build_info_json` (Fable reviewer on PR #1370). The plugin list comes from `ovt_plugins_list` (WI-2.520, merged; not a Depends entry because of the §16.2.5 milestone-order rule). The Android About of WI-A.456 reuses `AboutDialog.qml`.

### WI-1.516 — Reading from stdin: `-` input and spooling (part a, §16.2.6, #1369, PR #1371)
**Goal:** FR-CLI-106 and the stdin half of FR-CLI-012: `-` as an input path means stdin for every subcommand that reads a stream; the input is always copied to a private temporary file under `<cache-dir>/spool` (the system temporary directory when that cannot be created), the copy is removed when the command ends, the analysis cache is not used for it (as with `--no-cache`), output names the input `-`, and `CLI-0007` fires on a second `-`. Ruling: Reviewer C on #1371 (comment 7994544777).
**Depends on:** WI-1.500, WI-1.121, WI-1.131, WI-1.509.
**Produces:** `cli/src/input/stdin_source.{h,cpp}` (spool file under `<cache-dir>/spool`, `flock` held for the run, removed on exit; free-space reserve: every 64 MiB written it checks `std::filesystem::space(dir).available` and stops with `CLI-0004` (exit 3, `stdin spool stopped: less than <N> free in '<dir>'; write the input to a file and pass its path`) before less than min(1 GiB, 5 % of the filesystem's capacity) would remain, removing the spool file; a write failure (ENOSPC, EFBIG) is `CLI-0004` too; a new spool sweeps `stdin-*` files that are unlocked, older than 10 minutes and whose inode is unchanged); the `-` handling in the shared input resolver of `cli/src/`; `cli/tests/test_stdin_input.cpp` (including a reserve hook such as `OVT_TEST_SPOOL_RESERVE_BYTES` read only in test builds, or the `RLIMIT_FSIZE` test plus a unit test of the threshold function).
**Interface:** §12.1.5 input rules, `CLI-0004`, `CLI-0007`; `ovt_file_open` (§12.3.6).
**Steps:** 1. Resolve `-` once per invocation; stdin is always spooled, redirected files included (every reader opens by path; no memory-file entry point is added). 2. Spool directory checks, free-space reserve, leftover sweep. 3. Tests.
**Acceptance tests:** 1. Given `cat core/tests/data/container_stream/h264.mpegts | ovt probe -`, When run, Then the output equals `ovt probe` on the file with the input named `-`. 2. Given an MP4 piped to `ovt index -`, When run, Then it spools under `<cache-dir>/spool`, the index equals the file-backed one byte for byte, the analysis cache gains no entry and the spool file is gone afterwards. 3. Given `ovt probe - -`, When run, Then `CLI-0007` and exit 2. 4. Given the reserve hook tripping on the first chunk, When stdin is spooled, Then `CLI-0004`, exit 3, and no spool file remains.
**Size:** M.
**Notes / pitfalls:** added by #1369: WI-1.500's steps never mention stdin; only `-o -` existed. No size-limit option (a grammar change with no requirement behind it). CLI only; no public header change. Headerless YUV input is part b.

### WI-1.516b — Headerless YUV input: `--raw-format` and `--input-format raw`, including from stdin (part b, §16.2.6, #1369)
**Goal:** The `--raw-format WxH:pix_fmt[:fps]` clause of FR-CLI-012 (D21): no subcommand on main implements `--raw-format` or `--input-format raw` (they appear only in help text and comments); every subcommand that reads a stream accepts them for a headerless `.yuv` file and for `-`. CLI wiring only: the core reader is WI-3.322's `raw_frames` (#1389, Reviewer D), and this item must not grow a second raw reader.
**Depends on:** WI-1.516, WI-1.500, WI-3.322.
**Produces:** the global `--raw-format`/`--input-format raw` wiring in the shared input resolver of `cli/src/` for `probe`, `info`, `frames` and `dump`, and for stdin, over `ovt_container_open_format(…, "raw", fmt, …)` and, for subcommands that need pixels, WI-3.322's `raw_frames`; `cli/tests/test_raw_input.cpp`.
**Interface:** §12.1.5 (`--raw-format`, `--raw-candidates`, `--input-format`); chapter 08 §8.6.6.
**Steps:** 1. Geometry parsing and validation (`CLI-0001` on a bad geometry). 2. Reader selection for `raw`. 3. Tests.
**Acceptance tests:** 1. Given a 64×64 `yuv420p` file `<tmp>/raw64.yuv` written by the test, When `cat <tmp>/raw64.yuv | ovt probe - --raw-format 64x64:yuv420p` runs, Then the output equals `ovt probe <tmp>/raw64.yuv --raw-format 64x64:yuv420p`. 2. Given that file without `--raw-format`, When `ovt probe <tmp>/raw64.yuv --raw-candidates` runs, Then the §8.6.6 candidates are printed as `CNT-RAW-0002` diagnostics and the exit code is 4.
**Size:** S.
**Notes / pitfalls:** added by #1369 (Reviewer C, comment 7994544777): `--raw-format` was confirmed unimplemented on main (`cli/src/cmd/dump.cpp:400`, `dump.cpp:934` help text, `probe.cpp:546` are comments and help only). Scheduled with M3.1 because it depends on WI-3.322 (§16.2.5); the metrics flags `--reference-raw`/`--distorted-raw` stay in WI-3.530.

### WI-2.520 — `ovt plugins` and plugin search-path implementation
**Goal:** Implement `ovt/plugins.h` (§12.3.11) and `ovt plugins` (§12.2.14).
**Depends on:** WI-1.511, WI-2.150 (plugin registry).
**Produces:** `core/src/api/plugins_api.cpp` (the nine entry points of `ovt/plugins.h`, under `core/src/api/` per §12.3.1 rule 8, #1043), `core/src/analysis/plugin_registry.cpp` (the host logic: both registries as one search path, `PluginInfo`/`PluginList`, SHA-256), `cli/src/cmd/plugins.cpp` (part b), `core/tests/test_plugin_registry.cpp` (uses a test plugin `core/tests/plugins/libovt_plugin_fake.so` with wrong ABI version).
**Interface:** §12.3.11, `PluginList`.
**Steps:** 1. Search path list per platform; 2. `dlopen`/`dlsym` with `RTLD_LOCAL|RTLD_NOW`, SHA-256 of the file; 3. duplicate/ABI rejection diagnostics; 4. static registration; 5. defaults per codec; 6. CLI table and `--check` (part b, WI-2.520b).
**Acceptance tests:** 1. Given the fake plugin on a directory added with `ovt_plugins_add_search_path()`, When `ovt_plugins_load_file()` and `ovt_plugins_list()` run, Then the fake plugin is rejected with `ANA-PLG-0001` and `PluginList.search_paths` lists the added directory first (`test_plugin_registry`, part a). 2. (part b) Given the fake plugin in `--plugin-dir`, When `ovt plugins --check`, Then exit 6 and diagnostic `ANA-PLG-0001`. 3. (part b) Given `OVT_PLUGIN_PATH=<a>:<b>` and no `--plugin-dir`, When `ovt plugins -f json` runs, Then `search_paths` starts with `a`, `b` in that order (`PluginList.search_paths` is the resolved directory list in search order; nothing precedes the variable's entries when no `--plugin-dir` is given, #1043).
**Size:** M.
**Notes / pitfalls:** The WI is split per §16.2.6: part a (PR #1044) the C API, the plugin host, the fake plugin and the library tests (steps 1–5, acceptance test 1); part b (WI-2.520b, below) the `ovt plugins` subcommand (step 6, acceptance tests 2–3), which also carries the `--plugin-dir`, `--check` and `--decoders` rules of §12.1.2 and §12.2.14 as amended by #1043; WI-2.520 is Done only when both parts are. `ANA-PLG-0004` (chapter 07 §7.5.1 file-permission check) is implemented by neither part and stays open for a follow-up (#1043). On macOS, `dlopen` of an unsigned dylib fails under hardened runtime without the `disable-library-validation` entitlement (chapter 13 §13.5.4). On Android, only `nativeLibraryDir` and app-private `filesDir` are allowed (W^X policy; chapter 13 §13.4.6).

### WI-2.520b — `ovt plugins` subcommand (follow-up to WI-2.520, §16.2.6)
**Goal:** §12.2.14 `ovt plugins` over part a's `ovt/plugins.h`: the table and JSON output, `--analysis`/`--metrics`/`--decoders`, `--verbose`, `--check`, and the `--plugin-dir` replace semantics of §12.1.2 (#1043).
**Depends on:** WI-2.520 (part a).
**Produces:** `cli/src/cmd/plugins.cpp`, `cli/tests/plugins_test.sh` (or the Catch2 equivalent under `cli/tests/`).
**Interface:** §12.2.14; §12.1.2 `--plugin-dir`; `PluginList` (chapter 06 §6.3); `CLI-0012` for `--decoders`.
**Steps:** 1. Subcommand, flags and the `PluginList` → table/JSON printing. 2. `--plugin-dir`: `ovt_plugins_add_search_path()` per directory and `OVT_PLUGIN_PATH` removed from the process environment before the first scan. 3. `--check` with the Error/Warning rule of §12.2.14. 4. `--decoders` empty with `CLI-0012` until WI-2.171.
**Acceptance tests:** 1. Given the fake plugin in `--plugin-dir`, When `ovt plugins --check`, Then exit 6 and diagnostic `ANA-PLG-0001` (WI-2.520 acceptance test 2). 2. Given `OVT_PLUGIN_PATH=<a>:<b>` and no `--plugin-dir`, When `ovt plugins -f json` runs, Then `search_paths` starts with `a`, `b` in that order (WI-2.520 acceptance test 3). 3. Given `--plugin-dir <d>` and `OVT_PLUGIN_PATH` set, When `ovt plugins -f json` runs, Then `search_paths` starts with `d` and contains no entry of the variable.
**Size:** S.
**Notes / pitfalls:** part b of a split, not a narrowing: WI-2.520 is Done only when both parts are (coordinator ruling 2026-12-12, PR #1044); keep the CLI free of Qt and of any second registry (the host is part a's).
### WI-2.521 — `ovt analyze` and `ovt dump` non-recon stages (part a, §16.2.6, #1289)
**Goal:** Implement §12.2.8 for all formats and enable `dump --stage` ≠ `recon`, including `dump --order decode` (AV1 hidden frames) through an analysis-plugin stage, which the playback path cannot yield (#1199). **Split (§16.2.6, #1289, Fable reviewer), every acceptance test in exactly one part:** part a (this block, M) = steps 1–3 (flags, selectors, `--fields`/`--no-*`, streaming over `ovt_analysis_range`, `fb`/`json`/`csv`/`mv-csv`), AT3; WI-2.521b (M) = steps 4, 5, 8 (`--format yuview`, `--format aom-inspect`, `--validate`, goldens), AT1, AT2 and WI-0.086 AT1's CLI form; WI-2.521c (M) = steps 6, 7 (`--planes`/`--planes-dir` + sidecar, `dump --stage` ≠ `recon`, `dump --order decode`), new AT4; WI-2.521d (M) = `--verify-with` over the `ovt_verify_*` handle (§12.3.10), new AT5 and AT6, WI-4.106 tests 1–2 re-recorded through this driver. WI-2.521 is Done only when a, b, c and d are Done; `dump --order decode` stays `CLI-0001` until c merges (#1199).
**Depends on:** WI-2.520, WI-1.507, WI-2.151, WI-2.523 (analysis path), WI-0.089 (YUView CSV exporter), WI-0.090 (aom-inspect exporter).
**Produces:** `cli/src/cmd/analyze.cpp` (flags, selectors, streaming `fb`/`json`/`csv`/`mv-csv`), `cli/src/output/cell_csv.cpp`, tests (the format wiring and goldens are WI-2.521b, `planes_dir.cpp` is WI-2.521c, the verify driver WI-2.521d).
**Interface:** `ovt_analysis_*`, `FrameAnalysis`, `--csv-rows` (`--planes` is WI-2.521c, `--verify-with` WI-2.521d).
**Steps:** 1. Flags incl. selectors and `--fields`; 2. `ovt_analysis_range` with streaming writers; 3. per-cell CSV; 4. (WI-2.521b) YUView export via chapter 06 exporter; 5. (WI-2.521b) `aom-inspect` writer; 6. (WI-2.521c) planes dir with sidecar JSON; 7. (WI-2.521c) `dump --stage pred/...` through `ovt_analysis_plane`; `dump --order decode` registered here: it requires `--stage` other than `recon` or `recon` with an explicit `--plugin` (the plugin's `Reconstruction` stage), `CLI-0006` on the playback path (#1199); 8. (WI-2.521b) golden tests vs `aom inspect` JSON on AV1 corpus (chapter 14 normalisation).
**Acceptance tests:** 1. (WI-2.521b AT1.) 2. (WI-2.521b AT2.) 3. Given `--fields qp`, When `ovt analyze` runs with it, Then `grid` has only `cells_w, cells_h, qp`.
**Size:** L (umbrella; part a ≈ M).
**Notes / pitfalls:** Emitting `--all` for a long stream must not keep `FrameAnalysis` buffers for `fb`, `json` and `csv` (stream to disk as they arrive); `yuview` and `aom-inspect` hold the selected records because their writers take the whole set (#1289; a streaming YUView writer is a later `ovt/cxx` change). `blob_id` strings must be filenames relative to `--planes-dir`, never absolute (determinism).

### WI-2.521b — `ovt analyze`: YUView and aom-inspect formats, `--validate`, goldens (part b of WI-2.521, §16.2.6, #1289)
**Goal:** WI-2.521 steps 4, 5 and 8: `--format yuview` (`--yuview-types`, `--yuview-poc-column`) and `--format aom-inspect` through the WI-0.089/WI-0.090 exporters (compiled into the CLI the way `yuview_csv.cpp` is for `ovt stats`, #1288), `--validate` on a stream and on stored `.fa`/`.fa.zst`/`fb`-stream/cache input (`ovt_validate_frame_analysis`; the §12.2.8 **Stored input** rules, #1401), and the goldens `cli/tests/golden/analyze/*`.
**Depends on:** WI-2.521.
**Produces:** the format wiring in `cli/src/cmd/analyze.cpp`, `cli/tests/golden/analyze/*.{json,csv}`, tests.
**Interface:** §12.2.8 `yuview`/`aom-inspect` hand-off rules (display order to `write_yuview_csv`, decode order to `write_aom_inspect_json`, writers' own defaults) — the same calls WI-2.492's Export ▸ FrameAnalysis makes; `--validate` (§12.2.8); chapter 06 §6.9.
**Steps:** 1. YUView export via the chapter 06 exporter. 2. `aom-inspect` writer, with the §6.8.3 8-aligned MI grid and padding fill rule (#1406): a core test in `core/tests/model/test_aom_json.cpp` on synthetic 66×64, 64×66 and 66×66 records, each holding (a) a `BLOCK_4X4` leaf lying wholly in the padding column or row with a `mode`, `skip` and `TxSize` different from its in-frame neighbour, whose values the padding cells must carry, (b) an 8×8 leaf straddling the edge, whose values must fill both its in-frame and its padding cells, and (c) the same record without the wholly-outside leaf, which must give the clamp values; each asserts the `mi_rows × mi_cols` dimensions and the corner cell `(mi_cols − 1, mi_rows − 1)`. The PR confirms whether the AV1 plugin emits leaves lying wholly outside the coded picture (WI-0.090 instrumentation; V-012's converse ignores them) and says so if it filters them. 3. `--validate` (stream and stored input: recognition, loader rules, order, flag exclusions, source-hash source, the `CLI-0013`/`CLI-0014` Info lines, violations into `diagnostics[]` and to stderr for `yuview`/`aom-inspect`/`text`; §12.2.8, #1401). 4. Golden tests vs `aom inspect` JSON on the AV1 corpus (chapter 14 normalisation).
**Acceptance tests:** 1. Given the AV1 streams `aom_av1_1_b8_01_size_16x16`, `aom_av1_1_b8_01_size_66x66` and the 352×288 stream of `ovt_tests_cli_analyze_aom`, When `--frame 0 --format aom-inspect` runs, Then every per-MI layer the libaom `inspect` oracle has (every per-MI key of the oracle's frame object that §6.8.3 maps, not only `blockSize`) equals the oracle on all three; a layer that differs for a reason other than the §6.8.3 padding is listed in the PR body with its cause rather than dropped from the comparison (#1406). 2. Given `--format yuview`, When `ovt analyze` runs with it, Then YUView 2.14 opens it (manual, recorded in chapter 14) and `tools/yuview_csv_lint.py` passes. 3. WI-0.086 AT1 in its CLI form (`ovt analyze --validate` reports the seeded V-nnn violations). 4. Given the stored inputs of §12.2.8 **Stored input** (#1401), When `ovt analyze --validate` runs on each, Then an empty directory exits 4; a directory with one non-record `*.fa` exits 4 and its valid records are still validated; `--plugin` with a stored input exits 2; a stored non-AV1 input with `--format aom-inspect` exits 2; a lone `.fa` file prints the `CLI-0014` Info line; a mutated record in a cache entry exits 5.
**Size:** M.
**Notes / pitfalls:** `--fields`/`--no-*` are `CLI-0006` with these two formats; WI-2.492 AT2 depends on this part, not on part a. A stored input never exits 0 silently: zero records, a non-record member, a duplicate `decode_index` and mixed codecs are `CLI-0009` exit 4, and `CLI-0013` is always printed (#1401).

### WI-2.521c — `ovt analyze --planes` and `ovt dump` non-recon stages / decode order (part c of WI-2.521, §16.2.6, #1289)
**Goal:** WI-2.521 steps 6 and 7: `--planes`/`--planes-dir` with the JSON sidecar (`cli/src/output/planes_dir.cpp`), `dump --stage` ≠ `recon` through `ovt_analysis_plane`, and `dump --order decode` (#1199).
**Depends on:** WI-2.521.
**Produces:** `cli/src/output/planes_dir.cpp`, the `dump` stage/order wiring in `cli/src/cmd/dump.cpp`, tests.
**Interface:** §12.2.8 `--planes` row (sidecar fields, `CLI-0006` without `-o`/`--planes-dir`) and the frame-by-frame drive of "Order and streaming" for `--planes` (#1935); §12.2.6 `--stage`/`--order decode` (#1199); `ovt_analysis_frame`, `ovt_analysis_plane`.
**Steps:** 1. Planes dir + sidecar. 2. `dump --stage pred/...` through `ovt_analysis_plane`. 3. `dump --order decode` (requires `--stage` other than `recon`, or `recon` with an explicit `--plugin`; `CLI-0006` on the playback path). 4. Tests.
**Acceptance tests:** 1. Given the `mockplanes` test plugin of WI-2.523's tests, When `ovt dump --stage pred --container yuv --plugin mockplanes` and `ovt analyze --planes pred --plugin mockplanes` run on the same frames, Then each frame's dumped bytes equal that frame's `{decode_index:06}_pred_{plane}.raw` files concatenated in plane order; and Given an AV1 stream with hidden frames and `ovt-plugin-aom` built on stock libaom, When `ovt dump --order decode --stage recon --plugin aom --frames <range before the first hidden frame>` runs, Then it writes one picture per decode index of the range, and When the selection includes the first hidden frame, Then it exits 4 with **Error** `CLI-0012` naming that decode index and no output file remains (`[cli][analyze]`; the dump of every decode index including hidden frames is WI-2.159b's acceptance test, #1946).
**Size:** M.
**Notes / pitfalls:** `blob_id` = the raw file name only; raw files tightly packed, little-endian, coded size. #1935 (reviewer C, 2026-12-30): `--planes` cannot ride `ovt_analysis_range` (callback may not read planes, only the last 4 stay resident), so it drives `ovt_analysis_frame` in ascending decode order; the added cost per frame is one call, a `FrameAnalysis` unpack and repack and the plane copies; a plane-sink callback on the range API would be a public-header change and is out of scope. The `SPEC-ASSUMPTION(#1935)` marker comes out once this text is in. #1946 (reviewer C, 2026-12-30): no AV1 analysis plugin in the tree yields hidden-frame reconstruction without libaom patch 0003, so that half of acceptance test 1 is deferred to WI-2.159b and `dump --order decode` stops at such a frame (§12.2.6).

### WI-2.521d — `ovt analyze --verify-with` over the `ovt_verify_*` handle (part d of WI-2.521, §16.2.6, #1289)
**Goal:** `--verify-with <id>` as §12.2.8 specifies, over the new public verify handle of §12.3.10 (`ovt_VerifyOptions`, `ovt_verify_open/frame/map/report/close` in `ovt/analysis.h`, exports in `core/ovt_core.map`): the oracle handle, `ovt_verify_frame` before each emitted frame's `ovt_analysis_frame`, `VER-*` Diagnostics appended to the emitted record, exit 8 on any mismatch, 6 when the oracle plugin is unavailable.
**Depends on:** WI-2.521, WI-4.106b.
**Produces:** `core/include/ovt/analysis.h` verify declarations, `core/src/api/verify_api.cpp`, `core/ovt_core.map` exports, the short-struct conformance test and the `fuzz_c_api_model` extension, the `--verify-with` driver in `cli/src/cmd/analyze.cpp`, tests; `docs/acceptance/wi/WI-4.106.md` re-recorded through this driver.
**Interface:** §12.3.10 verify handle and rules; §12.2.8 `--verify-with` row; chapter 07 §7.6.4.
**Steps:** 1. Header + `verify_api.cpp` + map exports (public header: Fable reviewer and owner approval). 2. Conformance and fuzz additions. 3. The CLI driver (frames through `ovt_analysis_frame`, the CLI's job and `--threads` honoured). 4. Tests and the WI-4.106 re-record.
**Acceptance tests:** 1. Given an HEVC_v1 Main stream and `de265` with `hm` available, When `ovt analyze --range 0-9 --verify-with hm -f json` runs, Then exit 0 and no `VER-*` diagnostic in any emitted record. 2. Given the WI-4.106 test hook that flips one sample of a plugin's reconstruction plane, When the same command runs, Then exit 8 and the emitted record of that frame carries `VER-0001` naming the coordinate; and given `--verify-with nosuchplugin`, Then exit 6 with one `CLI-0008` Error naming the plugin (the §12.1.3 plugin-unavailable exit; a loaded plugin that does not analyse the stream's codec takes the same code and exit, its `{list}` naming the installed plugins that do; Reviewer C on PR #1573). WI-4.106 acceptance tests 1–2 are re-recorded through this driver in `docs/acceptance/wi/WI-4.106.md`.
**Size:** M.
**Notes / pitfalls:** the range callback may not call back into the handle (`analysis.h`), so verify runs drive frames through `ovt_analysis_frame`; the `VerifyReport` is `ovt verify`'s output (WI-4.543), not `ovt analyze`'s. Scheduled in M4.1 (phase 4) because it depends on WI-4.106b (§16.2.5 milestone-order rule); WI-2.521 therefore completes in phase 4.
### WI-2.522 — "Copy as command" in the GUI
**Goal:** Implement §12.5 item 1 for the container, syntax, frames and analysis panels.
**Depends on:** WI-2.481, WI-2.482 (GUI panels), WI-2.521.
**Produces:** `app/src/command_builder.h/.cpp`, QML context-menu items, `app/tests/models/test_command_builder.cpp` (the repository's snake_case and test layout; accepted `spec-question` #2100).
**Interface:** §12.2 grammar.
**Steps:** 1. A single builder mapping panel state → argv; 2. shell quoting (POSIX); 3. clipboard; 4. tests that the produced command parses with the CLI11 app tree (link `cli` parsing library as `ovt_cli_lib`).
**Acceptance tests:** 1. Given QP overlay on frame 10, When "Copy as command", Then clipboard equals `ovt analyze '<path>' -t 0 --frame 10 --fields qp --format json`.
**Size:** S.
**Notes / pitfalls:** Quote paths with spaces per shell (POSIX single quotes; PowerShell not targeted); omit options that equal their defaults so the copied command stays short, with two exceptions that are always written (accepted `spec-question` #2100): `--format json`, because the `--format` default depends on the terminal (§12.1.2) and a pasted command runs in one, where the default is `text`, while the panels show structured records; and `-t <track>`, because the default is the first video track and the GUI's selected track need not be that one. Every other option is left out at its default: `--order` (`display`), `--fields` (all), `--offset`. Where a file has no command-line equivalent (a `content://` document on Android, or a raw YUV file opened with a format dialog), "Copy as command" is not offered, or says why.
### WI-2.523 — `ovt_analysis_range` callback API and LRU plane store exposure
**Goal:** Implement the range API and `ovt_analysis_plane(_copy)` with the 4-frame plane LRU of §0.7 rule 3.
**Depends on:** WI-2.151, WI-2.152 (analysis host).
**Produces:** `core/src/api/analysis_api.cpp` (extended: `ovt_analysis_range`, `ANA-LRU-0001`; the home of every `ovt_analysis_*` entry point per §12.3.1 rule 8 and WI-2.151 — the former `core/src/analysis/c_api.cpp` was a stale name, #935), `core/tests/analysis/test_analysis_api.cpp` (range and eviction tests), `core/tests/analysis/mock_plugin/mock_plugin.cpp` (`OVT_MOCK_PLANE_SIZE` knob).
**Interface:** §12.3.10.
**Steps:** 1. `ovt_analysis_range`: iterate decode indices through the analysis host, invoking the callback inside a `noexcept` wrapper (rule 8) and translating a non-zero return into `OVT_E_CANCELLED`; 2. `blob_id` → `PictureStore` lookup (chapter 06 §6.6) for `ovt_analysis_plane`, tightly packed copy for `_plane_copy`; 3. LRU of 4 frames with `ANA-LRU-0001` on a miss; 4. tests with the 60-frame synthetic GOP and RSS measurement.
**Acceptance tests:** 1. Given a 60-frame GOP, When `ovt_analysis_range(0,59)`, Then callback invoked 60 times in decode order and RSS stays < 1 GB at 4K. 2. Given a `blob_id` of a frame evicted from the LRU, When `ovt_analysis_plane` is called with it, Then `ovt_analysis_plane` returns `OVT_E_INVALID_ARG` with diagnostic `ANA-LRU-0001`.
**Size:** S.
**Notes / pitfalls:** The LRU holds decoded planes, not FlatBuffers: at 4K 4:2:0 10-bit a frame is ~25 MB per stage, so 4 frames × 3 stages must stay under the RSS budget (D5); evict by frame, never by single plane, so the `blob_id`s of one frame are all valid or all `ANA-LRU-0001`.
### WI-2.524 — Core statistics aggregator and CSV/JSON writer, panel export through it (part a, §16.2.6, #1238, #1288)
**Goal:** The core statistics writer of §12.2.20 (`histogram,bin,count,area_pct` rows) that both `ovt stats` and the Statistics panel's Export CSV call, so the two files are byte-identical. **Split (§16.2.6, #1288, Reviewer D):** part a (this block) = the Qt-free `StatsAggregator` of WI-2.485 moved to `core/src/analysis/stats_csv.{h,cpp}` with the CSV/JSON writer, the panel's Export CSV (and File ▸ Export ▸ Statistics CSV) through it, and the identity test; WI-2.524b = the `ovt stats` subcommand. With part a the panel's Export CSV stops writing the YUView CSV of WI-0.089: YUView CSV is a FrameAnalysis export (FR-BLK-022) owned by WI-2.492, byte-identical to `ovt analyze --format yuview` (WI-2.521); the core writer `model/yuview_csv.cpp` and its WI-0.089 tests stay.
**Depends on:** WI-2.523, WI-2.485, WI-2.488.
**Produces:** `core/src/analysis/stats_csv.{h,cpp}` (aggregator + writer; no `core/include` header, no export-map entry), the panel wiring in `app/src/models/stats_aggregator.cpp`, `app/tests/models/test_stats_csv_identity.cpp`; the WI-2.485 `test_stats_aggregator.cpp` cases moved with the code or kept running against it (no assertion dropped); any app test asserting YUView bytes from the panel export moved (not deleted) to the WI-0.089 writer tests; user-facing "YUView"/"Statistics"/"Export CSV" text in `docs/` and GUI scripts updated.
**Interface:** §12.2.20 output and histogram rules; `StatsAggregator` (WI-2.485); File ▸ Export ▸ Statistics CSV (WI-2.488 AT2 still holds: both call the same function).
**Steps:** 1. Move the aggregator Qt-free into core. 2. CSV/JSON writer (§12.1.4 numbers, locale-independent). 3. Panel export through the writer (a Selection rectangle covers what the table shows; unit test). 4. Identity and determinism tests.
**Acceptance tests:** 1. Given the Statistics panel with a scope, When Export CSV runs, Then every exported row equals the panel table's class, count and area % for that histogram. 2. Given the same scope, When the export runs twice, Then the two files are byte-identical. 3. Given any export, Then every non-empty `area_pct` vector sums to 100 ± 0.01.
**Size:** M.
**Notes / pitfalls:** no owning work item cited §12.2.20 before #1238; WI-2.521 stays `ovt analyze` and the dump stages. Studio has no YUView CSV export from part a until WI-2.492 (check-in item); `ovt analyze --format yuview` covers it once WI-2.521 lands.

### WI-2.524b — `ovt stats` subcommand (part b of WI-2.524, §16.2.6, #1288)
**Goal:** Implement the `ovt stats` subcommand of §12.2.20 over the part-a writer: `--frames`, `--order`, `--plugin`, `--by`, `--toolset`, `csv`/`json` output.
**Depends on:** WI-2.524, WI-2.523.
**Produces:** `cli/src/cmd/stats.cpp`, `cli/tests/test_stats.cpp`.
**Interface:** §12.2.20 flags and output; §12.1.5 `--order`; §12.1.3 exit codes.
**Steps:** 1. Flags and range/order handling. 2. `--by` grouping. 3. `--toolset` rows. 4. Tests.
**Acceptance tests:** 1. Given the Statistics panel with scope Range `r` (decode indices) and no Selection rectangle, When File ▸ Export ▸ Statistics CSV and `ovt stats --frames r --order decode --format csv` run on the same file, Then the files are byte-identical, and every CSV row equals the panel table's class, count and area % for that histogram (moved whole from WI-2.488 AT2 and strengthened, #1238; order and columns clarified, #1288). 2. Given `--by type --toolset`, When `ovt stats -f json` runs, Then every `toolset.<tool>` entry carries `blocks`, `frames`, `area_pct` and the per-type groups sum to the `all` totals.
**Size:** S.
**Notes / pitfalls:** the panel's Range scope is decode indices while `--frames` defaults to display indices (§12.1.5): AT1 passes `--order decode`.

### WI-3.530 — `ovt metrics` and `ovt compare`
**Goal:** Implement §12.2.9 including the libvmaf-compatible `--vmaf-json <path>` / `-f vmaf-json` export, `--fail-below`, and `ovt compare` of §12.2.19 (first-mismatch finder, identity report, difference image; chapter 04 FR-CLI-016, FR-PLN-009). **Split (§16.2.6, #2110, Reviewer C):** WI-3.530d = `--maps` PGM output, the `--csv` side file, the output path templates, `--display-model` and the normalisation shorthands and aliases of §12.2.9, split out to stay under the size limit; this block keeps the rest (`--subsample` and `--quick` stay here). WI-3.530 is Done only when both are.
**Depends on:** WI-1.507, WI-3.301, WI-3.302, WI-3.309, WI-3.311, WI-3.312, WI-3.312b, WI-3.312c (core exporters), WI-3.310a (`ovt_metrics_export_vmaf_json`; only the vmaf-json part and acceptance test 1 wait for it, #2107), WI-3.316, WI-1.500, WI-3.321, WI-3.322, WI-3.323.
**Produces:** `cli/src/cmd/metrics.cpp`, `cli/src/cmd/compare.cpp` (§12.2.19), `cli/src/output/vmaf_json.cpp` (uses `ovt_metrics_export_vmaf_json` of WI-3.310a; `-f vmaf-json` or `--vmaf-json` without a libvmaf metric in `-m` is `CLI-0006` `option --format vmaf-json needs a libvmaf metric`, exit 2, before anything runs, #2107), `tests/oracles/normalize/vmaf_json_compare.py` (`vmaf_json_compare.py A.json B.json --tol <t>`: compares every common key of `pooled_metrics.*` and per-frame `frames[].metrics.*`, ignoring `fps` and `version`; exit 0 equal within tolerance, 1 otherwise, printing the first differing key; also used by chapter 14 WI-3.591 and the chapter 16 §16.1.4 #2 exit demo), tests `cli/tests/test_metrics_cli.py`, `cli/tests/test_compare_cli.py`, golden JSON vs `vmaf` CLI.
**Interface:** `ovt_metrics_*`, `MetricsResult`.
**Steps:** 1. Flags → `MetricsConfig` JSON; 2. multi-distorted loop with exit 9 partial semantics; 3. alignment report; 4. per-frame CSV and pooled rows (`--format csv`; the `--csv` side file is WI-3.530d); 5. vmaf JSON export; 6. PGM maps (moved to WI-3.530d, #2110); 7. thresholds (`--fail-below`, `CLI-0015`, exit 9 precedence, §12.1.3); 8. golden tests on Netflix vectors (pooled and per-frame to 1e-4); 9. `ovt compare` (`--first-diff`, `--identity`, `--diff-image`, `--tolerance`) on the same normalisation front-end with normalisation off.
**Acceptance tests:** 1. Given the Netflix pair `src01_hrc00_576x324.yuv` / `src01_hrc01_576x324.yuv` (chapter 14 `netflix` source), When `ovt metrics -r src01_hrc00_576x324.yuv -d src01_hrc01_576x324.yuv --raw-format 576x324:yuv420p -m vmaf --align none -f vmaf-json -o o.json` runs (§12.2.9; `--json <path>` does not exist, `--json` is the `--format json` alias), Then `o.json` `pooled_metrics.vmaf.mean` equals `vmaf --json` output to 1e-4 (compared with `tests/oracles/normalize/vmaf_json_compare.py o.json <vmaf CLI json> --tol 1e-4`, produced by this WI). 2. Given `--fail-below vmaf=99`, When `ovt metrics` runs with it, Then exit 8. 3. Given one missing distorted among two, When `ovt metrics` runs with it, Then exit 9 and `result[1].status == "IO"`. 4. Given `syn_metrics_1080p_pair` reference and a copy of it with one sample of frame 37 flipped, When `ovt compare --first-diff A B -f json` runs, Then exit 8 and `result` is `{frame: 37, …}` with the flipped coordinates; and `ovt compare --identity A A` exits 0 with `identical_frames == total_frames`. 5. Given the WI-4.304c test sidecar `sidecar_fake.py` installed as manifest `fake_mse`, When `ovt metrics -m fake_mse` runs on the same corpus pair in CI, Then the per-frame values equal `psnr.mse_y` and `ovt metrics --list` names `fake_mse` (the CLI half of WI-4.304c, whose own acceptance goes through the C API; coordinator ruling 2026-12-25). 6. Given ColorVideoVDP installed (manual record, Mac Mini or developer machine), When `ovt metrics -m cvvdp --display-model pq_1000` runs on WI-4.305's two clips, Then the sequence JOD equals the WI-4.305 record's C API value within 1e-6 (#1655). 7. Given two 8-bit 4:2:0 Y4M files read through the WI-1.132 raw decoder, When `ovt compare --identity a.y4m b.y4m -f json` runs, Then each `frames[i].psnr[p]` equals the per-frame PSNR of plane p from `ovt metrics -m psnr` on the same pair within 1e-6 dB, for p = Y, U, V (moved from WI-1.132 AT5, #1930; reworded per accepted `spec-question` #2108).
**Size:** L.
**Notes / pitfalls:** The `vmaf` CLI's `--json` prints per-frame `frameNum` starting at 0 and uses `"integer_motion"` feature names; copy the key set from chapter 09, not from memory. One `ovt_MetricsJob` scores one distorted stream (#1621): step 2 creates one job per `--distorted` path, applies the exit-9 partial semantics across them, and splits `--group-by type,tid,scene` into the JobSpec `group_by` array; the JSON export's `spec` comes from `MetricsReport.spec_json`, the CLI inserts nothing after the fact (§9.9.2).
### WI-3.530d — `ovt metrics` maps, `--csv` side file, path templates and shorthands (part d of WI-3.530, §16.2.6, #2110)
**Goal:** the parts of §12.2.9 split out of WI-3.530 (Reviewer C ruling on `spec-question` #2110): `--maps`/`--maps-dir` 16-bit PGM output of `FrameScore.map_blob_id` maps, the `--csv <path>` side file, the `{distorted}`/`{metric}`/`{model}` output path templates, `--display-model`, and the normalisation shorthands and alias spellings (`--roi`, `--no-scale`, `--scale-kernel`, `--crop`, `--display`, `--ref`, `--dist`, `--metrics`, `--vmaf-model`, `--no-align`, `--offset`).
**Depends on:** WI-3.530.
**Produces:** `cli/src/output/pgm_writer.cpp`, the side-file, template and alias handling in `cli/src/cmd/metrics.cpp`, tests in `cli/tests/test_metrics_cli.py`.
**Interface:** §12.2.9 option rows `--maps`, `--maps-dir`, `--csv`, `--display-model`, the alias spellings paragraph and the path-template sentence; `ovt_metrics_map` (chapter 09 §9.10).
**Steps:** 1. PGM writer over `ovt_metrics_map` (`<maps-dir>/<metric>/<display_index:06>.pgm`, block size `map_block_size`). 2. `--csv` side file (the same chapter 12 table as `--format csv`). 3. Path templates. 4. `--display-model`, the shorthands and the aliases as CLI11 flags setting the canonical option (§12.1.2). 5. Tests.
**Acceptance tests:** 1. Given `-m psnr --maps` on a 60-frame pair, When the run ends, Then `<maps-dir>/psnr/000010.pgm` exists for every scored frame as 16-bit PGM with the map's block grid. 2. Given `--csv out.csv` with `--format json`, When the run ends, Then `out.csv` is byte-identical to the `--format csv` output of the same run. 3. Given `--vmaf-json out/{distorted}.json` with two `--distorted` files, When the run ends, Then one file per distorted basename exists. 4. Given `--no-align --no-scale --crop 0,0,64,64`, When parsed, Then the resulting `JobSpec` equals the one from the canonical `--align none --normalize …` spelling. 5. Given `ytugc_clip01`, When `ovt metrics -d clip.mp4 -m uvq` runs with CPU EP, Then the sequence MOS equals the WI-3.315 C-API run on the same clip within 1e-6 (the CLI re-run of WI-3.315 acceptance test 1, #2132).
**Size:** S.
**Notes / pitfalls:** an alias and its canonical option that disagree are `CLI-0006` (§12.1.2); the cache keeps the `.ovtmap` form (chapter 09 §9.9.4), PGM is export only.

### WI-3.530e — `ovt scenes` and `ovt models` (part e of WI-3.530, §16.2.6, #2130)
**Goal:** Implement §12.2.22 `ovt scenes` (shot-boundary detection to `SceneSegment`s over the chapter 09 §9.8.3 detector of WI-3.311) and §12.2.23 `ovt models` (`list`, `fetch <id>`, `verify <id>`, `path <id>`, `remove <id>` over the model manager of WI-3.315, chapter 09 §9.6.5 manifest), which §12.2.22 and §12.2.23 attributed to WI-3.530 without a block owning them.
**Depends on:** WI-3.530, WI-3.311, WI-3.315.
**Produces:** `cli/src/cmd/scenes.cpp`, `cli/src/cmd/models.cpp`, `cli/tests/test_scenes_cli.py`, `cli/tests/test_models_cli.py`.
**Interface:** §12.2.22 and §12.2.23 flags and output; `VQ-MODEL-0001` and `VQ-UVQ-0001` (chapter 09 §9.11.4); §12.1.3 exit codes.
**Steps:** 1. `ovt scenes`: `--method`, `--threshold`, `--min-length`, `[SceneSegment]` result and the csv columns. 2. `ovt models`: the five sub-verbs, `--models-dir`, `--offline`, `--force`, the result table. 3. Tests, offline (a local manifest and a served file; no network in the fast lane).
**Acceptance tests:** 1. Given `syn_h264_gop60_1080p` with a hard cut inserted by the test, When `ovt scenes --method hist-diff -f json` runs, Then `result` is `[SceneSegment]` records whose boundary lies at the inserted cut and whose segments respect `--min-length`, and `-f csv` has the header `index,first_display_index,last_display_index,boundary_score,method`. 2. Given a manifest entry whose file is absent, When `ovt models list -f json` runs, Then its row has `present:false`, and `ovt models fetch <id> --offline` exits 3 with `VQ-MODEL-0001`. 3. Given a fetched model whose file is then tampered, When `ovt models verify <id>` runs, Then exit 3 with `VQ-MODEL-0001` naming the file and the checksum, and `ovt models fetch <id> --force` re-downloads it (served locally by the test) and exits 0.
**Size:** S.
**Notes / pitfalls:** WI-3.315's `VQ-UVQ-0001` message names `ovt models fetch uvq`; the dependency points from this WI to WI-3.315, whose `model_fetch.cpp` does the download, not the other way (#2130). `ffmpeg-scdet` needs the ffmpeg plugin; `hist-diff` is the default and the one the fast lane tests.

### WI-3.531 — `ovt bdrate` and `ovt_bdrate`
**Goal:** Implement §12.2.10 and the C function.
**Overlap:** this WI delivers only `cli/src/cmd/bdrate.cpp`, the `ovt_bdrate` C function and its tests; the maths is `core/src/metrics/bd/` of WI-3.313 (no `core/src/metrics/bdrate.cpp`). See chapter 16 §16.3.
**Depends on:** WI-3.530, WI-3.313 (BD-rate maths).
**Produces:** `cli/src/cmd/bdrate.cpp`, `core/src/api/bdrate_api.cpp` (the `ovt_bdrate` C wrapper over `core/src/metrics/bd/`), `core/tests/test_bdrate.cpp` with reference values from libaom `tools/` and JVET Excel template vectors (chapter 14); the fuzz target `ovt_fuzz_bd_json` in `core/tests/fuzz/CMakeLists.txt`, which drives `ovt_metrics_bd` with the fuzzer's bytes split into `curves_json` and `options_json` (`compute_bd_json` of WI-3.313 parses caller-supplied JSON, so chapter 14 §14.1.2 item 3 applies; accepted `spec-question` #2062).
**Interface:** §12.3.13 `ovt_bdrate` and `ovt_metrics_bd(curves_json, options_json, out)` (chapter 9 §9.10; declared in `core/include/ovt/metrics.h` and exported by this WI as thin wrappers over the `core/src/metrics/bd/` entry points of WI-3.313, #2030), `BdRateResult`.
**Steps:** 1. Flags of §12.2.10 incl. `--interp` alias, `--hull`/`--targets`, `--collect`; 2. RD-point readers (`ovt metrics` JSON, reading the `result[]` array of §12.2.9 and taking `report` from the entries whose `status` is `OK`, and the chapter 12 single-file CSV of §12.2.9, not `_summary.csv`; inline `--rd`; #2110); 3. call `ovt_metrics_bd` (JSON form) and, for the two-curve C form, `ovt_bdrate` filling `ovt_BdResult`; 4. CSV/text renderers; 5. tests against libaom and JVET vectors; 6. the `ovt_fuzz_bd_json` target.
**Acceptance tests:** 1. Given the libaom example curves, When `--interpolator pchip`, Then `bd_rate_percent` matches libaom's script to 0.01 %. 2. Given a non-monotonic curve, When `ovt bdrate` runs, Then `diagnostics[]` contains `VQ-BD-0003` (chapter 09 §9.11.4 registry) and exit 0. 3. Given `ovt_fuzz_bd_json`, When it runs for 60 s in the fuzz lane, Then there is no finding, and malformed `curves_json` or `options_json` returns a status other than `OVT_OK` with a diagnostic instead of aborting (#2062).
**Size:** M.
**Notes / pitfalls:** `ovt_BdResult.diagnostics` is caller-owned (rule 3a); free it even when the status is not `OVT_OK`.
### WI-3.532 — `ovt hdr` (part a, §16.2.6, #1295)
**Goal:** Implement §12.2.11 using `ovt_hdr_measure` and container/bitstream metadata. **Split** (§16.2.6, #1295, Fable reviewer; the combined diff exceeds the 1 500-line cap): part a (this block, PR #1297, titled with the §16.2.6 letter suffix) = `ovt_hdr_measure` (`core/include/ovt/color.h` declaration, `core/src/color/hdr_measure.cpp`, `core/ovt_core.map`/`.exports`, `core/tests/color/test_hdr_measure.cpp`), new acceptance tests 1 and 2 in core form; WI-3.532b = `cli/src/cmd/hdr.cpp` with the original acceptance tests 1 and 2 and gate row 8. WI-3.532 is Done only when a and b are.
**Overlap:** this WI also owns sequence measurement (`--frames <sel>`, per-frame and sequence MaxCLL/MaxFALL JSON) formerly the `hdr-scan` subcommand proposal of WI-4.457 (not a subcommand; §12.2.0). See chapter 16 §16.3.
**Depends on:** WI-1.507, WI-1.402 (H.273 colour mapping), WI-1.223 (container HDR views); the CPU measurement `core/src/color/hdr_measure.cpp` is produced by this WI.
**Produces:** `core/include/ovt/color.h` (`ovt_hdr_measure` declaration), `core/src/color/hdr_measure.cpp`, `core/ovt_core.map`/`.exports`, `core/tests/color/test_hdr_measure.cpp` (`cli/src/cmd/hdr.cpp` is WI-3.532b).
**Interface:** §12.3.12 `ovt_hdr_measure`, `ovt_HdrMeasurement`; the §12.2.11 measurement conventions (#1295); chapter 14 §14.4.15 oracle (`HdrReport` and the flags are WI-3.532b).
**Steps:** 1. Transfer functions (PQ, HLG at `Lw`, SDR at 203 nits) and matrices per §12.2.11; 2. `max(R,G,B)` basis, conformance window, chroma repeated; 3. `p99_nits` via the 65 536-bin log10 histogram, 64-bin report histogram, `pct_above_threshold`; 4. `OVT_E_UNSUPPORTED`/`OVT_E_INVALID_ARG` contract; 5. export and `tools/check_c_api.py`; 6. tests against the float64 reference.
**Acceptance tests:** 1. Given a flat 10-bit PQ picture at code 769, When `ovt_hdr_measure` runs, Then `max_nits` is within 1 % of 1000 cd/m². 2. Given a random BT.2020 PQ picture (limited and full range, 4:2:0), When measured, Then `max_nits`, `fall_nits`, `p99_nits`, `min_nits` are within 1 % of the float64 method of `tests/oracles/normalize/nits_reference.py` and two runs give identical bytes.
**Size:** S (umbrella M).
**Notes / pitfalls:** MaxFALL is the per-frame average over the active picture area (crop applied), MaxCLL the maximum (CTA-861.3); there is no `--percentile` flag — `p99_nits` per frame is the robust figure (#1295). `ovt_hdr_measure` consumes decoded pictures, not untrusted bytes: no fuzz target.

### WI-3.532b — `ovt hdr` command (part b of WI-3.532, §16.2.6, #1295)
**Goal:** The `ovt hdr` subcommand of §12.2.11 over the part-a measurement: `--metadata`, `--measure`, `--threshold`, `--dynamic`, `--compare-declared`, `--frames`, csv.
**Depends on:** WI-3.532, WI-1.507, WI-1.223, WI-1.402.
**Produces:** `cli/src/cmd/hdr.cpp`, CLI tests on the committed synthetic PQ fixtures.
**Interface:** §12.2.11 flags and output (`csv` needs `--measure`; `CLI-0012` Error for unsupported matrices), `HdrReport`; §12.3.12.
**Steps:** 1. Flags; 2. declared-metadata collection via `ovt_container_hdr_metadata` and `ovt_stream_color`; 3. `--measure` loop: software decode in the coded bit depth with film grain applied (AV1), `ovt_hdr_measure` per frame, CTA-861.3 sequence MaxCLL/MaxFALL over `--frames <sel>`; 4. `--dynamic` records from SEI/OBU metadata units; 5. `--compare-declared` per §12.2.11; 6. tests.
**Acceptance tests:** 1. Given a synthetic PQ stream with code value 769 (≈ 1000 nits) everywhere, When `ovt hdr --measure` runs, Then `max_nits` within 1 % of 1000. 2. Given `--compare-declared` with declared MaxCLL 1000 and measured 1200, When `ovt hdr` runs, Then diagnostic `VQ-HDR-0002` Warning (§12.2.11; chapter 09 §9.11.4 registry).
**Size:** M.
**Notes / pitfalls:** the §16.6.5 gate row 8 (`ovt hdr --measure` within 1 % of `nits_reference.py`) runs through this command; `-f csv` diagnostics go to stderr (§12.1.4).
### WI-3.533 — `ovt_metrics_push` in-memory path
**Goal:** Allow scoring of frames supplied as `ovt_Picture` without a stream (Python `score_frames`, unit tests).
**Depends on:** WI-3.530.
**Produces:** `core/src/metrics/push_source.cpp`, tests.
**Interface:** §12.3.13 `ovt_metrics_push`, `ovt_metrics_finish`; `spec_json` with `"reference":"push"`.
**Steps:** 1. A `FrameSource` implementation fed by pushed `ovt_Picture`s (reference counted; the job holds a reference until scored); 2. normalisation path identical to stream sources; 3. `finish()` = drain + pooling + report.
**Acceptance tests:** 1. Given identical ref/dist planes, When pushed and finished with `psnr`, Then value is `inf` encoded as `1e9` (chapter 09 rule) and `ssim == 1.0`.
**Size:** S.
**Notes / pitfalls:** Pushed planes are borrowed for the duration of the call only (D4): the host copies or scores synchronously; a caller that frees the buffer after `ovt_metrics_push` returns is correct. Mixed push/stream use on one job is `OVT_E_INVALID_ARG`.
### WI-4.540 — Python package skeleton, pybind11 bindings, wheels
**Goal:** Build `ovt._core` over the C API with the object model of §12.4.2 for `open/Container/Stream/index/frames/unit/picture`. Split by the coordinator (2026-12-20, §16.2.6) into three parts delivered one after another on one branch: WI-4.540a = package skeleton and `_core` bindings (PR #1135), WI-4.540b = pure-Python object model, WI-4.540c = wheels workflow. WI-4.540 is Done when all three are.
**Depends on:** WI-1.511, WI-1.512.
**Produces:** `python/pyproject.toml`, `python/CMakeLists.txt` (target `ovt_py`), `python/src/_core.cpp`, `python/ovt/{__init__,_errors,_fb,_container,_stream,_picture}.py`, `python/ovt/_core.pyi`, `python/ovt/py.typed`, `python/tests/test_open.py`, `.github/workflows/wheels.yml` (chapter 13).
**Interface:** §12.4.2.
**Steps:** 1. scikit-build-core config, one extension per interpreter (`CIBW_BUILD="cp311-* cp312-* cp313-*"`); 2. holder classes with buffer protocol; 3. exception mapping; 4. generated FlatBuffers Python comes from WI-0.083/WI-0.095 under `python/ovt/fb/` (chapter 06; no `ovt/_fb/` copy, chapter 16 §16.3.13); 5. dataclass views; 6. GIL release; 7. cibuildwheel matrix; 8. `auditwheel`/`delocate` bundling of `libovt_core` + deps; 9. stubs + mypy.
**Acceptance tests:** 1. Given a wheel built by `wheels.yml`, When `pip install ovt-*.whl && python -c "import ovt; print(ovt.__version__)"` runs on that platform's runner (the FR-API-008 acceptance line; `python/tests/test_open.py::test_version_and_api`, CTest `python_api_pytest`, is the same check run by the cibuildwheel test command against every repaired wheel; #1132), Then it exits 0. 2. Given `s.frames[0]`, When read, Then `.type` is a `str` from `FrameType`. 3. Given `Picture.y`, When its flags and base are inspected, Then `y.flags.writeable is False` and `y.base` keeps the picture alive (`del pic; next(decoder); y.sum()` works — the capsule's `ovt_picture_release` runs only when the last view dies).
**Size:** L.
**Notes / pitfalls:** pybind11 does not support `Py_LIMITED_API`, so there is no abi3 wheel: build one extension per supported CPython (3.11–3.13) and add a new `cp3xx-*` entry when a new CPython is released. `auditwheel` rejects a wheel that links the system `libstdc++` newer than `GLIBCXX_3.4.25` — link it statically (§12.4.1). Record both in `python/README.md`. **Overlap:** step 4 reuses `python/ovt/fb/` produced by WI-0.083/WI-0.095; do not vendor a second generated copy under `ovt/_fb/`. See chapter 16 §16.3.

### WI-4.540a — Python package skeleton and `ovt._core` bindings (part a of WI-4.540, §16.2.6, PR #1135)
**Goal:** Steps 1, 2, 3, 6 and 9 of WI-4.540: scikit-build-core package, the pybind11 extension over the C API with holder classes, exception mapping, GIL release and stubs.
**Depends on:** WI-1.511, WI-1.512.
**Produces:** `python/pyproject.toml`, `python/CMakeLists.txt` (target `ovt_py`), `python/src/_core.cpp`, `python/ovt/{__init__,_errors}.py`, `python/ovt/_core.pyi`, `python/ovt/py.typed`, `python/tests/test_open.py`; the pybind11 pin in `tools/requirements-test.txt` and `third_party/VERSIONS.md` (#1133).
**Interface:** §12.4.1, §12.4.2.
**Steps:** steps 1, 2, 3, 6 and 9 of WI-4.540.
**Acceptance tests:** WI-4.540 acceptance tests 1 (the FR-API-008 import and version check, #1132) and 3 (`Picture.y` view: `writeable` False, `base` keeps the picture alive), both run against the build tree (`python/tests/test_open.py`, CTest `python_api_pytest`).
**Size:** M.
**Notes / pitfalls:** as WI-4.540; pybind11 comes from PyPI, `ovt_py` links the shared `ovt::core` (#1133).

### WI-4.540b — Python object model: `_fb`, `_container`, `_stream`, `_picture` (part b of WI-4.540, §16.2.6)
**Goal:** Step 5 of WI-4.540: the dataclass views over `python/ovt/fb/` (WI-0.095; no `ovt/_fb/` copy) and the full `__init__` exports.
**Depends on:** WI-4.540a.
**Produces:** `python/ovt/{_fb,_container,_stream,_picture}.py`, the full `__init__` exports, object-model tests appended to `python/tests/test_open.py`.
**Interface:** §12.4.2.
**Steps:** step 5 of WI-4.540.
**Acceptance tests:** WI-4.540 acceptance test 2 (`s.frames[0].type` is a `str` from `FrameType`).
**Size:** S.
**Notes / pitfalls:** as WI-4.540 (Overlap: `python/ovt/fb/` is WI-0.083/WI-0.095's).

### WI-4.540c — Wheels workflow (`wheels.yml`, cibuildwheel, repair) (part c of WI-4.540, §16.2.6)
**Goal:** Steps 7 and 8 of WI-4.540: the cibuildwheel matrix and `auditwheel` / `delocate` bundling of the shared `libovt_core` and its dependencies.
**Depends on:** WI-4.540b.
**Produces:** `.github/workflows/wheels.yml`, `python/README.md`, `tools/ci/wheel-before-all.sh`.
**Interface:** chapter 13 §13.7.1 `python-wheels` row; §12.4.1 Wheels and Bundled native code rows.
**Steps:** steps 7 and 8 of WI-4.540.
**Acceptance tests:** WI-4.540 acceptance test 1 run against the installed wheel as cibuildwheel's test step (`pytest python/tests/test_open.py` on cp311–cp313, manylinux_2_28 and macOS 13.0).
**Size:** M.
**Notes / pitfalls:** deviations from the §13.7.1 `python-wheels` row, recorded here until the owner rules: build only — no PyPI trusted-publishing step and no `id-token` permission (publishing waits for the owner); pull requests build the Linux x86_64 wheels only, pushes to `main` and tags the full matrix; the wheel's core is built with `OVT_PATENT_CODECS_IN_CORE=OFF` and without plugins or UVQ (§12.4.1 Bundled native code).
### WI-4.541 — Python analysis bindings: `Analysis`, `Stream.analyze/analyze_range`, `FrameAnalysis`, planes (part a, §16.2.6)
**Goal:** §12.4.2 `ovt._core.Analysis`, `Stream.analyze/analyze_range`, `FrameAnalysis` with zero-copy grids, `plane()`. `block_at`, `to_yuview_csv` and `ovt.export_yuview_csv` are WI-4.541b.
**Split (§16.2.6, coordinator 2026-12-22, PR #1246):** part a (this block) = the bindings and acceptance tests 1 and 2; part b (WI-4.541b, below) = `block_at`, the YUView export, the two examples and acceptance test 3, which depends on `tools/yuview_csv_lint.py`. WI-4.541 is Done only when both parts are.
**Depends on:** WI-4.540, WI-2.523.
**Produces:** `python/ovt/_analysis.py`, `python/src/_analysis.cpp`, `python/tests/test_analysis.py`.
**Interface:** §12.4.2 `FrameAnalysis`, `Stream.analyze/analyze_range`; C API §12.3.10.
**Steps:** 1. `ovt_analysis_frame`/`_range` wrappers releasing the GIL; 2. `CellGrid` vectors as read-only numpy views over the FlatBuffer (holder keeps the `ovt_Buffer`); 3. `plane()` over `ovt_analysis_plane` as a zero-copy view whose holder counts live views on the session; the next `analyze`/`analyze_range` call refuses while views are alive, serialised on the busy flag, closing never raises (#1243; tests: a slice outliving `del y` still blocks and the block lifts when it dies; the `analyze_range` loop pattern); 4. tests.
**Acceptance tests:** 1. Given the FR-API-002 acceptance line (chapter 04), When it is run against the wheel, Then it passes. 2. Given a `FrameAnalysis` `fa`, When `fa.grid.qp.shape` is read, Then it equals `(cells_h, cells_w)`. 3. Moved to WI-4.541b.
**Size:** M.
**Notes / pitfalls:** numpy views over a FlatBuffer vector must keep the owning `ovt_Buffer` alive (capsule as base object); `writeable=False`. Release the GIL only around the C calls, never while touching Python objects.
### WI-4.541b — Python analysis bindings: `block_at`, YUView export and examples (part b of WI-4.541, §16.2.6)
**Goal:** §12.4.2 `FrameAnalysis.block_at`, `FrameAnalysis.to_yuview_csv`, `ovt.export_yuview_csv`, and the two examples.
**Depends on:** WI-4.541, WI-2.584 (`tools/yuview_csv_lint.py`).
**Produces:** the `block_at`/`to_yuview_csv`/`export_yuview_csv` additions in `python/ovt/_analysis.py` and `python/src/_analysis.cpp`, `python/examples/plot_qp_map.py`, `python/examples/export_yuview.py`, their tests in `python/tests/test_analysis.py`.
**Interface:** §12.4.2 `FrameAnalysis.block_at`, `to_yuview_csv`; the chapter 06 YUView CSV exporter (WI-0.089); the model helper library (chapter 06 WI-0.084).
**Steps:** 1. `to_yuview_csv` via the chapter 06 exporter compiled into the extension (§12.4.1, #1239); `append=True` writes rows only after checking the header's statistic types, `ValueError` otherwise; `ovt.export_yuview_csv(path, frames)` for one exact file; 2. `block_at` via the model helper library (`tree`/`grid` helpers compiled in, #1239); 3. examples (`export_yuview.py` uses `ovt.export_yuview_csv`) and tests.
**Acceptance tests:** 1. Given `export_yuview.py` on the `fast` AV1 corpus, When its output is checked, Then `tools/yuview_csv_lint.py` (chapter 14 WI-0.567 / WI-2.584) passes.
**Size:** S.
**Notes / pitfalls:** the export must call the core exporter, never format CSV in Python (the byte-identity rule of WI-2.488 Notes applies to the Python package too).
### WI-4.542 — Python metrics and BD-rate bindings
**Goal:** `ovt.metrics.run`, `score_frames`, `MetricsResult.to_pandas/to_vmaf_json/map`, `ovt.bdrate`.
**Depends on:** WI-4.540, WI-3.530–WI-3.533.
**Produces:** `python/ovt/metrics.py`, `python/src/_metrics.cpp`, `python/tests/test_metrics.py`, `python/examples/batch_vmaf.py`.
**Interface:** §12.4.2 `ovt.metrics.*`, `ovt.bdrate`; C API §12.3.13.
**Steps:** 1. Build `spec_json` from keyword arguments (validated against `core/schema/normalization_config.schema.json`, chapter 09 §9.2.4); 2. `ovt_metrics_job_*` wrappers with `JobEvent` → `Progress` callbacks; 3. `MetricsResult` views over the `MetricsReport` buffer, `to_pandas`, `to_vmaf_json` (via `ovt_metrics_export_vmaf_json`), `map()` via `ovt_metrics_map`; 4. `score_frames` over `ovt_metrics_push/finish`; 5. `ovt.bdrate` over `ovt_bdrate`; 6. tests against the chapter 14 Netflix vectors.
**Acceptance tests:** 1. Given the FR-API-004 acceptance line (chapter 04), When it is run against the wheel, Then it passes. 2. Given identical planes `a`, When `score_frames(a, a, metrics=["ssim"])` is called, Then it returns `{"ssim": 1.0}`.
**Size:** M.
**Notes / pitfalls:** Progress callbacks arrive on a worker thread: marshal to Python with the GIL re-acquired and swallow exceptions into a cancellation (never propagate across the ABI, rule 8). BD-rate helpers must accept numpy arrays and plain lists.
### WI-4.543 — `ovt verify` (and the phase-4 `ovt hrd` wrapper)
**Goal:** Implement §12.2.12 (hash SEI, `--levels` and against-oracle modes) and the `ovt hrd` subcommand of §12.2.21 as a thin wrapper over `ovt_index_hrd_trace`.
**Depends on:** WI-2.521, WI-2.521d (`ovt_verify_*`, #1289), WI-4.105, WI-4.106 (HM oracle plugin and verify comparator), WI-4.112 (HRD trace for `ovt hrd`, §12.2.21).
**Produces:** `core/src/decode/picture_hash.cpp` (MD5/CRC/checksum per H.265 D.3.19), `core/src/index/level_limits.cpp` (`--levels` tables for H.264 A.3, H.265 A.4, AV1 Annex A), `cli/src/cmd/verify.cpp`, `cli/src/cmd/hrd.cpp`, tests on HEVC conformance streams (all carry hash SEI).
**Interface:** `VerifyReport`, `HrdTrace`; C API `ovt_decoder_*`, `ovt_analysis_plane`, `ovt_verify_*` (§12.3.10, #1289), `ovt_index_hrd_trace` (§12.3.8).
**Steps:** 1. Flags incl. aliases (`--hash`, `--picture-hash`, `--plugin-compare`); 2. hash-SEI mode: decode with the software decoder, compute the three hash kinds over cropped planes, compare per plane; 3. `--levels`: read profile/tier/level and the limit tables, check picture size, sample rate, DPB size, tiles/slices, HRD bit rate; 4. against-oracle mode via `ovt_verify_*` (§12.3.10) with `--tolerance`/`--stop-on-first`/`--report-planes` (`--report-planes` reads both handles' planes with `ovt_analysis_plane_copy` and the map with `ovt_verify_map`; #1289); 5. `ovt hrd`: map flags onto `ovt_HrdOptions`, print `HrdTrace` (json/csv/text); 6. tests.
**Acceptance tests:** 1. Given every HEVC conformance stream in the corpus, When `ovt verify --hash-sei`, Then exit 0. 2. Given a stream with one flipped sample in `mdat`, When `ovt verify` runs on it, Then exit 8 and `first_mismatch_xy` set. 3. Given corpus file `syn_h264_hrd_cbr` (chapter 07 WI-4.112), When `ovt hrd --type nal -f json`, Then `overflow_count == 0` and `underflow_count == 0`. 4. Given a stream whose SPS signals level 4.0 but whose picture size exceeds `MaxLumaPs` of that level, When `--levels`, Then `checks.levels == "fail"` and exit 8.
**Size:** M.
**Notes / pitfalls:** H.265 D.3.19 checksum: per sample `xorMask = (x & 0xFF) ^ (y & 0xFF) ^ (x >> 8) ^ (y >> 8)`, sum of `(sample & 0xFF) ^ xorMask` and, for > 8 bit, `(sample >> 8) ^ xorMask`, modulo 2^32; CRC is the CRC-16 polynomial 0x1021 over the samples in raster order with the bit order of D.3.19 (MSB first, 8-bit samples one byte, > 8-bit two bytes MSB first); MD5 for > 8 bit uses little-endian 2-byte samples. Copy the three procedures from the HM `SEIDigest`/`TComPicYuvMD5.cpp` behaviour and test against HM's own hash SEIs, not from memory. `ovt hrd` oracle (Reviewer D, WI-4.470, 2026-12-22): WI-4.470 AT1 and AT3 were run against the raw `ovt_index_hrd_trace` output because this subcommand did not exist yet, so the WI-4.543 test or acceptance record MUST check that `ovt hrd --format json` equals `ovt_index_hrd_trace` (same `HrdTrace`, canonical JSON) on `syn_h264_hrd_cbr` (chapter 14 §14.3.3 recipe 65) and on the halved `jctvc_HRD_A_Fujitsu_3` clip of WI-4.470a (`tools/hevc_halve_bit_rate.py`).
### WI-4.544 — `ovt doctor`
**Goal:** Implement §12.2.16.
**Depends on:** WI-2.520, WI-1.407 (display capability probe), WI-1.400 (headless `pl_gpu` enumeration), WI-2.171 (HW decoder probe).
**Produces:** `cli/src/cmd/doctor.cpp`, `core/src/decode/hw_probe.cpp`, `render/src/render_probe.cpp` (exposed as `ovt_render_probe_json` in `render/include/ovt/render/probe.h`; CLI links `ovt_render` only for this command and only if `OVT_CLI_WITH_RENDER_PROBE=ON`, default ON on desktop, OFF on Android), tests.
**Interface:** `DoctorReport`; `ovt_plugins_list`, `ovt_build_info_json`, `ovt_render_probe_json`, `ovt_cache_report`.
**Steps:** 1. Collect build info, env vars, plugin search paths and `PluginList`; 2. HW decoder probe per codec at 1080p/4K through `ovt_decoder_open(..., 2 /*hw required*/)` on embedded 2-frame test streams; 3. GPU/display probe through `ovt_render_probe_json` unless `--no-gpu`; 4. CPU features via Highway; 5. `--decode-test`; 6. text renderer and tests.
**Acceptance tests:** 1. Given `--no-gpu` in CI, When `ovt doctor --no-gpu -f json` runs, Then exit 0, `gpu_json == "{}"` and `displays_json == "[]"`. 2. Given a machine without HEVC plugin, When `ovt doctor` runs, Then a Warning diagnostic `DEC-PLUGIN-0001` (chapter 07 §7.9) naming `h265`. 3. Given a probe that throws, When `ovt doctor` runs without and with `--strict`, Then the report has a `fail` row with a `CLI-0012` Warning and the exit code is 0, then 1 (#1128).
**Size:** M.
**Notes / pitfalls:** `doctor` must never fail hard: every probe is wrapped so a crashing probe (e.g. Vulkan loader) yields a `fail` row, exit 0 unless `--strict` (flag table of §12.2.16). Do not load plugins from user paths before the signature check (chapter 13 §13.4.6 rules apply on Android). #1128 (reviewer C): not-available findings are `CLI-0012`; `--decode-test` results are `hw_decoders` lines; `ovt_render_probe_json()` is one `{gpu, displays}` document split by the CLI; the envelope `code` pattern in `ovt-cli-1.schema.json` was widened for qualified codes.
### WI-4.545 — Python docs, examples CI and typing gate
**Goal:** Sphinx docs, the `python-test` CI job (pytest + every example on the `fast` corpus), `python-typecheck` (`mypy --strict`) and `python-docs` (`sphinx-build -W`) — job names as in chapter 13 §13.7.1.
**Depends on:** WI-4.541, WI-4.542.
**Produces:** `python/docs/conf.py`, `python/docs/*.rst`, the jobs `python-test`, `python-typecheck`, `python-docs` in `.github/workflows/ci.yml` (chapter 13 §13.7.1 rows; no separate `python.yml`).
**Interface:** none (docs/CI only); consumes the public package of §12.4.2.
**Steps:** 1. Sphinx project with `autodoc`/`napoleon` over `ovt` and the `.pyi` stubs; 2. `python-test` job running `pytest` and every `python/examples/*.py` against the `fast` corpus subset; 3. `mypy --strict python/ python/examples/`; 4. publish `docs/python/` from the release job.
**Acceptance tests:** 1. Given a PR touching `python/`, When the `python-test` and `python-typecheck` jobs run, Then `pytest`, every `python/examples/*.py` (on the `fast` corpus) and `mypy --strict python/ovt` exit 0. 2. Given the docs tree, When the `python-docs` job runs `sphinx-build -W`, Then it exits 0 (warnings are errors).
**Size:** S.
**Notes / pitfalls:** Run the examples against the `fast` corpus subset only (CI time); `mypy --strict` on the stubs must pass with the pinned numpy version — numpy typing changes between minor releases, so pin it in `python/requirements-dev.txt`.
### WI-4.546 — Optional: Python console panel and "Open in terminal" (MAY)
**Goal:** §12.5 items 2–3 behind `OVT_BUILD_GUI_PYTHON`.
**Depends on:** WI-4.540, WI-1.451 (dock manager).
**Produces:** `app/src/python/EmbeddedPython.h/.cpp`, `app/qml/panels/PythonConsole.qml`, `app/src/OpenInTerminal.cpp`.
**Interface:** §12.5 items 2–3 (`app.container`, `app.stream`, `app.frame`, `app.selection`, `app.show`); chapter 11 setting `gui.terminal_command`.
**Steps:** 1. CMake option `OVT_BUILD_GUI_PYTHON` (chapter 13 §13.2.2) linking `libpython3` only when ON; 2. interpreter on a dedicated thread, `ovt` imported in-process against the open handles via the jobs pool; 3. console panel (input line, history, output view) as a dock; 4. "Open in terminal" per platform; 5. tests behind the option.
**Acceptance tests:** 1. Given the option ON on macOS, When `app.frame` is typed, Then the current display index prints. 2. Given OFF (default), When the app bundle is built, Then no `libpython` dependency in the bundle (`otool -L`).
**Size:** L.
**Notes / pitfalls:** the embedded interpreter must never run on the GUI thread (chapter 11 §11.7: ≤ 50 ms rule); `Py_Initialize` once per process and keep the GIL released while the console is idle; the console shares the open handles, so a script that closes a file must go through the jobs model, not the raw C API.

---

### Glossary additions (chapter 12)

Every term this chapter uses is defined in chapter 2 (Glossary). The entries below add chapter-specific detail that chapter 2 does not carry; entries that merely repeated chapter 2 were removed.

- **min-CVS** — the minimal set of units (parameter sets + decode chain from the preceding RAP) required to decode a given picture; `ovt extract --frames` emits it.
- **selector grammar** — the single range syntax of §12.1.5 (`N`, `A-B`, `A-`, `A-B/S`, `A,B,C`, `rap`, `every:N`, `all`) used by every range-valued CLI option.
**Notes / pitfalls:** The embedded interpreter shares the process with Qt: never call into the GUI from the console thread without `QMetaObject::invokeMethod`; a blocking console call must not stall the render loop (run it on the pool, `ovt_Job` cancellable from the GUI).
