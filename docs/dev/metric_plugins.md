# Writing a metric plugin

This guide shows how to add your own quality metric to Open Video Tools without rebuilding or relinking OVT. It
walks through the example plugin in [`plugins/ovt-metric-example/`](../../plugins/ovt-metric-example/), which
implements `msad`, the mean absolute difference between a reference and a distorted picture. The specification is
chapter 9 §9.2.2 (the ABI) and §9.12 (this work item); where this guide and the specification differ, the
specification wins.

## What a metric plugin is

A metric plugin is a shared library named `libovt_metric_<id>.so` (`.dylib` on macOS) that exports exactly one
function, `ovt_metric_v1()`. The function returns a table of five function pointers (`descriptor`, `create`,
`destroy`, `score`, `finish`). The host loads the library with `dlopen`, checks the table and the descriptor, and
from then on lists the metric next to the built-in ones: `ovt plugins --metrics`, `ovt metrics --metric <id>` and the
metrics C API all see it.

A plugin links **nothing** from OVT. The only header it needs is
[`core/include/ovt/abi/metric_v1.h`](../../core/include/ovt/abi/metric_v1.h), which is plain C11 and BSD-2-Clause,
so it can also be used from C++, Rust, Zig and other languages that can call C. The example is written in C on
purpose, to show that no C++ header is needed.

Rules that are easy to miss:

- `<id>` in the file name must equal the `id` in the descriptor and match `[a-z0-9_]{1,32}`. A mismatch rejects the
  plugin (`VQ-PLUG-0001`).
- A file must export `ovt_metric_v1` **or** `ovt_analysis_decoder_v1`, never both.
- `abi_version` must be 1 and `struct_size` must cover the whole table. A plugin built against a newer ABI is
  rejected; OVT never guesses.
- The host creates one instance per job, metric and chunk and uses it from one thread only. Keep per-sequence state
  in the instance, not in globals, and you need no locks.

## The five entry points

| Entry point | What it does | In the example |
|---|---|---|
| `descriptor()` | Returns the `MetricDescriptor` FlatBuffer: id, name, kind, domain, value range, licence, version. The bytes must stay valid until the library is unloaded. | `msad_descriptor()` builds the bytes once into a static array. |
| `create(options_json, &out)` | Makes an instance from a JSON object (`"{}"` for defaults). Unknown keys must return `OVT_E_INVALID_ARG` so that typos are caught. | `msad_create()` accepts only an empty object. |
| `score(m, ref, dist, id, &out)` | Scores one frame pair and returns a `FrameScore` FlatBuffer. `ref` is `NULL` for no-reference metrics. | `msad_score()` |
| `finish(m, &out)` | Ends the sequence; may return one sequence-level `FrameScore` (with `frame` absent), or `data == NULL`. | `msad_finish()` returns the mean over all frames. |
| `destroy(m)` | Frees the instance. | `msad_destroy()` |

Ownership: the `FrameScore` you return belongs to the instance until the next `score`, `finish` or `destroy` call
on it. The host copies it at once, so a buffer inside the instance struct is enough. You must never write to the
`ref` and `dist` sample buffers.

## Domains: what the samples look like

The host converts both pictures into the **domain** your descriptor asks for before it calls `score`, so a metric
never has to deal with colour conversion, scaling, bit-depth promotion or cropping. The domain is one of:

| Domain | Samples you receive | Typical use |
|---|---|---|
| `CodeValue` | Integer Y'CbCr code values, 8 to 16 bits, one or two bytes (little-endian) per sample, chroma at the source subsampling | PSNR, SSIM, MSAD |
| `LinearLight` | float32 R, G, B in cd/m², 4:4:4 | HDR metrics that need absolute light |
| `PU21` | float32 PU21-encoded values | perceptually uniform HDR metrics |
| `ICtCp` | float32 BT.2100 ICtCp, 4:4:4 | colour-difference metrics |
| `ModelRGB` | float32 model-specific RGB, 4:4:4 | neural-network metrics |

