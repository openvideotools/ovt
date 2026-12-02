# WI-4.214 acceptance record

## AT3 (hand-decoder coverage of the conformance corpus): manual record

Rule (spec rc67, #945 and #954): the figure is the share of counted boxes in `ovt probe --format json` output over the
Mac Mini conformance corpus that carry decoded `fields` (a hand decoder ran), at least 99 %. Counted boxes are those
whose registry kind is `Leaf` or `ContainerWithPrefix`, plus unknown fourccs (`CNT-1001`, counted as undecoded).
`Container` and `Opaque` boxes and the zero-type `wave` terminator (§8.3.10) are left out of both counts. Part a
(WI-4.214a, PR #947) records an interim figure; WI-4.214b records the final one.

The registry kind is not in the probe JSON, so `wi_4214_at3_count.py` reads it from `box_registry.gen.cpp`. Mini command
(corpus in `$OVT_CORPORA_DIR`, repo checkout at `$REPO` on the head under test, any `ovt` build; the script's
`unknown_fourcc` field must be checked by eye, a nonzero count that is only the synthetic root node is expected to be 0):

```sh
tmp=$(mktemp -d)
i=0
for f in "$OVT_CORPORA_DIR"/*/*.{mp4,m4a,m4v,mov,3gp,heic,avif,cmfv,cmfa}; do
  [ -f "$f" ] && ovt probe "$f" --format json > "$tmp/$i.json"; i=$((i + 1))
done
python3 -I "$REPO/tools/wi_4214_at3_count.py" "$REPO" "$tmp"/*.json
```

Record the command, output, date and machine here.

## Interim record (WI-4.214a)

- First run (superseded definition, every box node counted): Mac Mini, 2026-12-01 19:34 UTC, head 8eed027, 269 files,
  4970 of 6650 = 74.7 %. Log: `mini-947-wi4214-at3-20261201T193450Z.txt` (project files). Below target only because pure
  containers and payload boxes counted; that is why #954 was raised.
- The 21 nodes with fourcc `\x00\x00\x00\x00` are the QuickTime `wave` terminator (§8.3.10), now excluded by the rule.
- Re-run against the amended count: Mac Mini, 2026-12-01 22:37 UTC, head 74c9d5ae, 269 files, log
  `mini-947-wi4214-at3-amended-20261201T223743Z.txt` (project files). Script output 4909 of 4963 (98.91 %), which still
  counted the 21 `wave` terminators because the JSON spells their fourcc as the literal text `\x00\x00\x00\x00`
  (the script now matches that spelling too). Without them: **4909 of 4942 = 99.33 %**, at or above the 99 % target.
- Leftovers (33 undecoded counted nodes): unknown to the registry table the script reads: `©too` 13, `av01` 6,
  `mp4a` 3, `mp4s` 2, `mp4v` 1, `mpod` 1, `©nam` 1, `©ART` 1, `trkn` 1, `fred` 1; registered Leaf boxes without
  fields: `iods` 9, `lhvC` 4, `tyco` 2, `loci` 1 (`loci` is part b). `©too`/`©nam`/`©ART`/`trkn` are iTunes/QuickTime items
  and `av01`/`mp4a`/`mp4s`/`mp4v` are sample entries, which have their own tables rather than box rows, so the script
  counts them as unknown; whether the 13 `©too` nodes are really undecoded in those contexts is for WI-4.214b to check.

## AT1 and AT2

Both run on hand-built boxes on every CI platform in `core/tests/container/phase4_decoders_test.cpp`
(`dec3 built from the Annex F layout ...`, `sv3d: proj/equi bounds decode ...`).
