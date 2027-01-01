# WI-4.308 acceptance record

Convex hull and encoding-ladder table (chapter 9 §9.8.5), `core/src/metrics/bd/convex_hull.cpp`. The `--hull` and
`--targets` options of `ovt bdrate` and the `hull` and `targets` options of `ovt_metrics_bd` are wired by WI-3.531.

**Status: not Done.** Acceptance test 1 needs the run below, which needs network access to aomedia.googlesource.com
(spec-question #2106, item 1). Until the record is added, WI-4.308 stays open.

## Automated tests

| Acceptance line | Test |
| --- | --- |
| AT2: targets 500, 1000, 2000 give the max-metric hull point with rate ≤ each target | `ladder: the max-metric hull point with rate <= each target (WI-4.308 AT2)` |
| Extra check for AT1: the monotone chain equals a brute-force hull on random data, both planes | `hull: the chain matches an independent brute-force hull in both planes` |

## AT1: the CalcBDRate.py comparison (owed)

Command and what to record: `patches/wi-4.308/run.md` (project files). Test: `hull: linear_rate equals the
CalcBDRate.py hull of the libaom sample data` (`[manual]`, set `OVT_HULL_REF_JSON`).

Record (to fill in): date, machine, OVT head SHA, libaom revision, sample files, output.
