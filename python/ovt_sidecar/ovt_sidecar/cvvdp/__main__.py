# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""``python3 -m ovt_sidecar.cvvdp``: the ColorVideoVDP sidecar (manifest ``cvvdp.ovt-sidecar.json``)."""

# SPEC-ASSUMPTION(#1514): the manifest runs this module (the §9.7.5 layout), not §9.7.1's `ovt_sidecar_cvvdp`.

import sys

from .. import run
from . import Cvvdp

if __name__ == "__main__":
    sys.exit(run(Cvvdp()))
