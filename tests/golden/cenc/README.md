<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: CC-BY-SA-4.0
-->
# CENC per-sample goldens

`<corpus id>.mp4ff-senc.json`: the IV and the subsample list of every `senc` sample of every track (moov part,
then the fragments in file order), read with mp4ff (the module version of `tests/golden/isobmff/ORACLES.json`;
`mp4ff-info` itself does not print them). They are the oracle of the WI-1.221 acceptance tests
(`cenc: mpegff_video_cenc_128iv ...` for 1.221a, `cenc: mpegff_video_cenc_roll_frag1s ...` for 1.221b) and of
WI-1.571b AT1 (`isobmff views: syn_mp4_cenc_cbcs senc IVs and subsamples ...`, #1376). A sample whose `senc` carries
no IV (per-sample IV size 0, as in `cbcs` with a constant IV) prints `"iv": ""`, and the track prints the `tenc`
`default_constant_iv` instead. The oracle image builds the dump as `mp4ff_senc` (stamp
`$OVT_ORACLES_STAMPS/mp4ff_senc.version`); `tools/tests/test_mp4ff_senc_crosscheck.py` checks it there against
`mp4ff-info -l senc:1` on the fragmented file and against every golden below.
Regenerate inside the oracle image, with the corpus fetched:

    python -I tools/fetch_corpora.py --ids mpegff_video_cenc_128iv --cache-dir "$OVT_CORPUS_CACHE"
    (cd tests/oracles/mp4ff_senc && go run . "$OVT_CORPUS_CACHE/mpegff_video_cenc_128iv/video_cenc_128iv.mp4") \
        > tests/golden/cenc/mpegff_video_cenc_128iv.mp4ff-senc.json

    python -I tools/fetch_corpora.py --ids mpegff_video_cenc_roll_frag1s --cache-dir "$OVT_CORPUS_CACHE"
    (cd tests/oracles/mp4ff_senc \
        && go run . "$OVT_CORPUS_CACHE/mpegff_video_cenc_roll_frag1s/video_cenc_roll_frag1s.mp4") \
        > tests/golden/cenc/mpegff_video_cenc_roll_frag1s.mp4ff-senc.json

    python -I tests/corpora/synthetic/generate.py --only syn_mp4_edit_list_frag_cenc --out "$OVT_CORPUS_CACHE" --check
    mp4ff_senc "$OVT_CORPUS_CACHE/syn_mp4_edit_list_frag_cenc/syn_mp4_cenc_cbcs.mp4" \
        > tests/golden/cenc/syn_mp4_cenc_cbcs.mp4ff-senc.json
