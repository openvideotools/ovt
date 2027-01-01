# 11 — GUI specification (ovt-studio)

> **Scope.** The Qt 6 Quick application `ovt-studio` (`/app/`, GPL-3.0-or-later; ADR-004) and its Android/ChromeOS shell (`/android/`). It specifies the application shell, every panel, the interaction model, keyboard and mouse/touch maps, the colour language, Android adaptations, accessibility, error/progress UX, empty states and the GUI test plan. Everything the GUI shows comes from `libovt-core` FlatBuffers (§0.5) through the C API (§0.6.1) or from `libovt-render` (Chapter 10); the GUI computes nothing codec-specific itself.
>
> **Conventions used here.** "Panel" = a dockable view with a title; "Model" = a C++ `QAbstractItemModel`/`QObject` in `app/src/models/` exposed to QML; "Selection" = the `SelectionModel` singleton (§11.4.1). QML files live in `app/qml/`, panels in `app/qml/panels/<Name>Panel.qml`, reusable controls in `app/qml/controls/`. Qt version: **6.8.3 LTS** (pinned, chapter 14 §14.9.3 / D5; a later Qt 6.x is adopted only by a pin change in chapter 13).

---

## 11.1 Principles and requirements realised by this chapter

**Design principles (informative).** (1) Three-pane skeleton: timeline, picture canvas with overlays, and syntax/statistics of the selection visible together (usability lesson 1, Appendix A.5). (2) The GUI shows only what `libovt-core`/`libovt-render` produce; it never parses or computes codec data itself. (3) Keyboard-first; every action has a shortcut in the single keyboard map of §11.4.3. (4) Desktop idioms behave identically on macOS, Linux and Android/ChromeOS with a keyboard and mouse. (5) Spec terminology in labels, explanations in tooltips. (6) One `SelectionModel` for cursor synchronisation. (7) Nothing blocks the GUI thread.

### 11.1.1 Requirements realised by this chapter

Requirement ids and their normative text live only in chapter 4 (D1). The table copies the chapter 4 sentence verbatim and says where this chapter realises it; where this chapter is more specific than chapter 4 the Note column says so.

| ID | Requirement (chapter 4, verbatim) | Realised in | Note |
|---|---|---|---|
| **FR-GUI-001** | `ovt-studio` MUST implement the three-pane skeleton of UX-1: a timeline region (bottom), a picture region (centre) and a tabbed side region (right) with the panels Container, Syntax, Hex, Selection Info, Statistics, Metrics, HDR, Diagnostics, Reference Graph, Histogram; every panel MUST be dockable, floatable, closable and re-openable from the View menu. | §11.2.2, §11.3 | Histogram is its own panel (§11.3.21, WI-1.471): code values of the visible region of the current plane. The HDR panel's Scopes tab keeps its PQ-code histogram and the Statistics panel its syntax histograms (#1369, Reviewer D). Floating is desktop-only (§11.5.2). |
| **FR-GUI-002** | Panel layout, window geometry, open panels, last overlay mode, colour map and plane mode MUST persist across restarts in the per-user JSON settings file `settings.json` in `QStandardPaths::AppConfigLocation` (`~/.config/ovt/settings.json`, `~/Library/Application Support/ovt/settings.json`, the app files directory on Android; chapter 11 §11.2.5 is the single source, no `QSettings`), and a menu item View → Reset Layout MUST restore the default. | §11.2.5, §11.2.2, `Ctrl+0` | Settings are a plain JSON file, not `QSettings` (D8). |
| **FR-GUI-003** | The timeline MUST draw one bar per frame from `StreamIndex` (height = `size_bytes`, colour by `FrameType` per UX-6), MUST overlay `qp_base` as a line on a secondary axis, MUST support zoom (wheel) and pan (drag) over up to 1 000 000 frames with level-of-detail aggregation (max/mean per pixel column), MUST mark RAPs with a tick, and MUST draw within 16 ms per frame at any zoom level. | §11.3.1, WI-1.455 |  |
| **FR-GUI-004** | Clicking a bar MUST set the current frame; the current frame MUST be a single application-wide property (`AppState.currentFrame` holding a `FrameId`) and every panel MUST bind to it so that a change propagates to all panels within one render frame (UX-7). | §11.4.1 | The property is `Selection.frame` of the `SelectionModel` singleton; `AppState.currentFrame` is its chapter 4 name. |
| **FR-GUI-005** | Decode order and display order MUST be switchable globally by the `O` key and a toolbar toggle (UX-8); in display order the timeline MUST reorder bars by `display_index`, hidden frames (`display_index = −1`) MUST be shown as hatched bars attached to the frame that shows them, and tooltips MUST show `decode #<d> · display #<p> · POC/OrderHint <n> · <type> · <size> B · <pts s>`. | §11.3.1, §11.2.4 |  |
| **FR-GUI-006** | Frame search (`Ctrl+G`) MUST accept decode index (`d123`), display index (`123` or `p123`), POC/order hint (`poc45`), time (`12.5s`, `00:01:30.250`) and file byte offset (`@0x1A2B3C`, `@1715004`) and MUST navigate to the matching frame or report "no frame" without changing the current frame. | §11.2.3 Go to…, WI-1.466 |  |
| **FR-GUI-007** | The picture region MUST support wheel/pinch zoom about the cursor from 1/32× to 64×, primary-button drag pan, `R` fit-to-window, double-click of any mouse button fits, and MUST keep the zoom centre fixed under the cursor to within 1 pixel (UX-12). | §11.3.2, §11.4.4 | §11.3.2 allows 1/32×; double-click (any button) fits. |
| **FR-GUI-008** | Overlay modes MUST be bound to F1–F12 exactly as chapter 11 §11.4.2 lists them (F1 Coding flow, F2 Prediction, F3 Motion vectors, F4 Transform/residual, F5 QP map, F6 Bits heatmap, F7 Reference indices, F8 Loop filter, F9 In-loop filter params, F10 Metrics heatmap, F11 Plain picture, F12 HDR false colour), the letter toggles `P`, `I`, `G`, `M`, `T`, `L`, `H`, `D`, `K` (colour-blind palette), `E`, `S`, `A` (analyse), `B` (bookmark), planes `1`–`5`, `Space`, `←`/`→`, `Shift+←`/`→` (±10), `Ctrl+←`/`→` (RAP), `Tab` (block level) and `Ctrl+↓`/`↑` (next/previous error) MUST follow the canonical keyboard map of chapter 11 §11.4.3 (which chapter 3 UX-2 cites), and every binding MUST be remappable in Settings → Keyboard with conflicts rejected. | §11.4.2, §11.4.3, WI-1.466 | §11.4.3 is the single keyboard map (D8); the F-key order of UX-2 and the meanings of `K`, `A`, `B`, `Shift+←/→` in chapter 3/4 are to be rewritten from §11.4.3. |
| **FR-GUI-009** | Repeated left-clicks at the same canvas position MUST cycle the selection through the block hierarchy largest → smallest and wrap (UX-4): H.264 MB → sub-MB partition; HEVC CTU → CU → PU → TU; AV1 SB → block → TXB; the Selection Info header MUST show the current level and the selection outline MUST be drawn on the picture. | §11.3.9, §11.4.1 |  |
| **FR-GUI-013** | The Syntax panel MUST present the `SyntaxNode` tree with columns Name, Value (dec/hex per `H`/`D`), Descriptor, Derived, and MUST be backed by a lazily-populated `QAbstractItemModel` so that a `StreamIndex` with 1 000 000 units opens without materialising more than the visible rows plus 200. | §11.3.4, WI-1.457 |  |
| **FR-GUI-014** | The Hex panel MUST show the selected unit's raw bytes 16 per row with offset, hex and ASCII columns, MUST toggle to binary with `Ctrl+B`, MUST mark EPB bytes in a distinct colour, MUST highlight the selected `SyntaxNode.span` after EPB mapping, and MUST support search for a hex byte sequence across the whole file (`Ctrl+F`) returning results within 2 s for a 4 GiB file. | §11.3.5, WI-1.458 | Binary ribbon toggle is `Ctrl+B` (`B` is Add bookmark, §11.4.3). |
| **FR-GUI-016** | The HDR panel MUST display the fields of FR-HDR-002 and the live measurements of FR-HDR-006 for the current frame, and the status bar MUST show the display's HDR capability (`SDR` / `HDR headroom 4.0×` / `PQ pass-through`), distinguishing *declared* (container/bitstream metadata) from *measured* (FR-HDR-006) values by label. | §11.3.14, §11.2.4 | Also shows the declared-vs-measured verdict (§11.3.14). Until the HDR scopes/measurement work of phase 4 (WI-4.452) lands, the Measurements tab shows the declared MaxCLL/MaxFALL and the per-frame measurement of FR-HDR-006 only. |
| **FR-GUI-021** | Dual view MUST show two `VideoSurface` instances (horizontal or vertical arrangement) for slots A and B, with frame, zoom, pan, plane mode and overlay mode synchronised by default and individually unlockable, plus the compare modes of FR-PLN-007 in single-surface mode (UX-7; chapter 11 §11.10, realised by WI-2.489). | §11.3.2 (Dual view), WI-2.489 |  |
| **FR-GUI-022** | All operations that may take longer than 50 ms (the GUI budget of chapter 11 §11.7; 100 ms in the C API rule of FR-API-004) MUST run on `jobs::Pool` threads with a progress indicator in the status bar and a cancel button, and the UI thread MUST never block on core calls other than the cheap getters listed in `docs/dev/threading.md`. | §11.7 | This chapter uses the stricter 50 ms threshold. |
| **FR-GUI-024** | Every panel MUST be operable by keyboard alone (Tab order, arrow keys in trees and lists, `Enter` to activate, `Esc` to close floating panels), focus MUST be visibly indicated, and text/background contrast MUST be ≥ 4.5:1 in both light and dark themes. | §11.6, §11.4.3 |  |
| **FR-GUI-027** | `ovt-studio` MUST accept a file path as its first positional argument, MUST open a file the operating system hands it at or after launch (macOS Finder "Open With", `open -a` and the dock icon deliver a `QFileOpenEvent`, FR-MAC-008; Linux file managers, FR-LNX-005), a second such file following the second-file rule below, MUST accept drag-and-drop of files onto the window, MUST keep a recent-files list of 20 entries, and MUST open a second file in a new window (`Ctrl+N`) or as compare slot B (`Ctrl+Shift+O`). | §11.2.3, §11.8, WI-1.454 |  |
| **FR-GUI-030** | `ovt-studio` MUST render the picture region through `libovt-render`'s `VideoSurface` embedded in a `QQuickRhiItem`/`QSGRenderNode` (ADR-004) using Vulkan (MoltenVK on macOS, Vulkan or GLES on Android, Vulkan on Linux), and MUST NOT draw video or overlays with Qt Quick scene-graph primitives. | §11.2.1, §11.3.2 | Backends per chapter 10 §10.2.2 (Metal on macOS, GLES on Android). |
| **FR-VQ-016** | The Metrics panel MUST plot per-frame scores for every selected metric and plane as line charts over the timeline, MUST overlay frame size from `StreamIndex` on a secondary axis, MUST show a cumulative mean line, and clicking a point MUST seek the picture region to that frame (UX-7). | §11.3.13, WI-3.451 |  |
| **FR-VQ-018** | The GUI MUST support a **comparison project** of up to 16 distorted files against one reference (an encoding ladder of chapter 9 §9.8.4 commonly has 10–14 rungs), run metrics for all of them as one cancellable job set with a progress bar per file, and show RD points (bit rate from `StreamIndex.frames[].size_bytes` and container duration vs pooled metric) in an RD plot with BD-rate between any two selected files. | §11.3.13, WI-3.452 |  |
| **FR-PLN-009** | The **first-mismatch finder** MUST compare slots A and B frame by frame (after alignment) and report the first frame, plane, and (x, y) at which samples differ, with the two values, and MUST run as a cancellable job on a worker thread at ≥ 300 fps for 1080p 8-bit on the M1 reference. | §11.3.13, §11.3.16 (`VQ-DIFF-0001`) |  |
| **FR-AND-008** | The layout MUST adapt by width class exactly as chapter 11 §11.5 defines: ≥ 1200 dp shows the full three-pane skeleton (FR-GUI-001); 840–1199 dp shows the two-pane layout (picture + right tabbed area, compact timeline, left drawer); 600–839 dp shows the picture region with the tabbed panel area below the picture; < 600 dp (phones, unsupported) a single pane with bottom navigation that MUST not crash; the timeline MUST remain visible in every class of the panel layout. Below 1200 dp the default is the player layout of chapter 11 §11.5.8 (chosen by window width, so it also serves a folded Fold and small windows; phones stay unsupported but MUST not crash), in which the timeline strip MUST be visible whenever the player controls are, and the panel layout MUST stay selectable (setting `android.layout`) without losing the open file, frame, zoom or selection. | §11.5.2, §11.5.8 | §11.5.2 uses a tabbed area below the picture at 600–839 dp rather than bottom sheets; §11.5.8 player layout (WI-A.460). |
| **NFR-002** | The first frame MUST be displayed ≤ 500 ms after the open command for a 1080p stream. | §11.9 `bench_gui_open_first_frame` |  |
| **NFR-008** | Cold start of `ovt-studio` to an interactive empty window MUST take ≤ 1.5 s on the M1 reference and ≤ 3 s on the Pixel Tablet. | §11.9 `bench_gui_cold_start` |  |
| **NFR-023** | All GUI text MUST meet WCAG 2.1 AA contrast (≥ 4.5:1; ≥ 3:1 for ≥ 24 px text) in both themes, all controls MUST be keyboard-reachable, and the Qt Accessibility bridge MUST expose panel names and tree items to VoiceOver (macOS), TalkBack (Android) and Orca (Linux). | §11.6 |  |
| **FR-GUI-101** | Everything the GUI shows MUST be obtainable from core data (`StreamIndex`, `SyntaxTree`, `ContainerTree`, `FrameAnalysis`, `MetricsResult`, `Measurements`); the GUI MUST NOT parse or compute codec data itself. | whole chapter; test: every panel value equals the matching `ovt` CLI JSON (chapter 12) |  |
| **FR-GUI-102** | Specification terminology MUST be used in all labels (`SyntaxNode.name`, `BlockKind` names, `RefSlot.name`, untranslated); human explanations go in tooltips and derived columns (chapter 11 §11.3.4, §11.3.9, §11.6). | §11.3.4, §11.3.9, §11.6 (never translated) |  |

Other FR-GUI ids (010–012, 015, 017–020, 023, 025–026, 028–029, 031–032) and FR-AND-001…007/009 are realised by the chapters named in chapter 4 (containers, rendering, Android shell) or by work items of chapter 16; they are not restated here.

---

## 11.2 Application shell

### 11.2.1 Windows and the Picture host

- One main `ApplicationWindow` per open **project** (several projects = several windows; File ▸ New Window). Minimum size 1024×640 device-independent pixels (dip).
- Secondary windows (desktop only): **HDR monitor window** (a second `ApplicationWindow` holding only a Picture panel, typically dragged to an HDR display; its geometry persists as the optional layout key `monitorWindow` `[x, y, w, h]` of §11.2.6, written only once the window was placed, kept across presets, and left where it is by a layout that never placed it, WI-1.463b), **Scopes window**, detached panels (§11.2.2). On Android there is exactly one window; detachment is disabled.
- The Picture panel hosts the `VideoSurface` via `PictureHost` (`QQuickRhiItem`, Chapter 10 WI-1.405) in EMBEDDED mode and, in NATIVE mode, creates the platform child surface (`QWindow` with `MetalSurface`/`VulkanSurface`, or the Android `SurfaceView` sibling) sized to the item's scene-mapped rect (`mapToGlobal` → window coordinates × `devicePixelRatio`), updated on every geometry change through `onXChanged/onYChanged/onWidthChanged/onHeightChanged` and `Window.contentItem` transforms.
- Qt RHI backend is fixed per platform at startup in `app/src/main.cpp`: macOS Metal, Linux Vulkan, Android OpenGL ES (`QQuickWindow::setGraphicsApi`). Environment override `OVT_RHI=` is honoured for debugging.

### 11.2.2 Workspace and docking model

**Decision:** OVT implements its **own dock manager in QML on top of `SplitView`** (`app/qml/dock/`), not KDDockWidgets.

Why: (1) one code path for desktop and Android — KDDockWidgets' Qt Quick front-end relies on floating top-level windows for drag previews and detached docks, which Android does not support well; (2) the panel set is fixed and small (19 dock panels: §11.3.1–§11.3.17, the phase-4 Buffer panel §11.3.20 and the Histogram panel §11.3.21; the Jobs popover §11.3.18 and the Welcome page §11.3.19 are not dock panels; FR-GUI-001 names the minimum set), so a general dock tree is unnecessary; (3) layouts must serialise into the `.ovtproj` JSON (§11.2.6) and be restorable deterministically; (4) no additional third-party QML plugin to build for four ABIs/platforms. Rejected: KDDockWidgets 2.x (GPL-2/3 or commercial; excellent on desktop; QtQuick front-end less mature; Android floating windows); pure `TabBar` layouts (no resizing).

Model (`app/src/dock/dock_model.h`):

```cpp
enum class DockArea : uint8_t { Left, Center, Right, Bottom, Floating /* desktop only */ };
struct DockGroup { DockArea area; QStringList panelIds; int currentIndex; qreal sizeFraction; /* of the area's split axis */ };
struct Layout { QString name; QList<DockGroup> groups; bool leftVisible, rightVisible, bottomVisible;
                qreal leftSize, rightSize, bottomSize; /* share of window width / centre-column height, 4 decimals, clamped 0.05–0.9; defaults 0.18 / 0.24 / 0.28; sums (#1695, Reviewer D): leftSize (if leftVisible) + rightSize (if rightVisible) <= 0.7 and bottomSize <= 0.7, so the Picture keeps 30 %; on restore, in normalise(), when a side area is shown or hidden and when a panel is dropped into an empty side, the shown side areas shrink in proportion, neither below 0.05 (hidden areas keep their value and do not count); only a splitter drag (setLeftSize/setRightSize) makes just the dragged side give way, clamped to 0.7 minus the other shown side; no layouts.json format change, an old file over the limit loads clamped */
                QRect monitorWindow; /* HDR monitor window geometry, invalid = never placed (§11.2.6) */ };
// Panel ids are the snake_case names of §11.3: timeline, picture, overlay_legend, syntax, hex, units, container, stream_info, selection_info,
// block_samples, ref_graph, statistics, metrics, hdr, display_caps, diagnostics, bookmarks, histogram (WI-1.471b; the phase-4 Buffer panel adds `buffer`).
// They are a file format (`.ovtproj` layout.groups, layouts.json); unknown ids in a loaded layout are dropped. A new id is additive: an older
// layout simply does not contain it and that panel stays closed until it is opened (#1369).
```

Rules:
- Areas: Left and Right are vertical stacks of tab groups; Bottom is a horizontal stack; Center holds exactly the Picture panel group (Picture may share its group with other panels as tabs, e.g. Ref graph).
- Panels are tabs inside groups. Drag a tab header to: another group (insert as tab), an area edge (new group), or the window edge (desktop: float as a new `Window`). Drop targets highlight with `#39CCCC` 40 %.
- Splitters: `SplitView` handles 6 dip wide (12 dip touch hit area on Android); double-click a handle resets to the layout default. The three-pane splitters stop where the Picture would fall below 30 % of the window width (side areas) or of the centre-column height (bottom area), the same bounds as the `Layout` sums (#1695).
- Keyboard: `Ctrl+Shift+[1-9]` focuses panel N in the current layout's tab order; `Ctrl+Tab`/`Ctrl+Shift+Tab` cycles tabs in the focused group; `Ctrl+Shift+F` toggles "Picture only" (hides Left/Right/Bottom); `Ctrl+Shift+L` toggles the Left area, `Ctrl+Shift+R` Right, `Ctrl+Shift+B` Bottom.
- Named layout presets (View ▸ Layout): **Analyze** (default: Left = Container/Units, Right = Syntax/Selection Info/Block Samples, Bottom = Timeline/Hex), **Syntax** (Left hidden, Right = Syntax wide (`rightSize` 0.36), Bottom = Hex tall (`bottomSize` 0.40)), **Quality** (Right = Metrics/Statistics, Bottom = Timeline with metric series), **HDR** (Right = HDR/Display Capabilities, Bottom = Timeline), **Compare** (Picture in Split mode, Right = Selection Info A/B, Bottom = Timeline). In a preset a slash means one group per panel stacked along the area axis (Analyze: Left 0.6/0.4, Right 0.5/0.25/0.25, Bottom Timeline 0.6 | Hex 0.4); areas a preset does not name keep Analyze's content. The current layout is persisted to `layouts.json` in the settings directory (§11.2.5) as `{"layouts_version": 1, "current": <layout>}` (other keys hold custom layouts and are preserved; FR-GUI-002's "settings.json" means this per-user config directory); projects embed the same layout JSON. View ▸ Reset Layout restores the Analyze preset (FR-GUI-002).
- State preservation: the Layout is saved on every change (debounced 500 ms) and restored on open; panel-internal state (scroll position, expanded nodes, filter text) is kept per panel instance in a `QVariantMap` `panelState` persisted with the project.

### 11.2.3 Menus

| Menu | Items (shortcut) |
|---|---|
| **File** | Open… (Ctrl+O) · Open Reference… (Ctrl+Shift+O, sets role `reference`) · Open Recent ▸ · New Window (Ctrl+N) · Save Project (Ctrl+S) · Save Project As… · Switch File ▸ (the open files as `name · role`, active one checked; WI-1.454e, #1353) · Close File (Ctrl+W) · Close All Files (Ctrl+Shift+W; WI-1.454e) · Extract… (WI-2.492) · Export ▸ {Frame as PNG (SDR/HDR)…, Plane as PGM/Y4M… (WI-2.488b), Statistics CSV…, FrameAnalysis… (FB/JSON/YUView CSV/MV CSV, WI-2.492), Diagnostics… (JSON/CSV, WI-2.492), Metrics CSV/JSON… (WI-3.450), Syntax as JSON…, Container as JSON…, Selected Unit bytes…} · Quit (Ctrl+Q; macOS: app menu) |
| **Edit** | Copy (Ctrl+C: context-dependent — selected node as text, hex selection as bytes, block as JSON) · Copy as JSON (Ctrl+Shift+C) · Find… (Ctrl+F, in focused panel) · Go to… (Ctrl+G: frame / time / byte offset / unit index) · Preferences… (Ctrl+,) |
| **View** | Layout ▸ {Analyze, Syntax, Quality, HDR, Compare, Save current…, Manage…} · Panels ▸ (checkable list of all 19) · Picture only (Ctrl+Shift+F) · Dual view (Ctrl+D, checkable; Arrangement ▸ Horizontal/Vertical) · Full screen (F) · Decode order / Display order (O) · Zoom ▸ {In (+), Out (−), Fit (R), 100 % (Ctrl+1), 200 % (Ctrl+2), 400 % (Ctrl+4)} · Plane ▸ {YUV (1), Y (2), U (3), V (4), Gray (5)} · HDR output (Ctrl+H, checkable) · HDR monitor window (checkable, desktop only; WI-1.463b) · Theme ▸ {System, Light, Dark} |
| **Overlays** | Modes F1–F12 (§11.4.2) · Toggles: Picture (P), Info labels (I), Grid (G), Motion vectors (M), Heatmap (T), Legend (L), Hex/Dec (H / D) · Heatmap colour map ▸ · Colour-blind-safe palette (checkable) |
| **Navigate** | Next/Previous frame (→/←) · ±10 frames (Shift+→/←) · Next/Previous I/Key frame (Ctrl+→/←) · Next/Previous frame of type ▸ {I, P, B, same temporal id} · First/Last (Home/End) · Next/Previous error (Ctrl+↓ / Ctrl+↑) · Next/Previous bookmark (N / Shift+N) · Play/Pause (Space) · Playback rate ▸ |
| **Analysis** | Analyse current frame (A) · Analyse GOP (Shift+A) · Analyse range… · Cancel all jobs (Ctrl+.) · Metrics job… (Ctrl+M) · HDR scan range… · Clear cache for file |
| **Compare** | Mode ▸ {Single (C cycles), Side by side, Split vertical, Split horizontal, Overlay, Difference, Flicker} · Swap A/B (X) · Difference gain ▸ {1,2,4,8,16,32} · False colour difference · Lock pan/zoom (checkable, default on) |
| **Help** | Keyboard map (?) · Spec references (opens `docs/spec` HTML) · About (versions of Qt, libplacebo, FFmpeg, libaom, libde265, libvmaf; licences) · Report diagnostics bundle… |

### 11.2.4 Toolbar and status bar

Toolbar (left → right): Open · Open Reference · | · Play/Pause · Step ◁ ▷ · frame spin box (editable; shows `display#/decode#` per order mode) · order toggle (Dec/Disp) · | · Zoom − / Fit / + · plane selector (YUV Y U V Gray segmented control) · | · overlay mode combo (F1–F12 names) · toggles P I G M T L · | · Compare mode combo · | · HDR output toggle (lit when NATIVE active; disabled with tooltip reason when `DisplayCaps.hdr_capable == false`; the request `HdrView.hdrOutput` is kept while `hdr_capable` is false, the controls then show it unchecked and disabled with the reason, and NATIVE resumes if `hdr_capable` turns true again, accepted `spec-question` #1880) · | · Jobs indicator (spinner + count; click opens Jobs popover).

Status bar (left → right): file name and track (`clip.mp4 · track 1 (hvc1)`; with two or more files open the label is a button whose menu lists the open files as `name · role` with the active one checked, and picking one calls `Project.setActiveFile(id)`, WI-1.454e, #1353); frame summary (`#1203 disp / #1198 dec · B · 48,211 B · QP 27 · T2 · POC 2396`); cursor read-out (`x 1024 y 512 · Y 723 U 512 V 512`, the code values of FR-PLN-002; with `H` on each component is hex, `Y 0x2D3 U 0x200 V 0x200`; a pinned probe reads `Probe x … y … · …` while the pointer is off the picture; the `· 1000 nit` tail, the `nits_luminance` of `VideoSurface::pick()`, is WI-1.474b's); selection summary (`CU 14 32×32 @ (992,480) · Inter · bits 2,913`, that is `<kind> <id> <w>×<h> @ (<x>,<y>) · <PredKind> · bits <n>` from the Selection Info model, always decimal; `Block` carries no list term); HDR/DV label when applicable (`PQ BT.2020 · MaxCLL 1000` with `MaxCLL` only when the file declares it, `HLG BT.2020`, or the Dolby label of Chapter 10 §10.3.7; nothing for SDR); tone map (`Tone map <function> · peak <n> nit`, FR-HDR-004, shown only while the stream has an HDR label; the function is named as the FR-HDR-007 badge names it, `Auto` = `Spline`; the peak is the HDR panel override, else the Clip threshold for `Clip`, else headroom × 203 nit on an HDR output, else 100 nit); zoom (`400 %`); memory (`RSS 1.2 GB`); job progress bar (hidden when idle).

### 11.2.5 Preferences (settings file)

**Storage (D8; single source for chapters 4 and 5).** Settings are one plain JSON document written by `app/src/settings.cpp` (not `QSettings`, which has no JSON format) in the settings directory `$XDG_CONFIG_HOME/ovt` (default `~/.config/ovt`) on Linux, `~/Library/Application Support/ovt` on macOS, `<filesDir>/ovt` on Android — resolved as `QStandardPaths::GenericConfigLocation + "/ovt"`, `GenericDataLocation + "/ovt"` and `AppDataLocation + "/ovt"` respectively (`AppConfigLocation` would append the product name and, on macOS, use `~/Library/Preferences`): `<settings dir>/settings.json`. Schema `docs/spec/schemas/settings.schema.json` (JSON Schema 2020-12, `settings_version: 1`); unknown keys are preserved on save; the file is written atomically (temp file + rename) and read once at start-up. The same directory holds `layouts.json`, `keymap.json` and `recent_files.json` (FR-GUI-027: `path`, `codec`, `last_opened`, `pinned`; pinned first; capacity 20; the setting `recent_files_count` is the number shown in the File menu; on Android the menu lists `RecentFiles.kt` (WI-A.452b) instead, and `recent_files.json` is not used, #1273). `Platform` exposes the resolved paths; the `OVT_CONFIG_DIR` environment variable overrides the directory (used by the test harness, chapter 14 §14.10.3).

Groups: General (theme, language, recent files count, confirm on close), Decoding (prefer HW, threads, default analysis plugin per codec, cache directory + size limit, check decoded picture hashes `analysis.check_picture_hash` = `false` (default) | `true`, labelled "Check decoded picture hashes (SEI / MD5 side file)": off because the check costs an extra pass over every plane of every analysed frame, which breaks the analysis budget; when on, the app opens a hash-only verify handle (`ovt_verify_open` with a NULL oracle and `OVT_VERIFY_HASH_SEI`, chapter 12 §12.3.10) next to the analysis handle and routes the analysed frames through it, and the results show as the frame's `VER-0004` Diagnostics, no new panel; the schema key lands with WI-4.109c's PR; accepted `spec-question` #1631), Picture (default zoom, chroma upscale, downscale filter, picture background `picture.background` = `black` (default) | `grey18` | `checkerboard` (FR-GUI-025, chapter 10 §10.2.3; independent of the theme; replaces the earlier free-text background colour, whose unread `picture.background_colour` key needs no migration; WI-1.472b, #1369, #1505), sample-value threshold), Overlays (default mode, palette, heatmap LUT, label content), HDR (tone map default, gamut map, clip nits, macOS encoding scRGB/system PQ, Android desired headroom), Metrics (default metrics set, threads, libvmaf model), Keyboard (editable map, `keymap.json`), Android (`android.layout` = `player` (default) | `panels`, the layout below 1200 dp, §11.5.8; `android.player_cards` = list of `frame`, `bitrate`, `issues`, `probe`, default `["frame", "issues"]`; `android.player_pins` = list of the same names, default `[]`; a repeated name in either list is read once), Privacy (corpora download consent; there is no telemetry and no crash reporter, NFR-021).

### 11.2.6 Project file `.ovtproj`

JSON, UTF-8, schema `docs/spec/schemas/ovtproj.schema.json` (JSON Schema 2020-12):

```json
{
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "https://openvideotools.org/schemas/ovtproj-1.json",
  "type": "object", "required": ["ovtproj_version", "files"],
  "properties": {
    "ovtproj_version": { "const": 1 },
    "created": { "type": "string", "format": "date-time" }, "modified": { "type": "string", "format": "date-time" },
    "app_version": { "type": "string" },
    "files": { "type": "array", "minItems": 0, "items": {
      "type": "object", "required": ["id", "path", "role"],
      "properties": {
        "id": { "type": "string", "pattern": "^f[0-9]+$" },
        "path": { "type": "string", "description": "relative to the project file when possible; Android: content:// URI" },
        "role": { "enum": ["single", "reference", "distorted"] },
        "track_index": { "type": "integer", "minimum": 0, "default": 0 },
        "source_hash": { "type": "string", "pattern": "^[0-9a-f]{64}$", "description": "StreamIndex.source_hash, hex" },
        "raw_format": { "type": "object", "description": "only for raw YUV: width, height, chroma_format, bit_depth, fps, color (H.273 codes)" }
      } } },
    "active_file": { "type": "string" },
    "layout": { "type": "object", "properties": { "preset": { "type": "string" }, "groups": { "type": "array" }, "leftVisible": {"type":"boolean"}, "rightVisible": {"type":"boolean"}, "bottomVisible": {"type":"boolean"},
      "monitorWindow": { "type": "array", "items": {"type":"integer"}, "minItems": 4, "maxItems": 4, "description": "optional: HDR monitor window geometry [x, y, w, h] in screen pixels (WI-1.463b); written only once the window was placed, absent otherwise" } } },
    "panel_state": { "type": "object", "additionalProperties": { "type": "object" } },
    "view": { "type": "object", "properties": {
      "order": { "enum": ["decode", "display"] }, "frame": { "type": "object", "properties": { "decode_index": {"type":"integer"}, "display_index": {"type":"integer"} } },
      "overlay_mode": { "type": "integer", "minimum": 1, "maximum": 12 }, "overlay_toggles": { "type": "object" }, "plane_mode": { "type": "integer", "minimum": 0, "maximum": 4 },
      "zoom": { "type": "number" }, "pan": { "type": "array", "items": {"type":"number"}, "minItems": 2, "maxItems": 2 },
      "compare": { "type": "object" }, "tone_map": { "type": "string" }, "hdr_output": { "type": "boolean" } } },
    "bookmarks": { "type": "array", "items": { "type": "object", "required": ["id", "file", "decode_index"],
      "properties": { "id": {"type":"string"}, "file": {"type":"string"}, "decode_index": {"type":"integer"}, "name": {"type":"string"}, "color": {"type":"string", "pattern": "^#[0-9A-Fa-f]{6}$"}, "created": {"type":"string","format":"date-time"} } } },
    "comments": { "type": "array", "items": { "type": "object", "required": ["id", "file", "text", "created"],
      "properties": { "id": {"type":"string"}, "file": {"type":"string"}, "text": {"type":"string"}, "author": {"type":"string"}, "created": {"type":"string","format":"date-time"},
        "anchor": { "type": "object", "description": "exactly one of", "properties": {
          "frame": { "type": "object", "properties": { "decode_index": {"type":"integer"} } },
          "block": { "type": "object", "properties": { "decode_index": {"type":"integer"}, "rect": { "type": "array", "items": {"type":"integer"}, "minItems": 4, "maxItems": 4 } } },
          "bytes": { "type": "object", "properties": { "offset": {"type":"integer"}, "length": {"type":"integer"} } },
          "field": { "type": "object", "properties": { "unit_index": {"type":"integer"}, "path": {"type":"string"} } },
          "box": { "type": "object", "properties": { "path": {"type":"string", "description": "moov/trak[1]/mdia/minf/stbl/stsz" } } } } } } } },
    "metrics_jobs": { "type": "array", "items": { "type": "object", "description": "MetricsJobConfig JSON of Chapter 9 incl. reference/distorted file ids and NormalizationConfig" } }
  }
}
```

`panel_state` sections (#1227): one object per panel under a snake_case key chosen by the panel; `overlay_modes` is `OverlayModes::toJson()` (§11.4.2) and `dual` is `DualViewController::toJson()` of the one Picture panel that is not a monitor window — if several attach, the last to attach owns it (no merge); unknown sections are kept and written back unchanged (WI-2.491). Rules: paths are stored relative when under the project directory; on load, missing files raise a per-file error state (§11.7) but the project still opens. `source_hash` mismatch → warning "file changed since project was saved" (cache invalid). Autosave to `<name>.ovtproj.autosave` every 60 s when dirty; offered for recovery on next start. Recovery (#1388, Reviewer D): `autosaveNow()` and the timer are suspended from start-up until the user picks Recover or Discard, so the prompt's own session cannot overwrite the old autosave. Launched with no argument or an `.ovtproj`, Escape leaves the prompt undecided and it is offered again next time (the timer stays suspended for that session until a choice is made). Launched with a media file, the prompt still offers the older untitled autosave, its text names the launch file ("The file you opened (`<name>`) is added to the recovered project.") and it cannot be dismissed without a choice (`closePolicy: Popup.NoAutoClose`); Recover loads the autosave and then adds the launch file through `Project::openAs(path, Distorted)` with no Open-as dialog (an entry with the same normalised absolute path is just made active; an empty recovered project gets it as its single file), the launch file becomes `activeFile` and the project stays dirty so the next autosave records it; Discard deletes the autosave and keeps the launch file alone.

---

## 11.3 Panels

Common rules for every panel: (a) title bar with name, context menu (Detach / Close / Help), and a **state badge** (none, "loading…" spinner, "partial" yellow, "error" red — §11.7); (b) an **empty state** text when no file is open (§11.8); (c) all tables are `TableView`/`TreeView` over C++ models (virtualised; never `Repeater` over > 200 items); (d) numbers follow the Hex/Dec toggle (`H`/`D`) where marked ⓗ; (e) every row that identifies a frame, unit, byte range, block or field is clickable and writes to `SelectionModel` (§11.4.1); (f) `Ctrl+C` copies the focused row as tab-separated text, `Ctrl+Shift+C` as JSON.

### 11.3.1 Timeline

**Purpose.** Primary navigation (per-frame bar chart as the timeline): one bar per frame; filmstrip; range → bitrate.
**Data source.** `StreamIndex.frames[]` (`type`, `size_bytes`, `qp_base`, `temporal_id`, `is_rap`, `pts`, `declared_refs`), `StreamIndex.display_order[]`; metric series from `MetricsResult.frames[]` (Chapter 9) when present; thumbnails from the playback decoder (`ovt_decoder_*`) rendered at 96 px height into a `QImage` cache (`app/src/models/thumbnail_cache.cpp`, LRU 2000, disk-backed in the cache dir).
**Layout.**

```
┌ Timeline ───────────────────────────────────────────────── series [bits ▾] [QP] [PSNR] [VMAF] [Tid]  order [Dec|Disp] ┐
│ 60k ┤ █                 █                                                                                     │
│ 40k ┤ █     ▆   ▆       █     ▆   ▆          ▂▂▂▂▂▂▂ ← QP line (secondary axis, right)                         │
│ 20k ┤ █ ▃ ▃ ▆ ▃ ▆ ▃ ▃ ▃ █ ▃ ▃ ▆ ▃ ▆ ▃ ▃ ▃ ▆ ...                                                              │
│     ┼─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴─┴ │
│     I         GOP▲                I                                   I     ← GOP markers (RAP ticks)          │
│ ┌───┐┌───┐┌───┐┌───┐┌───┐┌───┐┌───┐┌───┐   ← filmstrip (toggle), ref arrows ⌒ above when enabled               │
│ │ 0 ││ 1 ││ 2 ││ 3 ││ 4 ││ 5 ││ 6 ││ 7 │                                                                      │
│ └───┘└───┘└───┘└───┘└───┘└───┘└───┘└───┘                                                                      │
│ [range: 120–240 · 121 frames · 2.02 s · 3.41 MB · 13.5 Mbit/s · avg QP 28.3]        ◀ ▶ zoom ──●──── [fit]     │
└───────────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

**Interactions.** Click bar → `Selection.frame`; drag → range selection (a first..last inclusive *position* in the current x order; shown as a translucent band `#39CCCC` 25 %; status line computes count = last − first + 1, bytes = Σ `size_bytes`, mean `qp_base`, and duration Δpts = (max pts − min pts of the range's frames) + d, where d is the pts distance from the max-pts frame to the next frame in presentation order of the whole stream (for the stream's final frame: the distance from the previous frame), converted with the first frame's time base; bitrate = bytes×8/duration; a one-frame range in a one-frame stream has Δpts = 0 and no bitrate); wheel → zoom about cursor (1.25× per notch), Shift+wheel → pan; double-click → fit; right-click → context menu {Analyse range, Metrics on range, Bookmark frame, Export range CSV, Copy stats}; hover → tooltip (`#disp/#dec · type · bytes · QP · Tid · POC · pts`); keyboard ←/→ when focused. Series combo switches bar heights: **bits** (`size_bytes`, default), **QP** (`qp_base`), **PSNR/VMAF/…** (any `MetricsResult` present, per plane selectable), **temporal id** (stepped). Secondary series may be drawn as a line (checkbox per series). Bars coloured by `FrameType` (§11.4.5); hidden frames (AV1 `shown == false`) hatched (part c of WI-1.455, split per §16.2.6; until then part b draws them at 55 % opacity of the type colour); `show_existing_of` frames drawn as outline-only bars pointing to their source. GOP markers: tick + "I"/"K" label at every `is_rap` (part c of WI-1.455, shared marker layer with the filmstrip). Order toggle switches the x axis between decode and display order (bars re-sort; the selection stays on the same frame).
**Filmstrip.** Thumbnails in the current order under the bars at zoom levels where a frame ≥ 48 px wide; reference arrows (toggle) drawn as arcs from each frame to its `declared_refs` in the current order (L0 orange, L1 purple as §11.4.5; long-term refs dashed); hover highlights a frame's arrows. Until the index carries list membership (`StreamIndex.declared_refs` is a plain list of decode indices with no L0/L1 or long-term information; an additive schema field is a separate, owner-approved WI), timeline arrows from `declared_refs` are drawn as L0, solid (#402); the Reference graph (§11.3.11) colours by list from `FrameAnalysis.refs` slot names when an analysis is loaded.
**States.** Empty (no file); loading (index building: bars appear progressively from the left as the job reports progress, with a grey "indexing…" region); partial (metrics series missing for some frames → gaps); error (index failed → red badge, message, "Open Diagnostics").
**Performance.** Custom `QQuickItem` `TimelineChart` with `QSGGeometryNode` (one node for bars, one for lines, one for markers); LOD: when more than one frame per device pixel, each pixel column shows max (bar) and mean (line) of its frames computed in C++ (`O(n)` prefix tables built once per series); handles 10⁶ frames at 60 fps. Thumbnails decode on a low-priority job; never block the chart.

### 11.3.2 Picture

**Purpose.** The canvas: decoded picture with overlays, zoom/pan, planes, compare, HDR, probe, selection rectangle.
**Data source.** `ovt_decoder_next` → `Picture` (playback path) or `ovt_analysis_plane` (stage planes) → `VideoSurface::set_frame`; overlays from `FrameAnalysis` via `OverlayBuilder` (the hand-over of `OverlayModes.config()` and the on-screen frame's `FrameAnalysis` to `PictureHost` is WI-2.481b, #1052); `Pick`/`Measurements` from the surface.
**Layout.**

```
┌ Picture ─────────────────────────────────────────── [YUV|Y|U|V|Gray] [Stage: Recon ▾] [Mode F2 Prediction ▾] [P][I][G][M][T][L] [HDR] ┐
│                                                                                                                                   │
│         ┌──────────────────────────────── picture with overlays ──────────────────────────┐                                       │
│         │  ┼ probe crosshair       ╔════╗ selected block (white/black outline)             │   ┌ Legend (L) ────────┐             │
│         │                          ║    ║                                                 │   │ ■ Intra  ■ L0  ■ L1 │             │
│         │   ┌ ─ ─ selection rect ─ ┐                                                      │   │ ▨ Skip   → MV       │             │
│         │   └ ─ ─ ─ ─ ─ ─ ─ ─ ─ ─ ┘                                                      │   └─────────────────────┘             │
│         └────────────────────────────────────────────────────────────────────────────────┘                                       │
│ A: clip.mp4 #1203 · B: ref.mp4 #1203 · Split 50 % ──●──  · gain ×8      ⓘ Dolby Vision: RPU-reshaped PQ rendering — not Dolby-certified │
└───────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

**Zoom/pan rules.** Zoom levels: fit, then powers of two 1/32 … 64 (ViewState.zoom = device px per luma sample). Wheel zooms about the cursor (the image point under the cursor stays fixed: `pan' = ix − (px − w/2)/zoom'`); `+`/`−` zoom about the viewport centre; `R` fit; `Ctrl+1/2/4` = 100/200/400 %; double-click resets to fit. Drag with left button on empty area (or middle button/Space+drag) pans; pan clamps so ≥ 64 device px of picture stay visible. Pan/zoom are shared between A and B when "Lock pan/zoom" is on (default).
**Plane selector.** `1–5` keys (YUV, Y, U, V, Gray = `plane_mode` 0–4) / segmented control → `ViewState.plane_mode`; Stage combo (visible when a `FrameAnalysis` with planes exists) chooses `PlaneStage` (Reconstruction default; Prediction, Residual (shown signed: mid-grey = 0), PreDeblock, PreSaoOrCdef, PreLoopRestoration) — Residual/Coefficients use a diverging LUT option.
**Compare modes.** Compare combo / `C` cycles Single → Side by side → Split V → Split H → Overlay → Difference → Flicker (requires B: a file with role `reference`/`distorted` or "Picture ▸ Set as B from memory" which snapshots the current frame as B). Split divider draggable; Overlay alpha slider; Difference gain combo and false-colour toggle; the status strip shows region PSNR (`Measurements.region_psnr`).
**Pair validity (#1493, Reviewer D; binding for every compare mode; WI-2.486c/d).** When B is a file, a second `PictureDecodeFeed` (slot B) decodes B's frames from B's own session into `PictureHost::set_picture_b`; slot B carries the identity of the picture it holds (B's file id and display index; "Set as B from memory" sets `bSource = memory`), and the host compares it with `SelectionB` (§11.4.1). Slot B never shows a picture that is not B's frame of the current pair as if it were a valid comparison. *Paused or stepping:* Difference, Overlay, Flicker and Split may show B only when slot B holds exactly `SelectionB`'s frame; until it does, B's side shows "B: decoding frame N…", Difference shows no difference picture (A only, with that state), Side by side may show the old B dimmed with the same label, and the status text and Selection Info B read `—`. *Playing:* B may lag; each presented A frame is paired with B's newest finished frame, so B never makes A wait, and whenever slot B's frame is not `SelectionB`'s the B side carries a visible "B not in step (frame N)" marker; when playback stops the paused rule applies, so the paused pair is always exact; playback counts only A's pictures. *After a decode failure, or past B's end:* slot B is cleared, no last picture is kept; B's side shows the error state ("B: <code>", as for A) or "B: no frame", and Difference, Overlay and Flicker show A alone with that state, never a difference. *Memory B* is always exact for the frame it was taken from; with any other A frame Difference shows it with a "B from memory (frame N)" label. *Find first mismatch* uses its own decoding runner (`CompareController::completeFirstMismatch`) and never reads the displayed slot B; its verdict does not depend on the feed. When B is the same file as A, `StreamSession` hands out a second decoder instance for slot B (closed with the session; internal API). B of a different size keeps `RND-0010` and no scaling, with the code shown in the compare status; a different bit depth or chroma format is converted per slot with no extra message.
**Dual view (FR-GUI-021, phase 2).** View ▸ Dual view (`Ctrl+D`; arrangement Horizontal/Vertical) replaces the single Picture with two `VideoSurface` instances hosted by two `PictureHost` items in one panel: A left/top, B right/bottom, each with its own `ViewState` and `OverlayConfig` and its own `FrameAnalysis` overlays (B's analysis is requested from B's stream). With one file open, B is the active file again — a second view of the same stream, so two frames of one stream can be compared once the frame lock is off; with two or more files B is the first file other than the active one, reference/distorted first, and when B's file becomes the active one B moves to the next other file or shares A. B uses the application's `AnalysisHost` store when it shows the same stream and its own store otherwise, never a second store on the same analyzer (#1121). A **sync set** {frame, zoom, pan, plane mode, overlay mode} is synchronised by default; each item is unlockable from a padlock row in the panel header (`Platform`-independent; persisted in `panel_state.dual.locks` once WI-2.491 wires `panel_state` into `Project`, #1121; `panel_state.dual` belongs to the one Picture panel that is not a monitor window, and when several attach the last to attach owns it, #1227). While locked, input on either surface writes `ViewState`/`SelectionModel` for both; unlocked properties diverge and the status strip shows both values. B's frame follows `SelectionB` (§11.4.1). The compare modes below remain available in single-surface mode only (Compare and Dual view are mutually exclusive; switching to Dual view sets `CompareMode::Single`). NATIVE HDR mode uses the first surface only; the second surface stays EMBEDDED (SDR badge). Delivered by WI-2.489 (controller) and WI-2.489b (panes); B from a second file by WI-2.486b.
**Overlay toggles.** `P` picture on/off (overlays over a flat `#202020`), `I` labels, `G` grid, `M` motion vectors, `T` heatmap, `L` legend; the Mode combo selects the F1–F12 preset (§11.4.2). Each toggle maps to `OverlayLayer` bits (§11.4.2 table).
**HDR toggle.** `Ctrl+H`/toolbar: requests NATIVE mode (Chapter 10 R-ARCH-2). Disabled with tooltip = `DisplayCaps.reason` when not capable. The tone-map/gamut/clip controls live in the HDR panel (§11.3.14).
**Pixel probe.** Hover shows the read-out in the status bar; `Ctrl+click` (or long-press on touch) **pins** the probe (crosshair at the pixel; `OverlayConfig.probe_x/y`; the Selection Info panel shows the full `Pick` incl. nits/xy; `Esc` unpins). Pinned probes survive panning. While a probe is pinned the Selection Info panel also shows the previous frame's values at the pinned position and the signed differences (FR-PLN-004): the previous frame is frame n−1 in the current order, display or decode; with WI-1.475 the rows appear when that frame is the picture that was on screen before the shown one (a forward single step with `→`), and after `←`, a seek or on the first frame one muted line ("Previous frame: step forward (→) to compare") stands in their place; WI-1.475b decodes frame n−1 on demand so the rows show after any navigation and equal `ovt dump --pixel` of frames n and n−1 (accepted `spec-question` #1947), and shows the probe block whatever the Selection Info state, with or without analysis data or a selected block (#1956).
**Selection rectangle.** `Shift+drag` draws a rect (luma samples, snapped to cells); the Statistics panel scopes to it when "Scope: selection" is chosen; `Esc` clears; context menu {Statistics for selection, Metrics for region, Export region as PNG/PGM, Copy rect}.
**Block selection.** Left click → `Selection.block_id` is the smallest block under the click and `Selection.level` the cycle level (§11.3.9; #2092); repeated click on the same point cycles levels; `Tab`/`Shift+Tab` cycle too; right-click → Details context menu (Open in Block Samples, Show in Syntax, Show in Hex, Copy block JSON, Follow MV to reference frame (seeks to `refs[ref].frame` and pins the probe at the displaced position)); hover → hover outline + tooltip (`CU 32×32 · Inter L0 (−12,+3) · QP 27 · 2,913 b`).
**States.** Empty (drop zone hint); loading (first frame decoding: dimmed previous frame + spinner); **analysis pending** (overlays requested but `FrameAnalysis` missing: picture shown, a hatched placeholder band at the top "Block data not analysed — press A", and a progress ring while the job runs); partial (plugin lacks some fields → affected overlays shown disabled in the Mode combo with "n/a (plugin)"); **no analysis plugin** (accepted `spec-question` #1623: the stream's analysis session cannot exist because `ovt_analysis_open` failed with `OVT_E_UNSUPPORTED`, the registry having no default plugin for the codec, `DEC-PLUGIN-0001`; a plugin that is present but fails to load, `ANA-PLG-*`/`OVT_E_PLUGIN`, shows the same state with that failure's reason and code; `hasAnalysis() == false` alone is not the trigger, since it also holds while the session opens: every mode with `needs_analysis` reads "n/a (plugin)" in the Mode list and the Legend with the accessible name "…, unavailable", the reason as tooltip or secondary line "No analysis plugin for H.264 is installed" with the codec's display name; no hatched "press A" band; the Analyse menu items stay disabled with the same tooltip and pressing **A** shows the reason once in the status bar and does nothing else; modes 11 and 12, the probe, the selection and playback keep working; "n/a (plugin)" takes precedence over "n/a (renderer)"; Diagnostics gets one Warning `DEC-PLUGIN-0001` row per stream, A and B each, with the catalog template `decoder plugin not installed (h264)` when the state is first entered and nothing more on frame steps, mode switches or re-syncs, the monitor window adding nothing and the core `ovt::log` Warn line staying in the Log tab; the state is evaluated when the stream opens, so a plugin installed later, WI-0.053 codec packs, applies at the next open); renderer-unavailable (the GPU cannot create an overlay pass, `RND-0080`, chapter 10 §10.5; picture still rendered, the affected overlays shown disabled in the Mode combo and the Legend with "n/a (renderer)", accessible name "unavailable"; #1530, WI-A.408); **analysis failed** (accepted `spec-question` #1876: the frame's analysis job ended with a status other than `OVT_OK`, `OVT_E_CANCELLED` or `OVT_E_PLUGIN`, for example `OVT_E_CORRUPT` from the verifier or a decode error: the frame leaves the pending state, the hatched "press A" band is replaced by the §11.7 red badge "Analysis of frame N failed (CODE)" with its "Details" link to Diagnostics, overlays stay off for that frame only, the picture stays, and pressing **A** retries; Diagnostics gets one Error row `GUI-ANA-0001` per failed frame, source `<id>/analysis` located at the frame, published once per frame and status and not again on a retry, for the first 10 failed frames per source and status; after that one summary row per source and status says "Analysis of N more frames failed (CODE)" and its count updates in place, so a file whose every frame fails the same way does not flood the panel (Reviewer D); the per-frame badge is unchanged; the Jobs popover shows the job ended failed with the status instead of dropping it; one `ovt.analysis` Warn log line per failure; `OVT_E_PLUGIN` from `ovt_analysis_frame` is not a per-frame failure: the stream goes to the no-analysis-plugin state above with the reason "Analysis plugin failed (code); playback continues" (§11.7) and is not retried per frame, and exactly one `GUI-ANA-0001` row stays in Diagnostics as the record of the frame that caused it, with no further rows because the stream's analysis is off; Statistics keeps counting failed frames); error (decode error → red badge, last decoded frame kept, message).
**Performance.** All drawing in `libovt-render` (FR-BLK-018, NFR-003). The QML layer only handles input and the legend. Input events are coalesced: at most one `render()` per vsync; `pick()` on every mouse move (cheap). Thumbnail/scrub: while the timeline is being dragged, the Picture shows playback-path frames (HW decoder) and defers analysis until the drag ends (200 ms debounce).

### 11.3.3 Overlay Legend

**Purpose.** Explain the colours/shapes of the active overlay mode; configure heatmap range and LUT.
**Data source.** `ovt_render_legend(OverlayConfig)` (Chapter 10 WI-2.439), `OverlayConfig`.
**Layout.** Vertical list `[swatch] name` (swatch kinds: fill, line, arrow, hatch); below, for heatmaps: LUT combo (viridis, cividis, turbo, jet, hot), range mode (auto / fixed with two spin boxes), gradient bar with min/max/unit labels (e.g. `QP 22 … 40`, `bits 64 … 8192 (log)`), alpha slider.
**Interactions.** Clicking a legend entry toggles that layer; hovering highlights blocks of that class on the Picture (sets `OverlayConfig::highlight_class`, chapter 10 §10.2.5; the fill passes dim other classes to 20 %, chapter 10 WI-2.431b, PR #1123; the hover state lives in the app's `OverlayModes`, #1034).
**States.** Hidden when no overlays; shows "Analysis pending" when the mode needs block data that is missing; "n/a (plugin)" with the reason when no analysis plugin serves the codec (§11.3.2 no-analysis-plugin state, #1623).
**Performance.** Trivial.

### 11.3.4 Syntax tree

**Purpose.** Header-level syntax (parameter sets, slice/frame headers, SEI/metadata OBUs) as a tree with spec names, values, descriptors and bit spans, linked to the Hex view.
**Data source.** `StreamIndex.units[].header` (`SyntaxNode` trees) for the selected unit; `StreamIndex.parameter_sets[]`, `sei[]`; unit bytes via `ovt_stream_unit_bytes`.
**Layout.**

```
┌ Syntax ──────────────────────── [Unit: #412 SLICE_TRAIL_R ▾]  [filter: log2_   ×]  [Expand ▸ Collapse ▾]  [Dec|Hex] [Copy JSON] ┐
│ Name                                   Value        Descr   Bits (off:len)  Derived / enum                 Spec           │
│ ▾ slice_segment_header()                                     0:412                                        H.265 7.3.6.1  │
│     first_slice_segment_in_pic_flag    1            u(1)     0:1                                           H.265 7.4.7.1  │
│     slice_pic_parameter_set_id         0            ue(v)    1:1                                                          │
│   ▾ short_term_ref_pic_set(num)                               17:38                                        H.265 7.3.7    │
│       num_negative_pics                2            ue(v)    17:3                                                         │
│       delta_poc_s0_minus1[0]           0            ue(v)    20:1          DeltaPocS0[0] = -1                            │
│     slice_qp_delta                     3            se(v)    88:5          SliceQpY = 29                                 │
│   ⚠ num_entry_point_offsets            4            ue(v)    102:5         exceeds tiles (Warning SYN-H265-0031)         │
└───────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

Columns: Name (`SyntaxNode.name` + `[array_index]`), Value ⓗ (`uvalue/ivalue/bvalue/svalue`, bytes as `hex…` truncated, `enum_name` appended), Descriptor, Bits (`span.bit_offset:bit_length`), Derived (`derived` text), Spec (`spec_ref`, click opens the spec reference popup of WI-1.467; until it lands the cell shows the text only). Diagnostics render as ⚠/✖ icons with tooltip and tint the row (§11.4.5).
**Interactions.** Unit combo (synced with Unit list and Selection); filter box filters the shown unit's flattened tree (background thread, debounce 150 ms, the keep flags are computed off the GUI thread and swapped in with one `invalidateFilter()` on the same proxy, so the view keeps its model (#867); matching rows and their ancestors kept, matches expanded automatically): plain text matches a case-insensitive substring of the name or of the shown value, and `name op literal` (`op` ∈ `== != < <= > >=`, literal as in chapter 12 §12.2.3.2) keeps the nodes of that name whose value satisfies it (#848); the cross-unit search of FR-SYN-015 is the Unit list's *Search all units* job (§11.3.6, WI-1.459), reached from the Syntax panel through the filter box's *Search all units* button, which WI-1.459 adds together with its job (#867); Expand all / Collapse all / Expand to level N; click row → `Selection.field_path` + `Selection.bit_range` → Hex highlights the bits (EPB-aware mapping §11.3.5); double-click a VCL unit's row in the unit combo → seek to that frame; right-click → {Copy value, Copy row, Copy subtree JSON, Show in Hex, Go to spec ref, Add comment}; keyboard ←/→ collapse/expand, `*` expand subtree, `Ctrl+F` focus filter.
**Tooltip glossary lookup (FR-SYN-017, #848).** The app embeds `docs/spec/02-glossary.md` and indexes every `- **Term** (aliases) — definition` entry. A node `name` (array suffix ignored) gets an entry when (a) the term or one of its comma-separated aliases equals `name` exactly, or else (b) the term, lower-cased with spaces and `-` turned into `_`, is a prefix of `name` at a `_` boundary **and** the definition names `name` in backticks (so `chroma_format_idc` → *Chroma format*, `level_idc` → *Level*; *Syntax element* and *ChromaArrayType* do not match). The sentence is the definition's first sentence (up to the first `. ` or `; ` outside backticks, or the `[Spec:`/`[OVT:` bracket) with markdown markup removed. No match → no glossary line; the tooltip shows `spec_ref` and the descriptor only.
**States.** Empty; loading (unit parse pending: skeleton rows); partial (parser stopped at an error → tree truncated with a red ✖ node "parse error SYN-… at bit N"); error.
**Performance.** `QAbstractItemModel` over the FlatBuffer (no copying; nodes addressed by pointer + child index), `TreeView` virtualised; SPS trees are small (< 5 k nodes) but AV1 frame headers with large arrays (`loop_filter_ref_deltas`, CDF-free) stay < 50 k nodes; filtering off-thread.

### 11.3.5 Hex view

**Purpose.** Bytes of the stream with bit-level highlighting of the selected field, unit/box boundaries, goto and search.
**Data source.** `ovt_file_read(file, offset, len)` through a windowed `HexModel` (`QAbstractTableModel`; rows = ⌈file size / 16⌉; window of 4096 rows paged from the core on demand); `StreamIndex.units[].file_span/prefix_span/epb_positions`; `ContainerTree` box spans; `Selection.byte_range/bit_range`.
**Layout.**

```
┌ Hex ─────────────── [goto: 0x1A3F40 ⏎]  [find bytes: 00 00 01 ⏎]  [◀ prev] [next ▶]  scope [File|Unit|Box]  [ASCII] ┐
│ Offset     00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F   ASCII                                           │
│ 001A3F30   00 00 00 01 26 01 AF 0C  34 2C 85 71 B2 90 00 03   ....&...4,.q....   ← NAL #412 band (blue tint)  │
│ 001A3F40  ▌00 03 00 03▐ 80 11 A5 F0  44 71 02 93 8E 1F 7B C0   ....... Dq....{.    EPB bytes shown dim + strike │
│            ████▓▓▒▒                                                                 field 4:0 highlighted       │
│ bit ribbon: 1A3F40: 0000 0000 | 0000 0011 | 0000 0000 | 0000 0011 | 1000 0001 | ...   [field bits 17..54 boxed] │
└────────────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

Rows of 16 bytes: offset (8 hex digits, 16 for files > 4 GiB), 16 byte cells grouped 8+8, ASCII column. **Bands**: each unit (`prefix_span` + `file_span`) gets an alternating background tint (`#1E88E5` 12 % / 8 %) with the start code/length prefix in a darker tint; box bands in Container scope use the same scheme with box headers darker. **Emulation-prevention bytes** (`epb_positions`) are drawn dimmed with a strikethrough and excluded from bit arithmetic. **Selected field**: whole bytes solid `#FFD700` 45 %; partially covered bytes striped; the **bit ribbon** (bottom strip, monospace) shows the 8 bytes around the field start in binary with the exact bit range boxed and the field name.
**RBSP→raw mapping (normative algorithm).** For a `SyntaxNode.span` in RBSP bits of unit `u`: `rbsp_byte = bit_offset / 8`; `raw = rbsp_byte`; `for p in u.epb_positions (ascending, raw offsets relative to file_span.offset): if p <= raw: raw += 1 else break`; file offset = `u.file_span.offset + raw`; bit within byte unchanged (`bit_offset % 8`). The end bit is mapped the same way; EPBs inside the range are skipped visually. AV1 (`epb_positions` empty): identity. Container fields: `BoxNode.file_span.offset + field.span.bit_offset / 8`.
**Interactions.** Goto (accepts `0x…`, decimal, `unit:N`, `frame:N`); find bytes (hex string with wildcards `??`; search runs in a job over the mmap, results as a list, `F3`/`Shift+F3` next/prev); click byte → reverse lookup (#704): the unit/box containing it is selected; when the byte lies inside a field of the current unit the click calls `Selection.setField` with the deepest field covering that bit (its raw bytes, which include the clicked byte, become `byte_range`, and the Syntax tree follows), otherwise (byte outside any field, or an EPB byte, which maps to no field) `Selection.setBytes` with that 1 byte; the inverse of the mapping above is `rbsp_byte = rel − count(epb_positions < rel)` with `rel = file offset − u.file_span.offset`. The per-unit flattened span list (`[{path, BitSpan}]`, binary search) comes through `HexModel::setFieldProvider(unit → …)`, fed from the flattened `ovt_stream_unit_syntax` tree that the Syntax panel builds once per unit (WI-1.457); without a provider the lookup stops at the unit. Drag → `Selection.setBytes` with the range; scope combo restricts the view to the current unit or box (offsets stay absolute); right-click → {Copy bytes hex, Copy bytes C array, Copy offset, Export selection…, Add comment}; `Ctrl+B` toggles the binary ribbon on/off (`B` is the global Add bookmark, §11.4.3).
**States.** Empty; loading (window page pending → grey cells); error (I/O).
**Performance.** `TableView` with `reuseItems`; cells are `Text` delegates (≤ 50 rows × 33 cells visible); paging in 64 KiB blocks; band lookup via binary search over unit spans; no full-file loads (multi-GB files OK).

### 11.3.6 Unit list

**Purpose.** Table of NAL units / OBUs / raw samples in decode order.
**Data source.** `StreamIndex.units[]`, `frames[]`.
**Layout.** Columns: # · Type (`type_name`, tinted by class: VCL grey, parameter set blue, SEI/metadata green, AUD/filler light) · L/T (`layer_id`/`temporal_id`) · Offset ⓗ · Size ⓗ · Frame (`decode#/display#`, blank for non-VCL) · Sample (`sample_index`) · Flags (RAP, ⚠ diagnostics count). Filter chips: VCL / non-VCL / SEI / errors only / type text.
**Interactions.** Click → `Selection.unit_index` (+ frame if VCL); double-click a VCL unit → seek frame; right-click → {Show in Hex, Show syntax, Export unit bytes (raw / RBSP), Copy row}; `Ctrl+F` filter; sortable columns (stable sort in C++); **Search all units** (FR-SYN-015, #848): a filter expression per chapter 12 §12.2.3.2 (`name op literal`, `&&`, `||`, `!`, parentheses), typed in the filter box with the `expr:` prefix or sent from the Syntax panel's *Search all units* button, runs as a job over every unit's header tree through the same engine as `ovt syntax --filter` (WI-1.504) and replaces the list with the units whose tree satisfies it, within 500 ms for 100 000 units on the M1 reference; `Esc` restores the full list.
**States.** Loading (rows appear incrementally during indexing); error.
**Performance.** `QAbstractTableModel` over the FlatBuffer vector; 10⁶ rows fine; sorting uses an index permutation.

### 11.3.7 Container tree

**Purpose.** Box tree with field table, hex linkage and derived tabs.
**Data source.** `ovt_container_tree` (`ContainerTree`, `BoxNode`, `Field`), `ovt_container_expand` for lazy children; derived views from Chapter 8 (`TrackInfo`, `SampleTable`, `EditList`, `FragmentTimeline`, `EncryptionInfo`, `HdrMetadata`).
**Layout.**

```
┌ Container ───────────────────────────────── tabs: [Boxes] [Tracks] [Samples] [Edit list] [Fragments] [Encryption] [HDR] ┐
│ ▾ ftyp            0          32    major_brand isom                      │ Field                 Value ⓗ    Bits   Spec   │
│ ▾ moov            32      48,120                                         │ version               0                    │
│   ▸ mvhd          40         108                                         │ creation_time         3,742,… (2018-08-…)   │
│   ▾ trak[0]       148     23,900   video hvc1 1920×1080                  │ timescale             90000                 │
│     ▸ tkhd                                                               │ duration              5,400,000 = 60.0 s    │
│     ▾ mdia                                                               │ next_track_ID         3                     │
│       ▾ minf › stbl                                                      │                                             │
│         stsz      …                 sample_count 1,500                   │ [hex ▸]  [raw payload 64 B ▸]                │
│ ▸ moof ×120  (fragmented)                                                │                                             │
│ ▸ mdat            48,152   38.2 MB  (not parsed)                         │                                             │
└──────────────────────────────────────────────────────────────────────────┴─────────────────────────────────────────────┘
```

Boxes tab: tree columns fourcc (+`uuid` short form), offset ⓗ, size ⓗ, summary (`description` + key fields chosen by Chapter 8: e.g. `stsd` codec, `tkhd` dimensions), ⚠ count. Right side: Field table for the selected box (`Field.name`, value with `svalue`/derived date formatting, `span` bits relative to the box, `spec_ref`), nested fields as a sub-tree; buttons "hex" (→ Hex at `file_span.offset`), "payload" (→ Hex scope Box for `payload_span`).
Derived tabs: **Tracks** (id, handler, codec fourcc + profile string, dimensions, timescale, duration, sample count, avg bitrate, language, default sample description; click → `Selection.track_index`, "Open as stream" button for non-active video tracks; for a fragmented file the whole track is counted, #1466: Samples = the `moov` samples (`stsz`) plus `trun.sample_count` of every `traf` of the track (`tfhd.track_ID`); Duration = the sum of the sample durations in the `mdhd` timescale (`stts` deltas plus each `trun` sample's own duration, else the `tfhd`/`trex` default), the media duration as for a non-fragmented file, edit lists excluded; `mehd.fragment_duration` is only a fallback, converted with the `mvhd` timescale, used when some `moof`s are not read yet (lazy walk, `CNT-0007`); when `mehd` and the sum differ by more than one sample duration after converting both to seconds the summed value is shown and the tooltip adds "mehd declares X s", with no new diagnostic; with every fragment read the cells are marked "(incl. fragments)", with some unread Samples shows "≥ N (fragments not all read)" and Duration the `mehd` value marked "(mehd)" or "≥ sum" without `mehd`; avg bitrate uses the same totals and the same "≥" marking); **Samples** (virtualised table: index, offset ⓗ, size, dts, cts, duration, sync, chunk, description index; click → `Selection.sample_index` → Hex + Unit list filter; row of the current frame highlighted); **Edit list** (segment, media time, duration, rate, derived "skips N samples": for a normal segment, the number of samples whose composition time lies after the last sample shown by the previous normal or dwell segment (from the start of the media for the first) and before the segment's first sample, where `first_sample`/`last_sample` are the `ovt_container_edit_list` indices that `ovt probe --edits` prints and the count is derived only from them and the track's `SampleTable`; for the last normal segment, also the number composed after its last sample (a dwell after the last normal segment is not subtracted); other kinds skip nothing; an overlapping or rewinding segment gives 0; accepted `spec-question` #1590, Reviewer D on PR #1589, WI-1.460g); **Fragments** (moof index, sequence number, base decode time, sample count, bytes, offset; click → tree + hex); **Encryption** (scheme (`cenc/cbcs/…`), `tenc` defaults, `pssh` systems with system ID names and base64 data, per-sample `senc` IVs and subsample ranges for the current sample); **HDR summary** (`colr` nclx codes with names, `mdcv`, `clli`, `dvcC/dvvC` profile/level/`bl_signal_compatibility_id`, `av1C`/`hvcC` HDR-relevant fields; row "Provenance: container" — the HDR panel merges this with SEI/OBU data).
**Interactions.** Expand lazily (`ovt_container_expand` on first expand; spinner on the node while pending); click box → `Selection.byte_range = file_span`, field click → bit range; search box (fourcc or field name); right-click → {Copy JSON, Export box bytes, Show in Hex, Validate (runs Chapter 8 checks, results to Diagnostics)}.
**States.** Loading (root boxes appear as the sniff completes); partial (box undecoded → "fields: not decoded (unknown box)", payload hex available); error (truncated box → ✖ with `Diagnostic`).
**Performance.** Lazy children, `mdat` never read; sample table windowed over `SampleTable` arrays (10⁶ samples OK).

### 11.3.8 Stream Info

**Purpose.** One-page summary of the open stream and its container.
**Data source.** `StreamIndex` (frames, parameter sets), `ContainerTree.tracks`, `ovt_ColorDescription` of the stream, `HdrMetadata`.
**Layout.** Two-column key/value groups: **Stream** (codec, profile/tier/level with spec names e.g. `Main 10 @ L5.1 Main tier`, chroma format, bit depth, coded size, crop size, frame rate (from container or VUI/timing info; both shown if they differ), frame count by type `I 60 · P 600 · B 840`, hidden frames (AV1), RAP count and mean GOP length, temporal layers count, duration, total bytes, mean/peak bitrate (1 s window), min/mean/max frame bytes, mean `qp_base` by type); **Colour** (H.273 codes with names, range, siting, HDR format label: `HDR10`, `HDR10+`, `HLG`, `Dolby Vision P8.1`, `SDR`); **Container** (format, brands, tracks count, fragmented yes/no, encrypted yes/no, edit list present, duration); **Analysis** (default plugin id/version for this codec, cache status, analysed frames count). A "Copy as text/JSON" button.
**Interactions.** Values that reference something are links (profile → SPS node in Syntax; HDR → HDR panel; bitrate → Timeline).
**Omitted rows (#1544).** Until WI-1.461b lands the panel leaves out three rows without a placeholder: Colour "siting" (the core has `HdrMetadata.color.chroma_siting`, the app's `HdrColor` does not carry it yet), Analysis "default plugin id/version" (shown as "analysis plugin: available / none for this codec" until an `AnalysisHost` property reads `ovt/plugins.h`, WI-2.520) and Analysis "cache status" (the app still builds every index fresh; `ovt/cache.h` exists and `ovt index` uses it, so the provider is app-side wiring, after which the row reads "index: cached / built · frames cached: N").
**States.** Loading (values fill in as index progresses); partial (no VUI → "frame rate: container only"); no timing at all (frame-count time base, chapter 6 §6.2.6) → the frame rate and the playback rate readout say "25 fps (assumed)" with `SYN-GEN-0104`'s text as the tooltip, and playback, the Timeline's seconds and frame navigation's time steps use the same assumed rate (#1539).
**Performance.** Computed once per index in C++ (`StreamSummary` struct), updated at index completion.

### 11.3.9 Selection Info

**Purpose.** Everything about the clicked block, with spec names, at the current level of the block hierarchy; also the pinned pixel probe.
**Data source.** `FrameAnalysis` (`grid` vectors at the cell, `blocks[]` chain from leaf to root, `Block.ext` decoded through FlatBuffers reflection with the schema binary `ovt_model.bfbs` so every extension field appears automatically with its schema name, `mvs[]` filtered by `block_id`, `refs[]`), `Pick`.
**Layout.**

```
┌ Selection Info ──────────────────────────────────────────────── level: [CTU ▸ CU ▸ PU ▸ TU]  (Tab cycles)  [Dec|Hex] [Copy JSON] ┐
│ Breadcrumb: CTU 37 (64×64 @ 1024,448) › CU 3 (32×32 @ 1056,480) › PU 0 (32×32)                                               │
│ ── Block (ovt.fb.Block) ──────────────────────  ── Cell grid @ (1060,484) cell (265,121) ────  ── Motion vectors ─────────────  │
│ kind            CU               pred        Inter      qp              27                     list ref      mv (1/4)  mvd  pred │
│ rect            1056,480 32×32   skip        false      intra_mode_y    —                      L0  L0[0]=#1198 −12,+3   −2,0 amvp[0]│
│ partition_type  PART_2Nx2N       merge       false      mv0             −48,+12 (1/16)         L1  L1[0]=#1210 +4,−1   0,0  merge[2]│
│ bits_x8         23,304 (2,913 b) tx_log2     3×3        ref0/ref1       0 / 1                  flags: bi-pred                   │
│ ── HevcCu (ext) ──────────────────────────────────────────────────────────────────────────────────────────────────────────────── │
│ cu_transquant_bypass_flag 0   cu_skip_flag 0   pred_mode_flag 0   part_mode 0 (PART_2Nx2N)   rqt_root_cbf 1   cu_qp_delta_abs 2 … │
│ ── Pixel probe (pinned) ── x 1060 y 484 · Y 723 U 512 V 512 (0x2D3 0x200 0x200) · RGB lin 4.93 4.93 4.93 · 1000 nit · PQ 0.752 · xy 0.3127 0.3290 │
└───────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────── ┘
```

**Cycle semantics per codec** (`Tab`, repeated click). The first click at a position selects the **coarsest** level (`level = 0`: MB/CTU/SB); each further click at the same position (± 2 device px) or `Tab` descends one level and wraps to the coarsest after the leaf; `Shift+Tab` ascends. H.264 `MB → SubMB` (partitions; MBs without sub-partitions have one level) `→ (transform 4×4/8×8 as TU level when `AvcMb.transform_size_8x8_flag` present)`; HEVC `CTU → CU → PU → TU`; AV1 `SB → Block → TXB` (no PU level; the "PU" step is skipped). The level persists across clicks on other blocks; the breadcrumb is clickable. The Picture outlines the block at the current level (`OverlayConfig.selected_block`). **Chain construction (#1032).** PU and TU are siblings under their CU in `Block.children`, not nested, so the chain is the coding-tree path from the root to the deepest block that contains the position, followed by one entry per sibling kind under that block, in rank order (PU, then TU), choosing the sibling that contains the position; same-kind nesting (a CU in a CU, a TU in a TU) descends to the deepest. The position is the click in image coordinates; a selection made without one (`Tab` after a Ref-graph or MV selection) uses the pinned probe when set, else the selected leaf block's origin.
**Interactions.** Click MV row → `Selection.mv_index` (arrow highlighted) and "Follow" button seeks to the reference frame with the probe displaced by the MV; click a ref → selects that frame in the Ref graph; right-click field → {Copy value, Show in Syntax (for fields with a `BitSpan` in the ext table, e.g. CU-level syntax when the plugin records spans), Explain (opens the spec reference popup of WI-1.467 when the ext table row carries a `spec_ref`, otherwise disabled; wired by WI-2.482). A row carries a `spec_ref` when its field has the `spec_ref` attribute in the schema binary `ovt_model.bfbs` (a FlatBuffers field attribute read through reflection); no `ext` field carries one yet, so Explain is disabled on every ext row until a schema work item adds the attribute (its own `.fbs` + chapter 6 PR, #1032)}.
**Pixel probe row (#1032).** The values (code values, RGB, nits, xy) are the renderer's `Pick` (chapter 10 §10.2.6) as the Picture host (`PictureController`) hands it over, the same data as the status-bar read-out of §11.2; the panel formats and never computes them (FR-GUI-101). Until the host exposes `Pick` as a property, the read-out text (`PictureController.readout`) stands in unchanged.
**States.** "No selection" hint; "Analysis pending" with an Analyse button; partial (field vectors empty → rows "n/a (plugin ovt-plugin-ffmpeg does not export intra modes)").
**Performance.** Reflection decoding of one block ≤ 1 ms; the panel re-renders only on selection change.

### 11.3.10 Block Samples

**Purpose.** Numeric sample grids of the selected block per pipeline stage.
**Data source.** `FrameAnalysis.planes[]` (`PlaneRef` per stage/plane) read via `ovt_analysis_plane(blob_id)`; the selected `Block.rect`; chroma rect = luma rect scaled by the chroma format.
**Layout.** Tabs per stage available (`Prediction`, `Residual`, `Reconstruction`, `PreDeblock`, `PreSaoOrCdef`, `PreLoopRestoration`, `Coefficients`); inside, plane tabs Y/U/V; a grid of cells (`TableView`, monospace) with row/column headers (sample coordinates), values ⓗ; cell background: grey ramp for samples, diverging blue–white–red for signed stages (Residual, Coefficients) centred at 0; header row shows `mean`, `min`, `max`, `energy (Σx²)`. Buttons: Dec/Hex, "Compare with B" (adds a second grid and a diff grid when a B frame with planes exists), Export CSV, Copy TSV.
**Interactions.** Hover a cell → Picture probe moves to that sample; click → pins probe; wheel scrolls; `Ctrl+wheel` adjusts font size.
**States.** "Select a block"; "Stage not exported by plugin" per tab (disabled tab with tooltip from `ovt_AnalysisCaps.plane_stages`); loading (plane job).
**Performance.** Max block 128×128 (AV1 SB) = 16 k cells → `TableView` virtualised; values read directly from the plane blob with stride arithmetic.
**Plane requests (#1082).** The GUI chooses `plane_stage_mask` for its `ovt_analysis_frame()` requests (`CoreFrameAnalyzer`, WI-2.480): all seven `PlaneStage` bits (the plugin intersects them with `ovt_AnalysisCaps.plane_stages`) **only while the Block Samples panel is open** (visible in a dock group or in the compact view), mask 0 otherwise. A frame analysed before the panel opened carries no planes; the panel's Analyse action re-analyses the selected frame on demand (the store keys grids by frame only, so the re-analysis replaces the record). Consequence: opening the panel costs one re-analysis of the selected frame; new requests carry 0 once it closes, but planes already standing in the plugin for the current decoder lifetime still arrive and are stored (§7.5.3), so the plane LRU (4 frames, 2 on Android, §0.7.3) fills only after the panel has been opened and empties as those frames age out. Wiring is WI-2.483b.

### 11.3.11 Reference / GOP graph

**Purpose.** Decode-vs-display order, reference arrows, DPB contents, temporal layers.
**Data source.** `StreamIndex.frames[]` (`id`, `type`, `poc`, `temporal_id`, `declared_refs`, `dpb_after`, `is_rap`, `shown`), `FrameAnalysis.refs[]` when analysed (actual usage counts `usage_cells`).
**Layout.**

```
┌ Ref graph ────────────────────────────────────── window ±64 frames · rows: [Temporal layers ▾]  [Decode|Display] arrows [declared|used] ┐
│ T3 ·      ·  B  ·  B  ·      ·  B  ·  B  ·                                                                                        │
│ T2 ·   B  ·     ·     ·   B  ·     ·     ·                                                                                        │
│ T1 ·      ·     B     ·      ·     B     ·                                                                                        │
│ T0 I ──────────── P ────────────── P ───────────── I                                                                                │
│    0  1  2  3  4  5  6  7  8  9 10 11 12 13 14 15 16   ← x = display order (or decode order), labels POC                            │
│ arrows: ⟶ L0 (orange) ⟶ L1 (purple), dashed = long-term;  thickness ∝ usage_cells when "used"                                       │
│ DPB after #1203: [#1198 L0[0]] [#1210 L1[0]] [#1194 LT] [#1201] [#1202]  (5 / 6 slots)                                              │
└─────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

Row modes: temporal layers (default), decode-vs-display (two rows with crossing lines), flat.
**Interactions.** Click node → seek; hover → highlight its in/out arrows and tooltip; wheel → scroll window; the current frame is outlined; DPB strip chips are clickable; right-click → {Export graph as SVG, Copy frame list}.
**States.** Loading; partial (`dpb_after` empty → strip reads "DPB: not derivable for this codec/plugin").
**Performance.** Only the ±window around the current frame is laid out (`QSGGeometryNode` for arrows); arrows as cubic Béziers tessellated at 16 segments.

### 11.3.12 Statistics

**Purpose.** Distributions over a frame, a selection rectangle, a GOP or a range: block sizes, prediction modes, intra modes, QP histogram, TX sizes/types, ref usage, MV scatter.
**Data source.** `FrameAnalysis.grid` and `blocks[]` of the scoped frames (aggregated in C++ `StatsAggregator`, runs as a job over cached `FrameAnalysis`; frames not analysed are analysed first, with progress), `qp_hist[]`, `mvs[]`.
**Layout.** Scope selector [Frame | Selection | GOP | Range | Stream (analysed frames)]; chart selector (Block size, Pred kind, Intra mode Y/C, QP histogram, TX size, TX type, Ref index usage, Partition type, MV scatter, MV magnitude histogram, Bits per class); normalisation radio **count / area (cells) / bits**; chart type pie/bar (histograms bar only); the data table beside the chart (class, count, %, area %, bits %); Export CSV / Copy.
**Charts** use **Qt Graphs 2D** (`BarSeries`, `PieSeries`, `ScatterSeries`; GPL — allowed for the GPL GUI); MV scatter plots `mv_x/16` vs `mv_y/16` with density colouring (binned 1-sample cells, viridis).
**Interactions.** Click a bar/slice → Picture highlights blocks of that class (`highlight_class`); hover tooltip with exact values; scope follows Selection.
**States.** Analysis pending (button); partial (fields missing → classes "n/a").
**Performance.** Aggregation O(cells) per frame (518 k at 4K ≈ 2 ms); range scopes run as a cancellable job; charts ≤ 256 classes.

### 11.3.13 Metrics

**Purpose.** Configure and run metric jobs (Chapter 9), browse per-frame results linked to the timeline, pooled values, heatmaps, BD-rate.
**Data source.** `ovt_metrics_*` API (Chapter 9): `MetricDescriptor` list from plugins, `MetricsResult` FlatBuffers; `FrameScore.map_blob_id` for heatmaps; BD-rate from `ovt_bdrate`.
**Layout.**

```
┌ Metrics ──────────────────────────────────────────── [New job… Ctrl+M] [Runs ▾ run-3: vmaf,psnr,ssim vs ref.mp4] [Export CSV/JSON] ┐
│ ── Job setup dialog (modal) ──────────────────────────────────────────────────────────────────────────────────────────────────── │
│  Reference: [ref.mp4 (role reference) ▾] [Browse…]   Distorted: [clip.mp4 ▾]      Range: [all | timeline range | 0–600]            │
│  Metrics:  [x] PSNR (Y,U,V,YUV)  [x] SSIM  [ ] SSIM (x264)  [x] VMAF v0.6.1 [model ▾]  [ ] VMAF-NEG  [ ] MS-SSIM  [ ] CAMBI  [ ] UVQ │
│  Normalisation: alignment [auto ▾] offset [0]  crop [auto ▾]  scale [reference size · bicubic ▾]  colour [to reference ▾]           │
│                 bit depth [promote lower ▾]   range [as signalled ▾]   HDR domain [per metric default ▾]   threads [8]              │
│  [Run]  estimated 2 min 10 s (1080p, 1500 frames)                                                                                  │
│ ── Results ───────────────────────────────────────────────────────────────────────────────────────────────────────────────────── │
│  plot (per frame, shared x with Timeline) ──────●──── click = seek                [series: vmaf ▾ psnr_y ▾]  [heatmap overlay T]  │
│  table: frame | vmaf | psnr_y | psnr_u | psnr_v | ssim                                              pooled: mean 93.1 · harm 92.4 │
│  BD-rate tab: anchor [set A ▾] vs [set B ▾] metric [vmaf ▾]  → table: metric, BD-rate %, BD-metric, points used, warnings           │
└──────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────── ┘
```

**Defaults.** Every normalisation control is initialised from the core's `NormalizationConfig` defaults (chapter 9 §9.2.4: `align.mode = auto`, `crop.auto_apply`, `scale.to = reference`, `scale.kernel = bicubic`, `bit_depth = promote_lower`, `range = as_signalled`); the dialog never carries its own defaults, so GUI and `ovt metrics` produce identical numbers for the same inputs.
**Interactions.** Job dialog validates (same frame count or alignment enabled; HDR metrics require matching transfer or conversion); Run → job in the Jobs model with progress/cancel; results appear per frame as they arrive (plot grows); click a plot point or table row → `Selection.frame`; "heatmap overlay" toggle sends the map (`map_blob_id`, `map_block_size`) to the Picture as `HeatmapSource::MetricMap` with range = metric range (e.g. PSNR 20–60 dB; configurable in the Legend); pooled values row; **comparison project** (FR-VQ-018): a run set holds one reference and up to 8 distorted files, run as one cancellable job set with a progress bar per file, shown as RD points (bit rate from `StreamIndex.frames[].size_bytes` over the container duration vs pooled metric) in the RD plot of the BD-rate tab; BD-rate tab needs ≥ 4 rate points per set (sets are groups of runs over files tagged with a bitrate/QP; "Add run to set" context action; BD-rate between any two selected files via `ovt_metrics_bd`); **first-mismatch finder** (FR-PLN-009): toolbar action "Find first mismatch" runs the core compare job (chapter 9 §9.3.3) and reports the result as diagnostic `VQ-DIFF-0001 {frame, plane, x, y, value_a, value_b}` in this panel and in Diagnostics; double-click seeks to the frame and pins the probe at (x, y). Export per run uses the core exporters only: CSV = chapter 9 §9.9.1 layout (`ovt_metrics_export_csv`), JSON = OVT metrics report (chapter 9 §9.9.2, `ovt_metrics_export_json`) or libvmaf-compatible JSON (`ovt_metrics_export_vmaf_json`, CLI `--format vmaf-json`).
**States.** No reference ("Open a reference (Ctrl+Shift+O) to run full-reference metrics; no-reference metrics (UVQ) can run now"); running (progress, partial results); cancelled (results kept, badge); error (engine message with code).
**Performance.** Plot via `TimelineChart` reuse (same LOD code); table virtualised; heatmap conversion to cell grid done in C++ (`map_block_size` → cells) once per frame.

### 11.3.14 HDR panel

**Purpose.** All HDR metadata with provenance, per-frame measurements, scopes, and the tone-mapping controls.
**Data source.** `HdrMetadata` (container, Chapter 8), SEI units (`StreamIndex.sei[]` headers: mastering display colour volume, content light level, alternative transfer characteristics, ST 2094-40, DV RPU summary), AV1 metadata OBUs (`METADATA_TYPE_HDR_CLL/HDR_MDCV/ITUT_T35`), `ovt_ColorDescription`, `VideoSurface::measure()`.
**Layout.** Tabs: **Metadata** (table: item, value, provenance (`container colr/mdcv/clli`, `SEI #unit`, `OBU #unit`, `DV RPU`), consistency ⚠ when container and bitstream disagree — e.g. `colr` says PQ, SPS VUI says BT.709 → `CNT-5001` (chapter 8 §8.4.6); the decode-time `DEC-HDR-0001` (chapter 7 §7.6.3) is a playback diagnostic and not shown in this tab, #1269), **Measurements** (current frame: MaxCLL, MaxCLL 99.99 %, FALL, min; running over the scanned range: MaxCLL, MaxFALL, with a "Scan range…" button → job calling `measure()` per frame; comparison row vs signalled `max_cll/max_fall` with ✔/⚠ — the **declared-vs-measured verdict**: ✔ when measured ≤ declared × 1.05, ⚠ `VQ-HDR-0002` (chapter 9 §9.11.4) when measured exceeds declared by more than 5 %, computed by the core exactly as `ovt hdr --measure --compare-declared` (chapter 12) so GUI and CLI agree), **Scopes** (waveform with axis mode [log nits | PQ code] and channel [Y | RGB parade]; vectorscope with gamut triangles 709/P3/2020 toggles and gain ×1/×2; CIE xy with locus and triangles; histogram in PQ code values with band markers; all drawn from `ScopeTexture`s through a small `QQuickRhiItem` plus QML axis labels), **Display** (tone map combo Auto/BT.2390/BT.2446a/Spline/Clip/None, clip nits, gamut map combo, target peak override, false colour toggle (F12), gamut-clip overlay toggle, dither toggle, macOS encoding option, Dolby label and profile).
**Interactions.** Metadata rows link to Syntax/Container; scopes hover shows the value at the cursor (nits at a waveform row; CbCr at a vectorscope point); false-colour legend (Chapter 10 Table 10.7-1) appears on the Picture when enabled.
**States.** SDR content → Metadata reads "SDR (BT.709)" and Measurements still work (203-nit reference); measurement `valid == false` → values greyed with "measuring…"; renderer-unavailable (`caps().measurements_available == false`, chapter 10 §10.2.7, never inferred from `measure().valid`: the GPU has no compute shaders, on Android every device until WI-A.409, chapter 10 §10.7, #1534) → the Measurements and Scopes tabs read "n/a (renderer)" with the accessible name "unavailable", one Warning per surface in Diagnostics; keyboard and accessibility parity of the panel unchanged.
**Performance.** `measure()` only while the panel or false colour is visible (Chapter 10 §10.7.9).

### 11.3.15 Display Capabilities

**Purpose.** Show `DisplayCaps` (Chapter 10 §10.4.5) for the screen hosting the Picture and for the HDR monitor window.
**Layout.** Key/value table exactly as listed in Chapter 10 §10.4.5 "Panel contents"; buttons Re-probe, Show test pattern (toggle), Copy report.
**States.** Re-probing spinner; "unknown" values shown as `—` with the reason.

### 11.3.16 Diagnostics / Log

**Purpose.** All `Diagnostic`s (families of D2: `CNT-*`, `SYN-*`, `DEC-*`, `ANA-*`, `VQ-*`, `RND-*`, `GUI-*`, …) and the log stream, with jump-to.
**Data source.** `*.diagnostics[]` vectors from every FlatBuffer, `ovt_set_logger` callback (ring buffer 10 000 lines). When a file opens, `StreamSessions` publishes its container diagnostics (`BoxNode`/`ContainerTree`, source `<owner>/container`, `CNT-0007` excluded) and its index diagnostics (`StreamIndex`/`Unit`, source `<owner>/index`); a file that fails to open adds one Error row with the core's code and message; closing the file removes both sources (WI-1.453b, #1274).
**Layout.** Tabs **Errors** (table: severity icon, code, message, location (`unit #412 bit 102` / `box moov/trak[1]/stsz` / `frame #1203 block 37` / `file offset`; box paths use the app box-path form: type names joined by `/`, `[n]` 0-based and only when the parent has several children of that type (§8.1 `ContainerTree::find`, #1274); the chapter 14 `box-tree` goldens use MP4Box's 1-based form), spec ref; filter by severity/module/text; count badge on the tab turns red when Errors > 0) and **Log** (level filter, module filter, text search, pause/follow, Save…).
**Interactions.** Double-click an error → navigates: unit/bit → Syntax + Hex; box → Container + Hex; frame/block → Picture selection; `VQ-DIFF-0001` → seek + pinned probe at (x, y); click spec ref → spec reference popup (WI-1.467; text only until it lands). Right-click → Copy, Copy all as text, Report bundle (zips log + diagnostics JSON + stream summary, never the media).
**States.** Empty ("No diagnostics"); "N more…" when > 10 000 (oldest dropped).
**Performance.** Diagnostics model merges vectors lazily; log appends in batches every 100 ms.

### 11.3.17 Bookmarks & Comments

**Purpose.** Named frame bookmarks and anchored comments, stored in the project.
**Data source.** `.ovtproj` `bookmarks[]`, `comments[]` (§11.2.6); `comments[].anchor.field` may carry `bit_offset`/`bit_length` (optional keys of `docs/spec/schemas/ovtproj.schema.json`) so that Hex can mark the field's bytes (#421).
**Layout.** Two lists: Bookmarks (colour dot, name, `disp#/dec#`, type, time — `decode_index` alone until the index lookups of WI-2.480 exist, #421; shown as markers on the Timeline) and Comments (anchor kind icon, excerpt, author, date). Buttons Add bookmark (`B`), Add comment (`Shift+B` → inline editor anchored to the current selection: frame, block, byte range, field or box), Export JSON/CSV, Import.
**Interactions.** Click → navigate to anchor (frame/block/bytes/field via `SelectionModel`; a box anchor is emitted as `boxRequested(path)` and the Container panel follows, since `SelectionModel` has no box selection, #421); `N`/`Shift+N` next/previous bookmark in ascending `decode_index` of the active file's bookmarks, wrapping at the ends (#421); rename inline; drag to reorder; right-click → Delete, Change colour.
**States.** Empty hints.

### 11.3.18 Jobs (popover, not a dock panel)

List of running/queued/finished jobs (`JobsModel` over `ovt_Job`): name, progress %, ETA, Cancel button, "Cancel all"; finished jobs keep errors for 5 minutes. Opened from the toolbar indicator; also `Ctrl+J`.

### 11.3.19 Welcome / Start page (replaces Picture when no file is open)

See §11.8.

### 11.3.20 Buffer (HRD) panel (phase 4, FR-GUI-032)

**Purpose.** Show the CPB fullness curve of the HRD model (FR-DEC-013) synchronised with the current frame.

**Data source.** `ovt_index_hrd_trace(stream, &opts, &buf)` → `HrdTrace` (chapter 7 §7.8; one `HrdPoint` per access unit in decode order with `init_arrival_time_90k`, `final_arrival_time_90k`, `removal_time_90k`, fullness in bits, plus `cpb_size_bits`, `bit_rate_bps` and the `DEC-HRD-0010` overflow / `DEC-HRD-0011` underflow diagnostics). Computed once per stream as a job (§11.7); `HrdModel` caches it.

**Layout.** Header row: `sched_sel_idx` combo, NAL/VCL HRD toggle (only the types the stream signals), CBR/VBR and low-delay badges. Body: a 2D line chart (QtQuick.Shapes — a `PathPolyline` for the curve, a dashed `ShapePath` for `CpbSize`, items for the cursor and markers, so the panel exists on every Qt the app builds with and shares one coordinate system with the markers; Qt Graphs is optional in the build, `OVT_STUDIO_GRAPHS`, and is not used here, #1137), x = time (seconds, from `removal_time_90k`), y = CPB fullness in bits with a dashed horizontal line at `cpb_size_bits`; a vertical cursor at the current frame's access unit; underflow/overflow events as red markers (`#E53935`) with the diagnostic text as tooltip. Footer: fullness at the cursor in bits and as % of `CpbSize`.

**Interactions.** Click on the curve → `Selection.frame` of the nearest access unit; double-click on a red marker → seek to that access unit; the trace's `DEC-HRD-0010`/`DEC-HRD-0011` diagnostics are published to the Diagnostics panel. Selecting the matching Diagnostics row is an open follow-up (#1137): it waits for a row-selection API on `DiagnosticsModel` and a frame location on core `Diagnostic`s. Streams without HRD parameters show the empty state "No HRD parameters in this stream".

**States.** Computing (progress band), empty (no HRD), error (diagnostic row). Delivered by WI-4.470.

### 11.3.21 Histogram (FR-PLN-006; WI-1.471, WI-1.471b)

**Purpose.** The code-value histogram of the visible region of the current plane (FR-GUI-001 lists it as a panel of its own; the HDR panel's Scopes tab keeps the PQ-code histogram and the Statistics panel the syntax histograms).

**Panel.** Dock id `histogram`, title "Histogram", home area Right, in no layout preset; View ▸ Panels opens it.

**Source.** The main window's `PictureHost`: its picture (the override view when WI-1.472a sets one), zoom, pan, `showCropped`, plane mode and pixel size. Visible region = the luma samples whose footprint overlaps the viewport (§10.2.3 transform), edge samples included, clipped to the crop when the picture is shown cropped, else the coded picture; chroma counts the covering samples.

**Plane.** "Follow picture" by default (U → Cb, V → Cr, YUV/Y/Gray → Y), or pinned to Y/U/V in the panel.

**Bins and markers.** 2^bd bins for every bit depth (the `ovt dump --histogram` rule); linear/log scale; hover reads the bin. Markers follow the effective range of the shown picture: limited `16/235 << (bd−8)` (luma) or `16/240 << (bd−8)` (chroma), full range `0` and `2^bd − 1` (H.273 nominal full range); a WI-1.472a range override moves them.

**Timing.** One CPU count per event-loop turn on the GUI thread over the CPU copy of the frame (no GPU readback); none while the panel is hidden; FR-PLN-006's 100 ms budget. Ruled in #1369 (Reviewer D comment 7995120136).

---

## 11.4 Interaction model

### 11.4.1 Selection and cursor synchronisation

Single source of truth: the `SelectionModel` singleton (`app/src/models/selection_model.h`), exposed to QML as `Selection`.

```cpp
struct SelectionState {
  QString file_id;                       // .ovtproj file id ("f0"); A side
  int track_index = 0;
  ovt::fb::FrameId frame{-1, -1};        // current frame (both indices always filled from StreamIndex)
  bool display_order = true;             // navigation/order mode (O)
  uint32_t block_id = 0xFFFFFFFFu;       // leaf block at the clicked cell (FrameAnalysis.blocks index)
  int level = -1;                        // index into the codec's cycle chain (0 = coarsest, set by the first click); -1 = none/leaf
  int mv_index = -1;                     // FrameAnalysis.mvs index
  int unit_index = -1;                   // StreamIndex.units index
  int sample_index = -1;                 // container sample
  ovt::fb::ByteSpan byte_range{0, 0};    // file bytes (length 0 = none)
  ovt::fb::BitSpan bit_range{0, 0};      // within unit_index: NAL header + RBSP (H.26x) or whole OBU from obu_header (AV1), see ch. 6 §6.2.7 (length 0 = none)
  QString field_path;                    // "slice_segment_header/short_term_ref_pic_set/num_negative_pics" or "moov/trak[1]/tkhd/duration"
  QPoint probe{-1, -1};                  // pinned pixel probe (luma samples)
  QRect selection_rect;                  // luma samples; null = none
  QString origin;                        // panel id that made the change (for echo suppression)
};
```

API: `setFrame(FrameId, origin)`, `setBlock(block_id, level, origin)`, `setMv`, `setUnit`, `setSample`, `setBytes`, `setField(unit_index, path, bit_range, origin)`, `setContainerField(path, file_bits, origin)`, `setProbe`, `setRect`, `clearBlock()`, `clear()`; one signal `changed(SelectionChange mask)` with bits {Frame, Block, Mv, Unit, Sample, Bytes, Field, Probe, Rect, Order}. Derived fields are filled by the model itself (never by panels): setting `frame` fills `unit_index` = first VCL unit of the frame and `sample_index` from it; setting `unit_index` fills `frame` (if VCL), `byte_range = file_span`, `sample_index`; setting `field` fills `byte_range` by the RBSP→raw algorithm (§11.3.5); setting `sample_index` fills `byte_range` and `frame`; setting `block` clears `mv_index`; setting `frame` to a different frame clears `block_id`, `mv_index`, `probe` **unless** "lock pixel selection" is on (probe kept). Changes are applied synchronously; panels react in slots connected to `changed` and MUST ignore changes whose `origin` is themselves.

**Container fields (#704, #1258).** A container (box) field adds no `SelectionState` member: it is `unit_index == −1` with a non-empty `field_path`, a non-empty `byte_range` and a non-empty `bit_range`, where `bit_range` counts from bit 0 of the file (`BoxNode.file_span.offset * 8 + Field.span.bit_offset`). `bit_range` is unit-relative when `unit_index ≥ 0` and file-absolute when `containerField` is true; it is meaningless otherwise. The one predicate is `SelectionModel::is_container_field()` (QML `Selection.containerField`, a read-only property notified on `changed`): true iff `unit_index == −1 && !field_path.isEmpty() && bit_range.bit_length > 0 && byte_range.length > 0`; panels and models test that property and never re-derive it. `setContainerField(path, file_bits, origin)` sets `unit_index = −1`, `sample_index = −1`, `field_path = path`, `bit_range = file_bits` and `byte_range` to the bytes covering the bits (`[⌊bit_offset / 8⌋, ⌈(bit_offset + bit_length) / 8⌉)`); it leaves `frame`, `block_id`, `level`, `mv_index`, `probe` and `selection_rect` untouched (selecting a box field does not move the picture); the mask follows `diff()`; an empty path or `bit_length == 0` is a no-op. `setField` with `unit_index < 0` is a no-op (no commit, no signal), so only `setContainerField` produces the container shape. Every other setter goes through the unit derivation, which clears `field_path` and `bit_range`, so `setFrame`, `setUnit`, `setSample` and `setBytes` end a container field. Hex (FR-GUI-015): when `containerField` is true, `HexModel` switches from Unit scope to file-offset scope and highlights `bit_range` directly as file bits (first byte `bit_offset / 8`, last byte `(bit_offset + bit_length − 1) / 8`, the usual edge masks, no EPB mapping); a Hex click in that mode still calls `setBytes`, which ends the container field. **Path grammar:** box fourccs joined by `/`, `[k]` (0-based) only where siblings share the fourcc, then the `Field.name` chain with the same `[k]` rule for repeated field names inside a box (`moov/trak[1]/tkhd/duration`; a lone `trak` is written `trak`; `trak[0]` is accepted on reading). Paths are produced in that canonical form everywhere: Selection, Diagnostics `box …` locations, `.ovtproj` `box.path` and chapter 14 §14.10 `box-tree`. Readers also accept an explicit `[0]` on a fourcc that occurs once (chapter 8 `BoxTree::find` writes `moov/trak[0]/…`): `trak` and `trak[0]` name the same box.

**Who updates on what:**

| Change ↓ / Panel → | Timeline | Picture | Syntax | Hex | Units | Container | Sel. Info | Block Pres. | Ref graph | Stats | Metrics | HDR | Bookmarks |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Frame | cursor | new picture; overlays (fetch/analyse) | unit combo → first VCL unit | scroll to unit | row | Samples row | cleared / probe | cleared | current node, DPB | scope Frame | plot cursor | measurements | marker |
| Block / level | — | outline | (if ext has spans) node | (idem) bits | — | — | fields | grids | — | highlight class off | — | — | — |
| MV | — | arrow highlight | — | — | — | — | MV row | — | ref frame highlight | — | — | — | — |
| Unit | (VCL) frame | (VCL) frame | tree for unit | band + scroll | row | Samples row | — | — | — | — | — | (SEI) row | — |
| Bytes | — | — | deepest field covering | highlight | containing unit | containing box | — | — | — | — | — | — | — |
| Field | — | — | row | bits (file-absolute for a container field) | — | (container field) row | — | — | — | — | — | — | — |
| Sample | frame | frame | — | bytes | units of sample | Samples row | — | — | — | — | — | — | — |
| Probe / Rect | — | crosshair / rect | — | — | — | — | probe values | hover cell | — | scope Selection | — | — | — |
| Order toggle | re-sort axis | — | — | — | — | — | — | — | row mode | — | plot x | — | labels |

Compare (B side): a second, read-only `SelectionState` `SelectionB` is derived, used by Picture B and Selection Info's A/B columns. Rule, first match wins: (1) if a manual frame offset is set (FR-PLN-004; Compare toolbar, persisted per project), `SelectionB.frame = SelectionA.frame + offset`, and when that index is outside B's frame range `SelectionB` is empty (Picture B shows the "no frame" placeholder, A/B columns show `—`); (2) else, when metrics alignment is known, the aligned index; (3) else the same `display_index`, again empty when B is shorter.
**Initial selection (#1493).** When a file's index becomes ready and nothing is selected, the first frame in display order is selected with origin `open`, so the Timeline, Selection Info, the picture and `SelectionB` agree from the start (a `PictureDecodeFeed` decoding display 0 on its own left `Selection.frameDisplayIndex` at −1); this selection must not start, stop or restart playback and must not mark the project modified (WI-2.486c).

### 11.4.2 Overlay modes (F1–F12) and letter toggles

A **mode** is a preset of `OverlayConfig` (layers, heatmap source, label content, stage). Letter toggles modify the active preset (changes persist per mode in `panel_state.overlay_modes`, the `OverlayModes::toJson()` object, #1227; the `Project` round trip is wired by WI-2.491, #1121).

| Key | Mode | `layers` | `heatmap` | `label` | Stage |
|---|---|---|---|---|---|
| F1 | Coding flow / partitions | GridCTU, GridCU, GridPartition, Labels | None | BlockSize | Recon |
| F2 | Prediction | GridCU, GridPU, PredFill, SkipHatch, IntraDirs, MvL0, MvL1, Labels | None | PredMode | Recon |
| F3 | Motion vectors | GridPU, MvL0, MvL1, MvBi, Labels | None | MvValues | Recon |
| F4 | Transform / residual | GridCU, GridTU, Labels | TxSize | TxType | Residual (if available, else Recon) |
| F5 | QP map | GridCU, Heatmap, Labels | QP | QP | Recon |
| F6 | Bits heatmap | GridCU, Heatmap, Labels | BitsX8 | Bits | Recon |
| F7 | Reference indices | GridPU, RefIdxFill, MvL0, MvL1, Labels | None | RefIdx | Recon |
| F8 | Loop filter | GridCU, DeblockEdges, GridPartition | None | None | PreDeblock |
| F9 | In-loop filter params (SAO / CDEF / LR) | GridCTU, Heatmap | FilterIdx | None | PreSaoOrCdef |
| F10 | Metrics heatmap | GridCU, Heatmap | MetricMap | None | Recon |
| F11 | Plain picture | none | None | None | Recon |
| F12 | HDR false colour | none (+ `ViewState.false_color = true`) | None | None | Recon |

Letter toggles: `P` picture (adds/removes the picture under overlays), `I` Labels bit, `G` all Grid* bits of the mode, `M` all Mv* bits, `T` Heatmap bit, `L` legend panel visibility, `H`/`D` hex/decimal for all ⓗ columns and label values, `K` colour-blind palette, `E` deblock edges, `S` skip hatch, `F` full screen, `R` fit. Modes 1–10 set the Picture state badge to "Analysis pending" when no `FrameAnalysis` exists and trigger analysis automatically if Preferences ▸ Decoding ▸ "Auto-analyse on overlay mode" is on (default on for desktop, off on Android to save battery).

### 11.4.3 Full keyboard map (desktop; macOS uses ⌘ for Ctrl)

**This table is the single normative keyboard map of the specification (D8).** Chapter 3 UX-2, chapter 4 FR-GUI-008/FR-PLN-001/FR-PLN-004/FR-SYN-014 acceptance lines and the chapter 16 demo scripts cite it and must not define bindings of their own. Precedence: a panel-local binding (e.g. Hex `F3`) applies only while that panel has focus; single-letter global shortcuts are suppressed while a text field has focus; `F1`–`F12` and `Ctrl+…` are window-global.

| Key | Action | Key | Action |
|---|---|---|---|
| `Ctrl+O` / `Ctrl+Shift+O` | Open / Open reference | `Space` | Play / pause on **release** of a tap: press and release with no pointer drag in between. Held while dragging in the Picture panel, it pans and does not toggle playback (§11.3.2). Auto-repeat presses are ignored. If Play/Pause is rebound to another key (§11.4.4), that key fires on press as usual, and `Space` stays the pan modifier only (#1419, Reviewer D). |
| `Ctrl+S` / `Ctrl+Shift+S` | Save project / as | `→` / `←` | Next / previous frame (current order) |
| `Ctrl+W` / `Ctrl+Shift+W` / `Ctrl+Q` | Close file / Close all files (WI-1.454e) / Quit | `Shift+→` / `Shift+←` | ±10 frames |
| `Ctrl+N` | New window | `Ctrl+→` / `Ctrl+←` | Next / previous RAP (I/Key) |
| `Ctrl+,` | Preferences | `Alt+→` / `Alt+←` | Next / previous frame of the same type |
| `Ctrl+F` | Find in focused panel | `.` / `,` | Next / previous frame in **decode** order regardless of mode |
| `Ctrl+G` | Go to (frame/time/offset/unit) | `Home` / `End` | First / last frame |
| `Ctrl+C` / `Ctrl+Shift+C` | Copy / Copy as JSON | `O` | Toggle decode/display order |
| `Ctrl+E` | Export menu | `A` / `Shift+A` | Analyse frame / GOP |
| `Ctrl+M` | New metrics job | `Ctrl+.` | Cancel all jobs |
| `Ctrl+H` | Toggle HDR output | `Ctrl+J` | Jobs popover |
| `Ctrl+Shift+F` | Picture only | `F` | Full screen |
| `Ctrl+Shift+L/R/B` | Toggle left/right/bottom areas | `Esc` | Clear block/probe/rect; close popups; leave full screen |
| `Ctrl+Shift+1..9` | Focus panel N | `Ctrl+Tab` / `Ctrl+Shift+Tab` | Next / previous tab in group |
| `F1`–`F12` | Overlay modes (§11.4.2) | `P I G M T L H D K E S` | Toggles (§11.4.2) |
| `1 2 3 4 5` | Plane YUV / Y / U / V / Gray (`plane_mode` 0–4) | `+` / `−` / `R` | Zoom in / out / fit |
| `Ctrl+1/2/4` | 100 / 200 / 400 % | `Tab` / `Shift+Tab` | Cycle block level down / up |
| `C` / `Shift+C` | Cycle compare mode forward / back | `X` | Swap A/B |
| `[` / `]` | Difference gain − / + | `V` | Toggle false colour (= F12) |
| `B` / `Shift+B` | Add bookmark / comment | `N` / `Shift+N` | Next / previous bookmark |
| `Ctrl+↓` / `Ctrl+↑` | Next / previous error (Diagnostics) | `?` | Keyboard map |
| `Ctrl+B` (Hex focused) | Toggle binary ribbon | `Ctrl+D` | Toggle Dual view (§11.3.2) |
| `Enter` (in trees/tables) | Activate row (navigate) | `Ctrl+Enter` | Activate in new window (desktop) |
| `Shift+arrows` (Picture, block selected) | Move selection to the neighbouring block at the current level | `Ctrl+Shift+arrows` | Move pinned probe by one sample |
| `PageUp` / `PageDown` | ±1 GOP | `Shift+PageUp/Down` | ±1 second |
| `Ctrl+0` | Reset layout to preset | `Ctrl+Shift+T` | Toggle theme |

The map is user-editable (`keymap.json` in the settings directory of §11.2.5: `{ "action.navigate.next": ["Right", "J"] }`; an action id is `action.` plus the menu id of §11.2.3 (`action.navigate.next`), and keys without a menu item follow the same pattern (`action.picture.levelDown`)); conflicts are judged on the whole file (`{ "action.navigate.next": ["Right", "L"] }` alone is rejected because `L` is still the legend toggle, while the same file that also moves the legend away loads) and only between actions that share a scope (window-level, or the same panel); they are flagged in Preferences ▸ Keyboard with `GUI-KEY-0001`. Single-letter shortcuts are **window-level** but suppressed while a text field has focus.

### 11.4.4 Mouse and touch gestures

| Gesture (mouse) | Touch equivalent | Where | Action |
|---|---|---|---|
| Wheel | Pinch (two fingers; centroid = cursor) | Picture, Timeline, scopes | Zoom about cursor/centroid (Picture: ×2 per wheel notch = 15° = `QWheelEvent::angleDelta().y() == 120`; smooth-scrolling devices accumulate `angleDelta` and apply 2^(Δ/120) so one notch's worth is still ×2; Timeline ×1.25 per notch) |
| Shift+Wheel | Two-finger horizontal pan | Timeline, Hex (horizontal), Ref graph (plain wheel too: §11.3.11 scrolls the fixed ±64-frame window, 8 frames per notch; the graph has no zoom, accepted `spec-question` #1588) | Pan/scroll horizontally |
| Left drag on empty area / Middle drag / Space+drag | One-finger drag (when no block under finger, or two-finger drag always) | Picture | Pan |
| Left click | Tap | Picture | Select block at cycle level; repeated → cycle |
| Shift+drag | Long-press then drag | Picture | Selection rectangle |
| Ctrl+click | Long-press (600 ms) | Picture | Pin/unpin pixel probe |
| Right-click | Long-press (600 ms) on a block / two-finger tap | all | Context menu ("Details"; until block hit-testing exists in the Picture panel, "Details" is disabled there, two-finger tap opens the menu and long-press pins the probe, #929) |
| Double-click | Double-tap | Picture / Timeline | Reset zoom to fit (Timeline: fit the view, §11.3.1; a single click or tap already selects and seeks to the bar, #1572) |
| Double-click | Double-tap | Ref graph / Units / Diagnostics | Navigate (seek / jump) |
| Drag | Drag | Timeline | Range selection; dragging the divider in Split compare moves it |
| Hover | — (touch has no hover; the status read-out follows the last tap) | all | Tooltips, hover outline, probe read-out |
| Drag tab header | Long-press tab then drag | Dock | Rearrange panels |
| Drag file onto window | Share-to / Open-with intent (Android) | Shell | Open file (second file while one is open → asks role: A/B/reference) |

A double-click that a two-finger gesture synthesizes, during the gesture or within the double-click interval after it, is not a double-tap and triggers none of the double-tap rows (#1572).

Hit targets ≥ 24×24 dip on desktop, ≥ 48×48 dip on touch (§11.5). Gestures never trigger core work synchronously; pans/zooms update `ViewState` only.

### 11.4.5 Colour language (all values from `ovt::render::kOverlayColors`, Chapter 10 §10.5.2, or defined here)

| Use | Light theme | Dark theme | Notes |
|---|---|---|---|
| Frame type I / Key | `#E53935` | same | timeline bars, filmstrip borders, ref-graph nodes; AV1 IntraOnly = I colour hatched; Switch = `#9E9E9E` |
| Frame type P / Inter | `#1E88E5` | same | |
| Frame type B | `#43A047` | same | |
| Hidden frame (AV1 `shown=false`) | hatch over type colour | same | |
| Intra / Inter L0 / Inter L1 / Bi / Skip | `#2ECC40` / `#FF851B` / `#B10DC9` / `#00E5FF` / hatch `#AAAAAA` | same | legend, Selection Info chips, ref arrows |
| Severity Info / Warning / Error / Fatal | `#607D8B` / `#FFB300` / `#E53935` / `#B71C1C` | same | icons ℹ ⚠ ✖ ⛔; row tint 10 % |
| Selection (block outline, current row) | `#FFFFFF`+`#000000` on Picture; `#1565C0` 25 % rows | `#1E88E5` 30 % rows | |
| Hover | `#FFD700` | same | |
| Range selection / selection rect | `#39CCCC` 25 % | same | |
| Hex: unit band / prefix / EPB / field / partial-byte | `#1E88E5` 12 % / 24 % / strikethrough grey / `#FFD700` 45 % / striped | same | |
| Role A / B | `#1E88E5` / `#FB8C00` | same | file chips, compare divider labels |
| Analysis pending | hatch `#FFB300` 40 % | same | |
| Heatmap default LUT | viridis | viridis | colour-blind safe; the Okabe-Ito overlay palette is used when `K` is on |
| UI chrome | Qt Quick Controls `Material`-free custom style `OvtStyle` (Fusion-like) with system accent | | text contrast ≥ 4.5:1 (checked by `app/tests/a11y/test_contrast.cpp`) |

---

## 11.5 Android / ChromeOS adaptations

### 11.5.1 Shell structure

`android/app/`: Kotlin `MainActivity` (`AppCompatActivity`), layout `FrameLayout { QtQuickView (match_parent), SurfaceView hdrSurface (positioned by code) }`. The Qt side is the same QML as desktop (`app/qml/`) compiled into the APK with `androiddeployqt` (ADR-012); platform differences are expressed through a `Platform` QML singleton (`Platform.isAndroid`, `Platform.widthDp`, `Platform.hasHover`, `Platform.windowingMode`). Native glue in `android/app/src/main/cpp/` (JNI) and `app/src/platform/android_*.cpp`. ABIs: `arm64-v8a`, `x86_64` (ChromeBooks). `minSdk 28`, `targetSdk 36`.

Manifest essentials: `android:resizeableActivity="true"`, `android:configChanges="orientation|screenSize|smallestScreenSize|screenLayout|density|keyboard|keyboardHidden|navigation|uiMode"` (no Activity restart on resize/rotation), `<meta-data android:name="WindowManagerPreference:FreeformWindowSize" android:value="maximize"/>`, `<meta-data android:name="WindowManagerPreference:FreeformWindowOrientation" android:value="landscape"/>` (ChromeOS defaults), `android:colorMode="hdr"`, `<uses-feature android:name="android.hardware.touchscreen" android:required="false"/>`, `<uses-feature android:name="android.software.leanback" android:required="false"/>`, intent filters for `video/*`, `application/octet-stream` with extensions `.mp4 .mov .m4v .ivf .obu .h264 .264 .h265 .hevc .y4m .yuv .ovtproj`, `ACTION_VIEW` + `ACTION_SEND` (share-to).

**Back** (#1252, WI-A.453d). `MainActivity` registers one AndroidX `OnBackPressedCallback` (the `OnBackPressedDispatcher` serves predictive back on API 33+ and the classic key below); `android:enableOnBackInvokedCallback="true"` is set explicitly in the manifest. The callback is always enabled, on every API level and from every launch source (#1392, Reviewer D). The QML property `AndroidShell.backConsumable`, true while a QML `Popup`/`Menu`/`Dialog` is open (the `Overlay.overlay` child count the §11.5.5 popup rule watches) or the two-pane drawer is open, only chooses what the callback does: when true, Back goes to `AndroidShell.handleBack()`, which closes the topmost popup, menu or dialog, or else the drawer (predictive-back progress is not animated in phase 1; the callback commits only on `handleOnBackPressed`, a cancelled gesture does nothing); when false, the callback calls `moveTaskToBack(true)`. Back never calls `finish()`, on any API level and from any launch source: jobs, the open project and the selection survive and return from recents unchanged (so §11.5.7's `onDestroy`/`isFinishing` job cancellation is not triggered by it). The system's predictive back-to-home preview at the task root is given up on purpose: the platform's own root handling moves a task to the background only for a home-app launch (AOSP `shouldMoveTaskToBack()`) and otherwise finishes the Activity, an Activity cannot see its launch source reliably, and losing a cosmetic animation is the safe failure (#1392). In a ChromeOS freeform window `moveTaskToBack(true)` minimises the window, which is acceptable.

### 11.5.2 Layouts by width (smallest-width breakpoints; `Platform.widthDp`)

| Width | Layout | Panels |
|---|---|---|
| ≥ 1200 dp (Chromebook maximised, 12"+ tablet landscape) | **Three-pane** = desktop layout presets unchanged | all; Left area default collapsed to icons until hovered/tapped |
| 840–1199 dp (≥ 10" tablets landscape, split-screen) | **Two-pane**: Picture (60 %) + Right tabbed area; Timeline bottom (compact, 120 dp); Left area becomes a modal drawer (swipe from left edge / hamburger) | Right tabs: Syntax, Selection Info, Statistics, Metrics, HDR, Container, Units, Hex (scrollable tab bar) |
| 600–839 dp (10" portrait) | **Two-pane vertical**: Picture top (50 %) + tabbed area below; Timeline as a 96 dp strip between them | same tabs |
| < 600 dp (phones — unsupported but MUST not crash) | **Single pane** with bottom navigation (Picture, Timeline, Info, More); panels full-screen one at a time | functional minimum |

**Player layout (Android, below 1200 dp, default; §11.5.8, WI-A.460; owner decision 2026-12-30).** Below 1200 dp the Android app starts in the player layout: the picture fills the window and everything else is controls, sheets and cards over it. The two-pane, vertical and single-pane classes above remain as the **panel layout**, chosen in More ▸ Panel layout or with `android.layout = "panels"`; the panel layout offers the player back from the compact Menu (View ▸ Player layout). At 1200 dp and wider the three-pane layout applies whatever the setting. Dual view is unavailable in the player layout (as below 840 dp); the Block Samples shows inside the Info sheet's Block tab.

Short windows (#1692, Reviewer D, comment 8094374296; the short-window rules apply to the panel layout only): in the two-pane and vertical classes the 120 dp (two-pane) and 96 dp (vertical) timeline strips are nominal heights. (1) The minimum is the frame's: the strip gives way until the Picture *frame* has 96 dp; the Picture group's tab bar, the Picture header and its status strip come on top of that; the strip never goes below 48 dp (one touch row), so the Timeline stays visible in every class of the panel layout (FR-AND-008); in the vertical class the tabbed area keeps at least 60 dp. Because the minimum includes the chrome, the strip keeps its nominal height only from about 430 dp (two-pane) or about 480 dp (vertical) of workspace height, and in the vertical class a window between about 480 and 600 dp tall gives the Picture slightly more than half; no tablet or Fold inner display is affected. (2) A **short window** is the two-pane or vertical class with the shell (between the toolbar and the status bar) under 480 dp tall, e.g. a phone in landscape (about 914 × 411 dp, #1616). Only on a short window: the drawer and Menu buttons stand in a 56 dp rail at the left of the workspace instead of a 48 dp bar above it, both keeping 48 dp or larger targets; a Picture alone in its group shows no tab header (that header only carries the title and the tab menu; the Picture cannot be closed, Detach is desktop-only, and the Help menu and the drawer reach everything else; a Picture sharing its group with another panel keeps its tabs); the Picture header keeps one row, the compare controls scrolling sideways beside the plane selector rather than stacking.

Dual view and the Block Samples by width class: at ≥ 1200 dp both behave as on desktop; at 840–1199 dp Dual view is forced to the Vertical arrangement inside the Picture region and the Block Samples becomes a tab of the Right tabbed area; below 840 dp Dual view is unavailable (the View ▸ Dual view action is disabled with the tooltip "needs a wider window", and an active Dual view falls back to single surface A, keeping `SelectionB` for Selection Info) and the Block Samples opens as a full-height tab of the tabbed area.

Layout switches on `widthDp` change without losing state (§11.5.7). Dock drag-and-drop is disabled below 1200 dp (tabs reorderable by long-press instead). Floating panels never exist on Android.

### 11.5.3 Free-form windows, keyboard, mouse, hover

- Resizable windows (ChromeOS, Android 15 QPR1+/16 desktop windowing): handled by the breakpoint table; `onConfigurationChanged` → QML re-layout ≤ 1 frame; no `Activity` recreation.
- Keyboard: the full desktop map (§11.4.3) applies; `Ctrl` is used as on Linux. Hardware keyboard presence (`Configuration.keyboard == KEYBOARD_QWERTY`) hides on-screen helper buttons (zoom ±, Analyse) that exist for pure-touch devices.
- Mouse: hover (`Platform.hasHover` from `InputDevice` sources containing `SOURCE_MOUSE`) enables tooltips and hover outlines; right-click = context menu; wheel = zoom/scroll as desktop; `Ctrl+wheel` zoom is the same.
- Touch: table of §11.4.4; two-finger tap = right-click; long-press over a block = right-click ("Details"), long-press over empty area = pin/unpin the pixel probe; while the Picture panel has no block hit-testing, long-press always pins (#929), except in the Android player layout, where a long-press on a block of the analysed frame opens the Info sheet's Block tab (§11.5.8 item 4; accepted `spec-question` #1981); elsewhere it pins.
- Stylus: treated as mouse with hover (S Pen / USI).

### 11.5.4 Touch targets and density

All interactive controls ≥ 48×48 dp hit area (Material guideline); visual size may be smaller (≥ 32 dp) with the hit area expanded (`TapHandler.margin`). Splitter handles 12 dp hit, 2 dp visible. Table rows ≥ 40 dp on touch, 24 dp with a mouse (`Platform.hasHover`). Text ≥ 12 sp. Qt 6 high-DPI scaling is always on; the app sets `QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough)` before the `QGuiApplication` is created so Android density and desktop fractional scales pass through unrounded.

### 11.5.5 HDR `SurfaceView` sibling positioning rules

1. The QML `PicturePanel` emits `pictureRectChanged(x, y, w, h)` in window pixels (`mapToItem(null)` × `Screen.devicePixelRatio`) on every geometry/visibility change; on Android the `AndroidShell.qml` root forwards it to Kotlin as one `pictureSurfaceChanged(string)` signal carrying `"x,y,w,h,visible"`, since a `QtQuickView` listener takes a single argument (chapter 10 WI-A.400, #849); the shell sets `hdrSurface.layoutParams` margins/size accordingly on the UI thread (`post`ed, coalesced per frame).
2. The `SurfaceView` sits **below** `QtQuickView`'s surface at the default z-order (no `setZOrderMediaOverlay` call, which is deprecated in API 36; chapter 4 FR-AND-002, chapter 13 §13.4.4 item 1, #436, #849); the Qt picture area is a transparent hole, and Qt UI drawn over the picture rectangle (popups) covers the sibling. **Overlays are still drawn by `libovt-render`** (Chapter 10 R-ARCH-1). Qt Items that are not children of `Overlay.overlay` (no `Popup`, `Menu`, `Dialog`, `Drawer` or `ToolTip`) may draw over the picture rect in NATIVE mode: the player's scrims, controls, sheets and cards (§11.5.8) are SDR Qt pixels in the Qt window, which the hardware composer blends over the PQ sibling, so the sibling keeps its dataspace and NATIVE stays on (device record of WI-A.464; the proof on the Pixel Fold, 2026-12-28, showed `BT2020_PQ`, both layers `DEVICE`). Nothing can blur the picture behind them, because Qt never has the NATIVE pixels; sheets use a solid translucent fill. Picture overlays (blocks, vectors, heatmaps, labels) stay in `libovt-render` (R-ARCH-1, FR-HDR-101); in the panel layout the legend/probe read-outs live outside the picture rect.
3. **Popup rule.** When any QML `Popup`/`Menu`/`Dialog` opens (tracked by a global `Overlay.overlay` child-count watcher) or the Picture panel is not fully visible (tab not current, drawer open (the panel layout's left drawer; the player's sheets are plain Items, not drawers, §11.5.8), rectangle empty; window focus is ignored, #702, #849), the shell calls `nativeSetVisible(false)` → `hdrSurface.visibility = GONE` and the Picture shows the EMBEDDED SDR texture (Chapter 10 R-ARCH-3). On close, the sibling is shown again. The brightness change during a popup is accepted behaviour and documented in Help. In the player layout the remaining switches are modal dialogs, the mouse's secondary-button Details menu and the system file picker; Help lists them. On Android a QtQuick.Controls `ToolTip` (a `Popup` parented to `Overlay.overlay`) counts as a popup only when its rect overlaps the picture rect (WI-A.400's overlap rule, kept for tooltips only), so a toolbar hover tip never changes the picture's brightness; every other `Popup`/`Menu`/`Dialog` hides the sibling whether or not it overlaps (accepted `spec-question` #1764, WI-A.454 part a QML test).
4. Scroll/resize: during a `SplitView` drag the sibling follows per frame; the `SurfaceView` resize causes `surfaceChanged` → `VideoSurface::resize` (no re-init).
5. Multi-window / picture-in-picture: PiP is not supported (`supportsPictureInPicture=false`); in split-screen the rules above apply unchanged.
6. On `onPause` the sibling is hidden and `VideoSurface` keeps its state. On `surfaceDestroyed` (Android UI thread, while the one `VideoSurface` renders on Qt's render thread) the host publishes EMBEDDED and waits, at most 250 ms and only for a frame in flight, until the renderer has retargeted away; the renderer holds its own `ANativeWindow` reference until then. With no frame in flight the call returns at once and the next frame sees EMBEDDED, retargets and destroys the EGLSurface. A timeout is memory-safe (the renderer's reference keeps the window object alive; a failed swap sends the host to EMBEDDED by RND-0002) and logs one line; the UI thread never calls `retarget()` itself and never waits unbounded (#1652, #1720; accepted `spec-question` #1762). On `surfaceCreated` → `retarget()` back.

### 11.5.6 File access (Storage Access Framework)

Open via `ACTION_OPEN_DOCUMENT` (`Intent.CATEGORY_OPENABLE`, MIME `*/*` with `EXTRA_MIME_TYPES` {`video/*`, `application/octet-stream`}); `takePersistableUriPermission(uri, FLAG_GRANT_READ_URI_PERMISSION)` so project files can reopen the URI; `ParcelFileDescriptor pfd = contentResolver.openFileDescriptor(uri, "r")` → `ovt_file_open_fd(pfd.detachFd(), size, &file)` (§0.6.1; core uses `pread`). Directory access for sidecar reference files via `ACTION_OPEN_DOCUMENT_TREE` (optional). Files on removable/cloud providers that do not support random access (`pfd` is a pipe) → diagnostic `GUI-AND-0001` ("provider does not support seeking; copy the file locally", §11.7 registry) with a "Copy to app storage" action (streams to `getExternalFilesDir`). Cache directory = `context.cacheDir/ovt` (size limit 2 GiB default on Android, chapter 14 §14.9.3 / D5). Recent files list stores URIs + display names (`OpenableColumns.DISPLAY_NAME`). Export uses `ACTION_CREATE_DOCUMENT`.

### 11.5.7 State preservation

Core handles (`ovt_File`, `ovt_Container`, `ovt_Stream`, caches) are owned by a process-lifetime `OvtSession` singleton (not by the Activity); `MainActivity` re-binds on recreation. `onSaveInstanceState` stores: project path/URI, `SelectionState`, `ViewState`, layout preset, panel state and the player state (controls shown, open sheet and its tab; the cards and pins live in settings, §11.5.8) (`QVariantMap` → JSON ≤ 100 KB). Rotation/resize never restarts the Activity (manifest), but when the system does recreate it (process death), the saved state restores the same frame and selection within 2 s of relaunch. Jobs continue across configuration changes; cancelled on `onDestroy` with `isFinishing`.

### 11.5.8 Player layout (Android, below 1200 dp)

Owner decision 2026-12-30 (FR-AND-008; delivered by WI-A.460, WI-A.460b, WI-A.461, WI-A.462, WI-A.463 and WI-A.464, milestone MA.4).

1. **Surfaces.** The Picture panel fills the window (no tab bar, no Picture header, no status strip); the system bars hide while the controls are hidden (`WindowInsetsControllerCompat.hide(WindowInsetsCompat.Type.systemBars())`, `BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE`) and show with them. The window keeps its size, so `Platform.widthDp` does not change; only the insets do, handled under the FR-AND-007 `configChanges` without recreation.
2. **States.** *Playing, nothing shown* (the picture and the pinned cards); *controls shown*; *Info sheet*; *Layers sheet*; *More sheet*. A tap on the picture toggles the controls (a tap that the Picture's §11.4.4 rows use, e.g. a block selection while a sheet is open, does not). While playing, the controls hide 3 s after the last touch; while paused or while a sheet is open they stay. With no file open the Welcome page shows under the top bar.
3. **Placement.** The top bar (file name and codec line; Open, Layers, Info, More) and the bottom controls (timeline strip, transport: frame counter, previous key frame, previous frame, play/pause, next frame, next key frame, overlay-mode chip) sit in the letterbox bands when the band above the fitted picture is ≥ 64 dp and the band below ≥ 104 dp; otherwise they sit over the picture on dark gradient scrims. The timeline strip is the Timeline chart of §11.3.1 (bits, decode order, frame-type colours of §11.4.5) at 36–40 dp; a tap or drag on it seeks.
4. **Sheets** are plain Items of the player root (§11.5.5 items 2–3), filled `#181D24` at 90 % (dark) or the panel colour at 94 % (light), corner radius 16 dp. At a window width ≥ 600 dp they open at the right (Info 312 dp, Layers 344 dp wide) between the top bar and the bottom controls; narrower, from the bottom (Info peeks at 274 dp and drags to full height; Layers 394 dp). They contain no `ComboBox`, `Menu` or `ToolTip` over the picture; choices are chips and segmented buttons.
   - **Info** (WI-A.461): tabs Frame, Block, Syntax, Stream. A ≥ 500 ms long-press on the picture (FR-AND-011) opens it on the Block tab for the pressed block; with a mouse the secondary-button Details menu stays a popup (FR-AND-009, an SDR switch, §11.5.5 item 3).
   - **Layers** (WI-A.462): "Drawn on the picture" chips (Off = F11 Plain picture, and the other overlay modes of §11.3.3, the same `OverlayModes` state as F1–F12; accepted `spec-question` #1992; the chip labels are Off, Partitions (F1), Prediction (F2), Motion (F3), Residual (F4), QP (F5), Bits (F6), References (F7), Loop filter (F8), In-loop (F9), Metrics (F10) and HDR colour (F12), the §11.4.2 names staying the modes' full names, shown under the chips as `OverlayModes.modeName` or "Nothing drawn" for Off; accepted `spec-question` #2028) and "Over the video" rows for the cards Frame card, Bitrate graph, Issues badge and Pixel probe, each with a switch and a pin (a pinned card stays while the controls are hidden).
   - **More** (WI-A.463): every action of the Android menu bar's menus as rows, plus Jobs and "Panel layout".
5. **Back** (§11.5.1): a popup first, then the topmost sheet, then the panel layout's drawer, then the task goes to the background. `backConsumable` is true while a sheet is open. Hiding the controls is not a Back step.
6. **Targets.** Every control, chip, segmented button and sheet row keeps the §11.5.4 48 dp hit area.
7. **Keyboard and mouse.** The desktop key map applies unchanged (§11.5.3); any key or mouse move shows the controls.
8. **Theme.** The player chrome follows the app theme: dark scrims and sheets in both themes over the picture (white text at ≥ 4.5:1 on the scrim's darkest third), the theme's colours elsewhere.

---

## 11.6 Accessibility and i18n

1. Every interactive QML item sets `Accessible.role`, `Accessible.name` (`qsTr`), and `Accessible.description` where the purpose is not obvious; tables expose rows/columns via `TableView`'s accessibility; the Picture exposes the current selection summary as its `Accessible.name` (so screen readers read "CU 14 32×32 Inter L0").
2. Keyboard focus order follows the visual order per area (Left → Center → Right → Bottom); focus is visible (2 dp outline `#1E88E5`); `Tab` never gets trapped (the Picture's `Tab` cycle is active only when a block is selected; otherwise `Tab` moves focus — documented in the keyboard map).
3. Contrast ≥ 4.5:1 for text and ≥ 3:1 for UI glyphs (§0.7.7, NFR-023); verified by `app/tests/a11y/test_contrast.cpp` over the theme palettes.
4. No information by colour alone: skip uses hatching, L0/L1 arrows differ by shaft pattern (L1 shafts are dashed 4/2 px, chapter 10 §10.5.4; heads are identical), severities have icons, frame types have letters in tooltips and on bars when ≥ 12 px wide.
5. Colour-blind-safe sets: viridis/cividis heatmaps; Okabe-Ito overlay palette (`K`).
6. Font scaling: all sizes in `sp`/points via `OvtStyle.fontScale` (0.8–1.6), honours system font size on Android and macOS accessibility zoom.
7. Reduced motion: when the OS asks (`QAccessible`/Android `ANIMATOR_DURATION_SCALE == 0`), transitions are instant; Flicker compare still works (explicit user action).
8. i18n: all strings `qsTr` with disambiguation contexts; `.ts` catalogues under `app/i18n/`; plurals via `%n`; numbers/dates through `QLocale` **except** code values, offsets, hex and spec identifiers (always C locale, no grouping unless the user enables "group digits" in Preferences); layouts use anchors/`Layout` (no fixed widths for text); RTL mirroring is not required in v1 but `LayoutMirroring` MUST not be broken by hard-coded `x` offsets. Spec names (`SyntaxNode.name`) are never translated.

---

## 11.7 Error and progress UX

- **Jobs model.** Every core call longer than 50 ms runs as a job (`ovt_Job`) with name, progress (0–1 or indeterminate), cancel. The toolbar indicator shows the count; the status bar shows the foreground job's progress; the Jobs popover lists all. Jobs that block a panel show the panel's "loading…" badge and a cancel link in the panel's empty area.
- **Cancellation.** `Esc` in a panel cancels its own pending job; `Ctrl+.` cancels all; closing a file cancels its jobs and waits ≤ 2 s (then detaches; the job finishes in the background and drops its result).
- **"Analysis pending" affordance.** Any panel that needs `FrameAnalysis` shows, when it is missing: a hatched band (colour language) with "Block data for frame #N is not analysed — [Analyse (A)] [Analyse GOP]" and, while running, a progress ring with ETA computed from the plugin's measured frames/s. The Picture keeps showing the playback-path image underneath.
- **Partial data.** Panels show what exists and mark gaps: yellow badge "partial" with a tooltip listing missing sources (e.g. "plugin does not export: intra_mode_c, cbf"); table cells read `n/a`; charts omit classes; metric plots leave gaps. Partial is never an error.
- **Errors.** Red badge + one-line message with the stable code (`SYN-H265-0007`, `RND-0002`, `GUI-AND-0001`) and a "Details" link to Diagnostics; panels keep their last good content. Fatal stream errors (cannot index) put the file chip in error state; the project stays open. Decoder plugin crash protection (ADR-013 phase 1 is in-process): a plugin returning `OVT_E_PLUGIN` disables block analysis for that stream with the message "Analysis plugin failed (code); playback continues".
- **Progress wording.** `"Indexing… 42 % · 1,203 / 2,870 frames · 00:12 left"`, `"Analysing GOP 37 (frames 1180–1239)… 18 / 60"`, `"VMAF 0.6.1 · 318 / 1500 frames · 47 fps"`.
- **Confirmations** only for destructive actions (clear cache, discard unsaved project, delete bookmark with comments); never for navigation.

**GUI diagnostic registry (`GUI-*`, D2).** Codes raised by `ovt-studio` itself (everything else comes from the core and keeps its family). Messages are `qsTr` templates.

| Code | Severity | Message template | When raised | Spec ref |
|---|---|---|---|---|
| `GUI-AND-0001` | Error | provider does not support seeking; copy the file locally | SAF `ParcelFileDescriptor` is a pipe/socket (`fstat` not regular) | §11.5.6 |
| `GUI-PROJ-0001` | Warning | file changed since project was saved (`{path}`) | `.ovtproj` `source_hash` ≠ `StreamIndex.source_hash` | §11.2.6 |
| `GUI-PROJ-0002` | Error | project file invalid: `{json_pointer}` `{reason}` | `.ovtproj` fails schema validation | §11.2.6 |
| `GUI-PROJ-0003` | Error | file not found: `{path}` | project file entry missing on load | §11.2.6 |
| `GUI-ANA-0001` | Error | analysis of frame `{frame}` failed (`{status}`) | a frame's analysis job ended with a status other than `OVT_OK`, `OVT_E_CANCELLED` or `OVT_E_PLUGIN` (§11.3.2 "analysis failed" state, #1876); one row per failed frame for the first 10 per source and status, then one summary row `Analysis of {n} more frames failed ({status})` whose count updates in place; source `<id>/analysis`; a frame failing with `OVT_E_PLUGIN` switches the picture to the no-analysis-plugin state and leaves exactly one row, the record of the frame that caused it; no further rows, since the stream's analysis is off | §11.3.2 |
| `GUI-KEY-0001` | Warning | shortcut `{key}` is bound to `{action_a}` and `{action_b}` | `keymap.json` conflict | §11.4.3 |
| `GUI-SET-0001` | Warning | settings file unreadable, defaults used (`{reason}`) | `settings.json` parse/schema failure | §11.2.5 |
| `GUI-RAW-0001` | Error | raw format does not match the file size (`{expected}` ≠ `{actual}`; `actual` = file size, `expected` = `max(1, floor(actual / frame_bytes)) × frame_bytes`; raised whenever `actual` is not a multiple of the frame size) | raw YUV dialog | §11.2.6 |
| `GUI-JOB-0001` | Warning | job `{name}` did not stop within 2 s; detached | close-file cancellation timeout | §11.7 |

---

## 11.8 First-run and empty states

- **Welcome page** (shown in the Center area when no file is open): big "Open file… (Ctrl+O)" and "Open project…", drag-and-drop zone ("Drop a video, elementary stream or .ovtproj"), Recent files (name, path/URI, codec, last opened) with pin/remove, "Sample streams" (at most 5 entries tagged `fast` with a URL from the corpus manifest, smallest first; the manifest is read from `OVT_CORPORA_MANIFEST`, else `<application dir>/../share/ovt/corpora/manifest.json`, and the list is empty when absent; a consent dialog showing size, SPDX id and licence text and the URL is shown every time and emits `sampleConsented(id)`; the download itself is a later WI; the Open buttons trigger `file.open` / `file.openProject` and are disabled until the file-open WI enables them), and a three-line "How it works" (Timeline → Picture → Syntax/Hex) with the keyboard map link.
- **First run**: a one-time, dismissible banner "ovt-studio sends no data anywhere: no telemetry, no crash reporter." On Android an additional banner explains SAF file access and the cache location. The first-run banners take at most a quarter of the shell height and anything that does not fit scrolls inside that area; the first banner shown always fits whole, including its Dismiss button, even when that means going past the quarter (#1692, Reviewer D, comment 8094374296).
- **Panel empty states** (one sentence each, `qsTr`): Timeline "Open a file to see its frames."; Picture (file open, nothing decoded yet) "Decoding first frame…"; Syntax "Select a unit in the Unit list or a frame."; Hex "Select bytes, a unit, a box or a syntax field."; Container: "Open a file to see its boxes." with no file open, "Reading the box tree…" while the tree loads, the `last_error` text when the tree failed to load (a failure is never shown as "no container"), and "This file has no container (elementary stream)." only when the container has no boxes (#1258); Selection Info "Click a block in the Picture (analysis required: press A)."; Block Samples "Select a block."; Ref graph "Index in progress…"; Statistics "No analysed frames in scope — press A."; Metrics "Open a reference (Ctrl+Shift+O) or run a no-reference metric."; HDR "SDR content — measurements use 203 cd/m² reference white."; Display Capabilities (never empty); Diagnostics "No diagnostics."; Bookmarks "Press B to bookmark the current frame."
- **Second file opened while one is open**: dialog "Open as: [Replace] [Reference (B), current becomes distorted] [Distorted (A), current becomes reference] [New window]". Replace keeps one file with role `single`.

---

## 11.9 GUI test plan

Normative test mechanics live in chapter 14: §14.10.1 (QML model tests), **§14.10.2 (screenshot harness — the only screenshot definition)**, §14.10.3 (test IPC and pytest interaction scripts), §14.10.4 (Android instrumentation), §14.9.3 (performance budgets). This table only lists what the GUI chapter requires those mechanisms to cover.

| Layer | Tool | Location | What |
|---|---|---|---|
| Models | Catch2 (C++) | `app/tests/models/` | `SelectionModel` derivation rules and echo suppression (every row of the §11.4.1 table); `HexModel` paging and RBSP→raw mapping (EPB cases: 0, 1, many, EPB inside the field); `SyntaxTreeModel` over fixture FlatBuffers (row counts, filter results); `TimelineChart` LOD aggregation; `StatsAggregator` normalisations; `.ovtproj` round trip + schema validation (`nlohmann::json-schema-validator`); keymap conflicts |
| QML units | Qt Quick Test (`qmltestrunner`) | `app/tests/qml/tst_*.qml` | panels instantiate with mock models; toggles map to `OverlayConfig` bits; dock model moves/serialises; breakpoints switch layouts at 600/840/1200 dp (`Platform.widthDp` mocked) |
| Interaction scripts | the in-app test IPC of chapter 14 §14.10.3 (`ovt-studio --test-ipc <socket>`, JSON lines: `open`, `click <objectName> [row]`, `key`, `get`, `screenshot`, `wait-idle`) driven by pytest | `app/tests/scripts/test_*.py` | in addition to the five required scripts of §14.10.3: `test_open_seek_select.py`, `test_syntax_to_hex.py` (click field → hex highlight offsets match the FFmpeg `trace_headers` golden), `test_container_to_hex.py`, `test_keyboard_only.py` (opens a file, seeks, selects a block, exports CSV with the keyboard alone), `test_compare_modes.py`, `test_dual_view.py` (FR-GUI-021 acceptance: pan A by (100, 50) → B pans identically; unlock pan → it does not), `test_metrics_job.py`, `test_desktop_idioms.py` (also run on ChromeOS), `test_android_breakpoints.py` |
| Screenshots | chapter 14 §14.10.2 harness (`ovt_studio_screenshots`, offscreen, 96 DPI, 1600×1000, bundled `Inter-Variable.ttf`, both themes, SSIM/tile tolerance as defined there) | `app/tests/screenshots/` per §14.10.2 | the §14.10.2 scene list plus: every panel in each state (empty/loading/partial/error) and each layout preset. Chrome scenes run with the stub renderer (`OVT_RENDER_STUB=1`, deterministic checker + text) so chrome is tested independently of the GPU renderer; renderer output has its own goldens (chapter 10 §10.9.1) |
| Performance | `tests/perf/gui/bench_gui_open_first_frame.cpp`, `bench_gui_scrub.cpp`, `bench_gui_cold_start.cpp` (chapter 14 §14.9.3 harness, D14) | self-hosted runners | open-to-first-frame ≤ 500 ms (M1, NFR-002); cold start ≤ 1.5 s M1 / ≤ 3 s Pixel Tablet (NFR-008); scrub 300 frames with F3 overlays: UI frame time p95 ≤ 16 ms on desktop and ≤ 33 ms on the Pixel Tablet (D5), no job on the GUI thread > 50 ms (`QElapsedTimer` instrumentation under `OVT_GUI_TRACE=1`, a runtime environment variable, not a CMake option) |
| Android | UI Automator / Espresso (chapter 14 §14.10.4) | `android/app/src/androidTest/` | SAF open via a test `DocumentsProvider`; rotation/resize keeps `Selection.frame`; `SurfaceView` bounds equal the picture rect; popup hides the sibling; breakpoints on emulator profiles (Pixel Tablet, Chromebook x86_64 1920×1080 free-form 1200×800 window) |
| Accessibility | `app/tests/a11y/test_a11y.cpp`, `app/tests/a11y/test_contrast.cpp` | | every focusable item has `Accessible.name`; contrast check over both themes; keyboard-only script passes |

CI (the `gui` job of `.github/workflows/ci.yml`, chapter 13 §13.7.1; chapter 13 owns the workflow files): models + QML units + interaction scripts + screenshots run on Linux (offscreen) per PR; macOS runs scripts natively; Android instrumentation on the emulator nightly; perf and real-device HDR on self-hosted runners nightly (chapter 14 §14.9.2: `android-hdr` device for HDR, Pixel Tablet is SDR).

---

## 11.10 Work items

All GUI WIs produce files under `app/` (or `android/`) and add tests to `app/tests/` as described in §11.9 (`app/tests/{models,qml,scripts,screenshots,a11y}/`; performance benchmarks under `tests/perf/gui/`). Every WI carries the §0.1 template lines (D15); "Interface" names the §/types it implements. "Fixture" = FlatBuffers/corpus fixtures from Chapters 6–8 test suites.

### Phase 1 — shell, docking, timeline, picture, syntax, hex, container, stream info, HDR panel skeleton

### WI-1.450 — Application skeleton, RHI selection, `Platform` singleton, settings
**Goal:** `ovt-studio` starts to an empty window with menus, toolbar and status bar on macOS and Linux.
**Overlap:** extends the `ovt_studio` target of WI-0.019 in place; do not recreate `app/CMakeLists.txt`. See chapter 16 §16.3.
**Depends on:** WI-0.001 (CMake presets), WI-0.018 (Qt 6.8.3 install), WI-0.019 (`ovt_studio` skeleton target, extended by this WI).
**Produces:** `app/CMakeLists.txt`, `app/src/main.cpp`, `app/qml/Main.qml`, `app/qml/controls/OvtStyle.qml`, `app/src/platform/platform.{h,cpp}`, `app/src/settings.{h,cpp}`, `docs/spec/schemas/settings.schema.json`, `app/tests/qml/tst_main.qml`, `app/tests/models/test_settings.cpp`.
**Interface:** §11.2.1, §11.2.3–11.2.5; `Platform` properties (`Platform::configDir()` resolves the §11.2.5 directories); `Settings` (JSON document in `Platform::configDir()`, `OVT_CONFIG_DIR` override).
**Steps:** 1. CMake target with `qt_add_qml_module`. 2. Backend selection per platform + `OVT_RHI`; `setHighDpiScaleFactorRoundingPolicy(PassThrough)` before the application object. 3. Menus/toolbar/status bar with disabled actions wired to a central `Actions` object. 4. Settings JSON (atomic write, schema validation, `GUI-SET-0001`). 5. Theme light/dark tokens.
**Acceptance tests:** 1. Given a built `ovt-studio`, When run with `--version`, Then it prints versions and exits 0. 2. Given `QT_QPA_PLATFORM=offscreen`, When `tst_main` runs, Then the window has all 8 menus and the status bar. 3. Given `OVT_CONFIG_DIR` pointing at an empty directory, When the theme is changed and the app restarted, Then `settings.json` validates against the schema and the theme is restored; given a corrupt file, When the app starts, Then defaults load and `GUI-SET-0001` is raised.
**Size:** M.
**Notes / pitfalls:** `QSettings` is not used anywhere in `app/` (D8); `Qt::AA_EnableHighDpiScaling` is a no-op in Qt 6 and must not appear.

### WI-1.451 — Dock manager (`SplitView`-based) with presets and serialisation
**Goal:** The dock model of §11.2.2 with drag/drop, tabs, presets, JSON persistence.
**Depends on:** WI-1.450.
**Produces:** `app/src/dock/dock_model.{h,cpp}`, `app/qml/dock/{DockArea,DockGroup,DockTabBar,DockDropIndicator}.qml`, `app/tests/models/test_dock_model.cpp`, `app/tests/qml/tst_dock.qml`.
**Interface:** `DockArea`, `DockGroup`, `Layout`; preset table.
**Steps:** 1. Model + JSON. 2. Areas with `SplitView`. 3. Tab drag (QML `DragHandler`) with drop indicators. 4. Presets. 5. Shortcuts `Ctrl+Shift+…`. 6. Floating windows (desktop) behind `Platform.isAndroid == false`.
**Acceptance tests:** 1. Given preset Analyze, When serialised and restored, Then the JSON is identical and the groups are equal. 2. Given preset Analyze, When a tab is dragged to the right edge, Then a new Right group exists with that panel.
**Size:** L.
**Notes / pitfalls:** floating windows must be compiled out, not just hidden, on Android (`Platform.isAndroid`); serialise `sizeFraction` with 4 decimals so round trips are byte-identical.

### WI-1.452 — `SelectionModel` and the derivation rules
**Goal:** §11.4.1 singleton with all derived fields and echo suppression.
**Depends on:** WI-1.450, WI-0.083 (generated FlatBuffers headers).
**Produces:** `app/src/models/selection_model.{h,cpp}`, `app/tests/models/test_selection_model.cpp`.
**Interface:** `SelectionState`, setters, `changed(mask)`; a small `SelectionIndex` interface (`unit`, `resolve_frame`, `first_vcl_unit`, `sample`, `unit_at_byte`) through which the model reads the index with app-side mirrors of `FrameId`/`ByteSpan`/`BitSpan` (the app links the generated FlatBuffers headers only from WI-1.455, which supplies the adapter over `fb::StreamIndex`; the adapter returns the sample span from the container sample table when present, else the union of the sample's units including prefixes); `setChainLength(fn(block_id) → n)` supplied by the Picture panel from the `FrameAnalysis` ("next" on the same leaf gives `(level + 1) % n`, on a new leaf 0; without a provider `n = 1`).
**Steps:** 1. Struct + Q_PROPERTYs. 2. Derivations (frame→unit/sample; unit→frame/bytes; field→bytes via EPB map; sample→bytes/frame) over `SelectionIndex`. 3. Clear rules + probe lock. 4. Tests for every table row.
**Acceptance tests:** 1. Given the `syn_h264_epb_dense.264` fixture (chapter 14 §14.3.3, EPBs inside SPS/PPS/slice-header fields) and its golden `tests/golden/epb/syn_h264_epb_dense.json` (field name → file byte offset and bit, produced by the FFmpeg `trace_headers` normaliser of chapter 14 §14.4.1), When `setField` is called for every golden field, Then `byte_range` equals the golden offset (until that golden exists — `trace_headers.py --epb-offsets` is produced by the WI that needs it, WI-1.458 — this WI ships the equivalent test against an independent emulation-prevention encoder over zero-run RBSPs). 2. Given a selected block, MV and probe with the lock off, When `setFrame` is called, Then `block_id`, `mv_index`, `probe` reset. 3. Given an analysed HEVC frame, When `setBlock(block_id, level=0)` is called and then two `setBlock` calls at the same leaf with `level = -1` (next), Then `level` reads 0, 1, 2 and wraps to 0 after the chain length.
**Size:** M.
**Notes / pitfalls:** derivations must never call the core synchronously beyond `StreamIndex` lookups; echo suppression keys on `origin`, not on value equality.

### WI-1.453 — Jobs model, progress UX and diagnostics model
**Goal:** `JobsModel`, `DiagnosticsModel`, status-bar progress, Jobs popover, Diagnostics/Log panel.
**Depends on:** WI-1.450, WI-1.512 (`ovt_Job` API).
**Produces:** `app/src/models/{jobs_model,diagnostics_model,log_sink}.{h,cpp}`, `app/qml/panels/DiagnosticsPanel.qml`, `app/qml/JobsPopover.qml`.
**Interface:** §11.7, §11.3.16; `DiagnosticsModel::NavigationSink`, a small abstract interface (`setUnit(unit_index, BitSpan)`, `setBox(path)`, `setFrameBlock(...)`, `setFrameProbe(FrameId, QPoint)`) that `SelectionModel` (WI-1.452, or a one-line follow-up in whichever lands second) implements; the location of a diagnostic is an app-side `DiagnosticLocation` filled by the producer of the entry (the `Diagnostic` table has `span` only).
**Steps:** 1. Job wrapper (name, progress, cancel) over the exported C `ovt_Job` API with the model's own `QThreadPool` (`ovt::jobs::Pool` is not reachable from the app). 2. Status bar + popover. 3. Diagnostics merge + jump-to via Selection. 4. Log ring buffer.
**Acceptance tests:** 1. Given a running job, When it reports progress, Then the status bar shows `%` within 100 ms. 2. Given a `Diagnostic` with a `BitSpan`, When double-clicked, Then the `NavigationSink` receives `setUnit(unit_index, bit_range)` (asserted on a fake sink; on `Selection.unit_index`/`bit_range` once `SelectionModel` implements the sink). 3. Given a `VQ-DIFF-0001` diagnostic, When double-clicked, Then the sink receives `setFrameProbe` with its fields (then `Selection.frame` and `Selection.probe`).
**Size:** M.
**Notes / pitfalls:** `GUI-*` codes come from the registry in §11.7; core codes are shown verbatim and never re-numbered. The spec-reference click of §11.3.16 is WI-1.467's (#886); this WI shows `spec_ref` as text.

### WI-1.453b — File diagnostics in the Diagnostics panel (follow-up to WI-1.453, §16.2.6, #1274)
**Goal:** The diagnostics of an opened file reach `DiagnosticsModel` (#1274, Reviewer C): 1. when a file's `StreamIndex` is ready, `StreamSessions` publishes source `<owner>/index`: `StreamIndex.diagnostics` (location none, or file offset when a span is present) and every `Unit.diagnostics` (location `UnitBits`: `unit.index`, the span's `bit_offset` and `bit_length`); 2. when the container opens, the open job reads `ovt_container_tree` and publishes source `<owner>/container`: every `BoxNode.diagnostics` (location `Box`, app box-path form) and `ContainerTree.diagnostics` (location `FileOffset` = `span.bit_offset / 8`, none when the span is empty); `CNT-0007` ("moof not expanded", Info) and any future not-yet-expanded Info marker are not published, being lazy-load markers and not findings about the file; 3. a file that fails to open shows one `GUI-PROJ-0003` Error row (`Project::setFileError` → `Project::raise`) whose message carries the core's `CODE: message` from `ovt_last_error_json` verbatim (§11.7: core codes are shown as they are, never re-numbered), and no second row under the core's own code; the `CNT-*` rows the container produced before the failing step are still published; `GUI-PROJ-0001/0002/0003` raised by `Project::raise` appear as rows with their GUI codes (#1660); 4. closing a file removes its two sources, rows of other files stay; 5. `Project::raise` keeps its stderr line. Found by the planning check of main at 80caf19: the model passed its tests while the app never fed it.
**Depends on:** WI-1.453, WI-1.121.
**Produces:** `app/src/models/file_diagnostics.{h,cpp}` (the two publishers), the `Project::raise` rows, tests in `app/tests/models/test_file_diagnostics.cpp` (publishers), `app/tests/models/test_stream_session.cpp` (app-shell cases) and `app/tests/qml/tst_diagnostics_panel.qml` (the open panel) (#1339).
**Interface:** §11.3.16 Data source and location column; `DiagnosticsModel::setSource`/`NavigationSink`; §8.1 `ContainerTree::find` box-path form.
**Steps:** 1. Container publisher inside the open job (copy the diagnostics out; hold no `ovt_container_tree` buffer past the job). 2. Index publisher at Ready on the GUI thread (O(units) pointer checks; stop at the model's 10 000-row cap). 3. Failed-open and `Project::raise` rows. 4. Source removal on close or replace (both sources removed before a new session publishes). 5. Tests.
**Acceptance tests** (#1274): 1. Given a `StreamIndex` with one stream-level and one unit-level `Diagnostic` (the unit's with a `BitSpan`), When the session reaches Ready, Then `DiagnosticsModel` holds two rows with the codes, severities, messages and `spec_ref` of the tables, and the unit row has location `unit #N bit B`; double-clicking it sends `showUnitBits(N, B, L)` to the sink (fake sink). 2. Given a `ContainerTree` with a `BoxNode` diagnostic under `moov/trak[1]/stsz` and a tree-level diagnostic with a byte span, When the file opens, Then the rows show `box moov/trak[1]/stsz` and `file offset 0x…`; double-click sends `showBox` and `showFileOffset`. 3. Given a real MP4 written by the test with bytes cut off inside `mdat` and a stray 4-byte tail, When it is opened through the app shell (`Project::addFile`, real core, no fake API), Then `DiagnosticsModel.warningCount + errorCount > 0` and a row carries the `CNT-*` code the core reports for the file (the same code `ovt probe` prints for it); a QML test shows that row in the open Diagnostics panel. 4. Given a file the core refuses (a text file renamed `.mp4`), When it is opened, Then the panel shows one `GUI-PROJ-0003` Error row whose message carries the core's code and message, no row under the core's own code, and the count badge shows 1 error (the badge text of §11.3.16; #1660). 5. Given two files open, When one is closed, Then only its rows leave. 6. Given a saved project whose file is missing, When it is opened, Then a `GUI-PROJ-0003` row is in the panel.
**Size:** S.
**Notes / pitfalls:** core codes are shown verbatim (§11.7); no re-numbering. The per-field diagnostics inside `SyntaxNode` header trees load lazily and stay with the Syntax panel.

### WI-1.454 — File open flow, project model and `.ovtproj`
**Goal:** Open/Recent/roles/second-file dialog, project save/load with schema validation and autosave.
**Depends on:** WI-1.452, WI-1.217 (`ovt_container_open` / `TrackInfo`), WI-1.121 (`ovt_stream_build_index`).
**Produces:** `app/src/project.{h,cpp}`, `docs/spec/schemas/ovtproj.schema.json`, `app/qml/dialogs/{OpenAsDialog,RawFormatDialog}.qml`, `app/tests/models/test_project.cpp`.
**Interface:** §11.2.6, §11.8 second-file dialog.
**Steps:** 1. Open → container → track choice (first video track default) → index job (`Project` records the file and emits `fileOpened(id)`; the container → track → index chain attaches to that signal in WI-2.490 (#941); `track_index` and `source_hash` are stored and validated). 2. Raw YUV dialog. 3. Roles (§11.8). 4. Project JSON + validation + relative paths; `recent_files.json` (§11.2.5). 5. Autosave/recovery. File chooser dialogs (`QtQuick.Dialogs`) are a follow-up after the CI image is checked; this WI covers the command line, drag-and-drop, Open-as and Raw format dialogs.
**Acceptance tests:** 1. Given a saved project with two files and bookmarks, When reopened, Then files, roles, layout, view and bookmarks are restored (test compares states). 2. Given a saved project whose file path no longer exists, When it is opened, Then the project opens with the file in error state (`GUI-PROJ-0003`). 3. Given a raw `.yuv` file, When the Raw format dialog changes width/height/bit depth, Then the preview frame updates within 200 ms and a size mismatch shows `GUI-RAW-0001`. 4. Given no running instance, When `ovt-studio clip.mp4` is run, Then the file opens; given that window, When a second file is dropped on it, Then the Open-as dialog of §11.8 appears.
**Size:** M.
**Notes / pitfalls:** store `content://` URIs verbatim on Android; relative paths only when the file is under the project directory.

### WI-1.454c — File chooser and recent files (follow-up to WI-1.454, §16.2.6)
**Goal:** Open… and Open Reference… (and the Welcome page's Open button) show a file chooser; every successful open is added to `RecentFiles`; File ▸ Open Recent shows the real list (Android: the chooser and recents are WI-A.452b; the Open Recent submenu is WI-A.453c, #1273). Desktop only. Error-state files are not added to recents; Open Recent shows the newest `recent_files_count` entries, pinned first, and "No recent files" while the list is empty (unit tests in `test_project.cpp`, #1275). Found by the planning check of main at 80caf19: the WI-1.454 file-chooser follow-up was never scheduled and Open Recent showed a placeholder.
**Depends on:** WI-1.454, WI-1.466.
**Produces:** `app/qml/dialogs/OpenFileDialog.qml` (`QtQuick.Dialogs`), the Open Recent submenu in `app/qml/Actions.qml` and `app/qml/Dialogs.qml` (the menus are built from `Actions.qml` since WI-1.450; there is no `app/qml/menus/` directory, PR #1387 review), `RecentFiles` updates in `app/src/project.cpp`, tests in `app/tests/models/test_project.cpp` and an interaction script.
**Interface:** §11.2.3 File menu, §11.2.5 `recent_files.json`, §11.8 Welcome page; WI-A.452 SAF flow.
**Steps:** 1. File chooser for Open and Open Reference (Android: WI-A.452b). 2. `RecentFiles` append on every successful open (`Project::fileOpened`); this feed and the desktop submenu binding are compiled out or skipped on Android (`Platform.isAndroid`), so no stray `recent_files.json` appears in the app's files directory — a unit or QML test checks it with the platform flag (#1273). 3. Open Recent submenu bound to the list. 4. Shell test.
**Acceptance tests** (as ruled on #1275, Reviewer D): 1. Given the app shell launched with an empty `OVT_CONFIG_DIR`, When File ▸ Open… is triggered and the chooser accepts `core/tests/data/container_stream/hevc.mp4`, Then the chooser was shown (its `visible` became true), the file opens (`Project.fileCount == 1` and its session reaches Ready with a non-zero frame count) and `recent_files.json` lists the file first. 2. Given that config directory, When the shell is relaunched, Then File ▸ Open Recent's first item is that file's name; When it is triggered, Then the file opens (`fileCount == 1`). 3. Given a file open, When File ▸ Open Reference… accepts a second file, Then that file has role `reference` (compare slot B). 4. Given a non-empty recent list, When Clear Recent Files is triggered, Then `recent_files.json` is empty and the submenu reads "No recent files". 5. Given the Welcome page (no file), Then its Open file button is enabled, and pressing it shows the chooser. Binding conditions: the chooser is driven, not bypassed (the test triggers the real menu action or button, waits for the `FileDialog` to become visible, sets `selectedFile` and calls `accept()`; a test calling `Project.openFile` directly does not count); "relaunch" = a fresh shell instance (new `QQmlApplicationEngine` and models) over the same config directory, or a second process; the in-tree fixture `core/tests/data/container_stream/` is used so the tests run in the CI `gui` job.
**Size:** M.
**Notes / pitfalls:** the `QtQuick.Dialogs` plugin is required (the reason WI-1.454 deferred the chooser): if it is missing from the CI image the test fails, it does not SKIP.

### WI-1.454d — File menu actions and recovery (follow-up to WI-1.454c, §16.2.6)
**Goal:** Enable and handle Close File, New Window, Save Project and Save Project As…, and offer autosave recovery on launch (the WI-1.454 step 5 autosave is written but never offered). Found by the planning check of main at 80caf19. Behaviour (#1275, Reviewer D): Close File (Ctrl+W) closes the active file (`Project.removeFile(activeFile)`), not all files; when the last file closes the Welcome page returns; the §11.8 "discard unsaved project" confirmation appears only when the close would leave a project with unsaved changes empty, closing one of several files asks nothing. New Window (Ctrl+N) calls `Project.launchNewWindow("")`. Save Project (Ctrl+S) calls `save()`, falling back to Save As when the project has no path. Save Project As… uses the WI-1.454c chooser in save mode; overwrite is confirmed once by the dialog's own replace confirmation (not turned off, no second prompt). Recovery: on start-up, when `Project.hasRecovery()` is true, show Recover / Discard; Recover calls `recover()`, Discard deletes the autosave so the prompt does not return.
**Depends on:** WI-1.454c.
**Produces:** the actions in `app/qml/Actions.qml` and `app/qml/Dialogs.qml` and in `app/src/project.cpp`, the recovery prompt in `app/qml/dialogs/RecoveryDialog.qml`, tests in `app/tests/models/test_project.cpp` and `app/tests/qml/tst_project_menu.qml`, which drives the real `Main.qml` shell (accepted in place of a pytest IPC script; Reviewer D on PR #1387).
**Interface:** §11.2.3 File menu, §11.2.6 `.ovtproj`, WI-1.454 step 5 autosave.
**Steps:** 1. Close File and New Window. 2. Save Project / Save Project As… with the chooser of WI-1.454c. 3. Recovery prompt on launch when an autosave is newer than its project. 4. Shell test.
**Acceptance tests** (as ruled on #1275, Reviewer D): 1. Given a file opened through the shell and a bookmark added, When Save Project As… writes `a.ovtproj` through the chooser, the app is killed and then relaunched with `a.ovtproj`, Then the file and the bookmark are restored. 2. Given an autosave newer than its project, When the app launches, Then the recovery prompt appears; When Recover is chosen, Then the autosaved state is restored; When Discard is chosen (in a separate run), Then the autosave is gone and the next launch shows no prompt. 3. Given a main file and a reference open, When Close File runs with the reference active, Then only the reference closes; When Close File runs again, Then the Welcome page returns and no `StreamSession` remains. 4. Given an untitled project with a file, When Save Project (Ctrl+S) is triggered, Then the Save As chooser is shown. New Window is checked by a unit test with an injected launcher (`launchNewWindow` called with an empty path); spawning a process is not an acceptance test.
**Size:** M.
**Notes / pitfalls:** never overwrite a project without the dialog's Replace confirmation.

### WI-1.454e — Switch the active file and Close All (follow-up to WI-1.454d, §16.2.6, #1353)
**Goal:** With two or more files open the user can pick the active file, and can close every file at once: the status-bar file label becomes a button whose menu lists the open files (`name · role`, active one checked) and calls `Project.setActiveFile(id)`; File ▸ Switch File ▸ offers the same list for keyboard and touch (Android: the WI-A.453c touch chrome shows the same submenu); File ▸ Close All Files (Ctrl+Shift+W, Cmd+Shift+W on macOS; enabled when `fileCount > 0`) closes the project the way closing the last file does in WI-1.454d: the §11.8 "discard unsaved project" confirmation appears only when the project has unsaved changes, then the Welcome page returns. Found by the Mac Mini app check of main at 542d086: nothing in QML wrote `Project.activeFile`, although WI-2.486b AT2 depends on switching it. Also carries the #1388 recovery behaviour of §11.2.6 (Reviewer D comment 7995520336): autosave suspended until the recovery prompt is answered, and Recover keeps a launch file.
**Depends on:** WI-1.454d.
**Produces:** the status-bar file menu in `app/qml/StatusBar.qml`, the Switch File ▸ submenu and Close All Files action in `app/qml/Actions.qml` (the menus are built there since WI-1.450, PR #1387 review), `Project::setActiveFile` wiring in `app/src/project.cpp`, the #1388 recovery changes (`RecoveryDialog.qml` remembers the launch file, `offerRecovery(file)` in `Main.qml` and `AppShell.qml`, autosave suspension in `app/src/project.cpp`), tests in `app/tests/models/test_project.cpp` and `app/tests/qml/tst_project_menu.qml`.
**Interface:** §11.2.3 File menu; §11.2.4 status bar; §11.4.3 key `Ctrl+Shift+W`; `Project.activeFile`/`setActiveFile`.
**Steps:** 1. Status-bar file menu. 2. File ▸ Switch File ▸. 3. Close All Files with the WI-1.454d close-project path. 4. Recovery with a launch file and the autosave suspension (#1388). 5. Tests.
**Acceptance tests:** 1. Given two files A and B open with A active, When B is picked from the status-bar menu, Then `Project.activeFile` is B and the Picture, Timeline and Syntax panels follow B. 2. Given the same, When B is picked through File ▸ Switch File ▸, Then the same. 3. Given two files and a dirty project, When Close All Files runs, Then the confirmation appears; Cancel keeps both files, Discard closes both and shows the Welcome page. 4. Given a clean project, When Ctrl+Shift+W is pressed, Then all files close without a prompt. 5. (#1388, in `tst_project_menu.qml`) Given an autosave holding A and a launch with B, When Recover is chosen, Then the project holds A and B, B is active and B appears once; launched with A instead, A appears once and is active. 6. Given the same autosave and a launch with B, When Discard is chosen, Then only B remains, the autosave is gone and the next launch shows no prompt. 7. Given the prompt open, When `autosaveNow()` is called or the timer fires, Then the autosave file's bytes are unchanged. 8. Given a launch with a media file, When the prompt appears, Then its text names the launch file.
**Size:** S.
**Notes / pitfalls:** Compare ▸ Swap A/B swaps the compare slots only and never changes `Project.activeFile`; Close All is kept out of WI-1.454d because that item is already ruled (#1275).

### WI-1.455 — Timeline panel
**Goal:** §11.3.1 chart, series, range selection, GOP markers, filmstrip with reference arrows.
**Depends on:** WI-1.452, WI-1.453.
**Produces:** `app/src/items/timeline_chart.{h,cpp}` (`QQuickItem` + SG nodes), `app/src/models/{stream_index_model,thumbnail_cache}.{h,cpp}`, `app/qml/panels/TimelinePanel.qml`, tests.
**Interface:** `enum class Series : uint8_t { Bits, Qp, TemporalId, Metric }` with `struct SeriesRef { Series kind; QString metric_id; int plane; }`; `rangeChanged(first, last)`.
**Steps:** 1. Index model. 2. Bars + LOD. 3. Order toggle. 4. Range + stats line. 5. GOP markers. 6. Thumbnails job + filmstrip. 7. Ref arrows.
**Acceptance tests:** 1. Given a 10⁶-frame synthetic index, When zoomed to fit, Then paint ≤ 16 ms and bars equal per-pixel maxima (unit test on the aggregator). 2. Given `syn_h264_gop60_1080p`, When the timeline is dragged over frames 120–240, Then the status line bitrate equals Σbytes×8/Δpts with Δpts per §11.3.1 (range extent plus the last frame's presentation distance) in seconds from the track time base, exact to 1 tick.
**Size:** L.
**Notes / pitfalls:** LOD prefix tables are per series and rebuilt only when the index grows; thumbnails never block the chart.

### WI-1.456 — Picture panel (EMBEDDED mode): zoom/pan, planes, probe, selection rect
**Goal:** §11.3.2 without compare/overlay modes (added in WI-1.458, WI-2.481).
**Depends on:** WI-1.405 (`PictureHost`), WI-1.452.
**Produces:** `app/qml/panels/PicturePanel.qml`, `app/src/picture_controller.{h,cpp}` (ViewState ownership, input → ViewState/Selection), tests `tst_picture.qml`.
**Interface:** `ViewState`; gesture table §11.4.4.
**Steps:** 1. Frame-change hook: `PictureController` emits `frameWanted(decode_index, display_index)` when `Selection`'s frame changes and `PictureController::setPicture()` / `PictureHost::set_picture()` take the result; WI-1.468 connects the WI-2.171 playback decoder job (HW first) to that signal (issues #650, #1079). 2. Zoom/pan math and clamping. 3. Plane selector + stage combo. 4. Probe hover/pin. 5. Selection rect. 6. Status bar read-out.
**Acceptance tests:** 1. Given a frame at zoom 1, When the wheel turns at device (400,300) so zoom becomes 2, Then the image point under the cursor is unchanged (`pick()` before/after equal). 2. Given a frame shown, When the picture is `Ctrl+click`ed, Then `Selection.probe` is set and the crosshair drawn (screenshot). 3. Given the Picture focused, When keys `1`–`5` are pressed, Then `ViewState.plane_mode` reads 0–4.
**Size:** L.
**Notes / pitfalls:** one `render()` per vsync — coalesce wheel events; the wheel notch is `angleDelta == 120` (§11.4.4). Interim until WI-2.436 lands (issue #650): the panel draws the probe crosshair (1 px `#FF4136`) and the selection rectangle (1 px `#39CCCC`, fill alpha `0x33`; the §10.5.2 row 17–18 colours) as thin Qt Quick items over the `PictureHost`, marked `SPEC-ASSUMPTION(#650)`; WI-2.436 removes them and passes `OverlayConfig.probe_x/y` / `selection_rect` instead. This is a temporary, narrow exception to FR-GUI-030 for two interaction markers; video and block overlays stay in the renderer. Until `VideoSurface::pick()` exists (WI-2.435) the status-bar read-out uses the CPU copy of the shown frame (`PictureHost::codeValues`). Acceptance tests 1–3 run with picture geometry given directly, without decoded frames.

### WI-1.457 — Syntax tree panel
**Goal:** §11.3.4.
**Depends on:** WI-1.452, WI-1.130 (`ovt_stream_unit_syntax`), WI-1.108, WI-1.112, WI-1.116 (parsers).
**Produces:** `app/src/models/syntax_tree_model.{h,cpp}`, `app/src/models/syntax_filter_proxy.{h,cpp}`, `app/qml/panels/SyntaxPanel.qml`, tests.
**Interface:** `SyntaxNode` FlatBuffer; `Selection.setField`; the per-unit flattened `[{path, BitSpan}]` list (built once per unit for the filter) also feeds `HexModel::setFieldProvider` (#704).
**Steps:** 1. Model over FlatBuffer. 2. Columns + hex/dec. 3. Filter off-thread. 4. Expand/collapse. 5. Diagnostics icons. 6. Context menu + JSON copy (via FlatBuffers reflection → JSON).
**Acceptance tests:** 1. Given the SPS of `syn_h264_epb_dense`, When it is selected, Then row count equals the node count and `name` texts match. 2. Given that SPS shown, When the filter "log2" is typed, Then only matching rows (and ancestors) remain within 200 ms for a 50 k-node tree. 3. Given a High-profile SPS, When the pointer hovers its `chroma_format_idc` (`ue(v)`) node, Then the tooltip shows its `spec_ref`, its descriptor `ue(v)` and the first sentence of the glossary entry *Chroma format* found by the §11.3.4 lookup rule (FR-SYN-017), no tooltip text is longer than that sentence plus the two fields, and a node without a glossary entry shows the two fields only (#848).
**Size:** M.
**Notes / pitfalls:** labels are `SyntaxNode.name` untranslated (FR-GUI-102); never materialise more than visible + 200 rows (FR-GUI-013). The Spec column click and *Go to spec ref* are WI-1.467's (#886); this WI shows `spec_ref` as text. The filter covers the shown unit only (§11.3.4, AT2); the cross-unit half of FR-SYN-015 (search across all units within 500 ms) is owned by WI-1.459 (*Search all units* job, §11.3.6), and the CLI half by WI-1.504 `--filter` (#848).

### WI-1.457b — Syntax panel over lazily indexed units (follow-up to WI-1.457, §16.2.6)
**Goal:** The Syntax panel shows the on-demand syntax of a lazily indexed unit: `SyntaxTreeModel::setSyntaxSource` is wired to the session's `ovt_stream_unit_syntax` (WI-1.125 lazy header trees), which the app never called (planning check of main at 80caf19). Owned by the Hex panel thread.
**Depends on:** WI-1.457, WI-1.125.
**Produces:** the `setSyntaxSource` wiring in `app/src/stream_session.cpp` (`StreamSession::unitSyntaxSource`, `StreamSessions::activeSyntaxSource`, the `StreamGuard` lock), the `sessions` property of `SyntaxTreeModel` bound in `app/qml/panels/SyntaxPanel.qml`, tests in `app/tests/models/test_syntax_tree_model.cpp` and `app/tests/qml/tst_syntax.qml` (the shell interaction script is WI-1.457c, #1307).
**Interface:** §11.3.4; `ovt_stream_unit_syntax`; `SyntaxTreeModel::setSyntaxSource`.
**Steps:** 1. Wire the source on `fileOpened`/`indexReady`. 2. Serialise every call on the session's `ovt_Stream` outside the index job (HRD trace, export calls, the Picture feed's decoder open, the on-demand unit syntax; §12.3.1 rule 4). 3. Model and QML tests.
**Acceptance tests:** 1. Given a file opened through the app's file-open chain (Project, JobsModel, StreamSessions over the core) whose StreamIndex carries no `Unit.header` trees, When its SPS unit is selected, Then the Syntax panel model shows its node rows within 200 ms and the node count equals that of `ovt_stream_unit_syntax` for the unit, and a model without `sessions` stays empty. 2. Given the Syntax panel in QML, Then its model's `sessions` is the `StreamSessions` singleton. (Reworded per #1307: the earlier shell-level test passed without the fix because §7.4.5 records full trees for every non-VCL unit.)
**Size:** S.
**Notes / pitfalls:** never materialise more than visible + 200 rows (FR-GUI-013).

### WI-1.457c — Syntax panel lazy-tree interaction script (split from WI-1.457b, §16.2.6, #1307)
**Goal:** Shell-level evidence that a VCL unit past frame 10 000 (no index tree, §7.4.5) shows its syntax in the Syntax panel.
**Depends on:** WI-1.457b, WI-1.125, the test IPC of chapter 14 §14.10.3.
**Produces:** recipe `syn_h264_lazy_10100` in `tests/corpora/synthetic/recipes.json` and its `tests/corpora/manifest.json` entry (tag `fast`; chapter 14 §14.3.3 recipe 81), `app/tests/scripts/test_syntax_lazy_units.py`.
**Interface:** §11.3.4; chapter 14 §14.10.3 test IPC; `ovt syntax --unit` as the oracle.
**Steps:** 1. Recipe: lavfi `testsrc2` 32×32 (64×64 is 6 MB, over the 2 MB cap; #1679), 10 100 frames, `x264 --preset ultrafast --keyint 250 --min-keyint 250 --no-scenecut --bframes 0 --threads 1 --demuxer y4m`. 2. Interaction script.
**Acceptance tests:** 1. Given `ovt-studio --test-ipc` with `syn_h264_lazy_10100` opened, When the first VCL unit of decode index 10 050 is selected in the Unit list, Then after `wait-idle` the Syntax panel shows node rows whose count and names equal `ovt syntax <file> --unit <n> -f json`. 2. Given the same file, When the first VCL unit of frame 0 is selected, Then the same comparison holds (eager tree path).
**Size:** S.
**Notes / pitfalls:** the file must stay under the 2 MB golden/corpus cap (cut the frame size, not the frame count, if it does not); the 200 ms budget is asserted by WI-1.457b's model test, not here (test-IPC round trips would make it flaky).

### WI-1.458 — Hex view panel
**Goal:** §11.3.5 incl. bands, bit ribbon, goto, byte search, EPB mapping.
**Depends on:** WI-1.452, WI-1.101 (`ovt_file_read` C API), WI-1.234 (byte service).
**Produces:** `app/src/models/hex_model.{h,cpp}`, `app/qml/panels/HexPanel.qml`, `app/qml/controls/BitRibbon.qml`, tests `test_hex_model.cpp`.
**Interface:** `Selection.byte_range/bit_range`, `Selection.setField/setBytes`; `HexModel::setFieldProvider` (fed by WI-1.457, #704); search job.
**Steps:** 1. Paged model. 2. Bands from unit/box spans. 3. Field highlight incl. partial bytes + ribbon. 4. Goto parser. 5. Search job with wildcards. 6. Reverse lookup (byte → unit/box/field through the field provider; §11.3.5 Interactions).
**Acceptance tests:** 1. Given a field spanning bits 17–54 of a unit with an EPB at raw offset 3, When it is selected, Then highlighted file offsets equal the oracle. 2. Given an Annex B file open, When `00 00 01` is searched, Then results equal the start-code positions of the index. 3. Given Hex focused, When `Ctrl+B` is pressed, Then the binary ribbon toggles and `B` still adds a bookmark.
**Size:** M.
**Notes / pitfalls:** EPB mapping is the normative algorithm of §11.3.5; search runs over the mmap in a job. Container fields (`BoxNode.file_span.offset + bit_offset/8`) have no reverse lookup yet and `Selection` does not yet tell a box field from a unit field; WI-1.460 settles that (#704). Phase-1 bug, follow-up to this WI (#1547, Reviewer D): the panel's `TableView` has one 18 px row per 16 bytes, so past 2³¹ px (about 1.9 GB into the file) `positionViewAtRow` never returns and selecting a field there freezes the app, which violates this section's > 4 GiB requirement, Go to and FR-GUI-014; the fix keeps the view below 2³¹ px (a sliding row window of at most ~100 M rows with its own scroll bar mapped to the file offset, or taller row pages), after which WI-1.576's reveal test extends to the end of a 2 GiB file. Until then the WI-1.576 PR lands a guard, marked `// #1547`: no `positionViewAtRow`/`contentY` call when `row × rowHeight` plus the viewport would pass 2³¹ − 1 px, the selection and the other panels still update, the Hex status line says the offset is beyond the view's current reach, the scroll bar is clamped below the same limit, and a QML test selects at 2 GiB, asserts the call returns, the status text and an unchanged `topRow`. The guard turns a hang into a message and does not meet the spec; #1547 blocks this follow-up's Done, not WI-1.576.

### WI-1.459 — Unit list panel
**Goal:** §11.3.6, including the cross-unit *Search all units* job of FR-SYN-015 (#848).
**Depends on:** WI-1.455 (index model), WI-1.504 (`--filter` expression engine, chapter 12 §12.2.3.2), WI-1.130 (`ovt_stream_unit_syntax`).
**Produces:** `app/src/models/unit_list_model.{h,cpp}`, `app/src/models/unit_search_job.{h,cpp}`, `app/qml/panels/UnitListPanel.qml`, `app/tests/models/test_unit_list_model.cpp`.
**Interface:** §11.3.6 columns; `Selection.setUnit`; the §12.2.3.2 filter engine shared with `ovt syntax --filter`; the Syntax panel's *Search all units* button, added by this WI together with the job (WI-1.457 part b ships without it, #867).
**Steps:** 1. Proxy model over the index model. 2. Type filter. 3. Double-click navigation. 4. *Search all units* job: evaluate the expression over every unit's header tree off-thread, replace the list with the matching units, `Esc` restores it.
**Acceptance tests:** 1. Given `syn_sei_h264_ga94_cc` open, When the filter "SEI" is typed, Then only SEI units are listed. 2. Given the unit list, When a VCL unit is double-clicked, Then `Selection.frame` changes to its frame. 3. Given `corpus/syn_h264_1h_1080p` open, When `slice_qp_delta > 10` is searched across all units, Then the result list appears within 500 ms on the M1 reference and lists exactly the units of `ovt syntax --filter "slice_qp_delta > 10" --json` (FR-SYN-015).
**Size:** M (was S; step 4 and AT3 added by #848).
**Notes / pitfalls:** unit types are shown with their spec names (`nal_unit_type` names, OBU type names). The search job reuses the WI-1.504 engine; do not write a second expression parser: move `cli/src/syntax_filter.{h,cpp}` (`SyntaxFilter`, §12.2.3.2) to a place `app/` can link (for example `core/src/syntax/filter/` behind the C++ API, or a small shared library under `cli/`) and switch the Syntax panel's own `name op literal` comparison parser (WI-1.457 part b, #867) to it in the same PR.

### WI-1.460 — Container tree panel with derived tabs (part a, §16.2.6)
**Goal:** §11.3.7. Split for size on 2026-12-22/23 (§16.2.6) into parts a to g, in order: part a (this block) is step 1 and the shell registration — the lazy box tree, `ContainerPanel.qml` with the tree only (no tab bar) and the `StreamSession` container hook that replaces the "not available yet" placeholder; it has no acceptance test of its own (the model and QML tests cover it). WI-1.460b is steps 2 and 4 (field table, the selection convention for container fields, Hex bit highlighting, the hex and payload buttons) and owns acceptance test 2. WI-1.460c is the first half of step 3 (the tab bar, Tracks and Fragments tabs) and owns acceptance test 1. WI-1.460d is the Encryption and HDR tabs and box search (#1433); WI-1.460f the context menu, Export box bytes and Validate (#1433); WI-1.460e the Samples tab and the Tracks totals on fragmented files (#1466); WI-1.460g the Edit list tab over WI-4.216b (M4.3). WI-1.460 is Done when all seven parts are Done.
**Depends on:** WI-1.452, WI-1.218, WI-1.219, WI-1.220, WI-1.221, WI-1.223 (container derived views).
**Produces:** `app/src/models/{container_tree_model,field_table_model,sample_table_model,edit_list_model,fragment_model,encryption_model}.{h,cpp}`, `app/qml/panels/ContainerPanel.qml`, `app/qml/panels/container/{Tracks,Samples,EditList,Fragments,Encryption,Hdr}Tab.qml`, `app/tests/models/test_container_tree_model.cpp`.
**Interface:** §11.3.7; `ovt_container_expand`; `Selection.setBytes/setSample/setField`.
**Steps:** 1. Lazy tree with `ovt_container_expand`. 2. Field table. 3. Tabs Tracks/Samples/Edit list/Fragments/Encryption/HDR. 4. Hex links. 5. Validate action.
**Acceptance tests:** 1. Given `syn_mp4_frag_cmaf` (chapter 14 §14.3.3 recipe 21), When the Container panel opens, Then Fragments lists every `moof` with correct base decode times. 2. Given the Container tree, When `tkhd.duration` is clicked, Then Hex highlights the field's bytes.
**Size:** L (umbrella; part a ≈ M).
**Notes / pitfalls:** expansion is lazy (FR-GUI-013 analogue for boxes); never walk the whole `mdat`.

### WI-1.460b — Container panel: field table, selection convention and hex links (part b of WI-1.460, §16.2.6)
**Goal:** WI-1.460 steps 2 and 4: the field table of §11.3.7, the selection convention for container fields (#1258), Hex bit highlighting of the selected field, and the hex and payload buttons.
**Depends on:** WI-1.460.
**Produces:** `app/src/models/field_table_model.{h,cpp}`, the field table, hex and payload buttons in `app/qml/panels/ContainerPanel.qml`, their cases in `app/tests/models/test_container_tree_model.cpp`.
**Interface:** §11.3.7; §11.3.5 (Hex); `Selection.setBytes/setField`.
**Steps:** 1. Field table. 2. Selection convention and Hex bit highlighting. 3. Hex and payload buttons.
**Acceptance tests:** 1. Given the Container tree, When `tkhd.duration` is clicked, Then Hex highlights the field's bytes (WI-1.460 AT2, moved here by the split).
**Size:** M.
**Notes / pitfalls:** the selection convention for container fields is ruled in #1258 (Reviewer D); cite it with a `SPEC-ASSUMPTION` until folded.

### WI-1.460c — Container panel: tab bar, Tracks and Fragments tabs (part c of WI-1.460, §16.2.6, #1348)
**Goal:** The first half of WI-1.460 step 3: the panel's tab bar and the Tracks and Fragments tabs of §11.3.7 over the derived views of WI-1.218 to WI-1.223. The Samples tab (with the #1466 Tracks totals) is WI-1.460e and the Edit list tab is WI-1.460g (split #1348: four tabs do not fit one PR under the 1 500-line cap, and the Edit list tab needs `ovt_container_edit_list` of WI-4.216b, so only it waits for M4.3).
**Depends on:** WI-1.460b.
**Produces:** `app/src/models/fragment_model.{h,cpp}`, the tab bar in `app/qml/panels/ContainerPanel.qml`, `app/qml/panels/container/{Tracks,Fragments}Tab.qml`, their cases in `app/tests/models/test_container_tree_model.cpp`.
**Interface:** §11.3.7.
**Steps:** 1. Tab bar and Tracks tab. 2. Fragments tab.
**Acceptance tests:** 1. Given `syn_mp4_frag_cmaf` (chapter 14 §14.3.3 recipe 21), When the Container panel opens, Then Fragments lists every `moof` with correct base decode times (WI-1.460 AT1, moved here by the split).
**Size:** S.
**Notes / pitfalls:** the tabs read the derived views lazily per track; never walk the whole `mdat`.

### WI-1.460e — Container panel: Samples tab and Tracks totals on fragmented files (part e of WI-1.460, §16.2.6, #1348, #1466)
**Goal:** The Samples tab of §11.3.7 over WI-1.219's sample table (`ovt_container_sample_table`), and the Tracks tab's whole-track Samples, Duration and avg bitrate on fragmented files (#1466: `moov` plus every `trun`, summed durations, `mehd` fallback and marking). The Edit list tab is WI-1.460g.
**Depends on:** WI-1.460c.
**Produces:** `app/src/models/sample_table_model.{h,cpp}`, `app/qml/panels/container/SamplesTab.qml`, the fragment totals in the Tracks model, their cases in `app/tests/models/test_container_tree_model.cpp`.
**Interface:** §11.3.7; `Selection.setSample`; `ovt_container_sample_table` (chapter 12 §12.3.7).
**Steps:** 1. Samples tab. 2. Tracks tab totals on fragmented files (§11.3.7, #1466).
**Acceptance tests:** 1. Given `core/tests/data/container_stream/h264_frag.mp4`, When the Tracks tab shows track 0, Then Samples and Duration count every `trun` (12 samples, 0.480 s), marked "(incl. fragments)". 2. Given a fragmented file whose `mehd` disagrees with the summed sample durations by more than one sample duration, When the Tracks tab shows the track, Then it shows the summed duration and the tooltip gives the `mehd` value. 3. Given fragments that were not all read, When the Tracks tab shows the track, Then it shows the "≥ N" form or the `mehd` value, marked as such. 4. Given an MP4 with samples, When the Samples tab is open, Then its rows equal `ovt_container_sample_table` for the track.
**Size:** S.
**Notes / pitfalls:** no public header, ABI, schema or CLI change; WI-1.460d and WI-1.460f do not wait for it.

### WI-1.460g — Container panel: Edit list tab (part g of WI-1.460, §16.2.6, #1348)
**Goal:** The Edit list tab of §11.3.7 over the `ovt_container_edit_list` view of WI-4.216b (as merged in PR #1320).
**Depends on:** WI-1.460c, WI-4.216b.
**Produces:** `app/src/models/edit_list_model.{h,cpp}`, `app/qml/panels/container/EditListTab.qml`, their cases in `app/tests/models/test_container_tree_model.cpp`.
**Interface:** §11.3.7; `ovt_container_edit_list` (chapter 12 §12.3.7).
**Steps:** 1. Edit list model. 2. Edit list tab.
**Acceptance tests:** 1. Given an MP4 whose `elst` has one empty edit followed by a normal edit, When the Container panel opens, Then the Edit list tab shows two segments whose kinds and durations equal `ovt probe --edits -f json` for the same file.
**Size:** S.
**Notes / pitfalls:** scheduled in M4.3 with its WI-4.216b dependency (§16.2.5 milestone-order rule); the other parts of WI-1.460 do not wait for it.

### WI-1.460d — Container panel: Encryption tab, HDR tab and box search (part d of WI-1.460, §16.2.6; narrowed by #1433, context menu / export / Validate moved to WI-1.460f)
**Goal:** The Encryption and HDR tabs of §11.3.7 and the box search field: the first half of what part d covered before #1433; the context menu, Export box bytes and Validate are WI-1.460f (split for size, §16.2.6, accepted 2026-12-24; #1433 proposed the names d1/d2, which `tools/check_wi_refs.py` cannot read, so the parts are d and f). Every core call already exists in `ovt/container.h` (`ovt_container_encryption`, `ovt_container_hdr_metadata`, `ovt_container_validate`, `ovt_container_bytes`); no public interface change. Reviewer D for both parts.
**Depends on:** WI-1.460c.
**Produces:** `app/src/models/encryption_model.{h,cpp}`, `app/qml/panels/container/{Encryption,Hdr}Tab.qml` (the HDR tab reuses the HDR panel's `HdrMetadataModel` fed with the chosen track's `ovt_container_hdr_metadata` table, so no separate model), the search field in `app/qml/panels/ContainerPanel.qml`, their cases in `app/tests/models/test_container_info_tabs.cpp` (owner note on #1433).
**Interface:** §11.3.7; `ovt_container_encryption`, `ovt_container_hdr_metadata` (chapter 12 §12.3.7).
**Steps:** 1. Encryption tab. 2. HDR tab. 3. Search field (box names and field names, Enter = next match).
**Acceptance tests:** 1. Given `syn_mp4_cenc` (chapter 14 §14.3.3), When the Encryption tab opens on its video track, Then it shows the scheme `cenc`, the default KID and each `pssh` system ID, each equal to the value the Boxes tree decodes from that file's `schm`, `tenc` and `pssh` boxes (an independent oracle); the corpus case is `[needs-corpus]` and a `[fast]` twin always runs in CI on a small encrypted file built in the test (`encv`/`sinf`/`schm`/`tenc` + `pssh`, built with the `core/tests/demux/mp4_fixture.h` helpers), because no encrypted fixture is in the tree. 2. Given the in-tree `core/tests/data/hdr/hdr_pq.mp4`, When the HDR tab opens, Then it shows the classification and the colour primaries, transfer and matrix, each equal to the `colr` fields the Boxes tree decodes; a `[fast]` case on a test-built file with `mdcv` and `clli` also checks the mastering-display and content-light values against the Boxes tree's decoded `mdcv` and `clli` fields. 3. Given `core/tests/data/container_stream/h264.mp4`, When "tkhd" and then a field name ("duration") are typed in the search field, Then the matching box becomes current, Enter moves to the next match, and no match shows "no match" without changing the selection.
**Size:** M.
**Notes / pitfalls:** the Boxes tree's own decode is the oracle for every tab value (#1433).

### WI-1.460f — Container panel: context menu, Export box bytes and Validate (part f of WI-1.460, §16.2.6, #1433)
**Goal:** The context menu (Copy JSON, Export box bytes, Show in Hex, Validate) and the Export and Validate actions of §11.3.7 (the second half of the former part d).
**Depends on:** WI-1.460d.
**Produces:** the context menu in `app/qml/panels/ContainerPanel.qml`, the export and validate code in `app/src/models/container_tree_model.{h,cpp}`, their cases in `app/tests/models/test_container_tree_model.cpp`.
**Interface:** §11.3.7; `ovt_container_bytes`, `ovt_container_validate` (chapter 12 §12.3.7).
**Steps:** 1. Context menu. 2. Export box bytes (atomic: temporary file, then rename; an existing target asks before it is overwritten). 3. Validate into the Diagnostics panel: `ovt_container_validate`'s `DiagnosticList` where it returns OK; while it returns `OVT_E_UNSUPPORTED` (`core/src/container/container.cpp`), `ovt_container_expand_all` plus every finding on the expanded tree, the same fallback `ovt probe --validate` uses (#1433, accepted).
**Acceptance tests:** 1. Given `core/tests/data/container_stream/h264.mp4`, When "Export box bytes" runs on `moov/trak/tkhd` to a new path, Then the file's bytes equal the box's file span read through the session's byte source; an existing target asks before it is overwritten and declining leaves the old file byte-identical; the write is a temporary file then a rename. 2. Given `syn_mp4_broken_stco_beyond_eof` (manifest `expected.diagnostics: ["CNT-2007"]`), When Validate runs, Then Diagnostics lists `CNT-2007` for that file, and given the clean `core/tests/data/container_stream/h264.mp4` Validate gives no Warning, Error or Fatal finding (a full expand leaves Info notes such as `CNT-0003` and `CNT-1007`, #1433 comment 8024909624); a `[fast]` twin always runs in CI on a test-built file whose `stco` points beyond EOF.
**Size:** S.
**Notes / pitfalls:** no public interface change (#1433). The `ovt_container_expand_all` fallback of step 3 is interim: WI-1.224g replaces it with `ovt_container_validate`'s list and removes the `SPEC-ASSUMPTION(#1433)` block (#1485); WI-1.224h then passes the Validate job to `ovt_container_validate_ex`, so the action becomes cancellable (#1719).

### WI-1.461 — Stream Info panel
**Goal:** §11.3.8 summary.
**Depends on:** WI-1.455, WI-1.460.
**Produces:** `app/src/models/stream_summary.{h,cpp}`, `app/qml/panels/StreamInfoPanel.qml`, `app/tests/models/test_stream_summary.cpp`.
**Interface:** §11.3.8 rows; reads `StreamIndex`, `ContainerTree`, `HdrMetadata` only.
**Steps:** 1. Summary model. 2. Panel. 3. Copy as JSON.
**Acceptance tests:** 1. Given the `syn_h265_main10_pq_hdr.mp4` fixture, When the Stream Info panel opens, Then the panel shows `Main 10 @ L4 Main tier` (the pinned file's `general_level_idc` is 120, Level 4; accepted `spec-question` #2090), `4:2:0 10-bit`, `HDR10`, frame counts matching `ovt index --format json`.
**Size:** S.
**Notes / pitfalls:** every derived value (bitrate, duration) is computed by the core summary API, not in QML. Three §11.3.8 rows are left out, without placeholders, until WI-1.461b (#1544; `SPEC-ASSUMPTION(#1544)` at the omitted rows in `summary_groups`, listed under Deviations); AT1 is unaffected.

### WI-1.461b — Stream Info follow-up: chroma siting, default plugin and cache status rows (follow-up to WI-1.461, §16.2.6, #1544)
**Goal:** The three §11.3.8 rows WI-1.461 left out, each from its provider: Colour "siting" carried from `HdrMetadata.color.chroma_siting` through `HdrColor` (app only, no core or schema change); Analysis "default plugin id/version for this codec" from an `AnalysisHost` property filled from `ovt/plugins.h` (WI-2.520); Analysis "cache status" ("index: cached / built · frames cached: N") from app-side wiring of the existing `ovt/cache.h` (`ovt_cache_get_index` by source hash before a build, `ovt_cache_put_index` after one, §12.3.14), which `ovt index` already uses.
**Depends on:** WI-1.461, WI-1.462, WI-2.520, WI-0.092.
**Produces:** `chroma_siting` in `HdrMetadataModel`'s `HdrColor`; `AnalysisHost::defaultPlugin()` (id and version); the cache lookup/store in the app's stream session and the three rows in `app/src/models/stream_summary.{h,cpp}` and `StreamInfoPanel.qml`; tests in `app/tests/models/test_stream_summary.cpp`.
**Interface:** §11.3.8 rows; `ovt/plugins.h`, `ovt/cache.h` (chapter 12 §12.3.14) unchanged. The app's cache wiring goes through the cache layer's own entry check (chapter 6 §6.7.3 I1–I4b, including `index_revision`) and must not read `meta.json` itself.
**Steps:** 1. Siting through `HdrColor`. 2. Plugin property. 3. Cache wiring and status row. 4. Remove the `SPEC-ASSUMPTION(#1544)` markers; tests.
**Acceptance tests:** 1. Given `syn_h265_main10_pq_hdr.mp4`, When the panel opens, Then the Colour group shows the siting named by `ovt hdr --format json`. 2. Given a codec served by a loaded plugin, Then the Analysis group shows that plugin's id and version equal to `ovt plugins --format json`; with none, "none for this codec". 3. Given a file indexed once before, When reopened, Then the row reads "index: cached" and a cache entry without `index_revision` is rebuilt through the cache layer's check (chapter 6 §6.7.3 I4b), the row then reading "index: built".
**Size:** S.
**Notes / pitfalls:** no placeholder rows before this WI; a cached index is only ever read through the cache layer, so I4/I4b apply to the app exactly as to `ovt index` (#1539, #1544).

### WI-1.462 — HDR panel skeleton (Metadata + Display tabs) and Display Capabilities panel
**Goal:** §11.3.14 Metadata and Display tabs; §11.3.15.
**Depends on:** WI-1.456, WI-1.407, WI-1.411.
**Produces:** `app/src/models/hdr_metadata_model.{h,cpp}`, `app/qml/panels/{HdrPanel,DisplayCapsPanel}.qml`, `app/tests/qml/tst_HdrMetadataModel.qml`.
**Interface:** §11.3.14 Metadata/Measurements/Display tabs, §11.3.15; `DisplayCaps` (chapter 10 §10.4.5).
**Steps:** 1. Merge container/SEI/OBU metadata with provenance + consistency diagnostics. 2. Tone-map/gamut/clip controls bound to `ViewState`. 3. Dolby label. 4. DisplayCaps table + re-probe + test pattern.
**Acceptance tests:** 1. Given an `HdrMetadata` table carrying the `CNT-5001` diagnostic (container `colr` vs SPS VUI, chapter 08 §8.4.6, #1269) a `colr`/VUI mismatch produces (the table the core will return for `syn_h265_main10_pq_hdr_mismatch.mp4`; Catch2 + Qt Quick Test against the model), When the HDR panel's Metadata tab opens, Then it shows an ⚠ row with that diagnostic. The real-file run of this line is recorded as deferred in `docs/acceptance/wi/WI-1.462.md` and belongs to the WI that wires `Project` to `ovt_container_hdr_metadata` after WI-1.223 (#682). 2. Given an SDR display, When the HDR panel opens, Then the HDR output toggle is disabled with the reason tooltip. 3. (Moved to the Measurements-tab binding, WI-4.452's GUI binding after WI-3.532, #682: Given a stream declaring MaxCLL 1000, When a range scan measures 1200, Then the verdict row shows ⚠ `VQ-HDR-0002` (chapter 9 §9.11.4) equal to `ovt hdr --measure --compare-declared` (chapter 12 §12.2.11).) The §10.4.5 test-pattern toggle is the model property `DisplayCaps.testPattern`; the Picture or native host renders `pq_patches_1000` once it can (WI-1.463 or later).
**Size:** M.
**Notes / pitfalls:** the consistency and declared-vs-measured verdicts come from the core (chapter 8/9/12 diagnostics); the model only displays them.

### WI-1.463 — HDR output toggle and NATIVE-mode host (desktop)
**Goal:** Picture panel creates/positions the child `QWindow` and calls `retarget()`.
**Overlap:** phase-1 scope is the macOS NATIVE host only; the Linux host is added by WI-4.450. See chapter 16 §16.3. The HDR monitor window is split off as WI-1.463b (§16.2.6, #702).
**Depends on:** WI-1.406 (macOS native target), WI-1.456. (The Linux host arrives in phase 4 with the Linux HDR work item and is not a dependency.)
**Produces:** `app/src/native_surface_host.{h,cpp}`, `app/src/platform/mac_native_host.mm` (the `CAMetalLayer` target itself is the chapter 10 WI-1.406 file in `render/src/platform/`), `app/tests/models/test_native_surface_host.cpp`; amends `render/src/surface/video_surface_impl.cpp` so that `retarget()` to a NATIVE target is accepted from the `MetalTexture` (EMBEDDED) state, not only from offscreen (#702).
**Interface:** `NativeSurfaceHost { retarget(), setGeometry(QRect), setVisible(bool) }`; `VideoSurface::retarget` (chapter 10 §10.2.2).
**Steps:** 1. Child window lifecycle. 2. Geometry sync. 3. Desktop popup rule (`Popup.popupType = Popup.Window` where supported; otherwise hide the child window only while a popup intersects the picture rect). 4. `retarget()` from the EMBEDDED state (`video_surface_impl.cpp`). (The HDR monitor window is WI-1.463b.)
**Acceptance tests:** 1. Given an XDR Mac, When `Ctrl+H`, Then `active_encoding() == ScRgbLinear16F` and the child window rect equals the item rect ±1 px during a 100-step splitter drag.
**Size:** M.
**Notes / pitfalls:** geometry must be mapped through `Window.contentItem` and `devicePixelRatio` on every change (§11.2.1). Desktop popup rule (#702): where `Popup.Window` is unavailable, only a QML `Popup`/`Menu`/`Dialog` whose rect intersects the picture rect hides the NATIVE child window (the Picture shows the EMBEDDED texture meanwhile); a window that merely loses focus keeps NATIVE output. §11.5.5 item 3 (hide on any popup or on focus loss) stays Android-specific.

### WI-1.463b — HDR monitor window
**Goal:** `View ▸ HDR monitor window` opens a second `ApplicationWindow` holding only a Picture panel (§11.2.1), typically dragged to an HDR display, driven by the same `NativeSurfaceHost` and following the current frame of the main window.
**Split:** from WI-1.463 step 4 (§16.2.6, #702); the toggle and host land in WI-1.463 first.
**Depends on:** WI-1.463, WI-2.171 (playback decoder; the second window shows decoded frames).
**Produces:** `app/qml/HdrMonitorWindow.qml`, `app/src/models/hdr_monitor_window.{h,cpp}`, `app/tests/models/test_hdr_monitor_window.cpp`.
**Interface:** `View ▸ HDR monitor window` (§11.2.3, checkable); `NativeSurfaceHost` (WI-1.463); `PicturePanel` (WI-1.456).
**Steps:** 1. Second `ApplicationWindow` with a Picture panel bound to the main window's `SelectionState`. 2. `NativeSurfaceHost` per window; `Ctrl+H` applies to the focused window. 3. Close/reopen keeps the window geometry in the layout preset. 4. Tests.
**Acceptance tests:** 1. Given a file open, When `View ▸ HDR monitor window` is checked, Then a second window appears showing the current frame and stepping (`→`) in the main window updates it within one frame. 2. Given the monitor window on an XDR display and the main window on an SDR display, When `Ctrl+H` is pressed with the monitor window focused, Then only the monitor window's surface reports `active_encoding() == ScRgbLinear16F` and the main window keeps its `Tone-mapped` badge (FR-HDR-007).
**Size:** S.
**Notes / pitfalls:** chrome stays SDR (FR-HDR-101); on Android there is exactly one window (§11.2.1), so the menu entry is desktop-only. Decoded frames reach the window through WI-1.468 (#1079): the monitor window's `PictureHost` follows the main window's picture, so there is no second decode; until WI-1.468 lands, acceptance test 1 is recorded with a synthetic frame pushed into the main window's host and the `Tone-mapped` badge half of acceptance test 2 is deferred in `docs/acceptance/wi/WI-1.463b.md` (`SPEC-ASSUMPTION(#1079)`, PR #1085).

### WI-1.464 — Welcome page, empty states, first-run banners
**Goal:** §11.8.
**Depends on:** WI-1.454.
**Produces:** `app/qml/WelcomePage.qml`, `app/qml/controls/EmptyState.qml`, strings.
**Interface:** §11.8 texts; `Platform.isFirstRun`.
**Steps:** 1. Welcome page with recent list and consent dialog. 2. `EmptyState` control used by all panels. 3. First-run banners.
**Acceptance tests:** 1. Given a fresh profile, When the app starts, Then the welcome page and privacy banner appear (scene `welcome` of the chapter 14 §14.10.2 harness, both themes).
**Size:** S.
**Notes / pitfalls:** corpora downloads need the explicit consent dialog (licence shown) every time a new manifest entry is fetched.

### WI-1.465 — Interaction script runner, screenshot harness and CI wiring
**Goal:** the in-app test IPC server of chapter 14 §14.10.3, the stub renderer switch, and the GUI CI workflow.
**Overlap:** this WI delivers the in-app `--test-ipc` server (`app/src/testipc/`), `OVT_RENDER_STUB=1` and the `gui` job of `.github/workflows/ci.yml`; the interaction scripts, the Python client and the screenshot harness are WI-0.568/WI-1.576 (no `script_runner`). See chapter 16 §16.3.
**Depends on:** WI-1.456, WI-0.568 (screenshot diff tool and GUI scaffolding).
**Produces:** `app/src/testipc/{test_ipc_server,command_dispatch}.{h,cpp}`, `app/src/render_stub.cpp` (`OVT_RENDER_STUB=1`), the `gui` job added to `.github/workflows/ci.yml` (file owned by chapter 13 WI-0.031; this WI contributes the job definition).
**Interface:** chapter 14 §14.10.3 command set (`open`, `click`, `select-syntax-node`, `key`, `get`, `screenshot`, `wait-idle`) and its request/response JSON shape (`{"id","cmd","args"}` → `{"id","ok","value"|"error"}`; issue #353), JSON lines over a Unix domain socket (`QLocalServer`), enabled only with `--test-ipc <socket>`.
**Steps:** 1. Socket server on the GUI thread (`QLocalServer`). 2. Command dispatch to `objectName` lookups (`QQuickItem::mapToScene` for click coordinates). 3. `wait-idle` = no running jobs and no pending render. 4. Stub renderer. 5. Workflow job wiring (`ctest -L gui`).
**Acceptance tests:** 1. Given CI on Linux offscreen, When the `gui` job runs `ctest -L gui`, Then the Catch2 tests of the dispatch and socket server (`app/tests/testipc`) pass and `app/tests/scripts/test_test_ipc.py` runs every §14.10.3 command against the real `ovt-studio` started with `--test-ipc` (the §14.10.3 scripts and the §14.10.2 screenshot comparison are WI-1.576's, per the Overlap line and §16.3; #690). 2. Given no `--test-ipc` flag, When the app starts, Then no socket exists.
**Size:** M.
**Notes / pitfalls:** the IPC is GPL app code and must not be compiled into release builds (`OVT_BUILD_TESTS`); `QTest::mouseClick` on QML items needs scene coordinates, never item-local ones.

### WI-1.466 — Keyboard map, Go to dialog, Preferences dialog
**Goal:** §11.4.3 map (editable), `Ctrl+G`, Preferences groups.
**Depends on:** WI-1.450.
**Produces:** `app/src/keymap.{h,cpp}`, `app/qml/dialogs/{GotoDialog,PreferencesDialog,KeymapDialog}.qml`, `app/tests/models/test_keymap.cpp`, `app/tests/qml/tst_Shortcuts.qml`.
**Interface:** §11.4.3 map (actions `action.<group>.<name>`), `keymap.json`, `GUI-KEY-0001`; Go to grammar of FR-GUI-006 (`d123`, `123`/`p123`, `poc45`, `12.5s`, `00:01:30.250`, `@0x1A2B3C`, `@1715004`, plus `unit:N`).
**Steps:** 1. Action registry and default map. 2. JSON overrides with conflict detection. 3. Go to parser. 4. Preferences groups bound to `Settings`. 5. Keymap dialog.
**Acceptance tests:** 1. Given `keymap.json` rebinding `action.navigate.next` to `J`, When `J` is pressed, Then a frame advances and the Keyboard map dialog shows it; given a binding already used in the same scope (`L` while the legend toggle keeps it), When the file loads, Then `GUI-KEY-0001` and the conflicting entry is rejected. 2. Given a file open, When `Ctrl+G` "@0x1A3F40" is entered, Then Hex scrolls there and the containing unit is selected; given no frame with POC 9999, When `poc9999` is entered, Then "no frame" and the current frame is unchanged. 3. Given `tst_Shortcuts.qml`, When it sends each key of the §11.4.3 table, Then every row triggers its action exactly once.
**Size:** S.
**Notes / pitfalls:** the §11.4.3 table is the only source of defaults; chapter 3/4 bindings are not consulted.
### WI-1.467 — Spec reference popup (Syntax + Diagnostics)
**Goal:** Give the Syntax panel's Spec column click, its *Go to spec ref* context action, the Diagnostics panel's spec-reference click (§11.3.4, §11.3.16) one small, reusable popup that the Selection Info *Explain* entry (§11.3.9, WI-2.482) calls later, since no earlier WI builds the "spec reference help" those sections name (#886). The ITU-T and AOM texts cannot be bundled, so the popup shows the reference, a Copy button and, where a public landing page is known, an Open link.
**Depends on:** WI-1.457, WI-1.453, WI-1.466.
**Produces:** `app/src/spec_ref.{h,cpp}` (`SpecRef::parse(QString) → {standard, clause}`; `SpecRef::url()` from a static standard → landing-page table that lives in `spec_ref.cpp` as code data, not in this spec; landing pages only, no clause-level URLs), `app/qml/dialogs/SpecRefPopup.qml`, `app/tests/models/test_spec_ref.cpp`, `app/tests/qml/tst_SpecRefPopup.qml`, the `action.help.spec_ref` action id (§11.4.3 pattern, no default key; context-menu only).
**Interface:** `spec_ref` strings of chapter 06 (`"H.265 7.3.2.2.1"`, `"AV1 5.9.2"`, `"ISO/IEC 14496-12 8.6.1.2"`), §11.3.4 Spec column and context menu, §11.3.16 Interactions, §11.4.3 action registry (WI-1.466).
**Steps:** 1. `SpecRef::parse` (standard token up to the first clause digit; the rest is the clause; unknown standards keep `url()` empty). 2. `SpecRefPopup.qml` anchored at the clicked cell: reference text, Copy (clipboard), Open (`Qt.openUrlExternally`, hidden when `url()` is empty). 3. Wire the Syntax Spec column click, *Go to spec ref*, the Diagnostics spec-reference click to it; expose `SpecRefPopup.open(spec_ref, anchorItem)` so WI-2.482 can call it from the Selection Info *Explain* entry. 4. Tests.
**Acceptance tests:** 1. Given `spec_ref` strings `H.264 7.4.2.1.1`, `AV1 5.9.2`, `ISO/IEC 14496-12 8.6.1.2` and `Foo 1.2`, When parsed, Then standard/clause split as stated and the last yields an unknown standard with empty `url()` (`test_spec_ref.cpp`; the landing-page values themselves are not asserted). 2. Given the SPS of `syn_h264_epb_dense` in the Syntax panel, When the Spec cell of `log2_max_frame_num_minus4` is clicked, Then the popup shows `H.264 7.3.2.1.1` (the SPS syntax clause the parser sets as scope `spec_ref` and every leaf inherits, FR-SYN-007; #916) with Copy and Open, and Copy puts exactly that text on the clipboard (`tst_SpecRefPopup.qml`). 3. Given a Diagnostics row with a `spec_ref`, When its spec reference is clicked, Then the same popup opens; given a row without one, Then nothing opens.
**Size:** S.
**Notes / pitfalls:** no network access from the app beyond `Qt.openUrlExternally`; never embed or fetch the standards' text (licensing); `url()` returns landing pages only, so a wrong clause URL cannot be shown. The Selection Info *Explain* caller (§11.3.9) is WI-2.482's: it opens this popup only when the ext-table row carries a `spec_ref` (#886).

### WI-1.468 — Picture panel decode feed and `Tone-mapped` badge
**Goal:** Connect the application's decoded frames to the Picture panel: a listener for WI-1.456's `frameWanted(decode_index, display_index)` hook that runs the WI-2.171 playback decoder (hardware first: `ovt_decoder_open(prefer_hw = 1)`, `ovt_decoder_frame(display_index)`, §12.3.9) as a job, converts the `ovt_Picture` with `make_picture_frame()` and hands it to `PictureHost::set_picture()`; and the FR-HDR-007 badge (`Tone-mapped (Spline, 203 → 100 nit)` under the default `ToneMap::Auto`, #1096) over the picture region whenever the surface outputs SDR for HDR input (#1079).
**Depends on:** WI-1.456, WI-2.171, WI-1.463.
**Produces:** `app/src/picture_decode_feed.{h,cpp}`, `app/qml/controls/ToneMapBadge.qml` (`ui-test:ToneMapBadge`), tests `app/tests/picture/test_picture_decode_feed.cpp` and `app/tests/qml/tst_tone_map_badge.qml`.
**Interface:** §11.3.2 (Picture states: loading), WI-1.456 step 1, `ovt/decode.h` (§12.3.9), FR-HDR-007 (§10.1); no public header, schema or ABI change.
**Steps:** 1. One decode job per `frameWanted`, at most one in flight; a newer request supersedes the pending one; the decoder is reused across requests (`ovt_decoder_seek()` only when the target is not the next output picture). 2. `ovt_Picture` → `PictureFrame` → `PictureHost::set_picture()`; the Picture shows its loading state meanwhile. 3. Badge bound to the surface's `active_encoding()` and the renderer's tone-map function and target peak: the function is the curve actually applied (`Auto` resolves to `Spline` per §10.3.4; every other `ToneMap` value by its own name), the target peak is the HDR panel's target-peak override when set, `ViewState.clip_nits` for `Clip`, else the SDR peak of 100 nit; the source side is the 203 cd/m² BT.2408 reference white (#1096); hidden on HDR output. 4. Tests.
**Acceptance tests:** 1. Given a file open, When the selection frame changes, Then the Picture shows the decoded picture of that `FrameId` (synthetic stream; the shown frame's MD5 equals the `ovt_decoder_frame()` output). 2. Given 30 frames stepped in rapid succession, When the feed runs, Then at most one decode job is in flight at any time and the frame finally shown is the last one requested. 3. Given HDR input shown on an SDR surface, When the frame is shown, Then the badge is visible (`ui-test:ToneMapBadge`) and names the curve the renderer applies: `Tone-mapped (Spline, 203 → 100 nit)` under the default `ToneMap::Auto`, `Tone-mapped (BT.2390, 203 → 100 nit)` once `BT2390` is selected (#1096); and it is hidden once `active_encoding() == ScRgbLinear16F`.
**Size:** S.
**Notes / pitfalls:** added by #1079: after the WI-2.171 split every part of WI-2.171 is core/plugin-side and no `app/` file listened to `frameWanted`. The HDR monitor window (WI-1.463b) follows the main window's `PictureHost` picture and needs no second decode; Dual view (WI-2.489) feeds each `PictureHost` from its own stream's decoder. Added by #1096: FR-HDR-003 and the §10.3.4 table disagreed on what `Auto` is for an SDR target; ruling: the badge names what the renderer does, `Auto` is the §10.3.4 spline, and FR-HDR-003 now says so. A badge that read `BT.2390` for `Auto` is wrong and must be changed with its test.

### WI-1.469 — Frame navigation actions and toolbar stepping (#1368, #1369)
**Goal:** Deliver the stepping half of FR-DEC-009: every `navigate.*` move of §11.2.3 except play/pause is enabled and handled, and the toolbar's `Step ◁ ▷` buttons and frame spin box work; also (#1369) the global order toggle of FR-GUI-005 (`view.order`, the `O` key and the toolbar Dec/Disp button), the toolbar's Zoom −/Fit/+ buttons and plane, overlay and compare combos, which are wired to their already-enabled actions, and `Ctrl+F` reaching the Hex panel's search field (FR-GUI-014).
**Depends on:** WI-1.452, WI-1.455, WI-1.466, WI-1.468.
**Produces:** `app/src/frame_navigator.{h,cpp}` (the moves over `StreamIndexModel` and `Selection`); the `navigate.*` entries in `enabledIds` and `trigger()` of `app/qml/Actions.qml`; the Step buttons, the editable frame spin box, the Dec/Disp toggle and the enabled Zoom/plane/overlay/compare controls of `app/qml/MainToolBar.qml`; `view.order` and `edit.find` in `enabledIds`; `app/tests/models/test_frame_navigator.cpp`; `app/tests/qml/tst_navigation.qml`.
**Interface:** §11.2.3 Navigate menu and toolbar; §11.4.3 bindings (`navigate.next`, `previous`, `next10`, `previous10`, `nextKey`, `previousKey`, `nextSameType`, `previousSameType`, `nextDecode`, `previousDecode`, `first`, `last`, `nextGop`, `previousGop`, `forwardSecond`, `backSecond`); `Selection` (WI-1.452); FR-GUI-005 order modes.
**Steps:** 1. `FrameNavigator`: ±1 and ±10 frames, first/last, next/previous RAP, next/previous of type I/P/B/same temporal id, decode-order `.`/`,`, ±1 GOP, ±1 s, each in the current order (hidden frames skipped in display order). 2. Enable the actions and route them. 3. Step buttons and spin box (`display#/decode#` per order mode). 4. Global order toggle (`view.order`/`O`/Dec/Disp) driving `Selection`'s order mode, which the Timeline combo follows; the dead toolbar controls routed to their actions; `edit.find` enabled so `Ctrl+F` focuses the Hex search field. 5. Tests.
**Acceptance tests:** 1. Given `syn_h264_gop60_1080p` open in the app, When `Ctrl+→` is pressed three times, Then the selection is the third RAP (FR-DEC-009, through the app with the real file). 2. Given display and decode order modes in turn, When `←`/`→` are pressed, Then the selection moves by one frame in that order and hidden frames are skipped in display order. 3. Given the toolbar, When `Step ▷` is clicked and a number is entered in the spin box, Then the selection follows. 4. Given `keymap.json` rebinding `action.navigate.next` to `J` (WI-1.466 AT1), When `J` is pressed, Then the selection advances by one frame end to end. 5. Given display order, When `O` is pressed and when the toolbar Dec/Disp button is clicked, Then the Timeline, the spin box and `←`/`→` all follow decode order (FR-GUI-005). 6. Given the Hex panel open, When `Ctrl+F` is pressed, Then its search field has focus (FR-GUI-014).
**Size:** M.
**Notes / pitfalls:** `app/qml/Actions.qml` is also touched by WI-1.454c (PR #1277) and WI-A.453c, which restyles `MainToolBar.qml`: land after #1277 and agree the toolbar layout with WI-A.453c. Added by #1368: FR-DEC-009 was traced to WI-1.455 and WI-1.456, whose blocks never named play or stepping.

### WI-1.470 — Playback at 1× (#1368)
**Goal:** Deliver the play/pause half of FR-DEC-009: Space and a toolbar Play/Pause button drive a sequential playback mode paced at the container frame rate.
**Depends on:** WI-1.468, WI-2.171, WI-1.469.
**Produces:** the sequential mode of `app/src/picture_decode_feed.{h,cpp}` (decodes with `ovt_decoder_next()` instead of seeking per frame; frames dropped only when decoding falls behind); `app/src/playback_clock.{h,cpp}` (injectable clock); `navigate.playPause` in `app/qml/Actions.qml`, the toolbar Play/Pause button and the status-bar indicator; `app/tests/picture/test_playback.cpp` (fake clock); `docs/acceptance/wi/WI-1.470.md` (Mac Mini record).
**Interface:** §11.2.3 toolbar, §11.2.4 status bar; `ovt_decoder_next` (chapter 12 §12.3.9); WI-1.468 feed; `Selection`.
**Steps:** 1. Playback mode in the feed with an injectable clock at the container frame rate. 2. `Selection` follows at a throttled rate; playback stops at the end and pauses on any user navigation. 3. Play/Pause action, button and indicator; `Space` per the §11.4.3 row (#1419): while Play/Pause is bound to a bare `Space`, `ShortcutLayer` registers no `Shortcut` for it and a window-level key filter (after text inputs have had `ShortcutOverride`) tracks the press — on a non-auto-repeat press it records `spaceDown` and sets the Picture panel's `spaceHeld`; a pointer drag in the Picture panel while Space is down marks the press consumed; on release it clears `spaceHeld` and, if not consumed and Play/Pause is enabled, calls `Actions.trigger("navigate.playPause")`; without a file a tap does nothing and Space+drag pans as before; `help.keyboardMap` says "tap". 4. Fake-clock test; Mini record.
**Acceptance tests:** 1. Given `syn_h264_gop60_1080p` on the software decoder path and a fake clock, When playback runs through the file, Then every frame is presented at its scheduled tick with a drop count of 0, playback stops at the last frame, and a navigation action pauses it. 2. Given the Mac Mini (record in `docs/acceptance/wi/WI-1.470.md`), When the file plays for N seconds at 1× on the hardware path, Then 0 drops; the software path's drop count is reported in the same record. 3. Given a file open (#1419), When Space is tapped, Then `Playback.playing` toggles; When Space is pressed, the picture is dragged by more than the drag threshold and Space is released, Then the view pans and playback is unchanged; When Space is held, Then auto-repeat presses do not toggle; When a `TextField` has focus, Then Space types a space; When Play/Pause is rebound to `K`, Then `K` toggles on press and Space+drag still pans.
**Size:** M.
**Notes / pitfalls:** a wall-clock pacing test on shared hosted runners is flaky, so CI tests the pacing logic with the fake clock and the real-time 1× claim of FR-DEC-009 is the Mini record (#1368). `picture_decode_feed.cpp` is shared with the WI-2.489 follow-ups. The tap/hold split keeps the shipped Space+drag pan (WI-1.468) and never makes the key depend on the pointer position; the toggle on release costs about one key press of latency, which is accepted; `keymap.json` still binds `navigate.playPause` to `Space` (no keymap schema change, #1419).

### WI-1.471 — Histogram panel: code-value reduction and model (part a, §16.2.6, #1369)
**Goal:** The Histogram panel of FR-GUI-001 and FR-PLN-006 (§11.3.21): a per-plane histogram (2^bd bins) of the visible region of the current plane, updated within 100 ms after a pan/zoom or frame change, with markers of the effective range (limited `16/235 << (bd−8)` luma, `16/240 << (bd−8)` chroma; full range `0` and `2^bd − 1`), following the WI-1.472a override when one is set. Part a (PR #1383) is the reduction and the model; part b (WI-1.471b) the panel.
**Depends on:** WI-1.456, WI-1.403, WI-1.468.
**Produces:** `render/src/measure/code_histogram.{h,cpp}` (CPU reduction over the visible region, exported internal symbols; `PictureHost`'s fit moved onto the same helper); `app/src/models/histogram_model.{h,cpp}`; `render/tests/test_code_histogram.cpp`; `app/tests/models/test_histogram_model.cpp`; a case in `app/tests/picture/test_picture_host.cpp`.
**Interface:** §11.2.3 View menu, §11.3 panel list; FR-PLN-006; chapter 10 §10.2 (`ViewState` zoom/pan give the visible region).
**Steps:** 1. Visible-region CPU reduction (one count per event-loop turn on the GUI thread, none while hidden), bin count from the plane's bit depth. 2. Model with the 100 ms update budget (coalesce pan/zoom events), plane follow/pin, effective-range markers. 3. Tests.
**Acceptance tests:** all `fast`; 1–4 open the committed `core/tests/data/container_stream/hevc.mp4` through the app chain and compare every bin with an independent count over `ovt_decoder_frame()`'s planes. 1. Given the picture at fit, When counted, Then 2^bd bins, every crop sample counted, markers of the effective range. 2. Given a zoom then a pan, When 100 ms have passed, Then exactly the visible samples are counted. 3. Given a frame change, When the picture updates, Then the new frame is counted within 100 ms. 4. Given the plane selector, When it changes, Then the plane follows, chroma with the 240 marker. 5. (H1, FR-PLN-006's own test) Given the committed 10-bit `core/tests/data/hdr/hdr_pq.mp4` at fit with the full frame, When counted, Then all 1024 Y bins equal what `ovt dump --frames 1 --histogram y --format json` reports (the CLI's histogram code run on the same decoded picture, or the built `ovt`); `corpus/syn_h265_main10_pq_hdr` stays the corpus-lane case or owes a manual record.
**Size:** M.
**Notes / pitfalls:** added by #1369: the panel was in FR-GUI-001's list and nowhere else; only the PQ light-level histogram of WI-4.452 exists in render. Split per §16.2.6 (Reviewer D comment 7995120136): the whole item was over the §16.2 line cap. Whichever of PR #1383 (this part) and PR #1374 (WI-1.472a) lands second adds one test: with a range override of Full the markers move to `0` and `2^bd − 1` and the counts do not change. Opus implementer.

### WI-1.471b — Histogram panel: QML panel, dock id and View entry (part b of WI-1.471, §16.2.6, #1369)
**Goal:** The visible half of §11.3.21: the panel, its dock id and the View ▸ Panels entry, on the model of WI-1.471.
**Depends on:** WI-1.471, WI-1.456, WI-1.403, WI-1.468.
**Produces:** `app/qml/panels/HistogramPanel.qml` (`ui-test:HistogramPanel`; linear/log scale, hover bin readout, plane pin); the `histogram` dock id in `app/src/dock/dock_model.cpp` (home Right, no preset) and the AppShell registration; `app/tests/qml/tst_histogram.qml`; the a11y scan row; `app/tests/scripts/test_histogram_panel.py`.
**Interface:** §11.2.2 dock ids, §11.2.3 View menu, §11.3.21.
**Steps:** 1. Panel QML bound to the model. 2. Dock id and View entry. 3. QML test, a11y row, IPC script.
**Acceptance tests:** 1. Given the real `ovt-studio` over the test IPC with the panel docked, When a file is opened, zoomed and key 3 pressed, Then the panel counts the opened file and recounts on zoom and on key 3, and the test fails rather than skips if no picture decodes. 2. Given View ▸ Panels, When scanned, Then the panel is listed and meets the 48-dip scan.
**Size:** S.
**Notes / pitfalls:** follows after PR #1383 merges, on the same branch; the new dock id is additive to `.ovtproj`/`layouts.json` (older layouts leave the panel closed).

### WI-1.472a — Colour override (part a, §16.2.6, #1369)
**Goal:** FR-HDR-005 and rung (3) of FR-HDR-001: the user overrides matrix (BT.601, BT.709, BT.2020-NCL), range (limited, full), primaries (BT.709, BT.601-625, BT.601-525, BT.2020, DCI-P3, Display P3) and transfer (BT.709/BT.1886, sRGB, gamma 2.2, linear, PQ, HLG) for display; the override is applied by the app at display time on the `Picture` handed to the surface (a shallow copy with a fresh monotonic `generation`, planes re-uploaded, never re-decoded) and is always shown as an override. Design: #1369 comment 7994076855, ruled by Reviewer D (comment 7994130549).
**Depends on:** WI-1.402, WI-1.403, WI-1.456, WI-1.462, WI-1.463b, WI-1.468.
**Produces:** the override applied where both the main `PictureHost` and the HDR monitor window's following host see it (the controller builds the overridden `PictureFrame` before `set_picture`, or a host property mirrored by `set_follow`; the copy keeps the original `PictureFrame` alive and takes a new `generation` when the override is set and when it is cleared); the `Colour override` badge (top left, warning colour, listing the overridden fields) in both windows; the Display-tab `Colour override` group of `app/qml/panels/HdrPanel.qml` whose combos start with `From file (…)` and a Reset; the Metadata-tab banner (the table and `HdrMetadata` unchanged); the effective primaries/transfer in the `cICP` chunk of HdrPng16 exports; `app/tests/picture/test_color_override.cpp`, `app/tests/qml/tst_color_override.qml`.
**Interface:** §11.3.10 HDR panel; §11.3.2 picture; FR-HDR-001 rung (3), FR-HDR-005; no change to `ovt/color.h`, `core/include` or `ViewState`.
**Steps:** 1. Overridden `PictureFrame` copy and its lifetime. 2. Display-tab group, badge, Metadata banner. 3. Session-only lifetime: cleared when the active file changes (an A/B swap counts as an active-file change), and by Reset; never saved to `settings.json` or `.ovtproj`. 4. Dolby Vision: any overridden field turns off RPU application and the badge says `Dolby Vision off`. 5. Tests.
**Follows the override:** the picture region, plane views 1–3, `pick()` (Selection Info and cursor read-outs), `measure()`, the tone-map badge, File ▸ Export ▸ Frame as PNG (HdrPng16 samples are code values, so only its `cICP` chunk changes), the HDR monitor window, and the Histogram panel's range markers (WI-1.471). **Ignores the override, by design:** the Metadata/HDR panel table and `HdrMetadata`; every core and CLI output (`ovt probe`/`ovt syntax` JSON; the only CLI counterpart is `ovt dump --range`); slot B; core-run analysis and metric jobs started from the app (they read the stream's own description); in compare/diff mode the override applies to A only, so the diff shows it, and the badge stays visible.
**Acceptance tests:** all through the app's own decode chain on a committed file into a rendered `PictureHost` read back. 0. Given `syn_h265_vui_unspecified` (recipe 42; corpus lane, or, for `fast`, a committed `.265` whose VUI carries no colour description, which H.265 §E.3.1 infers as 2/2/2 limited, named in the PR body), When range is overridden to full, Then the black level at (0, 0) changes from `0` to the `16/255` equivalent (the stream is limited; code 16 renders as black by default and Full lifts it; Reviewer D, #1369 comment 7994681264) and the app's SdrPng8 export matches `ovt dump --range full --png` pixel-equal or within ±1 (dither). 1. Given `core/tests/data/hdr/sdr_bt709.mp4` frame 0, When range is overridden to full, Then the item matches a reference surface rendering the same frame with `full_range = 1` (≤ 0.1 % of pixels differ by more than 1), a black pixel reads 0 instead of 16, the render differs from the non-overridden one, and no further decode ran (decoder call count unchanged, same `PictureFrame`). 2. Given `core/tests/data/hdr/hdr_pq.mp4`, When transfer and primaries are overridden to BT.709, Then the item matches the reference with those codes, the tone-map badge is hidden, the override badge lists both fields, and the exported HdrPng16 carries the cICP per the §10.8 export rule applied to the effective description (BT.709 transfer → `1,13`; an HLG override → `9,18`; the primaries override cannot show in an HDR export's cICP because of the fixed BT.2020 target and is checked through the pixel comparison; Reviewer D on PR #1374, comment 7996410347). 3. Given `core/tests/data/hdr/sdr_bt709.mp4`, When matrix is overridden to BT.601, Then the pixels match the reference for matrix 6, a known colour patch matches the analytic BT.601 conversion within ±2 code values, and `measure()` and `pick()` equal the reference surface's. 4. (QML) Given an override, Then the badge shows in the main and monitor windows and the monitor window's pixels carry the override, the Metadata banner shows and the table rows are unchanged; When Reset is pressed, another file is opened or A/B are swapped, Then the override and the badge are gone.
**Size:** M.
**Notes / pitfalls:** app-only: no Fable review. Added by #1369: FR-HDR-005 was traced to WI-1.402 and WI-1.462, whose steps never mention an override; `ViewState` had only `target_peak_override`. Opus implementer (colour work).

### WI-1.472b — Picture background (part b, §16.2.6, #1369)
**Goal:** FR-GUI-025: the picture background is selectable among black, 18 % grey and checkerboard, independent of the theme (`picture.background` ∈ `black | grey18 | checkerboard`, default `black`; §11.2.5).
**Depends on:** WI-1.403, WI-1.456.
**Produces:** `bool background_checkerboard = false;` in `ViewState` (chapter 10 §10.2.3, render header, not `core/include`); the surface clears with libplacebo `pl_frame_clear_tiles` (16 × device-pixel-ratio px tiles of sRGB `#666666`/`#999999`) when set, else `background_rgba` (black `0x000000FF`; 18 % grey = linear 0.18 of SDR white = sRGB `0x767676FF`); on HDR outputs `background_rgba` is read as sRGB relative to SDR white and converted to the output encoding (§10.2.3); the `picture.background` setting and its Preferences ▸ Picture and View-menu controls (replacing the unwired free-text background colour row); `render/tests/test_background.cpp`; `app/tests/qml/tst_background.qml`; regenerated app/render goldens that depended on `0x202020FF`, if any.
**Interface:** chapter 10 §10.2.3 `ViewState`; §11.2.5 Preferences ▸ Picture; FR-GUI-025.
**Steps:** 1. `ViewState` field and clear path. 2. HDR-output encoding of `background_rgba`. 3. Setting and UI. 4. Tests and goldens.
**Acceptance tests:** 1. Given `core/tests/data/hdr/sdr_bt709.mp4` at a zoom that leaves a border, When the background is black, grey18 or checkerboard, Then the border pixels are (0,0,0), (118,118,118) or alternating 16-px tiles of the two colours, and the choice survives a `settings.json` round trip. 2. (render) Given a PQ10 offscreen target, When the background is grey18, Then the border pixel decodes to 0.18 × `sdr_white_nits` ± 2 %.
**Size:** S.
**Notes / pitfalls:** a render-wide header change: do not run alongside another render PR that edits `ViewState` (freshness rule); state the HDR-output behaviour change under Deviations. `pl_frame_clear_tiles` is in the pinned libplacebo 7.349.0. Reviewer D, no Fable.

### WI-1.474 — Status bar contents (#1369)
**Goal:** The status bar shows every field of §11.2.4: frame summary, cursor read-out (FR-PLN-002, moved out of the Picture panel strip), selection summary, HDR/DV label, tone-map function and display peak (FR-HDR-004), live zoom and `RSS`.
**Depends on:** WI-1.450, WI-1.456, WI-1.403, WI-1.462.
**Produces:** `app/qml/StatusBar.qml` with the §11.2.4 fields bound to `Selection`, the picture controller's cursor read-out, the renderer's tone-map function and target peak, the colour description and `Platform` memory; the strip of `app/qml/panels/PicturePanel.qml` reduced to the Dual view status text (#1179) and hidden while Dual view is off; `app/tests/qml/tst_status_bar.qml`.
**Interface:** §11.2.4 (the six formats accepted in `spec-question` #1931); FR-PLN-002 (`Y <v> U <v> V <v>`, `H`/`D` toggle); FR-HDR-004.
**Steps:** 1. Frame summary and selection summary. 2. Cursor read-out moved. 3. HDR label, tone-map function and peak. 4. Zoom and RSS. 5. Test.
**Acceptance tests:** 1. Given `core/tests/data/hdr/hdr_pq.265` open with frame 2 (its last) selected and the cursor over (32, 24) (the file is 64×48 Main10 with three frames; reviewer D on PR #1933), When the status bar is read (`ui-test:StatusBar`), Then it shows the §11.2.4 frame summary for that frame, `x 32 y 24 · Y … U … V …` with the 10-bit values, `PQ BT.2020`, the active tone-map function and peak, the live zoom and `RSS`. 2. Given the `H` toggle, When pressed, Then the read-out switches to hex.
**Size:** S.
**Notes / pitfalls:** added by #1369. Collides with WI-A.453c on status-bar sizing; run after #1277 and in step with WI-1.469. #1931 (reviewer D, 2026-12-30): the cursor read-out ends after the code values, the nit tail is WI-1.474b; the `SPEC-ASSUMPTION(#1931)` markers come out once this text is in.

### WI-1.474b — Status bar: nit value in the cursor read-out (follow-up to WI-1.474, §16.2.6, #1931)
**Goal:** The cursor read-out of §11.2.4 ends with `· <n> nit`, the `nits_luminance` that `VideoSurface::pick()` (WI-2.435) already returns for the pointer position, so the status bar shows the luminance of the sample under the cursor on HDR and SDR content alike.
**Depends on:** WI-1.474, WI-2.435.
**Produces:** the nit tail in `app/qml/StatusBar.qml`, bound to `pick()` through the picture controller (`PictureHost::codeValues` keeps supplying the code values); a case in `app/tests/qml/tst_status_bar.qml`.
**Interface:** §11.2.4 cursor read-out; chapter 10 §10.2.6 `Pick.nits_luminance` (−1 when unavailable: the tail is then omitted). No public interface change.
**Steps:** 1. Route `pick()` for the hovered position. 2. Append `· <n> nit` (integer, rounded) when `nits_luminance ≥ 0`. 3. Test.
**Acceptance tests:** 1. Given `core/tests/data/hdr/hdr_pq.265` open with frame 2 selected and the cursor over (32, 24), When the status bar is read (`ui-test:StatusBar`), Then the read-out ends with the nit value `pick()` returns for that sample, and the tail is absent while `nits_luminance < 0`.
**Size:** S.
**Notes / pitfalls:** scheduled in M2.2 with WI-2.435; the app reads code values from the CPU copy and must not replace them with `pick()`'s (FR-PLN-002 wants the stored code values).

### WI-1.475 — Pinned probe: previous-frame value and difference (#1369)
**Goal:** The second half of FR-PLN-004: for the pinned position the Selection Info panel shows the current frame's Y/U/V values and the difference to the previous frame in the current order, frame n−1 in display or decode order (#1947, reviewer D). This WI shows the rows when that frame is the picture that was on screen before the shown one (a forward single step); after `←`, a seek or on the first frame it shows one muted line ("Previous frame: step forward (→) to compare") instead. Decoding frame n−1 on demand is WI-1.475b; FR-PLN-004 is met for its acceptance test with this WI and in full with WI-1.475b.
**Depends on:** WI-1.456, WI-1.468.
**Produces:** the previous-frame sample read in `app/src/picture_controller.cpp` over the WI-1.468 decode feed (the previous picture is kept while a probe is pinned); the `Δ` columns of the pinned-probe block in `app/qml/panels/SelectionInfoPanel.qml`; `app/tests/picture/test_pinned_probe_delta.cpp`.
**Interface:** §11.3.2 pixel probe, §11.3.9 Selection Info; FR-PLN-004.
**Steps:** 1. Keep the picture that went off screen while a probe is pinned, with its display and decode indices, and show the rows only when it is frame n−1 of the shown picture in the current order (decode index − 1 with the order toggle on Dec). 2. Read both samples at the pinned position (chroma per §6.2.2 siting). 3. Panel rows, and the muted placeholder line when no n−1 picture is kept. 4. Test.
**Acceptance tests:** 1. Given `syn_h264_gop60_1080p` with the probe pinned exactly on (1260, 780) on frame 10 (a sample that differs between neighbouring frames; (100, 100) is flat on every frame, accepted `spec-question` #1974), When the selection moves to frame 11, Then Selection Info shows frame 11's Y/U/V, frame 10's values and the signed, non-zero differences, equal to the `ovt dump --pixel 1260,780` values of both frames; with the order toggle on Dec the record also gives the values of decode index n−1 and checks that they differ from the shown frame's. 2. Given a pan, When the view moves, Then the pinned position and its values are unchanged. 3. Given the probe pinned on frame 11, When the selection steps back to frame 10 or seeks to frame 50, Then no Previous/Δ rows are shown and the placeholder line is, until the next forward single step (#1947).
**Size:** M.
**Notes / pitfalls:** added by #1369: pinning (WI-1.456) works but shows only current values. #1947 (reviewer D, 2026-12-30): a Δ against whatever was on screen before would compare unrelated frames after a seek, so it is never shown; one extra picture is held (about 3 MB at 1080p 8-bit 4:2:0).

### WI-1.475b — Pinned probe: decode frame n−1 on demand; probe block without analysis (follow-up to WI-1.475, §16.2.6, #1947, #1956)
**Goal:** While a probe is pinned, the Previous/Δ rows of FR-PLN-004 show after any navigation (`←`, a seek, `±10`), not only after a forward single step: the frame before the shown one in the current order is decoded for the purpose through the WI-1.468 decode feed, and the differences equal `ovt dump --pixel` of frames n and n−1. The probe block (pinned values, previous frame, Δ) shows in every Selection Info state, without analysis data and without a selected block, because FR-PLN-004 depends on neither (#1956).
**Depends on:** WI-1.475, WI-1.468.
**Produces:** the second feed request (frame n−1 next to the shown one, with its own cancel/replace rules) in `app/src/picture_controller.cpp` and `app/src/picture_decode_feed.{h,cpp}`, the pending state of the rows while that decode runs; `probe_text_` built in `app/src/models/selection_info_model.cpp` whenever the probe is pinned with a `probePinned` flag, and the probe block of `app/qml/panels/SelectionInfoPanel.qml` moved out of the `ready` column (#1956); `app/tests/picture/test_pinned_probe_prev_decode.cpp`, a model test with a pinned probe and no analysis, and a QML test per state.
**Interface:** §11.3.2 pixel probe, §11.3.9 Selection Info; FR-PLN-004; WI-1.468 decode feed. No public interface change.
**Steps:** 1. Second feed request for frame n−1 in the current order (display or decode) while pinned; replaced on every frame change, cancelled on unpin. 2. Rows show the muted placeholder while the decode is pending and the values once it lands. 3. Probe block independent of the panel state (#1956). 4. Test with back-steps and seeks.
**Acceptance tests:** 1. Given `syn_h264_gop60_1080p` with the probe pinned exactly on (1260, 780) on frame 11 (#1974), When the selection steps back to frame 10 and then seeks to frame 50, Then after each move Selection Info shows the shown frame's Y/U/V, frame n−1's values and the signed, non-zero differences, equal to the `ovt dump --pixel 1260,780` values of both frames (display order); with the order toggle on Dec the same holds for decode index − 1, and the record gives those values too and checks that they differ from the shown frame's (a move where they do not differ is replaced by one where they do). 2. Given the probe unpinned, When a frame changes, Then no second decode is requested. 3. Given a file without analysis data and no block selected, When a probe is pinned and the selection steps forward, Then Selection Info shows the pinned values, the previous frame's values and the Δ rows under its empty or "Analysis pending" text (#1956).
**Size:** M.
**Notes / pitfalls:** about one extra frame decode per step and seek while pinned, on top of the GOP-local work; keep the shown picture's request first in the feed.

### WI-1.476 — Translations (part a, §16.2.6, PR #2134; #1369)
**Goal:** FR-GUI-023 and §11.6 rule 8: every user-visible string in `qsTr()` with disambiguation contexts, catalogues `app/i18n/ovt-studio_*.ts` (English source and a pseudo-locale), and language switching from Settings without restart. **Split (§16.2.6, PR #2134):** part a (this block) = the runtime switch (`Translator` singleton following `general.language`, one `QTranslator` swap and `QQmlEngine::retranslate()`), the catalogues and their build integration, and the `lupdate` freshness check for the strings that are already `qsTr`; WI-1.476b = the `qsTr` sweep of `app/qml/`, the literal-text lint (a string without `qsTr` fails), the menu and panel titles re-evaluating on a language change, and the move of the English and pseudo catalogues from the tree to the build (`spec-question` #2139, option A: `app/i18n/` holds only catalogues written by people). Part a keeps `app/i18n/ovt-studio_en.ts` and `app/i18n/ovt-studio_pseudo.ts` committed. Both parts stay in M1.4 (first-release item). WI-1.476 is Done only when both are.
**Depends on:** WI-1.450, WI-1.466.
**Produces:** `app/i18n/ovt-studio_en.ts`, `app/i18n/ovt-studio_pseudo.ts`, `qt_add_lrelease` and the embedded catalogues in `app/CMakeLists.txt`, `app/src/translator.{h,cpp}` (the `QTranslator` swap on the Settings language change, retranslation through the QML engine), `app/tests/qml/tst_i18n.qml`, `tools/i18n.py` (`update`, `check`, `check --lupdate`) with the `ovt_i18n_catalogues_fresh` CTest entry and the `check-i18n` pre-commit hook, `docs/dev/translations.md`; the `qsTr` sweep of `app/qml/` and the literal-text lint are WI-1.476b.
**Interface:** §11.6 rule 8, §11.2.5 Preferences ▸ General (language); FR-GUI-023.
**Steps:** 1. Catalogues and build integration. 2. Runtime switch. 3. Pseudo-locale test and freshness check. (The `qsTr` sweep is WI-1.476b step 1.)
**Acceptance tests:** 1. Given the pseudo-locale selected in Preferences, When the setting is applied, Then the strings already in `qsTr` (the Preferences title, group names and the Language row) show the pseudo-localised text without restart, and a start-up with the stored language applies it (`tst_i18n`, `ovt_studio_self_test_pseudo`); "every menu title and panel title" is WI-1.476b acceptance test 1. 2. Given the tree, When the `lupdate` freshness check runs, Then no untranslated or obsolete entry (`ovt_i18n_catalogues_fresh`, `check-i18n`); "a string without `qsTr` fails" is WI-1.476b acceptance test 2.
**Size:** M.
**Notes / pitfalls:** added by #1369: no `app/i18n/` existed; `PreferencesDialog.qml` already stores a language. Collides with #1277, #1280 and #1346 in `app/CMakeLists.txt`. With `en` no translator is installed, so English start-up, goldens and screenshots are byte-identical; Android stays English until a follow-up (no `QQmlApplicationEngine` in the QtQuickView path).

### WI-1.476b — Translations: the `qsTr` sweep and the literal-text lint (part b of WI-1.476, §16.2.6, PR #2134)
**Goal:** every user-visible string of `app/qml/` in `qsTr()` with disambiguation contexts, a lint that fails on a literal user-visible string without `qsTr`, and menu titles (`Actions.qml`) and panel titles (`DockModel::panelTitle`) re-evaluating on a language change, so that WI-1.476 acceptance test 1 holds for every menu and panel title.
**Depends on:** WI-1.476.
**Produces:** the `qsTr` sweep of `app/qml/`, the literal-text lint in `tools/i18n.py` (run by `check-i18n` and the `lint` job), the menu and panel title bindings; and, per `spec-question` #2139 (option A): `app/i18n/README.md` (how a translator starts a human catalogue, until one exists), `tools/i18n.py` extraction, the pseudo-locale and the freshness check, `qt_add_lrelease` of the generated English and pseudo catalogues in `app/CMakeLists.txt` (`app/i18n/ovt-studio_en.ts` and `app/i18n/ovt-studio_pseudo.ts` are deleted and generated in the build tree; `app/i18n/` holds only `ovt-studio_<locale>.ts` written by people), and the `lupdate` freshness test in CTest.
**Interface:** §11.6 rule 8; FR-GUI-023; WI-1.476's `Translator` and catalogues.
**Steps:** 1. `qsTr` sweep, after the open Studio PRs have merged. 2. Menu and panel titles as bindings that retranslate. 3. Literal-text lint. 4. Generate the English and pseudo catalogues in the build tree, delete the committed ones, and add the `lupdate` freshness test to CTest (#2139).
**Acceptance tests:** 1. Given the pseudo-locale selected in Preferences, When the setting is applied, Then every menu title and panel title shows the pseudo-localised text without restart. 2. Given the tree, When the freshness test runs, Then `lupdate` reports no warning, every committed human catalogue has no untranslated or obsolete entry, and a string without `qsTr` fails it. 3. Given a QML file with a user-visible string literal outside `qsTr`, When the lint runs, Then it fails naming the file and line, and the tree as committed passes.
**Size:** S.
**Notes / pitfalls:** every open Studio PR that adds a `qsTr` string turns `check-i18n` red until it runs `python3 tools/i18n.py update`; merge order is the coordinator's. #2139: the fast CTest runs the pinned `lupdate` over `app/qml` and `app/src` and fails on any extraction warning, an unwrapped literal and a committed human catalogue that is not fresh; in CI it fails, not skips, when `lupdate` or LinguistTools is missing. The Android host build already runs Python at build time (`cmake/OvtFlatBuffers.cmake`, `OvtNotices.cmake`, `OvtThirdPartyCommon.cmake` require `Python3 3.11`), so no fallback is needed.

### WI-1.132b — Picture panel and stream session for Y4M and raw input (part b, §16.2.6, #1774)
**Goal:** The app opens a stream session for a `y4m` file at once and for a headerless `raw` file once the FR-CNT-105 format dialog has supplied its format, so that the Picture panel shows frame 0 of uncompressed input through WI-1.132's raw decoder (today `StreamSessions` is "one per readable, non-raw file" and the panel shows only the loading text, #1771). Part b of the #1774 ruling (Fable reviewer); the Android instrumented tests, whose fixtures are Y4M, wait for this part.
**Depends on:** WI-1.132, WI-1.229.
**Produces:** `StreamSessions` rule change (`app/src/stream_session.cpp`; accepted `spec-question` #2048), the raw-format hand-off from the dialog to the session, `PictureDecodeFeed` unchanged; host GUI test and an instrumented test.
**Interface:** §11.3 Picture panel; chapter 12 §12.3.9 (consumer only); §8.6.6 raw format. Depends on the #1771 fix (a bug, not a work item) so that a failed session shows its reason instead of the loading text.
**Steps:** 1. Session for `y4m`. 2. Session for `raw` after the dialog. 3. Tests on the host GUI lane and the CI emulator.
**Acceptance tests:** 1. Given `ovt-studio` with the one-frame Y4M file the WI-A.454 instrumented test writes, on the host GUI lane and on the CI emulator, When the file opens, Then the Picture panel shows frame 0 within the `bench_gui_open_first_frame` budget and the status bar reports no error. 2. Given a headerless `.yuv`, When opened, Then no session exists until the format dialog is confirmed, after which frame 0 is shown at the chosen parameters.
**Size:** S.
**Notes / pitfalls:** must not be folded into WI-1.132's PR. Reviewer D.

### Phase 2 — selection info, overlay modes, block samples, ref graph, statistics

### WI-2.480 — Analysis orchestration and `FrameAnalysisStore`
**Goal:** GUI-side LRU of `FrameAnalysis` per frame with GOP-local analysis jobs and the "analysis pending" affordance.
**Depends on:** WI-2.150, WI-2.151, WI-2.152 (plugin host and analysis session), WI-1.453.
**Produces:** `app/src/models/frame_analysis_store.{h,cpp}`, `app/qml/controls/AnalysisPendingBand.qml`, `app/tests/models/test_frame_analysis_store.cpp`.
**Interface:** `FrameAnalysisStore { request(FrameId), get(FrameId) -> const FrameAnalysis*, cancelAll() }`; signal `arrived(FrameId)`. The store is bound to its stream through its `FrameAnalyzer` (the `ovt_Analysis` session) at construction, so `request` takes the frame only; WI-2.489 constructs one store per stream (#932).
**Steps:** 1. Request/cancel per frame; coalesce scrub requests (200 ms). 2. LRU 64 grids (§0.7.3). 3. Pending band + ETA. 4. Auto-analyse preference.
**Acceptance tests:** 1. Given a file open, When 30 frames are sought in rapid succession, Then at most 2 analysis jobs are started (last two). 2. Given an unanalysed frame, When `A` is pressed, Then the band shows progress and disappears when the FlatBuffer arrives.
**Size:** M.
**Notes / pitfalls:** the store is per stream (A and B have separate stores in Dual view, WI-2.489); the LRU cap counts grids, not frames. `AnalysisHost::attach()` is called by the file-open chain of WI-2.490 (#941); until then the band is hidden and `A` is disabled.

### WI-2.481 — Overlay modes F1–F12, toggles, Legend panel
**Goal:** §11.4.2 presets → `OverlayConfig`; §11.3.3 Legend.
**Depends on:** WI-2.480, WI-2.431, WI-2.432, WI-2.433, WI-2.434, WI-2.435, WI-2.436, WI-2.439.
**Produces:** `app/src/overlay_modes.{h,cpp}` (presets, toggles, the Legend data model), `app/tests/models/test_overlay_modes.cpp`; `app/qml/panels/LegendPanel.qml` moved to WI-2.481d (§16.2.6 size cap, PR #1036).
**Interface:** §11.4.2 table → `OverlayConfig` (chapter 10 §10.2.3); `ovt_render_legend`.
**Steps:** 1. Preset table. 2. Letter toggles with per-mode persistence. 3. Legend data model bound to `ovt_render_legend` (the `LegendPanel.qml` view with its shell, CMake and accessibility lines is WI-2.481d). 4. Highlight-class hover (app-side state; `OverlayConfig::highlight_class` and the render-side dimming are WI-2.431b, landed in PR #1123, #1034). The `K` toggle sets `OverlayModes.cvdPalette`; the render side of `OverlayConfig::cvd_palette` (chapter 10 §10.2.5) is WI-2.481c.
**Acceptance tests:** 1. Given an analysed frame, When `F3` then `M` are pressed, Then `layers` has no `Mv*` bits, and When `M` is pressed again, Then they are restored. 2. Given an analysed HEVC or AV1 frame, When `F5` is pressed, Then the legend shows the QP gradient 0–51 for HEVC and 0–255 for AV1.
**Size:** M.
**Notes / pitfalls:** presets are data, not code paths; a mode the plugin cannot serve shows "n/a (plugin)" instead of an empty picture, both when the loaded plugin lacks the fields and when no analysis plugin serves the stream's codec at all (§11.3.2 no-analysis-plugin state, #1623: `OverlayModes` learns the `StreamSession` open result; the implementing PR carries `SPEC-ASSUMPTION(#1623)` and tests the no-plugin registry: needs-analysis modes read "n/a (plugin)" with the reason and modes 11–12 do not, no pending band, exactly one Warning `DEC-PLUGIN-0001` row after several frame steps and mode switches, **A** shows the status message and starts nothing, and the pending → analysed path with the plugin present is unchanged). This WI ends at `OverlayConfig`: handing `OverlayModes.config()` and the current frame's `FrameAnalysis` to `PictureHost` so the presets draw is WI-2.481b (#1052); until it lands F1–F10 select a preset and a legend but the picture shows no block overlays. **Size-cap split (PR #1036 comment 7669815241, §16.2.6, coordinator ruling 2026-12-13):** the render-side `cvd_palette` change is WI-2.481c and `LegendPanel.qml` (view, `overlay_legend` shell registration, CMake and accessibility scan entry) is WI-2.481d; the Legend data model, acceptance tests 1 and 2, the corpus tests and the pending Mini record stay here. WI-2.481 is Done when parts c and d are too; WI-2.481b (#1052) is the separate plumbing gap WI.

### WI-2.481b — Picture overlay plumbing: `OverlayModes.config()` and `FrameAnalysis` to `PictureHost` (follow-up to WI-2.481)
**Goal:** Close the gap #1052 found: `PictureHost` takes `OverlayModes.config()` and `FrameAnalysisStore::get(frame)` for the frame on screen, builds the `OverlaySet` through `OverlayBuilder` (cache of WI-2.437), merges its own draw-time fields (probe, selection, hover, `highlight_class`) and calls `VideoSurface::set_overlays`; shows the §11.3.2 "analysis pending" state while the `FrameAnalysis` is missing.
**Depends on:** WI-2.481, WI-2.480, WI-2.490, WI-1.405, WI-2.437.
**Produces:** overlay wiring in `app/src/picture_host.cpp` (drops its "No FrameAnalysis reaches the Picture panel yet" note), `app/tests/models/test_picture_overlays.cpp`.
**Interface:** §11.2 Picture panel data source; chapter 10 §10.2.5 `OverlayBuilder`/`OverlayConfig`; WI-2.480 `FrameAnalysisStore::get`/`arrived`; WI-2.481 `OverlayModes.config()`.
**Steps:** 1. Subscribe to `OverlayModes` config changes and `FrameAnalysisStore::arrived` for the on-screen `FrameId`. 2. On either, `request(frame)` when missing (pending band) else build + `set_overlays`; the host's draw-time fields are merged after the build so they never enter the cache key. 3. Clear overlays on frame change until the new frame's analysis is present (keep the picture). 4. Tests with a fake store and a recorded `set_overlays` call.
**Acceptance tests:** 1. Given an analysed frame and `F3` pressed, When the frame is shown, Then `VideoSurface::set_overlays` receives a set whose `OverlayConfig` equals `OverlayModes.config()` with the host's probe/selection fields merged (`test_picture_overlays`). 2. Given a frame whose `FrameAnalysis` is missing, When an overlay mode is active, Then the "analysis pending" band of §11.3.2 shows, `request(frame)` is issued once, and the overlays appear on `arrived(frame)` without a further user action. 3. Given overlays shown, When `F11` (Plain picture, §11.4.2) is pressed, Then `set_overlays` is called with an empty set within one frame (#1102: F1 is Coding flow per FR-GUI-008; the earlier `F1` here was a slip).
**Size:** M.
**Notes / pitfalls:** a gap WI, not a split: WI-2.481 keeps its scope (presets, toggles, Legend data model, model bindings) and its acceptance tests (ruling on #1052, 2026-12-13); the size-cap parts of WI-2.481 are WI-2.481c and WI-2.481d below. Dual view (WI-2.489) repeats this per `PictureHost`.

### WI-2.481c — Render-side `cvd_palette`: palette and halo rebuild, cache key (follow-up to WI-2.481, §16.2.6)
**Goal:** The render half of the `K` toggle: `OverlayConfig::cvd_palette` at its §10.2.5 position, the colour-vision-deficiency palette and halo textures rebuilt from it, the WI-2.437 cache key covering it, and `cfg.cvd_palette = cvd_;` in `OverlayModes::config()`.
**Depends on:** WI-2.481, WI-2.437.
**Produces:** `render/src/overlay/` palette/halo build from `cvd_palette`, cache-key change in `render/src/overlay/overlay_cache.cpp`, the `config()` line in `app/src/overlay_modes.cpp`, test in `render/tests/test_overlay_cache.cpp` (patch `wi-2481b-render-cvd-palette.patch` of PR #1036).
**Interface:** chapter 10 §10.2.5 `OverlayConfig::cvd_palette`; WI-2.437 cache key (`cvd_palette` is a key field, #1034).
**Steps:** 1. Field and palette/halo rebuild. 2. Cache key. 3. `config()` wiring. 4. Cache test.
**Acceptance tests:** 1. Given a built overlay set, When `cvd_palette` is switched, Then the next build is a WI-2.437 cache miss and switching back is a hit (`test_overlay_cache`).
**Size:** S.
**Notes / pitfalls:** part c of the WI-2.481 size-cap split (PR #1036 comment 7669815241), not a narrowing; parts c and d may land as one PR when the size allows.

### WI-2.481d — Legend panel view (`LegendPanel.qml`) and its accessibility scan (follow-up to WI-2.481, §16.2.6)
**Goal:** `LegendPanel.qml` over WI-2.481's Legend data model (`legend()`, `gradient()`), its `overlay_legend` shell registration, CMake entry and the 48 dp accessibility scan entry.
**Depends on:** WI-2.481.
**Produces:** `app/qml/panels/LegendPanel.qml`, shell registration, CMake and accessibility-scan entries (patch `wi-2481c-legend-panel.patch` of PR #1036).
**Interface:** §11.3.3 Legend panel; WI-2.481 Legend data model; chapter 11 accessibility scan.
**Steps:** 1. Panel QML bound to the model. 2. Shell registration and CMake. 3. Accessibility scan entry.
**Acceptance tests:** 1. Given the Legend panel registered, When the 48 dp accessibility scan runs, Then every interactive element of `LegendPanel.qml` passes and the panel lists every row of the Legend data model in order with its colour swatch and label.
**Size:** S.
**Notes / pitfalls:** part d of the WI-2.481 size-cap split (PR #1036 comment 7669815241), not a narrowing; acceptance test 2 of WI-2.481 (legend content) stays with the model in WI-2.481.

### WI-2.481e — Overlay modes without an analysis plugin: the §11.3.2 no-analysis-plugin state (follow-up to WI-2.481, §16.2.6, #1623)
**Goal:** `OverlayModes::legendState()` knows only "has a `FrameAnalysis` for this frame", so with no analysis plugin for the codec (the Android APK today, a desktop build without the plugin) every needs-analysis mode shows the pending band and "press A" for an action that is greyed out (#1623, Pixel Fold record). Implement the §11.3.2 **no analysis plugin** state: `OverlayModes` learns the `StreamSession` open result (`ovt_analysis_open` failed with `OVT_E_UNSUPPORTED`, `DEC-PLUGIN-0001`, or a plugin that failed to load with its own code), the needs-analysis modes read "n/a (plugin)" with the reason in the Mode list and the Legend, no band, the Analyse actions carry the reason and **A** shows it once in the status bar, and Diagnostics gets one Warning `DEC-PLUGIN-0001` row per stream.
**Depends on:** WI-2.481.
**Produces:** the state in `app/src/overlay_modes.cpp` and `StreamSession` (`app/src/stream_session.cpp`), the Analyse action tooltips and the status-bar message, the PictureView band condition, the Diagnostics row; tests in `app/tests/`; the `SPEC-ASSUMPTION(#1623)` markers removed once the amendment has merged.
**Interface:** §11.3.2 no-analysis-plugin state and Legend States; §11.2.4 status bar; chapter 7 §7.10 `DEC-PLUGIN-0001` (Warning here). App side only: no public header, schema or CLI change.
**Steps:** 1. Open-result plumbing from `StreamSession` to `OverlayModes`. 2. Mode list and Legend text, precedence over "n/a (renderer)". 3. Band, Analyse actions and **A**. 4. Diagnostics row once per stream. 5. Tests.
**Acceptance tests** (Reviewer C ruling on #1623, item 5; app tests with a registry that has no plugin for the codec): 1. Given the no-plugin registry and an H.264 stream, When F5 is chosen, Then every needs-analysis mode reads "n/a (plugin)" with the reason "No analysis plugin for H.264 is installed" (accessible name "…, unavailable") and modes 11 and 12 do not, and the pending band is not shown. 2. Given several frame steps and mode switches on that stream, Then `DiagnosticsModel` holds exactly one Warning `DEC-PLUGIN-0001` row for it (`decoder plugin not installed (h264)`), and a compare B stream gets its own. 3. Given **A** pressed, Then the status bar shows the reason once and no analysis starts. 4. Given the plugin present, Then the existing pending → analysed path is unchanged. On Android, the Fold record of #1611 may note that the state reads correctly (manual check, not a gate).
**Size:** S.
**Notes / pitfalls:** evaluated when the stream opens; a plugin installed later (WI-0.053 codec packs, WI-A.410) applies at the next open, no live rescan. The core `ovt::log` Warn line stays in the Log tab; the Diagnostics row is the app's own, added once; the monitor window adds nothing (#1533, #1611). Not part of WI-A.408c (#1611).

### WI-2.482 — Selection Info panel with reflection-based extension display and level cycling
**Goal:** §11.3.9.
**Depends on:** WI-2.480, WI-0.083 (`ovt_model.bfbs` resource).
**Produces:** `app/src/models/selection_info_model.{h,cpp}`, `app/src/fb_reflection.{h,cpp}`, `app/qml/panels/SelectionInfoPanel.qml`, `app/tests/models/test_selection_info_model.cpp`.
**Interface:** §11.3.9 sections; `SelectionModel.level` cycle rule (first click → level 0).
**Steps:** 1. Cycle chains per codec. 2. Cell/Block/ext/MV sections. 3. Reflection decode of `ext` by `ext_type`. 4. Probe section. 5. Follow-MV action.
**Acceptance tests:** 1. Given an analysed frame of `syn_h265_gop60_1080p`, When a CU is selected, Then every `HevcCu` schema field appears with its name and value (part b, WI-2.482b). 2. (part b) Given no selection, When the same point is clicked three times, Then `level` reads 0, 1, 2 and the breadcrumb header reads CTU, CU, PU in turn; a fourth click reads TU and a fifth wraps to CTU. 3. (part a) Given the `ovt_model.bfbs` resource, When a `Block.ext` `HevcCu` table is decoded through reflection, Then every `HevcCu` field appears with its schema name and value, in schema order (`test_fb_reflection`).
**Size:** M.
**Notes / pitfalls:** reflection uses the `ovt_model.bfbs` resource of WI-0.083, so new `ext` tables appear without GUI changes. The *Explain* context entry (§11.3.9) opens WI-1.467's `SpecRefPopup` and is enabled only when the ext-table row carries a `spec_ref` (#886; the `spec_ref` schema attribute, #1032). The WI is split per §16.2.6: part a (PR #1041) the reflection decode of `Block.ext` (`app/src/fb_reflection.{h,cpp}`, step 3) and acceptance test 3; part b (WI-2.482b, below) `SelectionInfoModel`, the panel, the cycle chains, the probe row and Follow-MV (steps 1, 2, 4, 5), acceptance tests 1 and 2; WI-2.482 is Done only when both parts are.

### WI-2.482b — Selection Info panel: model, panel, cycle chains and probe (follow-up to WI-2.482, §16.2.6)
**Goal:** The §11.3.9 panel on top of part a's reflection decoder: `SelectionInfoModel`, `SelectionInfoPanel.qml`, the per-codec cycle chains with the #1032 chain construction, the Pixel probe row from `Pick`, and the Follow-MV action.
**Depends on:** WI-2.482 (part a), WI-2.480, WI-0.083.
**Produces:** `app/src/models/selection_info_model.{h,cpp}`, `app/qml/panels/SelectionInfoPanel.qml`, `app/tests/models/test_selection_info_model.cpp`.
**Interface:** §11.3.9 sections, chain construction and Pixel probe row; `SelectionModel.level` cycle rule (first click → level 0); part a's `fb_reflection.h`.
**Steps:** 1. Cycle chains per codec (§11.3.9 chain construction). 2. Cell/Block/ext/MV sections over part a's rows. 3. Probe section from `Pick` (read-out text until the host exposes `Pick`). 4. Follow-MV action. 5. Explain entry disabled while no field carries `spec_ref`.
**Acceptance tests:** 1. Given an analysed frame of `syn_h265_gop60_1080p`, When a CU is selected, Then the HevcCu (ext) section shows every row part a decodes, in schema order (WI-2.482 acceptance test 1). 2. Given no selection, When the same point is clicked three times, Then `level` reads 0, 1, 2 and the breadcrumb header reads CTU, CU, PU in turn; a fourth click reads TU and a fifth wraps to CTU (WI-2.482 acceptance test 2). 3. Given a pinned probe, When the panel shows the Pixel probe row, Then its text equals the status-bar read-out for the same pixel.
**Size:** M.
**Notes / pitfalls:** part b of a split, not a narrowing: WI-2.482 is Done only when both parts are (coordinator ruling 2026-12-12, PR #1041); the panel computes no codec or colour data itself (FR-GUI-101).

### WI-2.483 — Block Samples panel
**Goal:** §11.3.10.
**Depends on:** WI-2.482, WI-2.523 (`ovt_analysis_plane`), WI-2.158, WI-2.166 (plane export by the plugins).
**Produces:** `app/src/models/block_grid_model.{h,cpp}`, `app/qml/panels/BlockSamplesPanel.qml`, `app/tests/models/test_block_grid_model.cpp`.
**Interface:** §11.3.10; `ovt_analysis_plane` (`PlaneStage`).
**Steps:** 1. Grid model over plane blobs. 2. Stage/plane combos. 3. Hex/dec and signed display. 4. Compare-with-B column.
**Acceptance tests:** 1. Given a 32×32 CU selected, When the Residual stage is chosen, Then the grid shows 1024 signed values equal to the plane blob at the rect (test reads the blob directly). 2. Given that grid, When the hex toggle is set, Then values render as `0x…`.
**Size:** M.
**Notes / pitfalls:** residual values are signed; mid-grey = 0 only in the Picture, the grid shows raw signed integers. The panel and `BlockGridModel` work on whatever planes the analysis carries (tested with in-memory planes); choosing `plane_stage_mask` so that the application exports planes at all is WI-2.483b (#1082).

### WI-2.483b — Block Samples: `plane_stage_mask` wiring (follow-up to WI-2.483, §16.2.6)
**Goal:** Make the application request planes per §11.3.10 "Plane requests": `CoreFrameAnalyzer` passes all seven `PlaneStage` bits while the Block Samples panel is open and 0 otherwise, and the panel's Analyse action re-analyses the selected frame (#1082).
**Depends on:** WI-2.483, WI-2.480.
**Produces:** mask plumbing in `app/src/models/frame_analysis_store.{h,cpp}` (`FrameAnalysisStore::setPlaneStageMask(uint32_t)`, applied to the next request; a re-request of a frame whose record lacks the requested planes replaces it), the Analyse action and open/closed binding in `app/qml/panels/BlockSamplesPanel.qml`, tests in `app/tests/models/test_frame_analysis_store.cpp`.
**Interface:** §11.3.10, §11.10 (WI-2.480 `FrameAnalysisStore`); no public header, schema or ABI change.
**Steps:** 1. Mask setter on the store, default 0. 2. Panel visibility → mask (all seven bits open, 0 closed). 3. Analyse action re-requests the selected frame. 4. Tests.
**Acceptance tests:** 1. Given the Block Samples panel closed, When a frame is analysed, Then the request carries `plane_stage_mask = 0` and the record has no planes. 2. Given the panel open and Analyse pressed on the selected frame, When the analysis arrives, Then the request carried all seven `PlaneStage` bits and the stage tabs follow `ovt_AnalysisCaps.plane_stages` (the plugin's intersection). 3. Given the panel closed again, When the next frame is analysed, Then the request carries 0 again (planes that still arrive under the plugin's standing request of §7.5.3 are tolerated).
**Size:** S.
**Notes / pitfalls:** a follow-up, not a narrowing: WI-2.483 is complete at the panel-and-model scope (PR #1083). Dual view (WI-2.489) has one store per stream; both get the mask. The plugin treats a mask as a standing request for later pictures (§7.5.3), so the store must not assume an earlier record gained planes.

### WI-2.484 — Reference / GOP graph panel
**Goal:** §11.3.11.
**Depends on:** WI-1.455.
**Produces:** `app/src/items/ref_graph.{h,cpp}`, `app/qml/panels/RefGraphPanel.qml`, `app/tests/models/test_ref_graph_layout.cpp`.
**Interface:** §11.3.11; `StreamIndex.frames[].declared_refs`, `temporal_id`.
**Steps:** 1. Layout by temporal id. 2. Arrows. 3. DPB view. 4. Click navigation.
**Acceptance tests:** 1. Given `syn_h265_bpyramid` (chapter 14 §14.3.3 recipe 43) — until the H.265 indexer (WI-1.115, WI-1.121) produces its `StreamIndex` and the GUI tests have a corpus loader, an in-memory `StreamIndex` of the same shape (GOP 8, decode-order POC 0 8 4 2 1 3 6 5 7, temporal ids 0..3, HEVC-style references); the WI that completes the indexer or adds the loader swaps in the real fixture and `tests/corpora/bpyramid_edges.json` (#457, owner OK 2026-11-14) —, When the Reference graph panel opens, Then rows by temporal id match `temporal_id` and arrows equal `declared_refs`. 2. Given the same fixture, When a node is clicked, Then `Selection.frame` changes to that node's frame.
**Size:** M.
**Notes / pitfalls:** `declared_refs` come from the index (headers), not from decoded data; mark frames whose refs are unknown.

### WI-2.485 — Statistics panel (Qt Graphs 2D)
**Goal:** §11.3.12.
**Split (§16.2.6, PR #948 merged; part b PR #970):** part a (this block) delivers the aggregator, the Frame/Selection/Range scopes with incremental analysis, the table panel and the CSV export; part b (WI-2.485b, below) delivers the Qt Graphs 2D charts (`StatisticsCharts.qml`, the `OVT_STUDIO_GRAPHS` CMake switch for Qt ≥ 6.8, the chart loader and the Bar/Pie combo). Both parts test AT1 and AT2 on in-memory `FrameAnalysis` buffers of the `syn_h265_gop60_1080p` shape (480 × 270 cells) with a fake analyzer until the file-open chain of WI-2.490 (#941) exists; AT2's chart half is part b's.
**Depends on:** WI-2.480.
**Produces:** `app/src/models/stats_aggregator.{h,cpp}`, `app/qml/panels/StatisticsPanel.qml`, `app/tests/models/test_stats_aggregator.cpp`.
**Interface:** §11.3.12; scope {Frame, Range, Selection}; CSV via the §12.2.20 writer (WI-2.524 part a; the WI-0.089 YUView CSV was the stopgap until then, #1288).
**Steps:** 1. Aggregator over `FrameAnalysis` grids. 2. Charts (Qt Graphs 2D). 3. Scope handling and incremental analysis. 4. Export.
**Acceptance tests:** 1. Given an analysed frame of `syn_h265_gop60_1080p`, When the Statistics panel shows it, Then "Pred kind by area" percentages equal the per-cell counts/total (unit test). 2. Given 10 frames of which 4 are unanalysed, When the scope is set to Range over them, Then analysis jobs run and the table (part a) and the chart (part b) update incrementally.
**Size:** M.
**Notes / pitfalls:** percentages are by area (cells), not by block count, unless the chart says so. "Count" is the number of leaf blocks, each counted once at its first cell in raster order with that cell's class.

### WI-2.485b — Statistics panel charts (Qt Graphs 2D) (follow-up to WI-2.485, §16.2.6)
**Goal:** The Qt Graphs 2D charts of §11.3.12 over the aggregator of part a: `StatisticsCharts.qml`, the `OVT_STUDIO_GRAPHS` CMake switch (Qt ≥ 6.8; the table stays the fallback below it), the chart loader and the Bar/Pie combo.
**Depends on:** WI-2.485 (part a).
**Produces:** `app/qml/panels/StatisticsCharts.qml`, the `OVT_STUDIO_GRAPHS` option in `app/CMakeLists.txt`, the chart loader in `app/qml/panels/StatisticsPanel.qml`, `app/tests/qml/tst_statistics_charts.qml`.
**Interface:** §11.3.12 charts; `StatsAggregator` series of part a.
**Steps:** 1. Chart loader behind `OVT_STUDIO_GRAPHS`. 2. Bar and Pie series bound to the aggregator. 3. Incremental refresh on `framesAnalysed`. 4. QML tests and the §11.6 screenshot scene.
**Acceptance tests:** 1. Given an analysed frame, When the Statistics panel shows the "Pred kind by area" chart, Then the bar values equal the aggregator's percentages (QML test over the in-memory buffers until WI-2.490). 2. The chart half of WI-2.485 AT2: given 10 frames of which 4 are unanalysed, When the scope is Range, Then the chart updates after each arrival.
**Size:** S.
**Notes / pitfalls:** part b of a split, not a narrowing: WI-2.485 is Done only when both parts are (#948, coordinator ruling 2026-12-01).

### WI-2.486 — Compare modes UI and B-side selection
**Goal:** Compare combo, divider drag, gain, A/B swap, `SelectionB`, memory snapshot ("Set as B").
**Depends on:** WI-1.410, WI-1.456.
**Produces:** `app/src/compare_controller.{h,cpp}`, QML in `app/qml/panels/PicturePanel.qml`, `app/tests/scripts/test_compare_modes.py`.
**Interface:** `CompareMode` (chapter 10 §10.2.4); `SelectionB` (§11.4.1).
**Steps:** 1. Mode cycling and combo. 2. Divider/alpha/gain controls. 3. `SelectionB` derivation including the manual-offset rule (§11.4.1). 4. Memory snapshot. 5. "Find first mismatch" toolbar action (FR-PLN-009): run the core compare job (chapter 9 §9.3.3) as a cancellable job, post `VQ-DIFF-0001`, and jump to the frame with the probe pinned at (x, y).
**Acceptance tests:** 1. Given A and B open, When `C` is pressed 6 times, Then modes cycle in the documented order (script). 2. Given Split mode, When the divider is dragged to 25 %, Then `CompareMode.split_position == 0.25 ± 0.01`. 3. Given `src_1080p_8bit` as A and `syn_metrics_1080p_bitflip_f37` as B (chapter 14 §14.3.3 recipe 52), When "Find first mismatch" runs, Then `VQ-DIFF-0001` reports frame 37, plane Y, (611, 203) with the values recorded in `tests/corpora/compare_expected.json`, `Selection.frame.display_index == 37` and the probe is pinned at (611, 203). 4. Given a manual offset of +3 and B shorter than A by 2 frames, When A's last frame is selected, Then `SelectionB` is empty and Selection Info's B column shows `—`.
**Size:** M.
**Notes / pitfalls:** compare modes are single-surface only; entering Dual view (WI-2.489) resets the mode to `Single`. Deferred from this WI (#1121): `CompareController::setFileB` (B from a second open file) and the `aFrameCount`/`bFrameCount` feed are WI-2.486b; until then `SelectionB` uses its fallback (the same display index, or the manual offset).

### WI-2.486b — Compare slot B from a second file: `CompareController::setFileB` (follow-up to WI-2.486, §16.2.6)
**Goal:** Wire `CompareController::setFileB` so slot B can be a second open file (reference/distorted first, §11.3.2), feed `aFrameCount`/`bFrameCount` from the two streams, and make `SelectionB` (§11.4.1) derive from B's own frame count and offset instead of its same-display-index fallback (#1121).
**Depends on:** WI-2.486, WI-2.490.
**Produces:** the `setFileB` path in `app/src/compare_controller.{h,cpp}`, the frame-count feed from `StreamSessions`, tests in `app/tests/models/test_compare_controller.cpp`.
**Interface:** WI-2.486 Interface line; `SelectionB` (§11.4.1); `StreamSessions` (WI-2.490).
**Steps:** 1. `setFileB(fileId)` and the active-file rule of §11.3.2. 2. `aFrameCount`/`bFrameCount` from the sessions. 3. `SelectionB` derivation uses them. 4. Tests.
**Acceptance tests:** 1. Given two files open with B shorter by 2 frames and a manual offset of +3, When A's last frame is selected, Then `SelectionB` is empty and Selection Info's B column shows `—` (WI-2.486 acceptance test 4, now against a real second file). 2. Given B set from a second file, When the active file is switched to B's file, Then B moves to the next other file or shares A (§11.3.2).
**Size:** S.
**Notes / pitfalls:** split out of WI-2.486 by #1121 (reviewer D): WI-2.486 and WI-2.489 both left `setFileB` unwired. Its tests used `setFileB(10)` or the memory snapshot, so nothing decodes file B into slot B on main (#1493): WI-2.486c and WI-2.486d.

### WI-2.486c — Compare slot B decoded from its file: feed, frame identity, exact pairs (follow-up to WI-2.486b, §16.2.6, #1493)
**Goal:** Slot B is decoded from file B. On main `PictureHost::set_picture_b` is reached only by "Set as B from memory" and `clearB`, so Side by side, both Splits, Overlay, Difference and Flicker show only A when B is a file, and after open `Selection.frameDisplayIndex` stays −1 so `SelectionB` is empty (#1493). Part c: the initial selection (§11.4.1), the B feed for a second file, slot-B frame identity, the paused/stepping exact-pair rule and the past-B's-end state of §11.3.2 Pair validity.
**Depends on:** WI-2.486b, WI-1.468, WI-1.469.
**Produces:** a slot-B mode of `PictureDecodeFeed` (`app/src/picture_decode_feed.{h,cpp}`: requests from `CompareController.bFrameIndex` (`selectionBChanged`) instead of `PictureController::frameWanted`, decoder = the session of `bFileId`, sink `PictureHost::set_picture_b`; empty `SelectionB` clears slot B; off while `bSource` is not `file`), its wiring in `app/qml/panels/PictureView.qml`, the slot-B identity in `PictureHost`, the initial-selection rule in `app/src/frame_navigator.cpp` or `stream_session.cpp`, tests in `app/tests/models/test_compare_feed_b.cpp` and `app/tests/qml/tst_compare_b.qml`.
**Interface:** §11.3.2 Compare modes and Pair validity; §11.4.1 `SelectionB` and Initial selection; `CompareController` (WI-2.486, WI-2.486b). No public header, schema or ABI change.
**Steps:** 1. Initial selection with origin `open`. 2. Slot-B feed and frame identity. 3. Exact-pair gating while paused or stepping; past-B's-end clears slot B. 4. Limit of this part: slot B is not decoded while A plays; when playback stops the feed requests `SelectionB`'s exact frame (the playing-pair rule with its "B not in step" marker is WI-2.486d). 5. Tests on two real files (the test IPC's `open <path> reference`, chapter 14 §14.10.3, opens B).
**Acceptance tests:** 1. Given `core/tests/data/container_stream/h264.mp4` as A and `core/tests/data/container_stream/hevc.mp4` as B, When both are open and nothing was stepped, Then `Selection.frame.display_index == 0` and `SelectionB` is frame 0. 2. Given the same files, When Compare mode is each of Side by side, Split H, Split V, Overlay, Difference and Flicker and the pair is exact, Then the host's slot B holds B's frame (its pixel hash equals B's decoded frame) and the Difference output is not all zero. 3. Given B shorter than A by 2 frames, When A's last frame is selected, Then slot B is empty, no difference picture is drawn and A is unchanged. 4. Given a step while B's decode is still pending, When Difference is shown, Then no difference picture is drawn and Selection Info B reads `—` until the pair is exact.
**Size:** M.
**Notes / pitfalls:** the initial selection happens before any playback, because Playback stops on a selection change it did not make; Reviewer D names the dependency as part a of WI-1.469, which has no separate §16.4 row, so the row depends on WI-1.469.

### WI-2.486d — Compare slot B: same-file B, playback lag marker, failure state (follow-up to WI-2.486c, §16.2.6, #1493)
**Goal:** Part d of the #1493 ruling: B as the same file as A through a second decoder instance from `StreamSession`, the "B not in step (frame N)" marker while playing, and the failure state (slot B cleared, "B: <code>" badge, no difference drawn) of §11.3.2 Pair validity; a different size keeps `RND-0010` and no scaling.
**Depends on:** WI-2.486b, WI-1.468, WI-1.469.
**Produces:** the second decoder instance in `app/src/stream_session.{h,cpp}` (closed with the session), the lag marker and failure badge in `app/qml/panels/PictureView.qml`, the compare status text for `RND-0010`, tests in `app/tests/models/test_compare_feed_b.cpp`.
**Interface:** §11.3.2 Pair validity; `StreamSession` (internal). No public header, schema or ABI change.
**Steps:** 1. Second decoder for same-file B. 2. Relax WI-2.486c's limit: B is decoded while A plays, each presented A frame paired with B's newest finished frame, the "B not in step (frame N)" marker whenever slot B's frame is not `SelectionB`'s, and the paused rule on stop. 3. Failure state and badge; size mismatch status. 4. Tests.
**Acceptance tests:** 1. Given playback of A, When B is a second file, Then A's presented and dropped counts equal those of a run without B (B never makes A wait). 2. Given B failing at frame N, When N is selected, Then slot B is empty and shows "B: <code>", and no difference is drawn. 3. Given B of a different bit depth or chroma format, When any compare mode is shown, Then it does not crash and no extra message is shown; given a different size, Then `RND-0010` is shown in the compare status and B is not scaled.
**Size:** M.
**Notes / pitfalls:** the §0.7.3 decoder cache limits apply per decoder; playback counts only A's pictures.

### WI-2.487 — Bookmarks & Comments panel
**Goal:** §11.3.17 with anchors and timeline markers.
**Depends on:** WI-1.454, WI-1.455.
**Produces:** `app/src/models/bookmarks_model.{h,cpp}`, `app/qml/panels/BookmarksPanel.qml`, `app/tests/models/test_bookmarks_model.cpp`.
**Interface:** §11.3.17; `.ovtproj` `bookmarks[]`/`comments[]`.
**Steps:** 1. Models over the project. 2. Anchors → `SelectionModel`. 3. Timeline markers. 4. Import/export.
**Acceptance tests:** 1. Given a comment anchored to a field, When clicked, Then Syntax and Hex select it. 2. Given three bookmarks, When `N` is pressed three times, Then bookmarks cycle in frame order.
**Size:** S.
**Notes / pitfalls:** anchors reference `decode_index`, which is stable across order toggles.

### WI-2.488 — Export menu (PNG/PGM/Y4M/CSV/JSON/unit bytes) (part a, §16.2.6, #1238)
**Goal:** File ▸ Export items wired to Chapter 10 exports and core exporters: Frame as PNG (SDR/HDR) listed and disabled with a reason until WI-2.488d, Statistics CSV (the panel's own core CSV exporter), Syntax as JSON and Container as JSON (`ovt_fb_to_json(pretty = 1)` of the current unit's `ovt_stream_unit_syntax` buffer, root `SyntaxNode`, and of `ovt_container_tree`, root `ContainerTree`; no §12.1.4 envelope), Selected Unit bytes; Plane as PGM/Y4M visible and disabled (tooltip "needs WI-2.488b"); Metrics CSV/JSON disabled until WI-3.450 step 6.
**Split (§16.2.6, #1238; PR #1248):** part a (this block) = steps 1–2 without the PictureHost path; WI-2.488b = `ovt_picture_export_plane` and the Plane export; WI-2.488c = Copy-as-JSON in every panel; WI-2.488d = Frame as PNG (SDR/HDR) through the PictureHost and the render thread, taking acceptance test 1 whole (Reviewer D on PR #1248, a relocation, not a narrowing); WI-2.488 is Done only when WI-2.488d merges; WI-2.492 = the Extract dialog and the FrameAnalysis/Diagnostics exports of FR-GUI-028; WI-2.524 owns `ovt stats` (§12.2.20) and the CLI-identical Statistics CSV. The FR-GUI-028 mapping of this row is partial.
**Depends on:** WI-1.412 (PNG export), WI-0.088 (JSON exporter), WI-0.089 (YUView CSV exporter), WI-1.508 (`ovt extract` unit bytes), WI-2.485.
**Produces:** `app/src/export_actions.{h,cpp}`, `app/qml/dialogs/ExportDialog.qml`, `app/tests/models/test_export_actions.cpp`.
**Interface:** File ▸ Export items (§11.2.3); core exporters (`ovt_render_export_png`, `ovt_fb_to_json`, the JSON/CSV exporters of WI-0.088/WI-0.089, `StatsAggregator::exportCsv` = the WI-0.089 YUView CSV until WI-2.524).
**Steps:** 1. Export dialog. 2. Per-item wiring.
**Acceptance tests:** 1. (Moved whole to WI-2.488d AT1, PR #1248.) 2. Given the Statistics panel, When File ▸ Export ▸ Statistics CSV runs, Then the file is byte-identical to the panel's own Export CSV of the same scope (the CLI-identity form of this test moved whole to WI-2.524 AT1, #1238).
**Size:** S.
**Notes / pitfalls:** the GUI never formats numbers for export itself; all exports call core exporters, and where an `ovt` subcommand writes the same record through the same exporter the files are byte-identical (`ovt syntax`/`ovt probe` write `result` through the CLI's streaming `fb_json` printer, so no byte guarantee there, #1238).

### WI-2.488b — Plane export: `ovt_picture_export_plane` and Export ▸ Plane as PGM/Y4M (part b of WI-2.488, §16.2.6, #1238)
**Goal:** Add `ovt_picture_export_plane(const ovt_Picture*, int plane, const char* format, const char* path)` to `ovt/decode.h` with exactly the §12.3.9 signature, exported per the `ovt_core.map` header rule; Y4M bytes follow the `ovt dump` rules of §12.2.6 (FFmpeg `yuv4mpeg` tags, `XCOLORRANGE=`, `XCSITING=`; one frame; `plane < 0` only), the header builder moves from `cli/src/output/y4m_writer.cpp` into core and the CLI calls it; PGM as chapter 10 §10.8 (`P5`, `maxval 2^bd−1`, big-endian when `bd > 8`); the Export ▸ Plane menu item is enabled.
**Depends on:** WI-2.488, WI-2.171c (`ovt_Picture`), WI-1.507.
**Produces:** `ovt_picture_export_plane` in `core/include/ovt/decode.h` and `core/src/decode/picture_export.cpp`, the Y4M header builder in core (`core/src/io/y4m_header.{h,cpp}`), compiled into `ovt_cli_lib` and used by `cli/src/cmd/dump.cpp` in place of a CLI-side writer (`cli/src/output/y4m_writer.{h,cpp}` has no separate copy once this lands, #1315), `core/tests/api/test_picture_export.cpp`, the enabled menu item in `app/src/export_actions.cpp`.
**Interface:** §12.3.9 `ovt_picture_export_plane` (public C header addition: Fable reviewer, check-in item); §12.2.6 Y4M header rules; §10.8 PGM.
**Steps:** 1. Move the Y4M header builder to core. 2. The entry point and its export. 3. Enable the menu item. 4. Tests.
**Acceptance tests:** 1. Given a 10-bit decoded frame, When plane 0 is exported as `pgm`, Then the file is the `P5` header plus the big-endian samples of the decoded plane. 2. Given the same frame, When exported as `y4m` with `plane = −1`, Then the bytes equal `ovt dump --frames <i> --container y4m -o` of that frame.
**Size:** S.
**Notes / pitfalls:** one builder for both paths is the point of the item; do not re-implement the tag table in the app. AT2 is byte-identical on streams without index timing (the Annex B seeds, where `ovt dump` also writes `F25:1`); on a timed stream only the `F` tag differs (#1315). PGM covers the plane's conformance window at the plane's own depth; statuses per the §12.3.9 comment (#1315).

### WI-2.488c — Copy-as-JSON in every panel (part c of WI-2.488, §16.2.6, #1238)
**Goal:** `Ctrl+Shift+C` in every built panel per the §11.3 common rule (f) (the 18 dock panels built before the Metrics panel; Metrics gets its `copyJson()` with WI-3.450, accepted `spec-question` #1967): JSON from `ovt_fb_to_json` of the focused record, or a `syntax_subtree_json`-style helper where the focused row is not a whole table. The focused row is the view's current row: the row last clicked or reached with the keyboard (§11.4), the first row when there is none. A panel without `copyJson()` (a placeholder) copies nothing and does not fail.
**Depends on:** WI-2.488, WI-0.088.
**Produces:** `app/src/copy_as_json.{h,cpp}`, the per-panel hooks, `app/tests/models/test_copy_as_json.cpp`.
**Interface:** §11.3 common rule (f); `ovt_fb_to_json` (WI-0.088).
**Steps:** 1. Shared helper. 2. Hook every built panel's focused row (`copyJson()` per panel, dispatched by `DockWorkspace` for the focused panel). 3. Test over all built panels.
**Acceptance tests:** 1. Given a focused row in every built panel, When `Ctrl+Shift+C` is pressed, Then the clipboard parses as JSON and round-trips through the record's schema, which means per kind of record (#1967): (a) a FlatBuffers record (Unit, FrameInfo, BoxNode, the syntax subtree, Block, Diagnostic, HdrMetadata, HrdTrace / HrdPoint for the Buffer panel) is the JSON of that table, and the test parses it back with a `flatbuffers::Parser` loaded with the schema and that root type, rebuilds the table and compares it with the original (checking that every key is a field name is not a round-trip); (b) a record whose schema is a JSON Schema (bookmarks and comments in `ovtproj.schema.json`) is the object as the project file stores it, validated against that schema; (c) a panel with no record (Legend, Display capabilities, the Diagnostics Log tab) copies the projection only, `{"panel", "projection"}`, and the test checks that it parses as JSON; the PR body lists these panels. For a projection panel the round-trip applies to `record`, not to the wrapper.
**Size:** S.
**Notes / pitfalls:** panels whose rows are projections (Statistics bins, timeline points, Histogram, Ref graph, Picture, Block samples) copy `{"panel", "projection", "record"}` with the nearest whole record under `record` plus the projection fields. Done with the 18 built panels; the Metrics panel is WI-3.450's line (#1967).

### WI-2.488d — Export ▸ Frame as PNG (SDR/HDR) through the PictureHost (part d of WI-2.488, §16.2.6, PR #1248)
**Goal:** The Frame as PNG (SDR/HDR) export item of WI-2.488: the PictureHost / render-thread path that hands the shown frame to `ovt_render_export_png` (Chapter 10 §10.8, `SdrPng8`/`HdrPng16`), enabling the item that part a lists disabled.
**Depends on:** WI-2.488, WI-1.412.
**Produces:** the PictureHost export path in `app/src/export_actions.cpp` and the picture host; the parked AT1 test in `app/tests/models/test_export_actions.cpp`.
**Interface:** File ▸ Export ▸ Frame as PNG (§11.2.3); `ovt_render_export_png` (§10.8).
**Steps:** 1. Render-thread hand-over of the shown frame. 2. Enable the item; error reporting as in part a. 3. The parked test.
**Acceptance tests:** 1. Given an HDR frame shown, When Export ▸ Frame as HDR PNG runs, Then the file validates (cICP present) (WI-2.488 AT1, moved whole).
**Size:** S.
**Notes / pitfalls:** exports of a closed or deleted session finish with `ok = false` and write no file, as part a does; the GUI never formats pixels itself.

### WI-2.492 — Extract dialog (FR-GUI-028 remainder, #1238; part a, §16.2.6, PR #1937)
**Goal:** File ▸ Extract… dialog exposing the FR-SYN-018 selectors (unit, frame, minimum CVS, RAPs) over `ovt_stream_extract`. Export ▸ FrameAnalysis and Export ▸ Diagnostics are WI-2.492b (split by reviewer D on `spec-question` #1936, 2026-12-30: the first cut of one PR was 1 626 lines). FR-GUI-028's WI-2.492 share is Done when both parts are Done.
**Depends on:** WI-2.488, WI-2.521b, WI-1.508b, WI-0.089.
**Produces:** `app/qml/dialogs/ExtractDialog.qml`, `app/src/extract_actions.{h,cpp}`, the AT1 cases of `app/tests/models/test_extract_and_fa_export.cpp`.
**Interface:** §11.2.3 File row Extract… entry; `ovt_stream_extract`, `ovt_stream_min_cvs_units` (§12.3.8).
**Steps:** 1. Extract dialog over the selectors and `--to` framing. 2. Byte-identity test against `ovt extract`.
**Acceptance tests:** 1. Given a frame `N`, When Extract… with minimum CVS runs, Then the written bytes equal `ovt extract --frames N`.
**Size:** M.
**Notes / pitfalls:** FR-GUI-028 is realised by WI-2.488, WI-2.488b/c/d, WI-2.492, WI-2.492b, WI-2.524 and, for metrics, WI-3.450 step 6. The extract selection this part adds to the app moves into the shared library of WI-2.492b, which deletes the app's copy.

### WI-2.492b — Export ▸ FrameAnalysis and Export ▸ Diagnostics (part b of WI-2.492, §16.2.6, #1936)
**Goal:** Export ▸ FrameAnalysis (FlatBuffers/JSON/YUView CSV/MV CSV/aom-inspect, byte-identical to `ovt analyze`) and Export ▸ Diagnostics (JSON/CSV) from the app, with the `ovt analyze` writers and the extract selection shared between `ovt_cli` and the app.
**Depends on:** WI-2.492, WI-2.521b, WI-1.508b, WI-0.089.
**Produces:** an internal static library under `cli/` (GPL-3.0, built whenever the CLI or the app is built, headers internal) holding the writers of `cli/src/output/` and the extract selection, linked by `ovt_cli` and the app, the app's own copy of the extract selection deleted in the same change (the move is this part's first commit, or a small PR of its own when it would push this part over the §16.2 cap); the "FrameAnalysis…" and "Diagnostics…" entries in `app/src/export_actions.cpp`; the AT2 and AT3 cases of `app/tests/models/test_extract_and_fa_export.cpp`.
**Interface:** §11.2.3 File row Export entries; the `ovt analyze` exporters (WI-2.521b, WI-0.089); `DiagnosticList` JSON/CSV: the CSV is RFC 4180 as §12.1.4, header `severity,code,message,spec_ref,bit_offset,bit_length`, one row per row of the Diagnostics model, unfiltered, `severity` written with the enum name `ovt_fb_to_json` writes, the two span columns empty when the diagnostic has no `BitSpan`; the JSON is `ovt_fb_to_json(pretty = 1)` of the `DiagnosticList` built from the same rows (a unit's bit span, or a file offset × 8 as `bit_offset`); `DiagnosticList` has no location field, so a box-path or frame-block location is dropped while the row is kept (#1936). No public header, ABI or schema change. Export ▸ FrameAnalysis as YUView CSV / aom-inspect hands `write_yuview_csv` the records in display order and `write_aom_inspect_json` the records in decode order, with the writers' own defaults (all types, `display_index` POC column), exactly as `ovt analyze --format yuview|aom-inspect` does (§12.2.8, #1289), so AT2's byte identity holds for the same frame set and defaults. The comparison run uses no `--validate`: violations change `fb`/`json`/`csv` bytes (`diagnostics[]`) but not `yuview`/`aom-inspect` bytes, which go to stderr only (#1401).
**Steps:** 1. The shared library under `cli/` and the app's extract selection moved into it. 2. FrameAnalysis export through the `ovt analyze` exporters (a range analysis through `ovt_analysis_range`, the WI-2.521b hand-off rules). 3. Diagnostics export. 4. Byte-identity tests against the subcommands.
**Acceptance tests:** 2. Given a frame range, When Export ▸ FrameAnalysis as YUView CSV runs, Then the file is byte-identical to `ovt analyze --format yuview` of the same range, run without `--validate` (#1401). 3. Given a file with diagnostics, When Export ▸ Diagnostics as JSON runs, Then the file parses as a `DiagnosticList` and lists every diagnostic the Diagnostics panel shows (counted by rows, not locations), and the CSV has the same number of rows under the header above.
**Size:** M.
**Notes / pitfalls:** part b of the WI-2.492 split (reviewer D, #1936). Keeping the library under `cli/` with GPL-3.0 needs no licence decision because the app is GPL-3.0 too; moving the writers into `core/` would change their licence to LGPL-2.1 and is a question for the owner first.

### WI-2.489 — Dual view (two `VideoSurface` instances, synchronised and unlockable) (part a, §16.2.6, PR #1122)
**Goal:** FR-GUI-021 (part a: `DualViewController`, `StreamSession::releaseAnalysis` and the controller/session/decode-feed tests; the QML panes, `PictureDecodeFeed.fileId` and the interaction script are WI-2.489b): two `PictureHost`/`VideoSurface` instances for slots A and B in one panel, horizontal or vertical, with frame, zoom, pan, plane mode and overlay mode synchronised by default and individually unlockable; B shows its own `FrameAnalysis` overlays.
**Depends on:** WI-2.486 (compare controller, `SelectionB`), WI-2.481 (overlay modes), WI-1.405 (`PictureHost`).
**Produces:** `app/src/dual_view_controller.{h,cpp}`, `StreamSession::releaseAnalysis` in `app/src/stream_session.{h,cpp}`, `app/tests/models/test_dual_view_controller.cpp` and the session/decode-feed tests under `app/tests/` (part a); `app/qml/panels/DualViewPanel.qml`, `app/qml/controls/SyncLockRow.qml`, `app/tests/scripts/test_dual_view.py` moved to WI-2.489b.
**Interface:** §11.3.2 "Dual view"; `DualViewController { arrangement, locks{frame,zoom,pan,plane,overlay}, viewStateA/B, overlayA/B }`; `panel_state.dual` (`DualViewController::toJson()/fromJson()` here; the `Project` round trip is WI-2.491, #1121).
**Steps:** 1. Second `PictureHost` + `VideoSurface` (EMBEDDED) and second `FrameAnalysisStore`. 2. Sync set propagation with per-property locks. 3. Padlock row and arrangement toggle (`Ctrl+D`). 4. Mutual exclusion with compare modes. 5. `toJson()/fromJson()` of arrangement and locks (the `panel_state` round trip is WI-2.491, #1121).
**Acceptance tests:** (tests 1–3 are delivered through the panes of WI-2.489b; part a covers sync-set propagation with per-property locks, slot-B selection and the JSON round trip in `test_dual_view_controller.cpp`) 1. Given `syn_metrics_1080p_pair` (chapter 14 §14.3.3) open in Dual view, When the left surface is panned by (100, 50) device px, Then the right surface's `ViewState.pan` changes identically; When "unlock pan" is enabled and the left surface is panned again, Then the right `pan` is unchanged (FR-GUI-021 acceptance). 2. Given Dual view with overlay unlocked, When `F3` is set on A and `F5` on B, Then the two surfaces show different overlays from their own `FrameAnalysis`. 3. Given Split compare active, When Dual view is enabled, Then `CompareMode == Single` and the Compare combo is disabled.
**Size:** M.
**Notes / pitfalls:** two surfaces double GPU memory — B uses the same decoder cache limits (§0.7.3); NATIVE HDR applies to A only; keep one `render()` per vsync for both surfaces. #1121 (reviewer D): slot B with one file is the active file again (§11.3.2); `panel_state.dual` is written by WI-2.491; `CompareController::setFileB` stays unwired here and is WI-2.486b, so `SelectionB` uses its fallback meanwhile. Split a/b by the coordinator (2026-12-20).

### WI-2.489b — Dual view panes: `DualViewPanel.qml`, `SyncLockRow.qml`, `PictureDecodeFeed.fileId`, interaction script (follow-up to WI-2.489, §16.2.6)
**Goal:** The user-facing half of FR-GUI-021 on top of WI-2.489's controller: the two `PictureHost` panes, the padlock row and arrangement toggle, `PictureDecodeFeed.fileId` so B's feed decodes B's stream, and the interaction script.
**Depends on:** WI-2.489, WI-1.468.
**Produces:** `app/qml/panels/DualViewPanel.qml`, `app/qml/controls/SyncLockRow.qml`, the `fileId` property of `app/src/picture_decode_feed.{h,cpp}`, `app/tests/scripts/test_dual_view.py`.
**Interface:** WI-2.489 Interface line; §11.3.2 "Dual view"; `Ctrl+D` (§11.4.2).
**Steps:** 1. Panes and padlock row bound to `DualViewController`. 2. `PictureDecodeFeed.fileId` and B's feed. 3. `Ctrl+D` and the arrangement toggle. 4. Interaction script.
**Acceptance tests:** WI-2.489 acceptance tests 1–3, run through `app/tests/scripts/test_dual_view.py`.
**Size:** S.
**Notes / pitfalls:** part b of the WI-2.489 split (coordinator, 2026-12-20); FR-GUI-021 is met when both parts are Done.

### WI-2.491 — Wire `panel_state` persistence: overlay modes and Dual view
**Goal:** `panel_state` of `.ovtproj` (§11.2.6) is written and read for the first two panels that define sections: `OverlayModes` per-mode changes (§11.4.2) and `DualViewController` arrangement and locks (`panel_state.dual`, §11.3.2), through `Project` (WI-1.454). Added under the D28 procedure (#1121, reviewer D): no WI owned the `panel_state` round trip.
**Depends on:** WI-1.454, WI-2.481, WI-2.489.
**Produces:** the `panel_state` save/load hooks in `app/src/project.{h,cpp}`, the `OverlayModes::toJson()/fromJson()` and `DualViewController::toJson()/fromJson()` registrations, `app/tests/models/test_panel_state_roundtrip.cpp`.
**Interface:** §11.2.6 `panel_state` (`{ "<panel>": { … } }`, `additionalProperties` objects, no schema change); sections `overlay_modes` (`OverlayModes`, WI-2.481) and `dual` (`DualViewController`, WI-2.489; owned by the one non-monitor Picture panel, last to attach wins, #1227).
**Steps:** 1. A `PanelStateRegistry` on `Project` where a panel registers its section name and `toJson`/`fromJson`. 2. Register `OverlayModes` and `DualViewController`. 3. Round-trip test.
**Acceptance tests:** 1. Given a project with Dual view vertical, pan unlocked and `F3` modified by two letter toggles, When the project is saved and reopened, Then the Dual view arrangement and locks and the per-mode overlay changes are restored (`test_panel_state_roundtrip.cpp`). 2. Given an `.ovtproj` with an unknown `panel_state` section, When it is opened, Then the section is kept and written back unchanged.
**Size:** S.
**Notes / pitfalls:** later panels add their sections through the same registry; `ovtproj_version` stays 1 (additive). Section names are fixed by #1227 (coordinator, 2026-12-22): `overlay_modes` and `dual`; both end up in saved `.ovtproj` files, so a rename needs a migration. A later WI that adds several main Picture panels keys `dual` by panel id.

### WI-2.490 — App file-open chain: container → track → index → analysis session
**Goal:** Own the chain that WI-1.454 step 1 left to a later WI: after `Project` emits `fileOpened(id)`, open the container, choose the track, build the `StreamIndex` as a job, hand it to the models, create the `ovt_Analysis` session and call `AnalysisHost::attach()` (WI-2.480); tear everything down in reverse on close (#941).
**Depends on:** WI-1.454, WI-1.217 (`ovt_container_open`/`TrackInfo`), WI-1.121 (`ovt_stream_build_index`), WI-1.131 (container-backed `ovt_Stream`), WI-1.453 (`JobsModel`), WI-2.151 (`ovt_Analysis`), WI-2.480 (`AnalysisHost`).
**Produces:** `app/src/stream_session.{h,cpp}` (one `StreamSession` per open file id: `ovt_Container`, chosen `track_index`, `ovt_Stream`, `StreamIndex` buffer, `ovt_Analysis`; `tracks()` — every track of the file as index, label, `video`, `eligible` (H.264/H.265/AV1 video) and `chosen`, for the Tracks tab of §11.3.7 (#955); signals `indexReady(id)`, `failed(id, code)`), the `fileOpened(id)` slot in `Project`, the track-choice step, the index job through `JobsModel`, the `AnalysisHost::attach()` call with `JobsModel::cancelOwner` before close, `app/tests/models/test_stream_session.cpp`; drops `SPEC-ASSUMPTION(#243)` from `app/src/project.h`.
**Interface:** §11.2.6; chapter 12 §12.3.7 `ovt_container_open`, §12.3.8 `ovt_stream_open`/`ovt_stream_build_index`, §12.3.9 `ovt_analysis_*`; WI-2.480 `AnalysisHost::attach()`; §11.7 jobs.
**Steps:** 1. `fileOpened(id)` → `ovt_container_open` → `TrackInfo` → the stored `track_index` when valid, else the first H264/H265/AV1 video track (FR-GEN-005). 2. `ovt_stream_open` + `ovt_stream_build_index` as a cancellable `JobsModel` job with status-bar progress; a failure puts the file in the `GUI-PROJ-0003` error state with the core `Diagnostic`. 3. `indexReady(id)` → `SelectionModel` and the panels take the `StreamIndex` (Timeline, Units, Syntax). 4. Create the `ovt_Analysis` session over the stream and `AnalysisHost::attach()`; on close `JobsModel::cancelOwner` and wait until every job of this session has finished (no `ovt_*` call may be in flight), then detach `AnalysisHost` → `ovt_analysis_close` → `ovt_stream_close` → `ovt_container_close`.
**Acceptance tests:** 1. Given `ovt-studio clip.mp4`, When the window opens, Then within 2 s the Timeline shows `frames.size()` frames of the index and the status bar names the track (`app/tests/models/test_stream_session.cpp` with the fast corpus; `[gui][open]`). 2. Given a two-video-track file, When opened, Then the first H264/H265/AV1 video track is chosen (FR-GEN-005) and the track list the session exposes for the GUI (`StreamSession::tracks()`) holds both; the Tracks tab's "Open as stream" button (§11.3.7) reads that list when it lands, and WI-2.490 adds no dialog (#955). 3. Given an open file, When it is closed while the index job runs, Then `cancelOwner` is called and waited for before any handle is closed (the job stub records the order: cancel, finished, detach, close), no `ovt_*` handle leaks and `AnalysisHost` is detached before the session closes.
**Size:** M.
**Notes / pitfalls:** phase-1 panels get a real index only when this WI lands; WI-1.454 stays Done as written (it never promised the chain). App-side C++ only, no public interface change.

### Phase 3 — metrics panel

### WI-3.450 — Metrics job dialog and results model
**Goal:** §11.3.13 job setup + per-frame table/pooled values.
**Depends on:** WI-3.316 (map store and C API for the GUI), WI-3.300, WI-1.455, WI-3.323.
**Produces:** `app/src/models/metrics_model.{h,cpp}`, `app/qml/panels/MetricsPanel.qml`, `app/qml/dialogs/MetricsJobDialog.qml`, `app/tests/qml/tst_MetricsModel.qml`, `app/tests/scripts/test_metrics_job.py`.
**Interface:** §11.3.13; `ovt_metrics_job_*` and `ovt_metrics_export_*` (chapter 9 §9.10); defaults from `NormalizationConfig` (chapter 9 §9.2.4).
**Steps:** 1. Job dialog bound to `MetricDescriptor` list and core defaults. 2. Job wrapper with per-frame delivery. 3. Table/pooled models. 4. Comparison project (run sets, per-file progress). 5. First-mismatch action (`VQ-DIFF-0001`). 6. Export via core exporters. 7. `copyJson()` of `MetricsPanel.qml` for the §11.3 common rule (f) (the 19th panel of WI-2.488c, #1967).
**Acceptance tests:** 1. Given the `syn_metrics_1080p_pair` fixtures, When PSNR+VMAF run, Then the table values equal `ovt metrics -r … -d … -m psnr,vmaf --format json` for every frame (exact). 2. Given a running metrics job, When it is cancelled mid-run, Then partial results stay with the badge. 3. Given factory settings, When the dialog opens, Then every normalisation control equals the core default (`scale.kernel == bicubic`, `bit_depth == promote_lower`). 4. Given a focused Metrics row, When `Ctrl+Shift+C` is pressed, Then the clipboard parses as JSON and round-trips through `ovt_metrics.fbs` (WI-2.488c acceptance test 1 rule (a), #1967).
**Size:** L.
**Notes / pitfalls:** no metric math, pooling or normalisation in `app/` — the GUI only drives the chapter 9 API.

### WI-3.451 — Metrics plot linked to the timeline and heatmap overlay
**Goal:** Plot series via `TimelineChart`, click-to-seek, `HeatmapSource::MetricMap` plumbing with range control in the Legend.
**Depends on:** WI-3.450, WI-2.481.
**Produces:** `app/src/metric_map_bridge.{h,cpp}`, QML in `app/qml/panels/MetricsPanel.qml`, `app/tests/models/test_metric_map_bridge.cpp`.
**Interface:** `HeatmapSource::MetricMap` (chapter 10 §10.2.3); `ovt_metrics_map` (chapter 9 §9.10); `TimelineChart` `Series::Metric`.
**Steps:** 1. Series registration with the timeline. 2. Click-to-seek. 3. Map bridge (blob → cells). 4. Legend range control.
**Acceptance tests:** 1. Given SSIM maps, When `F10`, Then the Picture heatmap cell values equal the map blob resampled to cells (unit test on the bridge). 2. Given a metrics plot, When it is clicked at frame 77, Then `Selection.frame.display_index == 77`. 3. Given a finished metrics run, When the frame-size series is enabled (FR-VQ-016), Then the plot shows frame size on a secondary axis and a cumulative mean line.
**Size:** M.
**Notes / pitfalls:** map blobs are per frame and per metric; resample in C++ once per frame change.

### WI-3.452 — BD-rate tab and run sets
**Goal:** Sets of runs, anchor selection, BD-rate table via core.
**Depends on:** WI-3.450, WI-3.313 (BD-rate API).
**Produces:** `app/src/models/bdrate_model.{h,cpp}`, `app/qml/panels/metrics/BdRateTab.qml`, `app/tests/models/test_bdrate_model.cpp`.
**Interface:** §11.3.13 BD-rate tab and RD plot; `ovt_metrics_bd` (chapter 9 §9.8.4) with the `ovt bdrate` options of chapter 12 (`--pool`, `--interpolator`, `--range`).
**Steps:** 1. Run sets. 2. RD plot. 3. BD-rate table with warnings (`VQ-BD-*`). 4. Export.
**Acceptance tests:** 1. Given two sets of 4 runs each, When the BD-rate tab computes, Then BD-rate equals `ovt bdrate` output exactly; given a set of 3 points, When it is computed, Then the `VQ-BD-0002` warning row appears and `--interpolator cubic` is disabled.
**Size:** S.
**Notes / pitfalls:** the RD bit rate is `Σ size_bytes × 8 / container duration`, computed by the core summary API.

### Phase 4 — Buffer panel

### WI-4.470 — HRD buffer graph panel (Buffer panel)
**Goal:** §11.3.20 Buffer (HRD) panel realising FR-GUI-032: CPB fullness curve, cursor synchronised to the current frame, fullness in bits and % of `CpbSize`, underflow/overflow marks. Added under the D28 procedure (chapter 16 §16.2, sub-range 4.470–4.479); phase 4, milestone M4.3. Split by the coordinator (2026-12-21, §16.2.6; the single PR was 1 901 lines): WI-4.470a = the `bit_rate_value_minus1` halving tool and its pytest (PR #1138), WI-4.470b = the Buffer panel itself (this block's Produces, Steps and acceptance tests). WI-4.470 is Done when both parts are.
**Depends on:** WI-4.112 (HRD model and `HrdTrace`), WI-1.455 (timeline cursor), WI-2.483 (panel pattern for per-frame grids; the chart itself is QtQuick.Shapes, #1137).
**Produces:** `app/src/models/hrd_model.{h,cpp}`, `app/qml/panels/BufferPanel.qml`, `app/tests/models/test_hrd_model.cpp`, `app/tests/qml/tst_buffer_panel.qml` (snake_case like every other app file, #1137), registration of the panel in the View menu and in the dock presets (§11.2.2).
**Interface:** `ovt_index_hrd_trace(ovt_Stream*, const ovt_HrdOptions*, ovt_Buffer*)` → `HrdTrace`/`HrdPoint` (chapter 7 §7.8, FR-DEC-013; schema chapter 6 §6.3); diagnostics `DEC-HRD-0010` (overflow) and `DEC-HRD-0011` (underflow); `Selection.frame` (§11.4.1); the `ovt hrd --format json` output of chapter 12 as the oracle.
**Steps:** 1. `HrdModel` runs `ovt_index_hrd_trace` as a job and exposes points, `cpb_size_bits` and events. 2. Chart on QtQuick.Shapes with the CPB-size line, cursor and red event markers (#1137). 3. Header controls (`sched_sel_idx`, NAL/VCL) re-run the trace. 4. Cursor/click synchronisation with `Selection.frame`. 5. Empty state for streams without HRD parameters.
**Acceptance tests:** 1. Given `syn_h264_hrd_cbr` (chapter 14 §14.3.3 recipe 65) at frame 100, When the Buffer panel is open, Then the cursor is at frame 100 and the shown fullness in bits equals `ovt hrd --format json | jq .frames[100].fullness_bits` and the percentage equals that value / `cpb_size_bits` × 100 rounded to 0.1 (FR-GUI-032 acceptance). 2. Given `jctvc_HRD_A_Fujitsu_3`, When the panel opens, Then the curve has one point per access unit and no underflow/overflow marker appears. 3. Given the patched copy of `jctvc_HRD_A_Fujitsu_3` with halved `bit_rate_value_minus1` (made by `tools/hevc_halve_bit_rate.py` of WI-4.470a; chapter 14 §14.11 phase 4), When the panel opens, Then a red underflow marker appears at the first access unit for which `ovt hrd` reports `DEC-HRD-0011`. 4. Given a stream without HRD parameters (`syn_h264_gop60_1080p`, chapter 14 §14.3.3 recipe 26), When the panel opens, Then it shows "No HRD parameters in this stream" and no job error.
**Size:** M.
**Notes / pitfalls:** the trace is integer 90 kHz arithmetic in the core; the panel only converts to seconds for the x axis and never recomputes fullness; one trace per (`sched_sel_idx`, NAL/VCL) pair is cached. #1137 (reviewer D): chart on QtQuick.Shapes, not Qt Graphs; snake_case file names; marker double-click seeks and publishes the trace diagnostics — selecting the Diagnostics row is an open follow-up until `DiagnosticsModel` gains row selection and core diagnostics carry a frame location.

**Oracle note (Reviewer D, 2026-12-22):** AT1 and AT3 compare against the raw `ovt_index_hrd_trace` output while `ovt hrd` (WI-4.543) does not exist; WI-4.543 owes the check that `ovt hrd --format json` equals the trace on `syn_h264_hrd_cbr` and on the halved Fujitsu clip (its Notes).

### WI-4.470a — HRD test fixture: `tools/hevc_halve_bit_rate.py` (part a of WI-4.470, §16.2.6, PR #1138)
**Goal:** The "patched copy" of `jctvc_HRD_A_Fujitsu_3` that WI-4.470 acceptance test 3 and chapter 14 §14.11 phase 4 item 4 need: a deterministic mutator that halves every `bit_rate_value_minus1` of the NAL and VCL `hrd_parameters()` (H.265 E.2.2 / E.2.3, including sub-layer and sub-picture HRD) of every SPS and copies every other byte unchanged.
**Depends on:** WI-4.112 (HRD model, whose `DEC-HRD-0011` the patched copy must trigger).
**Produces:** `tools/hevc_halve_bit_rate.py`, `tools/tests/test_hevc_halve_bit_rate.py`.
**Interface:** `python3 tools/hevc_halve_bit_rate.py <in.265> <out.265>`; exit 2 when the stream has no HRD parameters; the output is consumed by WI-4.470b's `[needs-corpus]` acceptance test 3.
**Steps:** 1. H.265 SPS parse up to the VUI HRD (E.2.2). 2. Rewrite `bit_rate_value_minus1` as `(v + 1) // 2 − 1` (halving the actual `BitRate = (v + 1) × 2^(6 + bit_rate_scale)`; 0 stays 0) with byte-exact re-emulation. 3. pytest.
**Acceptance tests:** 1. Given synthetic SPSs (with and without sub-layers and sub-picture HRD), When halved, Then the output equals an SPS written with the halved values (`test_halved_sps_equals_an_sps_written_with_halved_values`). 2. Given a value of 0 and non-SPS NAL units, When halved, Then 0 stays 0 and the other units are byte-identical (`test_zero_stays_zero_and_the_stream_round_trips`). 3. Given a stream without HRD parameters, When run, Then exit 2 (`test_a_stream_without_hrd_parameters_is_refused`).
**Size:** S.
**Notes / pitfalls:** a test-fixture tool under `tools/`, not part of the product; `cpb_size_value_minus1` is left alone so only the rate changes.

### WI-4.470b — HRD buffer graph panel: `HrdModel`, `BufferPanel.qml`, tests and record (part b of WI-4.470, §16.2.6)
**Goal:** The Buffer panel of WI-4.470: everything in that block's Produces, Steps and acceptance tests 1–4, with acceptance test 3 run on the copy made by WI-4.470a.
**Depends on:** WI-4.470a, WI-4.112, WI-1.455, WI-2.483.
**Produces:** `app/src/models/hrd_model.{h,cpp}`, `app/qml/panels/BufferPanel.qml`, `app/tests/models/test_hrd_model.cpp`, `app/tests/qml/tst_buffer_panel.qml`, View-menu and dock-preset registration (§11.2.2), `docs/acceptance/wi/WI-4.470.md`.
**Interface:** as WI-4.470.
**Steps:** steps 1–5 of WI-4.470.
**Acceptance tests:** acceptance tests 1–4 of WI-4.470 (test 3 `[needs-corpus]`, on the WI-4.470a output).
**Size:** M.
**Notes / pitfalls:** as WI-4.470; #1148 (thread safety of `ovt_index_hrd_trace`) applies here.

### Phase A — Android shell, layouts, SAF

### WI-A.450 — Gradle project with `QtQuickView` embedding
**Goal:** The desktop QML runs inside the Kotlin Activity of WI-0.050 with a process-lifetime `OvtSession` and the §11.5.1 manifest entries.
**Overlap:** this WI delivers only `OvtSession.kt` and the §11.5.1 manifest entries on top of the Gradle project and `MainActivity.kt` of WI-0.050 (primary); the ChromeOS free-form launch test is WI-0.054. See chapter 16 §16.3.
**Depends on:** WI-1.450, WI-0.050 (Android Gradle project and `MainActivity.kt`).
**Produces:** `android/app/src/main/kotlin/org/openvideotools/studio/OvtSession.kt`, manifest additions in `android/app/src/main/AndroidManifest.xml` per §11.5.1 (intent filters, `configChanges`, free-form metadata, `colorMode`), `android/app/src/androidTest/java/org/openvideotools/studio/SessionTest.kt`.
**Interface:** `OvtSession` (singleton holding `ovt_File/ovt_Container/ovt_Stream` handles and caches across Activity recreation, §11.5.7); manifest keys of §11.5.1.
**Steps:** 1. `OvtSession` with JNI binding to the core handles. 2. Manifest entries. 3. Re-bind on `onCreate`. 4. Instrumentation test.
**Acceptance tests:** 1. Given the APK from `./gradlew -p android :app:assembleFossDebug`, When it is installed with `:app:installFossDebug` on the x86_64 API 36 emulator and launched, Then the welcome page shows. 2. Given the app running, When an `ACTION_VIEW` intent with a `video/mp4` URI arrives, Then the file opens in the running Activity without recreation. 3. Given a file open and "Don't keep activities" enabled, When the Activity is recreated, Then `OvtSession` keeps the open handles: the same native session handle, still live (`ovt_file_size` through it returns the file size), and `OvtSession.openCount` unchanged (nothing re-opened, so nothing re-indexed); the literal `source_hash` comparison is added by the WI that first puts an `ovt_Stream`/index into `OvtSession` (#444, narrowing approved by the owner 2026-11-14).
**Size:** M.
**Notes / pitfalls:** `targetSdk 36`, `minSdk 28` are pinned in chapter 13; do not duplicate Gradle files owned by WI-0.050.

### WI-A.451 — `Platform` singleton on Android and breakpoint layouts
**Goal:** §11.5.2 layouts switching live on resize.
**Depends on:** WI-A.450, WI-1.451.
**Produces:** `app/src/platform/platform_android.cpp`, `app/qml/dock/CompactLayout.qml`, `app/tests/qml/tst_breakpoints.qml`, `app/tests/scripts/test_android_breakpoints.py`.
**Interface:** `Platform.widthDp/hasHover/windowingMode/isAndroid`; §11.5.2 breakpoint table.
**Steps:** 1. `Platform` values from `Configuration`/`InputDevice`. 2. Compact layouts. 3. Drawer and bottom navigation. 4. State hand-over on switch.
**Acceptance tests:** 1. Given a file open, When the window is resized 1300 → 900 → 700 dp, Then layouts switch three-pane → two-pane → vertical without losing `Selection.frame`.
**Size:** M.
**Notes / pitfalls:** breakpoints use smallest-width dp from `Configuration.screenWidthDp` of the window, not the display.

### WI-A.451b — Vertical-class layout fits the window (follow-up to WI-A.451, §16.2.6, #1251)
**Goal:** In the §11.5.2 vertical class (600–839 dp, e.g. a Pixel Fold in portrait at about 701 dp) the Picture, the Timeline strip, the tabbed area, the toolbar and the status bar all lie inside the window, guarded by a QML test and a device record (#1251; accepted `spec-question` #2014).
**Depends on:** WI-A.451, WI-A.453c.
**Produces:** a `tst_breakpoints.qml` case (`test_verticalFitsTheWindow`) at 701×841 dp asserting that every pane and the header/footer intersect the window, and the Fold record in `docs/acceptance/wi/WI-A.451.md` (PR #1984, record PR #2012; no layout change).
**Interface:** §11.5.2 vertical layout (picture on top, Timeline strip, tabbed area; toolbar and status bar visible).
**Steps:** 1. QML test at 701×841 dp. 2. ~~Fix the column height~~ (not needed, #2014). 3. Device record.
**Acceptance tests:** 1. Given a 701×841 dp window with a file open, When the vertical layout is shown, Then every pane, the toolbar and the status bar intersect the window and the Picture is the topmost pane. 2. Given a Pixel Fold in portrait, When the app is rotated from landscape, Then the same holds on the device (record).
**Size:** S.
**Notes / pitfalls:** `tst_breakpoints` checked the class and pane order at 700 dp but not that each pane lies inside the window. #1251 was not reproducible after #1692/#1948 (not in a QML test on `main`, not on the QML of the report's build offscreen, not on a Pixel Fold at 701 dp); closed as guarded by the test and the Fold record (#2014).

### WI-A.452 — Storage Access Framework open/recent/export
**Goal:** §11.5.6.
**Overlap:** this WI delivers only the GUI flows (recent list, export, `GUI-AND-0001` copy action, Espresso tests) over `FilePicker.kt` and `ovt_jni_open_fd` of WI-0.051; no `Files.kt` and no `file_fd_bridge.cpp`. See chapter 16 §16.3.
**Depends on:** WI-A.450, WI-1.454, WI-0.051 (`FilePicker.kt`, `ovt_jni_open_fd`).
**Produces:** `android/app/src/main/kotlin/org/openvideotools/studio/RecentFiles.kt`, `android/app/src/main/kotlin/org/openvideotools/studio/ExportDocument.kt`, `android/app/src/main/kotlin/org/openvideotools/studio/CopyToAppStorage.kt`, `android/app/src/androidTest/java/org/openvideotools/studio/SafFlowsTest.kt` (with a test `DocumentsProvider`).
**Interface:** §11.5.6 flows; `GUI-AND-0001`; `ACTION_CREATE_DOCUMENT` export; recent list entries {uri, display name, codec}.
**Steps:** 1. Recent list over persisted URIs. 2. Non-seekable detection (`fstat` on the fd) → `GUI-AND-0001` + copy action streaming to `getExternalFilesDir`. 3. Export via `ACTION_CREATE_DOCUMENT`. 4. Instrumentation tests.
**Acceptance tests:** 1. Given a document URI, When opened, Then `ovt_file_open_fd` succeeds and the recent list shows its display name; after process restart the URI reopens. 2. Given a non-seekable provider, When a document is opened, Then `GUI-AND-0001` is raised with the copy action, and after the copy the file opens.
**Size:** M.
**Notes / pitfalls:** never read the whole file to detect seekability; persisted URI permissions are capped by the platform (128/512), evict oldest. #724 (2026-12-21): this WI ships the flows in Kotlin with native Android UI — the `GUI-AND-0001` prompt and the copy progress are `AlertDialog`s owned by `MainActivity`, the recent list and an export entry appear in the WI-0.051 debug overlay next to its "Open file…" button; bridging them into the QML shell is WI-A.452b, so in release builds the recent list is not visible until that part lands.

### WI-A.452b — SAF flows bridged into the QML shell (follow-up to WI-A.452, §16.2.6, #724)
**Goal:** The Kotlin recent list, open and export flows of WI-A.452 reach the QML shell: the Welcome page shows the Android recent list, and the shell's open, recent-open and export actions run the Kotlin flows, so a document opened through SAF reaches `Project`.
**Depends on:** WI-A.452, WI-A.450.
**Produces:** `app/qml/android/AndroidShell.qml` (recent-list property fed from `RecentFiles.kt`, root-item signals `openRequested`, `recentOpenRequested(uri)`, `exportRequested`), the Welcome page's Android branch, `MainActivity` signal listener over `QtQuickView` wiring the signals to `FilePicker.kt`, `RecentFiles.kt` and `ExportDocument.kt`, Espresso cases appended to `SafFlowsTest.kt`.
**Interface:** §11.5.1 (`Platform` singleton, same QML as desktop); §11.5.6 flows; `QtQuickView` signal listener; `ovt_file_open_fd` on a ContentResolver descriptor (`ContentFds.openReadFd` over JNI; #1204).
**Steps:** 1. Push `RecentFiles.kt` entries {uri, display name, codec} into an `AndroidShell.qml` list property. 2. Welcome page shows that list on Android instead of the desktop `RecentFiles` singleton. 3. `file.open`, recent-open and export actions emit root-item signals; `MainActivity` listens and runs the Kotlin flows; the document reaches `Project` by URI: `Project` keeps the `content://` URI as its path (§11.2.6) and, when the core opens that path, the app gets a fresh read descriptor from the ContentResolver (`ContentFds.openReadFd`, over JNI) and opens it with `ovt_file_open_fd` — the same core call `ovt_jni_open_fd` makes, but not that handle, which belongs to `OvtSession` (debug overlay and HDR surface, §11.5.7). Recents, `.ovtproj` files and restored state all reopen through this one path; each opened document therefore holds two descriptors (#1204). 4. Espresso tests.
**Acceptance tests:** 1. Given a document opened once through SAF, When the app restarts to the Welcome page, Then its display name is listed and tapping it opens the file into `Project`. 2. Given the shell's `file.open` action on Android, When triggered, Then `FilePicker.kt` runs and the picked document opens. 3. Given an open stream, When the export action (File ▸ Export ▸ Container as JSON…) is triggered, Then `ExportDocument.kt` runs `ACTION_CREATE_DOCUMENT` (the bytes written are WI-A.452c's acceptance test; until it lands the mapping in `Actions.qml` carries `SPEC-ASSUMPTION(#1322)`, PR #1205).
**Size:** S.
**Notes / pitfalls:** QML and Kotlin only, no public interface; one meaning per menu item (#1322): on Android, Container as JSON… writes the same document as on the desktop — the core's `ContainerTree` JSON of WI-2.488 — and only the destination changes; WI-A.452's info-JSON export is not a §11 menu item and stays reachable only from its Kotlin entry point. WI-A.452 is complete without this part (its flows are tested in Kotlin), this part only exposes them in release builds. `Project`/`StreamSession` take a path, not a native handle, so the `OvtSession` handle is not threaded through them (#1204, coordinator ruling 2026-12-22; marker in PR #1205).

### WI-A.452c — Container as JSON through a SAF write descriptor (follow-up to WI-A.452b, §16.2.6, #1322)
**Goal:** On Android, File ▸ Export ▸ Container as JSON… writes the desktop's bytes: `ExportDocument.kt` gets the URI from `ACTION_CREATE_DOCUMENT` and hands a write descriptor from the ContentResolver back to the app (`ContentFds.openWriteFd`, the mirror of the `openReadFd` read path of #1204); the app's existing export job (WI-2.488, `ovt_fb_to_json(pretty = 1)` of `ovt_container_tree`) writes to that descriptor instead of a path, and the `Actions.qml` mapping moves from WI-A.452's `exportInfo()` to the core exporter.
**Depends on:** WI-A.452b, WI-2.488.
**Produces:** the `openWriteFd` JNI addition next to `ContentFds`, the descriptor-backed export path in `app/src/`, the `Actions.qml` mapping change (marker removed), an Espresso or instrumentation test in `SafFlowsTest.kt`.
**Interface:** §11.5.6 flows; WI-2.488 Container as JSON; `ovt_fb_to_json`; no public header, schema or CLI change.
**Steps:** 1. Write descriptor over JNI. 2. Export job writes to a descriptor. 3. Mapping to the core exporter. 4. Byte-identity test.
**Acceptance tests:** 1. Given the same file opened on Android and on the desktop, When Container as JSON… is exported on both, Then the bytes written through SAF are identical to the desktop export.
**Size:** S.
**Notes / pitfalls:** QML, Kotlin and app code only; the info-JSON path of WI-A.452 stays as it is. Scheduled in MA.2 (runs with M2.3) because it depends on WI-2.488 (§16.2.5 milestone-order rule). Its FR-AND-017 claim covers Container as JSON only; the other Export items are WI-A.452d and stay disabled on Android until it lands (`Actions.isEnabled`, `SPEC-ASSUMPTION(#1964)`; accepted `spec-question` #1964).

### WI-A.452d — The other Export items through SAF on Android (follow-up to WI-A.452c, §16.2.6, #1964)
**Goal:** On Android, File ▸ Export ▸ Frame as PNG, Plane as PGM/Y4M, Statistics CSV, Syntax as JSON and Selected Unit bytes (WI-2.488) write through a document picked with `ACTION_CREATE_DOCUMENT` and the write descriptor of `ContentFds.openWriteFd` (the path WI-A.452c added), as §11.5.6 and FR-AND-005 require of every file the app writes; Frame as PNG on HDR content shows the FR-AND-017 SDR tone-map note (`ExportDocument.needsSdrNotice`) and offers the 16-bit PNG / raw plane alternative. Accepted `spec-question` #1964 (reviewer D).
**Depends on:** WI-A.452c.
**Produces:** the per-item routing in `app/qml/Actions.qml` (the Android disabling rule and its `SPEC-ASSUMPTION(#1964)` marker removed), the descriptor-backed writers for the five items in `app/src/`, `needsSdrNotice` in `ExportDocument.kt`, cases in `SafFlowsTest.kt`.
**Interface:** §11.5.6 flows; WI-2.488 Export items; FR-AND-017 (Frame as PNG); no public header, schema or CLI change.
**Steps:** 1. Route each item through the picked document and the write descriptor. 2. SDR note for Frame as PNG on HDR content. 3. Enable the items on Android. 4. Byte-identity and notice tests.
**Acceptance tests:** 1. Given the same file opened on Android and on the desktop, When each of the five Export items is written through a picked document, Then the bytes equal the desktop export of the same item. 2. Given HDR content, When Frame as PNG is chosen, Then the dialog shows the SDR note and offers the 16-bit PNG / raw plane alternative (FR-AND-017).
**Size:** M.
**Notes / pitfalls:** QML, Kotlin and app code only. Scheduled in MA.2 with WI-A.452c (§16.2.5 milestone-order rule).

### WI-A.453 — Touch, hover, right-click and keyboard parity
**Goal:** §11.4.4 touch column and §11.5.3/11.5.4.
**Split (§16.2.6, PR #931):** part a (this block) delivers `TouchHandlers.qml`, the Picture panel gestures and context menu, the parity script and the Picture-panel half of AT3; part b (WI-A.453b, below) delivers the `test_a11y` 48 dp scan over every other panel and the other panels' touch gestures once they have wheel zoom to mirror. AT3 is owned by both parts and the WI is Done only when every panel passes.
**Depends on:** WI-A.451, WI-1.456.
**Produces:** `app/qml/controls/TouchHandlers.qml` (pinch/long-press/two-finger tap), hit-area adjustments, `app/tests/scripts/test_desktop_idioms.py` run on Android/ChromeOS.
**Interface:** §11.4.4 gesture table; §11.5.3–11.5.4 rules.
**Steps:** 1. `PinchHandler`/`TapHandler` set. 2. Hover detection. 3. Hit-area expansion. 4. Parity script.
**Acceptance tests:** 1. Given a frame on the emulator, When a pinch is performed, Then zoom changes about the centroid. 2. Given a ChromeOS device with a mouse, When a block is right-clicked, Then the context menu opens. 3. Given every panel open at 900 dp width, When the automated `test_a11y` check runs, Then all touch targets are ≥ 48 dp (part a: the Picture panel in `tst_touch.qml` with `OvtStyle.touch = true`; part b: every other panel in `test_a11y.cpp`).
**Size:** M.
**Notes / pitfalls:** stylus hover arrives as `SOURCE_STYLUS`, treat like mouse hover. Until block hit-testing exists (WI-2.436 overlays), right-click and two-finger tap open the Picture context menu (Pin probe, Fit, Actual size, a disabled "Details") and long-press (600 ms) pins/unpins the pixel probe; when hit-testing lands, long-press over a block opens the menu with "Details" enabled and long-press over empty area keeps pinning the probe (#929).

### WI-A.453b — Touch targets and gestures on the remaining panels (follow-up to WI-A.453, §16.2.6)
**Goal:** The `test_a11y` 48 dp scan of §11.5.4 over every panel the shell can open, and the §11.4.4 touch gestures of the Timeline, Ref graph and scope panels once they have a wheel zoom to mirror.
**Depends on:** WI-A.453 (part a).
**Produces:** `app/tests/a11y/test_a11y.cpp` (the accessibility test file §11.6 names; no earlier WI produces it) with the every-panel case (900 dp, `OvtStyle.touch = true`, every visible control ≥ 48 × 48 dp), hit-area fixes in the panels that fail, pinch/two-finger pan on the panels that have wheel zoom.
**Interface:** §11.4.4 gesture table; §11.5.4 rules.
**Steps:** 1. Loop over the dock registry at 900 dp with `OvtStyle.touch = true` and assert every visible control is ≥ 48 × 48 dp. 2. Fix the hit areas that fail. 3. Mirror wheel zoom with pinch and Shift+wheel with two-finger pan on the panels that have them.
**Acceptance tests:** 1. Given every panel open at 900 dp width, When the automated `test_a11y` check runs, Then all touch targets are ≥ 48 dp (the WI-A.453 AT3 rule over every panel). 2. Given a Timeline with wheel zoom, When a pinch is performed on a touch device, Then zoom changes about the centroid.
**Size:** S.
**Notes / pitfalls:** every test that sets `OvtStyle.touch` resets it in `cleanup()`. Part b, not a narrowing: WI-A.453 is Done only when both parts are (#931 review, coordinator ruling 2026-12-01).

### WI-A.453c — Touch shell chrome: menu bar, toolbar and status bar (follow-up to WI-A.453, §16.2.6, #1183)
**Goal:** The §11.5.4 touch rule applied to the shell chrome, which the WI-A.453b panel scan does not cover: with `OvtStyle.touch`, menu-bar entries, toolbar controls and status-bar controls use the 48 dp hit sizes, and below 1200 dp the chrome is reorganised so it fits an 840 dp two-pane layout; and on Android the File ▸ Open Recent submenu lists `AndroidShell.recentDocuments` (#1273): items in list order (most recent first), at most `recent_files_count`, text = display name (never the `content://` URI, which may be the tooltip), "No recent files" while empty, choosing an entry emits `recentOpenRequested(uri)` (the WI-A.452b path through `MainActivity` → `Project`), Clear Recent Files hidden on Android (releasing persisted URI grants is a separate Kotlin follow-up).
**Depends on:** WI-A.451, WI-A.453b.
**Produces:** QML changes to the shell chrome (`app/qml/`): menu bar, main toolbar and status bar sized with `OvtStyle.hitHeight()` / `hitWidth()` when `OvtStyle.touch`; below 1200 dp one "☰ Menu" button at the start of the compact bar (CompactLayout) opening the eight menus as submenus of one `OvtMenu`, and a toolbar that keeps the controls with a working action plus Play/Pause, Step ◁/▷, Fit, the plane and overlay-mode combo boxes and Jobs, moving the rest into a "⋯" overflow menu; a shell-chrome case in `app/tests/a11y/test_a11y.cpp`.
**Interface:** §11.5.4 rules; §11.5.2 width classes; §11.2.4 toolbar; `OvtStyle.touch`; WI-A.452b `recentDocuments` / `recentOpenRequested`.
**Steps:** 1. Touch hit sizes on the three bars. 2. Compact (< 1200 dp) menu button and toolbar overflow. 3. `test_a11y` case. 4. Android Open Recent.
**Acceptance tests:** 1. Given the shell at 900 dp with `OvtStyle.touch = true`, When the `test_a11y` shell-chrome case runs, Then every visible menu-bar, toolbar and status-bar control is ≥ 48 × 48 dp. 2. Given the shell at 840 dp on touch, When it is laid out, Then the menu bar is one "☰ Menu" button whose menu holds the eight desktop menus and the toolbar fits the width with the remaining controls in the "⋯" overflow menu. 3. Given the shell at ≥ 1200 dp on touch, When laid out, Then the desktop menu bar is shown with 48 dp items. 4. Given `AndroidShell.recentDocuments` holding two entries {uri, display name}, When File ▸ Open Recent is opened (through the "☰ Menu" at 840 dp, and through the menu bar at ≥ 1200 dp, both with `OvtStyle.touch`), Then it lists the two display names in order, at ≥ 48 dp; When the first is chosen, Then `recentOpenRequested` is emitted with its URI. With the list empty, the submenu reads "No recent files" and has no Clear item (QML test, `tst_android_shell.qml` or the A.453c shell case, runs on every platform; the device record, if any, adds "File ▸ Open Recent → document reopened"; #1273).
**Size:** S.
**Notes / pitfalls:** QML only, no public interface; WI-A.453 stays Done-gated on its own acceptance tests; every test that sets `OvtStyle.touch` resets it in `cleanup()`.

### WI-A.453d — Android Back handling (follow-up to WI-A.453c, §16.2.6, #1252)
**Goal:** The §11.5.1 Back rule: one always-enabled `OnBackPressedCallback` in `MainActivity`; `AndroidShell.backConsumable` chooses between `AndroidShell.handleBack()` (closing the topmost popup, menu, dialog or drawer) and `moveTaskToBack(true)` with nothing open, on every API level and from every launch source (never `finish()`; #1392), predictive back supported, `android:enableOnBackInvokedCallback="true"` in the manifest.
**Depends on:** WI-A.453c.
**Produces:** the callback in `android/app/src/main/java/.../MainActivity.kt`, `AndroidShell.backConsumable`/`handleBack()` in `app/qml/shell/AndroidShell.qml`, the manifest attribute, an instrumented test (Back with a menu open closes the menu; Back with nothing open backgrounds the task and the Activity is not finished), a QML test for `handleBack`.
**Interface:** §11.5.1 Back paragraph; §11.5.5 popup rule (`Overlay.overlay` child count); §11.5.7 lifecycle.
**Steps:** 1. `backConsumable` and `handleBack()` in QML. 2. The always-enabled AndroidX callback with the `handleBack()` / `moveTaskToBack(true)` choice. 3. Manifest attribute. 4. Tests.
**Acceptance tests:** 1. Given the compact Menu open, When Back is pressed, Then the menu closes and the Activity stays in the foreground. 2. Given the Activity started by a launcher intent from the test process and nothing open, When Back is pressed, Then the Activity reaches STOPPED (not DESTROYED) with `isFinishing == false`, and the open project and selection are unchanged on return. 3. Given a popup open on API 33+, When a predictive-back gesture is started and cancelled, Then nothing changes. 4. Given `BackHandlingTest`, When it reads the callback, Then `isEnabled == true` both with and without `backConsumable`. 5. (manual, Pixel Fold record) Given a start by hand from home on this build, When Back is pressed with nothing open, Then STOPPED; the Chromebook check owed for WI-A.453 AT2 adds one line that `moveTaskToBack(true)` minimises the freeform window.
**Size:** S.
**Notes / pitfalls:** from targetSdk 36 the gesture never reaches `onBackPressed()`/`KEYCODE_BACK`; only the dispatcher callbacks see it. #1392 (Reviewer D): the earlier "with nothing open the callback is disabled and the system handles Back" rested on a platform behaviour that holds only for home-app launches (the owner's Fold result: DESTROYED for a launcher-intent start from the test process, STOPPED for a start by hand from home); the system back-to-home preview is given up, a custom `handleOnBackProgressed` animation is optional and out of this WI. The `SPEC-ASSUMPTION(#1392)` marker stays until this amendment merges.

### WI-A.454 — HDR `SurfaceView` sibling integration in the Picture panel
**Goal:** §11.5.5 rules incl. the popup rule.
**Depends on:** WI-A.400, WI-A.401b, WI-A.411, WI-1.456.
**Produces:** `app/src/platform/android_native_host.cpp`, `android/app/src/main/kotlin/org/openvideotools/studio/HdrSurfacePositioner.kt`, `android/app/src/androidTest/java/org/openvideotools/studio/SiblingSurfaceTest.kt`.
**Interface:** `NativeSurfaceHost` (WI-1.463) Android backend; `pictureRectChanged(x, y, w, h)`; `nativeSetVisible(bool)`.
**Steps:** 1. Geometry relay (coalesced per frame). 2. Popup watcher. 3. Lifecycle (`surfaceCreated/Destroyed` → `retarget`). 4. Tests.
**Acceptance tests:** 1. Given NATIVE HDR mode, When a popup opens over the picture, Then the sibling is `GONE` and the embedded texture is visible, and When it closes, Then the sibling returns. 2. Given NATIVE HDR mode, When the device rotates, Then `Selection.frame` and zoom persist and the sibling re-attaches.
**Size:** M.
**Notes / pitfalls:** HDR assertions run on the `android-hdr` device of chapter 14 §14.9.2; the Pixel Tablet (SDR) exercises only geometry and visibility. With PictureHost's `VideoSurface` retargeted to the sibling's window, the WI-0.052 pattern *producers* in `android/app/src/main/cpp/hdr_surface.cpp` and the sibling's second `VideoSurface` go; the PQ test pattern stays reachable as a debug-only `Picture` source fed into PictureHost, so WI-0.052's acceptance tests and Produces line still hold and the `OVT_HDR dataspace=…` line stays exactly as it is. The WI-A.401b acceptance tests run against both the pattern and a decoded PQ stream through PictureHost; the WI-A.454 part b PR maps every current `HdrSurfaceTest.kt` proof to its new test (accepted `spec-question` #1763). View ▸ HDR output (Ctrl+H, toolbar and HDR-panel toggles) is enabled only while `DisplayCaps.hdr_capable` is true (the request `HdrView.hdrOutput` is kept while `hdr_capable` is false; the controls then show it unchecked and disabled with the reason, and NATIVE resumes if `hdr_capable` turns true again, which on Android never happens after a process-wide fallback; accepted `spec-question` #1880), which on Android comes from WI-4.458's JNI-fed `display_probe()` (before it the probe was a stub, so the first emulator run could not enable NATIVE output): the user path needs WI-4.458 on the device, the acceptance tests force the display through debug-only seams and do not, and the WI-A.454 device record on the Lenovo Googlebook is taken with WI-4.458 present (accepted `spec-question` #1769; dependencies unchanged).

### WI-A.455 — State preservation and lifecycle
**Goal:** §11.5.7.
**Depends on:** WI-A.450, WI-1.454.
**Produces:** `app/src/platform/android_state.cpp` (state ↔ JSON), `onSaveInstanceState` glue in `MainActivity.kt` (owned by WI-0.050, extended in place), `android/app/src/androidTest/java/org/openvideotools/studio/StateRestoreTest.kt`.
**Interface:** §11.5.7 saved-state keys (project path/URI, `SelectionState`, `ViewState`, layout preset, panel state ≤ 100 KB).
**Steps:** 1. State serialiser. 2. Save/restore hooks. 3. Job continuity across configuration changes. 4. Test.
**Acceptance tests:** 1. Given "Don't keep activities" enabled, When backgrounded and resumed, Then the same frame/selection show within 2 s.
**Size:** S.
**Notes / pitfalls:** `OvtSession.kt` itself is produced by WI-A.450; this WI only uses it.

### WI-A.456 — Play / F-Droid packaging hooks for the GUI (icons, adaptive icon, splash, about/licences)
**Goal:** Store-ready presentation; licence texts (GPL-3, LGPL, AOM notice) in About.
**Depends on:** WI-A.450, WI-0.603 (`THIRD_PARTY_NOTICES.md` generator), WI-0.606b (branding generation, part b of WI-0.606), WI-0.056 (signing and F-Droid metadata).
**Produces:** `android/app/src/main/res/` (icons, splash), `app/qml/dialogs/AboutDialog.qml` (shared with desktop).
**Interface:** About dialog contents (§11.2.3 Help); `THIRD_PARTY_NOTICES.md` as a Qt resource.
**Steps:** 1. Adaptive icon and splash. 2. About dialog reading the generated notices. 3. Store listing assets.
**Acceptance tests:** 1. Given the release AAB, When `bundletool validate` runs, Then validation passes and About lists every third-party licence from `THIRD_PARTY_NOTICES.md`.
**Size:** S.
**Notes / pitfalls:** F-Droid builds must not include Play-only dependencies.

### WI-A.457 — Android instrumentation CI (emulator) and perf run
**Goal:** Nightly instrumentation suite on Pixel Tablet and Chromebook x86_64 emulator profiles; `bench_gui_scrub` on the Pixel Tablet runner.
**Overlap:** superseded by WI-1.577 (Android instrumentation workflow `android-nightly.yml`); the `bench_gui_scrub` device run is registered through the Android runner of WI-0.560. This WI only adds the GUI test classes of WI-A.450–A.455 to that workflow. See chapter 16 §16.3.
**Depends on:** WI-A.452, WI-A.453, WI-A.454, WI-A.455, WI-1.577.
**Produces:** job additions in `.github/workflows/android-nightly.yml` (instrumentation classes, `bench_gui_scrub` on `pixel-tablet`).
**Interface:** chapter 14 §14.10.4 and §14.9.3 (Android budgets; the scrub budget is read from `tests/perf/budgets.json`, D19).
**Steps:** 1. Register test classes. 2. Add the bench step with the §14.9.3 budget file. 3. Artifact upload.
**Acceptance tests:** 1. Given the nightly workflow, When it runs, Then all instrumentation tests pass on both profiles and `bench_gui_scrub` on `pixel-tablet` is within the scrub budget of chapter 14 §14.9.3 (`tests/perf/budgets.json`, D19).
**Size:** S.
**Notes / pitfalls:** no separate `android-gui.yml`; one Android nightly workflow (chapter 13).

### WI-A.460 — Player layout shell (part a, §16.2.6)
**Goal:** §11.5.8 items 1 (layout part), 2, 3 (top bar and placement), 5 and 7: below 1200 dp the Picture panel fills the window, a tap toggles the controls, they hide 3 s after the last touch while playing, the top bar sits in the letterbox or over the picture on a scrim, Back closes sheets first, and `android.layout` switches to the panel layout and back without losing state (owner decision 2026-12-30).
**Depends on:** WI-A.454, WI-A.453d.
**Produces:** `app/qml/player/PlayerShell.qml`, `app/qml/player/PlayerTopBar.qml`, changes in `app/qml/AndroidShell.qml`, `app/qml/dock/DockGroup.qml` (a reserved panel the player hosts), `app/qml/panels/PicturePanel.qml` (`bare`), `app/tests/qml/tst_player_shell.qml`.
**Interface:** §11.5.2 player paragraph, §11.5.5 items 2–3, §11.5.8, §11.5.1 Back, §11.2.5 `android.layout`.
**Steps:** 1. The player root hosts the Picture panel item (`bare`: no header, no status strip). 2. Controls state, tap and auto-hide. 3. Letterbox / scrim placement and the top bar. 4. Layout setting and the switch both ways. 5. Back and `backConsumable`. 6. Tests.
**Acceptance tests:** 1. Given `android.layout` unset and an 841 × 701 dp shell with a 1920 × 1080 file open, When the shell shows, Then the Picture panel fills the window, no menu bar, toolbar, status bar or tab bar is visible, and the controls are hidden. 2. Given that shell, When the picture is tapped, Then the top bar shows above the fitted picture (not over it); Given a 797 × 411 dp shell, Then it shows over the picture on a scrim. 3. Given the controls shown and playback running, When 3 s pass without input, Then they hide; Given playback paused, Then they stay. 4. Given a frame and zoom, When the layout is switched to panels and back, Then `Selection.frameDecodeIndex` and the zoom are unchanged. 5. Given a sheet open (test sheet), When Back is pressed, Then the sheet closes and `backConsumable` becomes false, and `Overlay.overlay` has no visible child throughout.
**Size:** M.
**Notes / pitfalls:** The panel items are reparented by `DockGroup.place()`; the player takes the Picture item and the group must skip it while the player holds it, then place it again on the switch back. The sibling geometry (`AndroidShell.updatePictureSurface`) follows the panel wherever it is parented. Sheets are WI-A.461–A.463; this WI ships only the open/close plumbing. Phones (< 600 dp) get this layout too and remain unsupported: no crash, no acceptance test.

### WI-A.460b — Player timeline strip, transport and immersive bars (part b of WI-A.460, §16.2.6)
**Goal:** §11.5.8 items 1 (system bars) and 3 (bottom controls): the timeline strip (Timeline chart, tap/drag seeks), the transport row, the overlay-mode chip (opens Layers), and the system bars hidden while the controls are.
**Depends on:** WI-A.460.
**Produces:** `app/qml/player/PlayerTransport.qml`, `android/app/src/main/kotlin/org/openvideotools/studio/MainActivity.kt` (immersive), tests in `app/tests/qml/tst_player_shell.qml`, an instrumented check in `android/app/src/androidTest/java/org/openvideotools/studio/PlayerLayoutTest.kt`.
**Interface:** §11.5.8 items 1 and 3; §11.3.1 Timeline chart; §11.4.3 `navigate.*` bindings; FR-AND-007, FR-AND-008.
**Steps:** 1. Timeline strip over the Timeline chart with seek. 2. Transport row and overlay-mode chip. 3. Immersive bars tied to the controls' visibility. 4. Tests.
**Acceptance tests:** 1. Given the controls shown, When the strip is tapped at frame 30, Then `Selection.frameDecodeIndex` is 30. 2. Given the transport, When next key frame is tapped, Then the selection moves as `navigate.nextKey` does. 3. Given the device, When the controls hide, Then `isVisible(statusBars())` and `isVisible(navigationBars())` are both false and the Activity was not recreated; When they show, Then both are true (`Type.systemBars()` includes the caption bar a full-screen window lacks, so `isVisible(systemBars())` is never true there; no test asserts that the top inset shrinks, because in immersive mode the root's insets are the display cutout's, as tall as the status bar on the AVD; accepted `spec-question` #1958).
**Size:** M.
**Notes / pitfalls:** the strip is the §11.3.1 chart at 36–40 dp, not a second timeline model.

### WI-A.461 — Player Info sheet
**Goal:** §11.5.8 item 4 Info: a side or bottom sheet with Frame, Block, Syntax and Stream tabs; a block tap updates Block; a ≥ 500 ms long-press opens Block for the pressed block; no popups inside.
**Depends on:** WI-A.460.
**Produces:** `app/qml/player/InfoSheet.qml`, `app/tests/qml/tst_info_sheet.qml`.
**Interface:** §11.5.8 item 4 Info; the Selection Info, Syntax and Stream Info content (§11.3); FR-AND-011 long-press.
**Steps:** 1. Sheet container (side or bottom, drag to full). 2. Tabs over the existing content. 3. Long-press to Block. 4. Tests.
**Acceptance tests:** 1. Given the controls shown, When Info is tapped, Then the sheet shows the four tabs and the Frame tab lists type, number, size and QP of the selected frame. 2. When a block is tapped, Then the Block tab shows it. 3. Given the controls hidden, When the picture is long-pressed for 600 ms on a block, Then the sheet opens on Block for that block and no popup opened. 4. `Overlay.overlay` has no visible child while the sheet is open.
**Size:** M.
**Notes / pitfalls:** a reused panel's `ComboBox` is replaced by chips or segmented buttons inside the sheet (§11.5.8 item 4). The long-press asks `SelectionInfoModel::selectBlockAt(x, y)` in the player layout only (`PicturePanel.bare`): it selects the smallest block of the selected frame that contains the luma sample, at the deepest level of its chain (smallest containing block; a tie goes to the later block, PU/TU over CU), and opens the sheet on Block; where no block contains the sample, or no analysis exists yet, the long-press pins the probe as before (FR-AND-011 fallback). The desktop and the panel layout are unchanged (#1981).

### WI-A.462 — Player Layers sheet and over-video cards
**Goal:** §11.5.8 item 4 Layers: overlay-mode chips bound to `OverlayModes`, the four cards with switches and pins in `android.player_cards` / `android.player_pins`.
**Depends on:** WI-A.460.
**Produces:** `app/qml/player/LayersSheet.qml`, `app/qml/player/PlayerCards.qml`, `app/tests/qml/tst_layers_sheet.qml`.
**Interface:** §11.5.8 item 4 Layers; `OverlayModes` (WI-2.481); §11.2.5 `android.player_cards`, `android.player_pins`.
**Steps:** 1. Chips bound to `OverlayModes`. 2. Cards with switches and pins. 3. Persistence. 4. Tests.
**Acceptance tests:** 1. When the Prediction chip is tapped, Then `OverlayModes` shows the same mode as F-key selection would. 2. Given the Frame card pinned, When the controls hide, Then it stays; unpinned, it hides. 3. The cards and pins survive a relaunch (settings). 4. `Overlay.overlay` stays empty.
**Size:** M.
**Notes / pitfalls:** no `ComboBox` for the mode (its list is a `Popup`); cards are plain Items of the player root.

### WI-A.463 — Player More sheet
**Goal:** §11.5.8 item 4 More: every action of the compact Menu as sheet rows (with submenus as sections), Jobs, Panel layout.
**Depends on:** WI-A.460.
**Produces:** `app/qml/player/MoreSheet.qml`, `app/tests/qml/tst_more_sheet.qml`.
**Interface:** §11.5.8 item 4 More; the Android menu bar actions (WI-A.453c) and the Jobs popover content.
**Steps:** 1. Sections over the existing action ids. 2. Jobs section. 3. Panel layout row. 4. Tests.
**Acceptance tests:** 1. Every enabled action id of the compact Menu is reachable in the sheet. 2. Panel layout switches the layout. 3. `Overlay.overlay` stays empty while the sheet is open.
**Size:** S.
**Notes / pitfalls:** actions that open a dialog (Preferences, Keyboard map, Go to) stay dialogs and are accepted SDR switches (§11.5.5 item 3).

### WI-A.464 — NATIVE HDR under the player chrome
**Goal:** Prove §11.5.5 item 2 on hardware: with NATIVE on, the controls, each sheet and the cards keep the sibling shown and PQ.
**Depends on:** WI-A.461, WI-A.462, WI-A.463.
**Produces:** new cases in `android/app/src/androidTest/java/org/openvideotools/studio/SiblingSurfaceTest.kt`, manual record `docs/acceptance/wi/WI-A.464.md`. Label `needs-hardware:android-hdr` (§16.5.3; the Pixel Fold is the device at hand).
**Interface:** §11.5.5 items 2–3; §11.5.8; chapter 14 §14.9.2 `android-hdr`.
**Steps:** 1. Test cases per state. 2. Patch read-out. 3. Device record.
**Acceptance tests:** 1. Given NATIVE HDR on the Pixel Fold, When the controls, then each sheet, are shown, Then the sibling stays VISIBLE, `pictureStateForTest` keeps `nativeActive=true encoding=Pq10`, and `dumpsys SurfaceFlinger` shows the SurfaceView `dataspace=BT2020_PQ` with `composition=DEVICE` (manual record). 2. Each PQ patch under a sheet, in the screenshot, is the sheet fill's blend over the same patch without the sheet: each channel within ±12 of α·F + (1 − α)·P (α and F the sheet's fill, §11.5.8 item 4: 0.90 and `#181D24` in the dark theme the test sets; P the patch in the screenshot without the sheet), read as the median of a vertical run of samples inside the patch so that the sheet's text does not count; a patch that reads 250 or more without the sheet may be clipped in the capture, so only the lower bound (α·F + (1 − α)·P − 12) applies to it, while the span and order conditions below still count it. The covered patches show the picture through the sheet: the brightest covered patch minus the darkest covered patch is at least half of (1 − α) times the same difference without the sheet, per channel, computed from the test's own uncovered read-out, and the covered values don't decrease by more than 2 where the uncovered ones increase; a hardware run shows AT2 only when each sheet covers at least 3 patches, at least 2 of them unclipped (on the Pixel Fold, the folded, bottom-sheet posture) (accepted `spec-question` #2055 and #2081; the measured covered values go into `docs/acceptance/wi/WI-A.464.md` so a later pass can tighten the bound). 3. (By eye, owner) the uncovered picture keeps its HDR brightness while a sheet is open.
**Size:** S.
**Notes / pitfalls:** the proof patch `patches/video-first/overlay-proof/` (project files) is the starting point. The emulator runs the same cases with `allowSdrNativeForTest`.

---

### Glossary additions (chapter 11)

Every term this chapter uses is defined in chapter 2 (Glossary). The entries below add chapter-specific detail that chapter 2 does not carry; entries that merely repeated chapter 2 were removed.

- **Interaction script** — a pytest script (`app/tests/scripts/test_*.py`) that drives the real application through the test IPC of chapter 14 §14.10.3.
- **Dual view** — the FR-GUI-021 mode with two `VideoSurface` instances for slots A and B whose frame, zoom, pan, plane mode and overlay mode are synchronised by default and individually unlockable (§11.3.2, WI-2.489).
- **Sync set / sync lock** — the five properties Dual view synchronises and the per-property padlock that unlocks one of them.
- **`OvtSession`** — the process-lifetime Android singleton owning the core handles across Activity recreation (§11.5.7, WI-A.450).
