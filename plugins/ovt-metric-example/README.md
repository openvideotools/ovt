# ovt-metric-example

An example third-party metric plugin for Open Video Tools: `msad`, the mean absolute difference between a reference
and a distorted picture per plane, normalised by the largest sample value (`0` = identical, `1` = maximum). It is
a complete, small plugin: about 270 lines of C11, no dependency on OVT other than `ovt/abi/metric_v1.h`.

| File | What it is |
|---|---|
| `src/msad.c` | The five entry points of the metric ABI and the one exported symbol `ovt_metric_v1` |
| `src/fbmin.h` | A tiny FlatBuffers writer in C, for the descriptor and score buffers |
| `CMakeLists.txt` | A stand-alone project: this is what your own plugin's build file looks like |

Build and install (`<ovt>` is an OVT source tree or install prefix):

```sh
cmake -S plugins/ovt-metric-example -B build-msad -DOVT_INCLUDE_DIR=<ovt>/core/include
cmake --build build-msad
cp build-msad/libovt_metric_msad.so ~/.local/share/ovt/plugins/     # macOS: libovt_metric_msad.dylib
ovt plugins --metrics                                               # lists msad
```

The step-by-step guide is [`docs/dev/metric_plugins.md`](../../docs/dev/metric_plugins.md). The file is named
`libovt_metric_msad` rather than `libovt_metric_example` because the host requires the file-name id to equal the
descriptor id.

Licence: MIT (see `LICENSES/MIT.txt` at the repository root). Copy it freely as the start of your own plugin.
