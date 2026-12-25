#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""siti-tools oracle of the 2023 definition (chapter 9 §9.4.9, WI-4.303 acceptance test 2).

    run_siti_tools.py -o core/tests/metrics/golden/si_ti_siti_tools.json

Builds every ``2023`` case of siti_clips.py as Y4M and runs ``siti_tools.siti.SiTiCalculator`` (the version pinned in
requirements.txt, siti-tools 0.6.0) with its default display model: BT.1886 with l_max 300 / l_min 0.1 for SDR,
``hdr10`` for a PQ clip (transfer 16), ``hlg`` for transfer 18, and the calculation domain ``pq`` or ``pu21``. The
per-frame SI and TI are written at full precision; TI of frame 0 is null.
"""

from __future__ import annotations

import argparse
import json
import sys
import tempfile
from pathlib import Path

from siti_tools import __version__ as siti_version
from siti_tools.siti import CalculationDomain, ColorRange, HdrMode, SiTiCalculator

sys.path.insert(0, str(Path(__file__).resolve().parent))
import siti_clips as sc

HDR_MODES = {1: HdrMode.SDR, 16: HdrMode.HDR10, 18: HdrMode.HLG}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("-o", "--output", required=True, type=Path)
    args = ap.parse_args()
    cases: dict[str, object] = {}
    with tempfile.TemporaryDirectory() as tmp:
        for name, (clip, bits, transfer, full, definition, domain) in sc.CASES.items():
            if definition != "2023":
                continue
            y4m = Path(tmp) / f"{name}.y4m"
            sc.write_y4m(y4m, clip, bits)
            calc = SiTiCalculator(
                hdr_mode=HDR_MODES[transfer],
                bit_depth=bits,
                color_range=ColorRange.FULL if full else ColorRange.LIMITED,
                calculation_domain=CalculationDomain(domain),
                # siti-tools 0.6.0 compares the PU21 mode with the plain string "banding" (siti.py l. 399), which the
                # default Pu21Mode.BANDING enum member never equals, so its own default raises "Invalid mode specified
                # for PU21". The string is the mode the default names.
                pu21_mode="banding",  # type: ignore[arg-type]
            )
            si, ti, count = calc.calculate(str(y4m))
            assert count == sc.FRAMES
            cases[name] = {
                "clip": clip, "bits": bits, "transfer": transfer, "full_range": full, "definition": definition,
                "domain": domain, "si": [float(v) for v in si], "ti": [None, *[float(v) for v in ti]],
            }  # fmt: skip
    args.output.write_text(
        json.dumps(
            {
                "siti_tools_version": siti_version,
                "width": sc.WIDTH,
                "height": sc.HEIGHT,
                "frames": sc.FRAMES,
                "cases": cases,
            },
            indent=1,
        )
        + "\n"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