`ovt_MetricPlanes` carries the pointers, strides in **bytes**, per-plane sizes, `bit_depth`, `sample_bytes`,
`sample_format` and the colour description. Use the stride, never `width * sample_bytes`: rows can be padded. For a
4:0:0 picture `planes` is 1 and `data[1]`, `data[2]` are `NULL`. The example checks all of this at the start of
`score()` (`planes_ok`) and returns `OVT_E_INVALID_ARG` instead of reading out of bounds: do the same, a bad
pointer in a plugin takes the whole process down.

To use another domain, change the one line in the descriptor and the `planes_ok` check; the host does the rest. The
table of exact sample layouts is §9.2.2 of the specification.

## Writing the FlatBuffers by hand (C) or with the builder (C++)

`descriptor()` and `score()` return FlatBuffers described by `core/schema/ovt_metrics.fbs`.

- **In C++** use `flatc --cpp` on that schema (it also needs `ovt_model.fbs`) and `flatbuffers::FlatBufferBuilder`.
  Keep the builder in the instance so the bytes stay alive.
- **In C** there is no official FlatBuffers builder in the OVT tree, so the example ships
  [`src/fbmin.h`](../../plugins/ovt-metric-example/src/fbmin.h), about 150 lines. It writes the buffer front to
  back (root offset, vtable, table, then the strings and vectors the table points to) into a fixed array and
  never allocates. Copy it if it helps; it is MIT-licensed like the rest of the example. It supports exactly what
  the two buffers need: scalar fields, one inline struct (`FrameId`), strings, a vector of strings and a vector of
  doubles.

Two things to know when you write the buffer yourself. First, a field that equals its schema default can simply be
left out (the example omits `higher_is_better = false`). Second, doubles must sit on 8-byte addresses: the buffer
must start 8-aligned and `fb_double_vector` pads so the values do. The FlatBuffers verifier does not insist on it,
but UBSan in OVT's own test runs does, which is how that was found while writing the example.

The host runs the real FlatBuffers verifier on your descriptor when loading, and rejects a malformed one with
`VQ-PLUG-0001`. Your own tests should do the same on every `FrameScore`; `core/tests/metrics/test_metrics_example_msad.cpp`
shows how.

## Frame order, scores and sequence scores

`score()` is called once per frame pair, in increasing reference display index; the `id` you receive names the
distorted picture. You may keep state between calls (motion-based metrics need the previous frame). Return the
numbers in `FrameScore.values`: one per plane (`per_plane = true`), or one combined value. Fill only `frame` and
`values`; `ref_frame`, the frame type and the timestamp are filled in by the host.

Two extensions of that pattern, both in §9.2.2 rule 3:

- A *chunked* metric returns `data == NULL` for most calls and emits one score every N frames
  (`temporal_unit_frames = N`).
- A metric whose score for frame *t* needs frame *t + 1* returns the score of *t* on the call for *t + 1*, and the
  last one from `finish()`.

A `FrameScore` from `finish()` **without** `frame` is the sequence-level score (the example returns the mean per
plane). Leave `frame` out; the host stores such a score as the result's sequence score and never lists it as a
frame.

## Options

`create()` receives one JSON object as text. Parse only the keys you document and return `OVT_E_INVALID_ARG` for
anything else, including a value of the wrong type. The user gives them in the metric's `"options"` object of the job
specification (`{"metrics":[{"id":"msad","options":{...}}]}`, chapter 12 §12.3.13); the host hands you that object
as text. `msad` has no
options, so the example only accepts `{}`, white space around it, an empty string or a `NULL` pointer; a plugin
with options would parse the object there (use a small JSON parser: the host does not link yours and you must not
link libovt-core).

## Maps

Built-in metrics can return a per-block quality map next to the score. ABI version 1 gives a *third-party* plugin
no way to hand a map to the host, so a plugin that is built as in this guide cannot produce maps. List only
`"score"` in `outputs`. If you need maps, ask for them in an OVT issue; it would be a new ABI version, not a change
to this one.

