# WI-4.214 acceptance record

## AT3 (box coverage over the conformance corpus): owed

AT3 asks for the "box-coverage report (WI-1.224)" to show at least 99 % of the conformance corpus boxes decoded by a
hand decoder. No such report exists in the repository (SPEC-ASSUMPTION(#945)). The proposed answer in #945: run it once
as a manual record on the Mac Mini corpus and record command, output, date and machine here. Owed until the
spec-question is triaged.

## AT1 and AT2

Both run on hand-built boxes on every CI platform in `core/tests/container/phase4_decoders_test.cpp`
(`dec3 built from the Annex F layout ...`, `sv3d: proj/equi bounds decode ...`).
