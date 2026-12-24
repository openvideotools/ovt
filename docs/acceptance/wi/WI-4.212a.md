# WI-4.212a acceptance record

Spec version: see the PR body. PR #1308 (merge commit `434297df81fe2a66be9c4c3f5e21cdca2ae1280b`).

Both corpus cases skip when the corpus is absent, so they did not run in the PR's CI. They ran in the first nightly
`corpora-linux` job whose head contains the merge commit.

Run: nightly run 51554707026 (event `schedule`, head `493259cfda8e6f7a1a9fe1421913d9e243975c98`), job `corpora-linux`
159334971347. Machine: GitHub-hosted runner `GitHub Actions 1000033882`, image `ubuntu-22.04` 20261213.390.1.
Date: 2026-12-24 (job 09:22Z to 11:57Z).

## Test 1: `syn_mp4_cenc_cbcs` with a PlayReady `pssh`

Test: `cenc report: syn_mp4_cenc_cbcs with a PlayReady pssh reports the WRMHEADER KID` (`[container][cenc][report]`).
Result: Passed (ctest test #1027, 0.02 s). The test appends the `pssh` to the corpus file in memory, as the spec
allows (ruling #1309: the check runs through the C API, not `ovt probe`).

## Test 2: `smooth_piff.ismv` is scheme `piff` with per-sample IVs

Test: `cenc report: smooth_piff.ismv is scheme piff with per-sample IVs` (`[container][cenc][report]`, corpus entry
`syn_mp4_piff`).
Result: Passed (ctest test #1060, 0.03 s).

The job as a whole failed on 35 other tests of 919; neither is a "cenc report:" case.