## Determinism

OVT compares results byte for byte in its own tests and users compare runs across machines, so a metric should give
the same bytes for the same input, whatever the thread count or CPU:

- Sum integers exactly (the example sums `uint64_t` and divides once per plane), or add floating-point values in a
  fixed order. Do not let a compiler reorder a sum (`-ffast-math`) and do not use unordered parallel reductions.
- Do not read the clock, the environment or a random source while scoring.
- If you use SIMD, make the scalar and SIMD paths agree bit for bit or document the tolerance in the descriptor
  version string.
- Do not keep state in globals: two jobs can run in one process.

The example has a test that scores the same pair twice and compares the returned bytes.

## Building and installing

The example is a stand-alone CMake project. It needs the directory that holds `ovt/abi/metric_v1.h`; that is
`core/include` in an OVT source tree and `<prefix>/include` in an installed one.

```sh
cmake -S plugins/ovt-metric-example -B build-msad -DOVT_INCLUDE_DIR=<ovt source>/core/include
cmake --build build-msad
```

This produces `build-msad/libovt_metric_msad.so` (`.dylib` on macOS; the example's `CMakeLists.txt` sets the suffix
explicitly, because CMake would otherwise name a macOS module `.so`, which OVT does not look for). Any build system works as long as the output file is named
`libovt_metric_<id>` and the library exports `ovt_metric_v1` (build with hidden visibility and export only that
symbol, as the example does through `OVT_PLUGIN_EXPORT`, so your internals cannot clash with other plugins).

To install, copy the file into one of the directories OVT searches, in this order:

1. directories passed with `--plugin-dir` (CLI) or added by the API;
2. `$OVT_METRIC_PATH`, then `$OVT_PLUGIN_PATH` (colon-separated; `$OVT_PLUGIN_PATH` replaces the directories below
   unless it ends in `:`);
3. the per-user directory: `~/.local/share/ovt/plugins` on Linux (or `$XDG_DATA_HOME/ovt/plugins`),
   `~/Library/Application Support/ovt/plugins` on macOS;
4. the system directories `<prefix>/lib/ovt/plugins` (that is `OVT_PLUGIN_DIR`), such as `/usr/local/lib/ovt/plugins`.

The first directory that holds a given id wins; a second file with the same id is reported as a warning. There is no
other directory for metrics.

## Checking that it works

```sh
ovt plugins --metrics --plugin-dir build-msad          # lists "msad" with kind metric, version 1.0.0, licence MIT
ovt plugins --check   --plugin-dir build-msad          # loads every file; exits 6 with VQ-PLUG-0001 on a bad one
```

A rejected plugin names the reason in the message: wrong ABI version, `struct_size` too small, a descriptor that is
not a valid FlatBuffer, a descriptor id that differs from the file name, or a descriptor string that is not UTF-8.

Test your plugin the way the example does: load it, run the FlatBuffers verifier on the descriptor and on every
score, feed it hand-made pictures with a known answer, feed it bad input (a `NULL` picture, mismatched sizes, a
wrong domain) and expect `OVT_E_INVALID_ARG`, run it under AddressSanitizer and UBSan, and compare it with an
independent implementation on real video. The example's comparison is the FFmpeg `msad` filter on the Netflix
`src01` pair (`tests/oracles/run_ffmpeg_msad.py` makes the reference numbers; the test allows 1e-4).

## Licensing and distribution

The licence of your plugin is yours: the ABI header is BSD-2-Clause so that any licence can link against it, and a
plugin links no OVT code. Put your licence into `descriptor.license`; OVT shows it in `ovt plugins` and the About
dialog. If your metric is covered by patents, say so in that string. The example is MIT. OVT does not ship or sign
third-party plugins. On macOS the OVT application is built so that it may load plugins that were not signed with its
own identity (chapter 13 §13.5), but a plugin you give to other people should still be signed by you.
