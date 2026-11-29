# WI-1.457 acceptance record

Parts: a (#857) and b (to follow). Spec version: 1.0-rc52.

Every acceptance line is an automated test (see the PR bodies). The AT1 case on `syn_h264_epb_dense` is tagged
`needs-corpus` and skips in CI, because the stream is a generated corpus file (recipe 22) that the fast-tag
corpora do not include. This record covers it. The same case also checks AT3 (the tooltip of `chroma_format_idc`)
on that SPS.

## AT1 (and AT3) on the SPS of `syn_h264_epb_dense`

AT1: Given the SPS of `syn_h264_epb_dense`, When it is selected, Then row count equals the node count and `name`
texts match. Automated: `SyntaxTreeModel: AT1 on the SPS of syn_h264_epb_dense`
(`app/tests/models/test_syntax_tree_model.cpp`, `[gui][syntax][needs-corpus]`).

Date: 2026-11-29 04:20 UTC. Machine: cloud container, Linux 6.18 x86_64, Ubuntu 24.04, GCC 13.3, Qt 6.4.2.
Preset: `linux-x64-debug` with system dependencies (no vcpkg).

The corpus file comes from recipe 22, with x264 built from source at the pinned version `0.164.3191 4613ac3`. The
system ffmpeg 6.1 wrote the lavfi `src_epb.y4m`, so `generate.py` refuses to run (it checks the ffmpeg version
too), and the recipe's x264 step was run by hand. The output's SHA-256 equals the manifest entry, so this is the
corpus file:

```console
$ ffmpeg -f lavfi -i color=black:size=1280x720:rate=30,format=yuv420p -frames:v 30 src_epb.y4m
$ x264 --threads 1 --preset medium --profile high --qp 1 --keyint 30 --no-scenecut \
    --output syn_h264_epb_dense/syn_h264_epb_dense.264 src_epb.y4m
encoded 30 frames, 238.68 fps, 16.47 kb/s
$ sha256sum syn_h264_epb_dense/syn_h264_epb_dense.264
cd07c483e0770487fc8104e52feec84ae8f816430d5190e05cdd81f028976b2a  syn_h264_epb_dense/syn_h264_epb_dense.264
$ OVT_CORPORA_DIR=<cache> OVT_REQUIRE_CORPORA=1 build/linux-x64-debug/app/tests/ovt_tests_app_models \
    "SyntaxTreeModel: AT1 on the SPS of syn_h264_epb_dense" -s
  REQUIRE( expected.size() > 15 )
with expansion:
  84 > 15
  CHECK( model.node_count() == expected.size() )
with expansion:
  84 == 84
  CHECK( shown.size() == expected.size() )
  CHECK( shown == expected )
  CHECK( model.toolTip(idx) == head.join(" · ") + '\n' + sentence )
All tests passed (15 assertions in 1 test case)
```

The SPS has 84 nodes. The model shows 84 rows, and their Name texts equal an independent preorder walk of the
`ovt_stream_unit_syntax` FlatBuffer.
