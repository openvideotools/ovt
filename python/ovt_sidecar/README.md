# ovt-sidecar

Research metrics that Open Video Tools runs as child processes over the sidecar protocol (chapter 9 §9.7 of the
specification): the protocol helpers (`ovt_sidecar`), the `SidecarMetric` base class (`ovt_sidecar.base`) and the
ColorVideoVDP adapter (`python -m ovt_sidecar.cvvdp`, extra `[cvvdp]`). Installing, running and writing an adapter:
`docs/dev/metrics_sidecars.md`.

Licence: GPL-3.0-or-later. ColorVideoVDP (MIT, Graphics and Displays group, University of Cambridge) is installed
from PyPI, not bundled.

The `[cvvdp]` extra also installs PyTorch (Apache-2.0, BSD and other permissive licences) from PyPI on your
machine. On Linux the default PyTorch wheel pulls NVIDIA's CUDA libraries (`nvidia-*` packages), which are under
NVIDIA's proprietary licence. To avoid them, install a CPU-only PyTorch first:
`pip install torch --index-url https://download.pytorch.org/whl/cpu`. OVT bundles none of these packages.
