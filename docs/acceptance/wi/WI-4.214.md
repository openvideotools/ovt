# WI-4.214 acceptance record

## AT3 (hand-decoder coverage of the conformance corpus): manual record

Rule (spec rc67, #945 and #954): the figure is the share of counted boxes in `ovt probe --format json` output over the
Mac Mini conformance corpus that carry decoded `fields` (a hand decoder ran), at least 99 %. Counted boxes are those
whose registry kind is `Leaf` or `ContainerWithPrefix`, plus unknown fourccs (`CNT-1001`, counted as undecoded).
`Container` and `Opaque` boxes and the zero-type `wave` terminator (§8.3.10) are left out of both counts. Part a
(WI-4.214a, PR #947) records an interim figure; WI-4.214b records the final one.

The registry kind is not in the probe JSON, so `WI-4.214-at3.py` reads it from `box_registry.gen.cpp`. Mini command
(corpus in `$OVT_CORPORA_DIR`, repo checkout at `$REPO` on the head under test, any `ovt` build; the script's
`unknown_fourcc` field must be checked by eye, a nonzero count that is only the synthetic root node is expected to be 0):

```sh
tmp=$(mktemp -d)
i=0
for f in "$OVT_CORPORA_DIR"/*/*.{mp4,m4a,m4v,mov,3gp,heic,avif,cmfv,cmfa}; do
  [ -f "$f" ] && ovt probe "$f" --format json > "$tmp/$((i++)).json"
done
python3 -I "$REPO/docs/acceptance/wi/WI-4.214-at3.py" "$REPO" "$tmp"/*.json
```

Record the command, output, date and machine here.

## Interim record (WI-4.214a)

- First run (superseded definition, every box node counted): Mac Mini, 2026-12-01 19:34 UTC, head 8eed027, 269 files,
  4970 of 6650 = 74.7 %. Log: `mini-947-wi4214-at3-20261201T193450Z.txt` (project files). Below target only because pure
  containers and payload boxes counted; that is why #954 was raised.
- The 21 nodes with fourcc `\x00\x00\x00\x00` are the QuickTime `wave` terminator (§8.3.10), now excluded by the rule.
- Re-run against the amended count: owed (Mini run of the command above on the current head of #947).

## AT1 and AT2

Both run on hand-built boxes on every CI platform in `core/tests/container/phase4_decoders_test.cpp`
(`dec3 built from the Annex F layout ...`, `sv3d: proj/equi bounds decode ...`).
