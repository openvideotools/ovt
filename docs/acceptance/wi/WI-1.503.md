# WI-1.503 acceptance record

Parts: a (#830, merged), b (#836, merged) and c (#840). Spec version: 1.0-rc50.

Every acceptance line is an automated test (see the PR bodies). The tests labelled `needs-corpus` skip in
CI because their streams are generated corpus files, so this record covers them: AT1 on `syn_mp4_frag`,
AT3 on `syn_h265_main10_pq_hdr_mismatch` (recipe 23) and the AT4 corpus test.

## AT1, AT2, AT3, AT4, AT5 (`ctest -R "probe AT"`)

AT3: Given a stream whose `colr` box disagrees with the SPS VUI, When `ovt probe --hdr`, Then
`hdr[].box_vs_bitstream_mismatch` is true and `hdr[].diagnostics` holds one CNT-5001..CNT-5006 row (#829).

Automated: `probe AT3: --hdr flags the colr vs SPS VUI mismatch with a CNT-50xx finding`,
`probe AT1 on syn_mp4_frag: init and media segments joined` and `probe AT4 on a corpus file`
(`cli/tests/test_probe.cpp`, `[cli][probe][needs-corpus]`), plus the four `fast` AT tests.

Date: 2026-11-28 21:29 UTC. Head: 5a43517. Machine: Mac Mini, Apple M4 (arm64), macOS 15.8.2.
Preset: `macos-arm64-debug` (build rc=0). Corpus files generated with the local oracle image.

```console
$ generate.py --check      # inside the oracle image
generate syn_h265_main10_pq_hdr
generate syn_h265_main10_pq_hdr_mismatch
bbc5a832dce68263dd94bb81003774c8b678e7f4b976799a9424f41dfaecf076  syn_h265_main10_pq_hdr
fb7fb81cb3ba343e6182c99b916e9908eb88eced1b4b54a8487bc2634aeb26b3  syn_h265_main10_pq_hdr_mismatch
generate rc=0
4cfd8d0583ed2dfc4294f4192563c82385cf37d546a707eb2d127d3966e367ba  syn_mp4_frag
generate syn_mp4_frag rc=0

$ OVT_REQUIRE_CORPORA=1 ctest --preset macos-arm64-debug -R "probe AT" --output-on-failure
1/7 Test #1883: probe AT2: --expand 1 leaves every box below level 1 without fields ...........   Passed    0.05 sec
2/7 Test #1870: probe AT1 on syn_mp4_frag: init and media segments joined .....................   Passed    0.05 sec
3/7 Test #1948: probe AT4: -f json is byte-identical across runs ..............................   Passed    0.04 sec
4/7 Test #1874: probe AT4 on a corpus file ....................................................   Passed    0.05 sec
5/7 Test #1914: probe AT1: --fragments -f csv has one row per moof ............................   Passed    0.01 sec
6/7 Test #1895: probe AT5: --list-diagnostics lists the registry without an input .............   Passed    0.02 sec
7/7 Test #1924: probe AT3: --hdr flags the colr vs SPS VUI mismatch with a CNT-50xx finding ...   Passed    0.02 sec
100% tests passed out of 7
```

Result: Passed. The generated hashes match `tests/corpora/manifest.json`. A first pass before
`syn_mp4_frag` was generated failed only `probe AT1 on syn_mp4_frag` with "corpus file missing"; the run
above is after generating it.
