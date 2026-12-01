# WI-4.214 acceptance record

## AT3 (hand-decoder coverage of the conformance corpus): owed Mini run

Ruled in #945 (spec rc66): AT3 is a manual record. The figure is the share of boxes in `ovt probe --format json` output
over the Mac Mini conformance corpus whose node carries decoded `fields` (a hand decoder ran), at least 99 %. Part a
(WI-4.214a, PR #947) records an interim figure; WI-4.214b records the final one.

Mini command (corpus in `$OVT_CORPORA_DIR`, release or debug `ovt` build; counts every box node recursively):

```sh
for f in "$OVT_CORPORA_DIR"/*/*.{mp4,m4a,m4v,mov,3gp,heic,avif,cmfv,cmfa}; do
  [ -f "$f" ] && ovt probe "$f" --format json
done | jq -s '[.[].result.root | .. | objects | select(has("fourcc"))]
  | {total: length, decoded: (map(select((.fields // []) | length > 0)) | length)}
  | . + {percent: (100 * .decoded / .total)}'
```

## Interim record (WI-4.214a)

- Machine: Mac Mini, 2026-12-01 19:34 UTC, head 8eed027, 269 files.
- Output: 4970 decoded of 6650 box nodes = 74.7 %. Log: `mini-947-wi4214-at3-20261201T193450Z.txt` (project files).
- Why below 99 %: the literal definition counts pure containers and payload boxes (which have no fields to decode)
  against the figure. Metric ambiguity raised as #954; not redefined here.
- The 21 nodes with fourcc `\x00\x00\x00\x00` are the QuickTime `wave` terminator (spec §8.3.10, `is_wave_terminator`),
  by design, not a parser bug.

WI-4.214b records the final figure once #954 is answered.

## AT1 and AT2

Both run on hand-built boxes on every CI platform in `core/tests/container/phase4_decoders_test.cpp`
(`dec3 built from the Annex F layout ...`, `sv3d: proj/equi bounds decode ...`).
