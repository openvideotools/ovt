# ovt-sidecar

Research metrics that Open Video Tools runs as child processes over the sidecar protocol (chapter 9 §9.7 of the
specification): the protocol helpers (`ovt_sidecar`), the `SidecarMetric` base class (`ovt_sidecar.base`) and the
ColorVideoVDP adapter (`python -m ovt_sidecar.cvvdp`, extra `[cvvdp]`). Installing, running and writing an adapter:
`docs/dev/metrics_sidecars.md`.

Licence: GPL-3.0-or-later. ColorVideoVDP (MIT, Graphics and Displays group, University of Cambridge) is installed
from PyPI, not bundled.
