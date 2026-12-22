# WI-4.596 acceptance record: golden suite for `ovt-plugin-hm` and `ovt verify --hash-sei` (part a)

Split by the coordinator (#1237): part a = the corrupt set `tests/golden/h265/corrupt/` and the library-level picture
hash tests; part b = the CLI-level AT2 after WI-4.543 (`ovt verify`); AT1 (RExt `hm-grid` golden) stays in part a
and is pending the oracle-image run below (#1241). Mismatch code: `VER-0004` (#1240).

## What no hosted CI lane runs

- `verify_picture_hash_de265` needs the `de265` plugin library. Whether a hosted PR lane builds that plugin is
  checked in the PR's CI log (see the PR body); the run below is the local record.
- `verify_picture_hash_hm` is registered only with `-DOVT_BUILD_PLUGIN_HM=ON` (nightly and the Mac Mini). No hosted
  PR lane builds HM, so this test is **not run by PR CI**; its record is owed from the Mini (commands below).
- The RExt `hm-grid` golden and its test entry (AT1) are not in this PR yet: the golden needs `hm_cu_dump` from the
  oracle image (command below).
- AT2 at the CLI (`ovt verify --hash-sei`, `DEC-H265-0001` read as `VER-0004`) is part b.

## Local run with de265, 2026-12-22

- **Machine:** cloud container (Ubuntu 24.04, x86-64, GCC 13), system libde265 1.0.14 (unpatched), no corpora.
- **Build:** `cmake --preset linux-x64-debug -DOVT_USE_VCPKG=OFF -DOVT_SYSTEM_DE265=ON -DOVT_BUILD_PLUGIN_DE265=ON ...`

```console
$ ctest -R verify_picture_hash
    Test #1: verify_picture_hash_de265 ... Passed
```

All 24 pictures of each clean stream match (MD5, CRC, checksum). With the hash SEI of picture 17 damaged, exactly
picture 17 reports `VER-0004`, and its declared and computed hashes differ in plane 0 only. With slice data of
picture 17 damaged, pictures 17 to 23 report `VER-0004` and 0 to 16 match. The same for all three hash types.

## Independent check of the CRC rewrite (x265 vs OVT)

Question: are x265's chroma CRCs wrong, or is OVT's chroma CRC wrong? Evidence, 2026-12-22, system libde265 1.0.14
(its own CRC code, hash check switched on with `DE265_DECODER_PARAM_BOOL_SEI_CHECK_HASH`; 20-line C driver that pushes
the file, decodes it and prints errors and warnings):

| Stream | libde265 |
| --- | --- |
| x265 `hash=1` (MD5), `hash=3` (checksum), as written | no error |
| x265 `hash=2` (CRC), as written | `image checksum mismatch` |
| `crc_clean.bit` (CRCs rewritten by `tools/h265_set_crc_sei.py`) | no error |
| `md5_slice_f17.bit`, `checksum_slice_f17.bit`, `crc_slice_f17.bit` | `image checksum mismatch` |

So an independent decoder rejects the original x265 CRC stream and accepts the rewritten one, and detects the slice
damage for all three hash types. The luma CRC of the original stream equals ours; the chroma CRCs differ, and the
bitwise D.3.19 computation in `tools/h265_set_crc_sei.py` (written from the specification text, not from
`picture_hash.cpp`) equals OVT's `plane_crc` on every plane of every picture (the de265 run of
`verify_picture_hash_de265`, CRC clean stream, passes on 24 pictures). Limit: libde265 did not flag the SEI-damaged
streams (it appears to check hashes only once per stream or ignores the damaged value); that case is covered by OVT's
comparator alone. No non-x265 CRC stream is available offline; the JCT-VC corpus streams that carry CRC hashes are
fetched on the Mini and the clean-stream test over them is owed there (the HM plugin run of the same executable
covers HM's own CRC computation on these streams).

## Owed: Mac Mini run (HM plugin)

```console
$ cmake --preset macos-arm64-release -DOVT_BUILD_PLUGIN_HM=ON
$ cmake --build --preset macos-arm64-release --target ovt_tests_verify_picture_hash ovt_plugin_hm
$ ctest --test-dir build/macos-arm64-release -R verify_picture_hash_hm --output-on-failure
```

## Owed: RExt golden (AT1)

Inside the oracle image, with the corpus fetched (`tools/fetch_corpora.py --ids jctvc_Main_422_10_A_RExt_Sony_2`):

```console
$ python -I tools/goldens/gen_h26x.py --manifest tests/corpora/manifest.json --out /tmp/gold \
    --only jctvc_Main_422_10_A_RExt_Sony_2 --oracles hm --corpora-dir <corpora>
```

Result goes to `h265/jctvc_Main_422_10_A_RExt_Sony_2.hm-grid.json.gz` and the entry of `h26x-index.json`.
