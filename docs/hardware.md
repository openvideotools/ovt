# Reference hardware

The hardware *roles* (`android-hdr`, `chromebook-hdr`, `pixel-tablet`, `m1-air-8gb`, …), what each role is used for
and how often it runs are defined in `docs/spec/14-testing.md` §14.9.2, and the work items bound to each role are
listed in `docs/spec/16-roadmap-and-work-items.md` §16.5. This file records the *actual devices* that fill those
roles, as §14.9.2 asks (“model recorded in `docs/hardware.md`”). Add a row when a device joins the lab; do not
move a role's definition here.

| Device | Role(s) | CPU / ABI | Display | Notes |
|---|---|---|---|---|
| Lenovo Googlebook 15 | `chromebook-hdr`; stands in for `android-hdr` while the project has no HDR Android tablet | Intel Core Ultra 5 325, x86_64 | OLED; reports HDR to apps (confirmed 2026-12-25, #1630) | Android runtime is ARCVM; the GLES driver is the virtualised Intel one, so a Mali 10-bit path is not exercised here. Runs WI-0.054 AT1/AT2 (#1625) and WI-A.401b AT1/AT3 (#1630). |
| Dell XPS Googlebook | SDR control for `chromebook-hdr`; may run `pixel-tablet` SDR-fallback tests where §16.5 says so | Snapdragon X Elite, arm64 | IPS, SDR | Non-gating second check for WI-0.054 (#1625); WI-A.401b AT2 (#1630), interchangeable with an SDR-only emulator. |
| Google Pixel Tablet | `pixel-tablet` | Tensor G2, arm64 | SDR | §14.9.2 row; SDR acceptance only (D12). Not yet in the lab (#1630). |
| Google Pixel Fold (kept unfolded) | stands in for `android-hdr`, next to the Lenovo Googlebook 15 (coordinator ruling for WI-A.404b, 2026-12-31) | Tensor G2 / Mali-G710, arm64 | HDR10, HLG, HDR10+; `hdrSdrRatio` above 1 in HDR mode | Android 17 (API 37); on the Mac Mini over adb. A record that uses it for an `android-hdr` test shows the app's own `hdr: types=[…] ratio=<r>` line with HDR10 in the types and a ratio above 1, and names the model. |
| HDR-capable Android tablet | `android-hdr` | — | HDR10 and `getHdrSdrRatio() > 1` | None in the lab; the Lenovo Googlebook 15 and the Pixel Fold stand in (#1630, WI-A.404b). |
