---
title: "Roadmap"
seotitle: "Development Roadmap: What's Shipped & Coming Next | Mission Vishwakarma"
weight: 10100
layout: "section"
---
Long Term Roadmap, capability targets are listed at our homepage. Here we list out detailed information. More like whats developers are currently prioritizing.

See [Technical Developments (Fine Grained)](#technical-developments-fine-grained) below for what is actively prioritized and remaining in code.

## Milestones
* ~~100,000 objects in Structure.~~ *(Completed)*
* 100,000 objects in Piping.
* 100,000 objects in 2D Drafting *(Completed)* / P&ID / SLD.
* ~~File Open & Save. Undo-Redo.~~ *(Completed)*
* Validation of scale.
* Live Collaboration development.
* Trial run on small live project.
* Structural Analysis.
* Piping Stress Analysis.
* Pressure Vessel Analysis.
* Tank Analysis.
* Exchanger Analysis etc.
* Full scale mega project implementation !
* Mobile & Web Interface.
* Setup Training, Center-of-Excellence and Sponsorship system for revenue. 
* and so on....... 


## Multi disciplinary Engineering POC Sequence
Water Tank / पानी टंकी is our guiding star !

* Water Tank and Pumping system P&ID
* Water Tank and Pumping 3D Modeling
* Water Tank Structural & R/f Design
* Pumping System Piping Design
* Water Tank Reinforcement detailing.
* Water Tank and Pump Piping Isometrics.

## What else?
If you have any suggestion, feel free to start a discussion. All feedback welcome.  
Even better if you would like to take up something for development yourself ! Go ahead, give it a try. There is no downside to failure.

All the best!

## Changelog
Refer to [Changelog](/start/changelog/) for more details on our recent milestones.

---

## Technical Developments (Fine Grained)

> Consolidated from internal planning notes (`Vishwakarma_Development_Plan_Analysis.md`, `UIImprovements.md`, and `release-plan.md`). Verified against `HEAD` (`98f8d7b`, 2026-12-27). Terminology matches current code: `.bha` (not `.yyy`), `.in` (not `.zzz`), `JantarExtension.exe` (compiled from `VishwakarmaExtension.cpp`), `Ed448` via wolfSSL (not `Ed25519`). Items already accomplished in code have been removed.

### Design Documents to Read Next

Pick the document matching the next track you commit to:

- **Fast local storage & AutoSave**:
  - `website/content/software/storage.md` (§4.1 Option S1, §14, §16, §20) — incremental `.bha` `UPSERT` saves via `dirtyObjectIds`, 5-minute AutoSave, shared enum registries to freeze before coding the full SQLite layer, and remaining `.bha` schema columns/tables.
- **Snapping completion**:
  - `website/content/software/snapping.md` (§15, §19) — Stage 5 `.bha` snap-mask persistence, Stage 9 3D GPU pick broad-phase, work-plane offset input, `Space` command repeat, right-click snap palette, Parallel snap, and Snap-from-object.
- **Inter-object & cross-file references**:
  - `website/content/software/id.md` (§3.1, §4.2, §5–§8) and `website/content/software/storage.md` (§7.3, §8, §9, §14.3, §14.5, §17) — `ForeignReference` proxies, `storageLogicalData`, two-phase repair proxies, tombstones, and open mount/skew decisions.
- **UI theming, distribution & security hardening**:
  - `website/content/software/theme.md` — Light/Dark palettes, background overrides, luminance-keyed 2D shader remap, and `Settings.txt`.
  - `website/content/software/release.md` — Microsoft Store (MSIX) packaging & packaged-mode updater gating (note: self-updater now lives in the v2 `Jantar.exe`/`Mantar.exe` launchers, not `Main.cpp`).
  - `website/content/software/extensions.md` and `website/content/software/security.md` — AppContainer + Job Object sandboxing and signed extension manifests (note: those docs still mention `Ed25519` in a few historical places; current code uses `JantarExtension.exe` and `Ed448`/wolfSSL).
- **Collaboration, server & cross-platform**:
  - `website/content/software/undo-redo.md` (Phase 7 & OPEN §8.1, §8.3, §13), `website/content/software/server.md`, and `website/content/software/storage.md` (§3, §5, §10, §15) — `outboxQueue`, FlatBuffers sync, `.in` project authority, and headless `VishwakarmaServer`.
  - `website/content/software/apple.md` — macOS & iOS Metal 3 port and engineering/rendering header decoupling.

### Remaining Developments to Plan

1. **Incremental `.bha` Persistence (Option S1) & 5-Minute AutoSave** (`storage.md` §4.1, §16, §20)
   - Add `tab.dirtyObjectIds` populated from `TransactionCommit`, `ExecuteUndo`, and `ExecuteRedo`.
   - Replace `DELETE FROM object_store` + full re-insert on Save / AutoSave of an open `.bha` (`code-core/DataStorage.cpp:1382`) with incremental SQLite `INSERT ... ON CONFLICT(object_id) DO UPDATE` (`UPSERT`) and `UPDATE object_store SET lifecycle_state = 1 WHERE object_id = ?` for soft-deletes of already-persisted rows (keeping "Save As" as full export).
   - Add a 5-minute AutoSave timer without clearing the local undo ring (wire up `TransactionSource::AutoSaveCommit = 2` in `code-core/TransactionLog.h:54`).
   - Persist and reload `object_version` into `META_DATA::dataVersion` (`code-core/डेटा.h:249`), plus add the remaining `object_store` integrity/sync columns (`payload_size`, `payload_crc32c`, `payload_hash`, `schema_hash`, `create_seq`, `change_seq`, `last_writer_transaction_id`). Today `object_store` (`DataStorage.cpp:114–125`) only has `object_id`, `parent_id`, `object_type`, `schema_version`, `lifecycle_state`, `data`.
   - Freeze the remaining shared enum registries recommended in `storage.md` §20 (`relation_type`, `operation_type`, `transaction_kind`, `reference_resolution_status`, `permission_mask`, mounted file role, `load_policy`, `mount_state`) across C++, Protobuf, FlatBuffers, and SQLite.

2. **Snapping Remaining Stages & Interaction Polish** (`snapping.md` §15, §19)
   - **Stage 5**: Persist `snapMask2D` and `snapMask3D` into `.bha` files (schema fields, file default, and propagation rule). Currently they are in-memory atomics on `DATASETTAB` (`code-core/विश्वकर्मा.h:307–308`).
   - **Stage 9**: Implement the GPU pick broad-phase for 3D snapping to replace the current `O(n)` CPU scan over `storageObjects3D` in `Scene3DGatherObjectSnaps` (`code-core/विश्वकर्मा.cpp:1523–1532`).
   - **Interaction polish**: Add ribbon text-box input for explicit 3D work-plane offset (`Viewport::workPlane.offset`, `code-core/Snap.h:163`), map `Space` to repeat the last active command (only `F3`/`F7`/`F8` are bound in `विश्वकर्मा.cpp:3214–3216`), and build the right-click snap palette, per-operation `X`/`Y`/`Z` axis constraints, Parallel snap, and Snap-from-object.

3. **Inter-Object References, `ForeignReference` Proxy & Tombstones** (`id.md` §3.1, §4.2, §5–§8; `storage.md` §8, §9, §14.3, §14.5, §17)
   - Add general domain inter-object reference fields (plain 64-bit `memoryID` in RAM / same-file `persistedId` on disk, following `Asset2DInsert::definitionObjectId`).
   - Add `ObjectType::ForeignReference` (after `Array2D = 39` in `CommonNamedNumbers.h:52`, outside `IsGeometry3DObjectType`) and the tab's fourth sorted directory `storageLogicalData`, wired into `ResolveObject` (`विश्वकर्मा.h:424`, which currently searches `storageObjects3D`, `storageObjects2D`, and `storageLogicalObjects`).
   - Implement authored proxies (`fileAlias >= 2`, persisted as ordinary `object_store` rows) backed by the `external_file` table and per-mounted-file `resolutionEpoch` invalidation.
   - Implement eager RAM-only repair proxies (`fileAlias == 0`, created during load Phase 2 and asserted never written to disk) plus the three-branch save path so unresolved references round-trip their original IDs unchanged.
   - Implement `object_tombstone` lookup (with depth cap and cycle guard for `replacement_object_id` chains) and widen `META_DATA::isDeleted` (`bool`, `डेटा.h:250`) to the 4-state `LifecycleState` enum once tombstone retention ships.
   - Settle open decisions in `id.md` §8 (when a local catalog `.bha` is safe to mount, mounted-catalog version-skew policy) and `undo-redo.md` §13 (authored-proxy orphan handling on undo).

4. **Theme System (Light / Dark & Background Overrides)** (`theme.md`, `code-core/colors.h`)
   - **Phase 1**: Move `struct UIColors` from `code-core/UserInterface.h:327` into `code-core/colors.h` and replace hardcoded UI and canvas color literals (160 hex literal matches in `code-core/UserInterface.cpp` alone, plus literals in other UI/render files) with theme fields.
   - **Phases 2–4**: Implement `kUIColorsLight` / `kUIColorsDark` (today only `uiLightDefaultColors` and `uiActiveColors` exist in `UserInterface.cpp:127`), luminance-keyed Page2D black↔white shader remap (`backgroundIsDark`), `RestartRenderThreads` RTT recreation for updated clear values, `%LOCALAPPDATA%\Mission Vishwakarma\Settings.txt` persistence, and the Tab 0 Settings UI (still a placeholder at `ApplicationTab.cpp:41`).

5. **Microsoft Store (MSIX) Distribution** (`release.md`)
   - Gate off the self-updater in `code-core/SoftwareUpdate.cpp` (compiled into the v2 `Jantar.exe`/`Mantar.exe` launchers; `Main.cpp:786–790` only delegates via `g_hostApi`) when packaged (`GetCurrentPackageFullName == ERROR_SUCCESS`).
   - Add `AppxManifest.xml` (`runFullTrust`, 4-part version mapped from commit count) and Store PNG tile assets exported from `code-core/logo.svg`.
   - Add MSIX staging & `makeappx.exe pack` packaging to `code-miscellaneous/GenerateRelease.ps1`, add `*.msix` / `*.msixupload` to `.gitignore`, and validate with Windows App Certification Kit (WACK).

6. **Extension Worker Hardening (AppContainer & Job Objects)** (`extensions.md`, `security.md`)
   - Sandbox `JantarExtension.exe` (source `code-core/VishwakarmaExtension.cpp`, launched via plain `CreateProcessW` at `code-core/ExtensionCommunications.cpp:283`) inside a Windows AppContainer with an enclosing Job Object (`KILL_ON_JOB_CLOSE`) and block child-process spawning at the OS level.
   - Add Ed448 signed-manifest verification and capability enforcement (using the existing wolfSSL Ed448 setup from commit `092bf5e`).
   - Security follow-ups (P3a/P3b): DPAPI wrapping for `InstallationKey.pem` and `staged.json` re-verification. (Opt-in telemetry checkbox in Setup + live ON/OFF toggle in Tab 0 -> Settings is now shipped.)
   - **TODO (Export Control — US EAR TSU / India SCOMET):** Before broad formal launch, send the one-time US BIS/NSA publicly-available open-source encryption notification email (`crypt@bis.doc.gov` and `enc@nsa.gov`) citing the public GitHub repository URL (`https://github.com/ramshankerji/Vishwakarma`) because binaries statically link `wolfSSL` and are distributed via GitHub Releases (US servers). (India DGFT SCOMET Category 5 Part 2 exempts publicly available / public-domain open-source software.)

7. **Direct Support Chat in Application Tab (View 4)** (`support.md`, `tabs.md`)
   - Build `SupportRequests.h/.cpp` with a 60-second polling thread against `https://mv-server.ramshanker.in/api/support/sync` authenticated via the existing **Ed448** installation keypair (`code-core/AccountManager.h:7–35`).
   - Replace the Tab 0 View 4 placeholder (`code-core/ApplicationTab.cpp:42`) with the rolling chat UI and add the Django `/api/support/sync` endpoint and developer inbox.

8. **Headless `VishwakarmaServer`, `.in` Schema & FlatBuffers Sync** (`server.md`, `storage.md` §3, §10–§12, §14–§15)
   - Create `VishwakarmaServer.vcxproj` linking the graphics-free core (`DataStorage.cpp`, `DataStorageCodec.cpp`, `AccountManager.cpp`, `MemoryManagerCPU.h`).
   - Implement the `.in` administrative schema (`project_folder`, `mounted_bha`, `mounted_in`, `principal`, `permission_rule`, `project_admin_transaction_log`, `project_audit_summary`) and remaining `.bha` sync/audit tables (`transaction_log`, `object_change_log`, `audit_summary`, `sync_checkpoint`, `schema_catalog`, `object_type_registry`, `object_schema_version`).
   - Implement FlatBuffers sync transport, authority permanent-ID assignment (`[2^42, 2^48)`) with local-band (`[2^40, 2^41)`) renumbering (`id.md` §4.2), local `.bha` virtual-server mode, and the embedded HTTP(S) admin web module.

9. **Undo/Redo Phase 7 (Collaboration) & Deferred Undo Work** (`undo-redo.md` §6.3, §8, §10, §13; `storage.md` §4.1 Option S2)
   - Attach `outboxQueue` (currently `nullptr` in `code-core/TransactionLog.h:201`, with optional on-disk spillover during the 24-hour offline grace window) and feed synthesised forward inverse transactions from `ExecuteUndo`/`ExecuteRedo`.
   - Implement remote-delta `persistedId ↔ memoryID` apply on `todoCPUQueue`, remote/live `guardVersion` refusal UX (local mismatch check already exists at `TransactionLog.cpp:108–112`), and drive `DATASETTAB::sessionEditable` to `false` for read-only / permission-denied / 24-hour grace expiry (`STALE - RELOAD REQUIRED`).
   - Settle **OPEN §8.1** (conflict cursor policy: skip-past vs stop-at-barrier) and **OPEN §8.3** (authority rejection conflict resolution: LIFO rollback vs per-entity-type, per-property merge).
   - Future optional work: logical container (`Folder`/`Page2D`/`Scene3D`) deletion design pass (`undo-redo.md` §6.3) and compact property/transform deltas (Option M3, if profiling justifies it).

10. **Deferred Arena Cleanup & Apple Platform Port** (`object-model-unification.md`, `apple.md`)
    - Add a CPU arena quiesce barrier in `DataStorage::LoadBhaIntoTab` (`code-core/DataStorage.cpp:1402`) when loading into an already-populated live tab so old CPU arena chunks are de-committed immediately instead of waiting until tab close.
    - Execute the `apple.md` header-decoupling audit and replace the 3-line stub `code-core/MemoryManagerGPU-Metal.h` with the full Metal 3 / AppKit / UIKit platform layer for macOS and iOS.

### Pre-Alpha Release Checklist & Other Deferred Work

*(Moved from `release-plan.md` — non-blocking items already covered above are not repeated.)*

- **Debug latest 2D entities (`620839d`)**: Test and debug newly added `Hatch2D`, `Array2D`, `Nurbs2D`, `Table2D`, `Grid2D`, `Paragraph2D`, and `RevCloud2D`.
- **Tab 0 placeholder text (`code-core/ApplicationTab.cpp:39–44`)**: Update `Launcher` / `Docs` placeholder copy to guide first-time pre-alpha users (`+` tab / Ribbon, `https://mv.ramshanker.in` docs, pre-alpha status & sample files).
- **Pre-release smoke test & publish**:
  - Push `main` and rebuild **Release** (`Jantar`, `JantarExtension`, `JantarSetup`).
  - Run a live **1-monitor** Windows Release smoke test: fresh install (check AGPLv3 License & Privacy Policy dialog), create 3D + 2D objects → Properties Pane edit → Undo/Redo/Delete → Save/Close/Reopen `.bha`, import one `.dxf` and one `.std`, minimize for 2+ minutes with a large 2D/3D scene loaded → restore cleanly (no `0x0000087d` crash), and test clean uninstall.
  - Republish `stable` release (and/or tag `v0.1.0-prealpha`).
- **Deferred (non-blocking for pre-alpha)**:
  - Wire up remaining disabled ribbon buttons (`AllUIControls[]` in `UserInterface.h` — safely grayed out today).
  - Replace remaining Tab 0 placeholders (`Profile`, `Settings`, `Support`, `Peer Chat`, `Common Geometry` in `ApplicationTab.cpp`).
  - 3D `holeBytes` page compaction & CPU large-pool per-tab tracking.

### UI Design Decisions & Deferred Items

*(Moved from `UIImprovements.md`.)*

- **Locked design decisions (do not change)**:
  - Keep mixed accent palette; future goal is giving each top-level tab's text its own distinct color identity.
  - Keep full top ribbon visible on Tab 0 (`जंतर`) so the future **Catalog Viewer** (`Common Geometry` / shared master catalog) can use ribbon commands directly.
  - Keep the left-side Data Tree frameless and floating directly over the viewport (no opaque/frosted panel; scrollbar on far left edge).
- **Deferred for future discussion**:
  - **Per-sub-tab selection sync**: Switching between `Page2D` and `Scene3D` currently retains tab-wide selection in the Properties Pane; per-sub-tab selection needs dedicated architectural/GPU performance discussion.
  - **3D viewport orientation triad & snap badge backdrop**: Corner 3D XYZ axis orientation triad for orbit reference, plus a small translucent pill backdrop behind 3D/2D snap hover labels for readability over dark or matching-colored geometry.
  - **Application Tab `Stats` page card layout**: Declined for now; keeps the existing flat scrollable diagnostic table without side-by-side Application/Hardware cards.

### Immediate Next Sprint Tasks

#### Task 1: Incremental `.bha` Persistence (Option S1)
- **Goal**: Eliminate full `object_store` rewrites on Save to prepare for 10M-object files and 5-minute AutoSave.
- **Files**: `code-core/DataStorage.cpp`, `code-core/TransactionLog.cpp`, `code-core/विश्वकर्मा.h`.
- **Action**: Track touched `memoryID`s in `tab.dirtyObjectIds` at `TransactionCommit` / `ExecuteUndo` / `ExecuteRedo`, replace `DELETE FROM object_store;` (`DataStorage.cpp:1382`) with batched SQLite `UPSERT`s + `lifecycle_state = 1` updates for persisted soft-deletes, and verify `validations/bha_roundtrip` stays 5/5 green.

#### Task 2: Snapping Stage 5 Persistence & Drafting Ergonomics
- **Goal**: Persist snap masks across save/load and finish core daily drafting shortcuts.
- **Files**: `code-core/DataStorage.cpp`, `code-core/Snap.h`, `code-core/UserInterface.cpp`, `code-core/विश्वकर्मा.cpp`.
- **Action**: Persist `snapMask2D` / `snapMask3D` in `.bha`, add the ribbon 3D work-plane offset input, and bind `Space` to repeat the last active command.

#### Task 3: Theme System Phase 1 (Color Tokenization)
- **Goal**: Remove hardcoded UI color literals as a zero-behavior-change prerequisite for Dark/Light mode.
- **Files**: `code-core/colors.h`, `code-core/UserInterface.h`, `code-core/UserInterface.cpp`.
- **Action**: Move `struct UIColors` (`UserInterface.h:327`) into `colors.h` and migrate hardcoded color literals (160 hex matches in `UserInterface.cpp` alone, plus other UI/render files) to `UIColors` fields.

---

### 3D Improvements

> **Baseline:** Verified against `HEAD` (`713ef64`). Page2D recently shipped a major wave of entities (`Rectangle2D`, `Polygon2D`, `Dimension2D`, `Leader2D`, `Hatch2D`, `Array2D`, `Nurbs2D`, `Table2D`, `Grid2D`, `Paragraph2D`, `RevCloud2D`), 12-bit HDR colors, Stretch, Fillet/Chamfer, and Direct Numeric Input. This plan brings **Scene3D** to engineering-grade CAD parity and beyond—building directly on the already-shipped GPU foundation (16-byte vertices, 64-byte `InstanceRecord`, `InstanceSlotOf` zero-clone redirect, 64-bit `VisibilityMask`, single `ExecuteIndirect` per Viewport via `ShaderSceneCull.hlsl`, Global Primitive Library with screen-space LOD, `Placement3D`, Properties Pane v2, and Undo/Redo `TransactionLog`) toward the **Water Tank / पानी टंकी** multi-disciplinary POC and the **100,000 objects in Piping** milestone.

#### Architectural Guardrails (Preserved Across All 10 Improvements)

Every design below obeys the codebase's established invariants:
1. **Four GPU Invariants (`website/content/software/graphics.md`):** Geometry pages and instance data stay decoupled; in-place GPU mutations are strictly naturally-aligned `<= 8 B` atomic stores; shared per-tab resources retire on `min(all monitor render fences)`; per-window/per-monitor scratch stays single-thread-owned.
2. **Zero-Clone Interactive Edits:** Moving, rotating, hiding, or ghosting 1,000+ objects mutates `InstanceRecord` + `InstanceSlotOf` or `VisibilityMask`/`DisplayModeMask` only—**zero** geometry page clones.
3. **Fixed-Slot & Lock-Free Render Boundaries:** Render threads never hold `storageObjectsMutex` or walk growing `std::vector`s owned by the engineering thread. Cross-thread HUD/overlay state uses fixed-slot arrays or double-buffered lock-free channels (like `DirectNumericInputChannel` and `SnapHoverState`).
4. **Diagnostics & Hygiene:** No runtime `assert()` (use `static_assert` and `#ifdef _DEBUG` tagged `std::cout`). UTF-8 bytes, LF line endings. Every new persisted `ObjectType` must round-trip cleanly through `validations/bha_roundtrip` and `TransactionLog` Undo/Redo.
5. **Locked UI Decisions:** Keep mixed accent palette; keep full top ribbon visible on Tab 0 (`जंतर`); keep left Data Tree frameless and floating directly over the viewport.

#### Dependency Map & Execution Tracks

```mermaid
flowchart LR
    I1["1. 3D Draw Buckets & CAD Shading"]
    I2["2. Work Plane Visual, GRID3D & Construction 3D"]
    I3["3. Ortho/Std Views, ViewCube & Clip Box"]
    I4["4. Multi-Point 3D Create, Live Preview & 3D Numeric"]
    I5["5. 3D Multi-Select, Box Marquee, GPU Snap & Gizmo"]
    I6["6. Structural 3D: Slab/Plate, BoltGroup, CurvedMember"]
    I7["7. Piping 3D: Reducer, Valve, Pipe Run & Lib Expansion"]
    I8["8. Equipment & Freeform: Vessel/Tank, Pump, Extrude"]
    I9["9. Theme System, Ribbon Overflow, Icons & Tooltips"]
    I10["10. 3D Measure, Right-Click Palette & HUD Polish"]

    I1 --> I2
    I1 --> I3
    I1 --> I4
    I1 --> I5
    I2 --> I4
    I3 --> I5
    I4 --> I5
    I2 --> I6
    I4 --> I6
    I4 --> I7
    I6 --> I8
    I7 --> I8
    I1 --> I10
    I2 --> I10
    I9 --> I10
```

| # | Improvement | Track | Primary Deliverable | Unlocks / Wires Existing Stubs |
|---:|---|---|---|---|
| **1** | **3D Draw Buckets & CAD Shading** | Scene3D Rendering | Line, WBOIT Transparent/Ghosted & Double-Sided PSOs + directional/headlamp shading | `VIEW3D_TYPE`, `renderFlags`, `packedColor` alpha |
| **2** | **Visible Work Plane, `GRID3D` & Construction 3D** | Construction / Grids | Adaptive 3D work-plane grid, persistent `Grid3D` (Cartesian + Radial, uniform + absolute offsets), `ConstructionPoint/Line/Plane3D` | `CREATE_GRID3D`, `SnapKind::GridObject`, work-plane offset |
| **3** | **Ortho/Standard Views, ViewCube & Clip Box** | Scene3D Navigation | Perspective/Ortho toggle, Top/Front/Iso presets, clickable corner X/Y/Z triad/ViewCube, 6-plane clip box | `VIEW_PROJECTION`, `VIEW_TOP..ISO`, `CREATE/DELETE_TEMP_CLIP` |
| **4** | **Multi-Point 3D Creation, Preview & 3D Numeric Input** | Scene3D Modeling | 2/3-point creation workflows, amber 3D ghost preview, 3D `DirectNumericInput`, X/Y/Z axis lock, `Space` repeat | `DirectNumericOverlaySnapshot` (`slotCount=3`), `snapping.md` §15 |
| **5** | **3D Multi-Select, Marquee, GPU Snap & Transform Gizmo** | Scene3D Manipulation | Shift/Ctrl select, L→R / R→L box marquee, Stage 9 GPU snap broad-phase, interactive Move/Rotate/Copy/Mirror/Array Gizmo | Zero-clone `Placement3D` rotation path, `SELECT_*` filters |
| **6** | **Structural 3D Objects** | New 3D Types | `SlabPlate3D` (slabs/walls/plates/gratings), `BoltGroup3D` (instanced), `CurvedMember3D`, `LINE_MEMBER` roll/offsets | `CONCRETE_SLAB_*`, `LINE_ELEMENT_WALL`, `PLATE_*`, `BOLT_GROUP_*` |
| **7** | **Piping 3D Objects & Library Expansion** | New 3D Types | `Reducer3D`, `Valve3D`, connected `PipeRun` auto-routing, Primitive Library expansion (Cone/Frustum/Pipe/Bolt) | `CREATE_VALVE`, `CREATE_PIPING`, `100k Piping` milestone |
| **8** | **Equipment & 2D→3D Freeform Objects** | New 3D Types | `VesselTank3D` (with nozzles), `Pump3D`, `ExtrudeRevolve3D` (2D profile to 3D solid) | Water Tank POC, `CREATE_VVESSEL3D`, `CREATE_PUMP3D`, `CREATE_SWIPE2D` |
| **9** | **Theme System, Ribbon Overflow, Icons & Tooltips** | UI Polish | Light/Dark themes + bg overrides, `Settings.txt`, ribbon horizontal scroll, SVG icon sweep, hover tooltips & snap pill | `theme.md` Phases 1–4, Tab 0 Settings, 1080p overflow fix |
| **10** | **3D Measure, Context Palette & Productivity HUD** | UI Polish | 3D Distance/Angle/Clearance measure tool, right-click context & snap palette, live 3D status bar, Profile Picker & Tree badges | `snapping.md` Stage 6, daily CAD ergonomics |

---

#### Improvement 1 — 3D Line, Transparent & Double-Sided Draw Buckets + Enhanced CAD Shading

##### 1. Why & Current Gap
Today, `code-core/RenderScene3D-DirectX12.cpp` draws all Scene3D geometry through a single opaque, back-culled triangle PSO (`ShaderSceneVertex_16` + `ShaderScenePixel`), and `code-core/ShaderScenePixel.hlsl` uses pure vertical hemispherical lighting (`dot(norm, (0,0,1))`). As a result:
- Every vertical wall/column face receives the exact same brightness regardless of orientation, making 3D box corners and structural frames visually flat.
- `InstanceRecord::renderFlags` and `packedColor` alpha already exist in GPU memory (`code-core/RenderScene3D.h:122-128`), and `ShaderSceneCull.hlsl` already binds `InstanceSlotOf` (`t2`) and `Instances` (`t3`), yet nothing routes line topology, double-sided sheets, or transparent/ghosted objects.
- Without a **3D Line Topology bucket**, 3D grids, construction lines, centerlines, wireframe mode, and measure callouts cannot scale on the 10M GPU pipeline.

##### 2. Scope & Core Features
- **Draw Buckets via `InstanceRecord::renderFlags`** (preserving zero-clone appearance changes):
  - Bit 0 (`kRenderFlagTransparent`): **Weighted Blended OIT (WBOIT)** accumulation pass (additive accum RTV `R16G16B16A16_FLOAT` + multiplicative revealage RTV `R8_UNORM`, depth-test `LESS`, depth-write `OFF`, followed by a fullscreen composite pass onto the scene RTT).
  - Bit 1 (`kRenderFlagDoubleSided`): `D3D12_CULL_MODE_NONE` (essential for thin plates, open shells, clipped interiors).
  - Bit 2 (`kRenderFlagLineTopology`): `D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE` + `IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST)` for grids, construction lines, centerlines, and wireframe overlays.
  - Up to 6 active PSOs (4 triangle buckets: Opaque-Back, Opaque-Double, WBOIT-Transparent-Back, WBOIT-Transparent-Double + 2 line buckets: Opaque-Line, Transparent-Line) plus 1 fullscreen WBOIT composite PSO, hoisted from per-tab to **device scope** (eliminating redundant per-tab PSO duplication flagged in `graphics.md`).
- **Per-Viewport Display Modes (`Commands::VIEW3D_TYPE` split dropdown):**
  - `Shaded` (default), `Shaded + Edges` (wireframe edge/crease overlay or polygon-offset depth-bias pass), `Wireframe` (rasterizer `D3D12_FILL_MODE_WIREFRAME` PSO—zero geometry duplication), and `X-Ray / Ghosted` (per-Viewport `b2` override alpha).
  - Optional per-object-per-Viewport `DisplayModeMask` (second 8-byte reserved-tile buffer alongside `VisibilityMask`, respecting Invariant 2) for "ghost structure, keep piping opaque" workflows.
- **Camera-Relative 3-Point CAD Headlamp Shading:**
  - Upgrade `ShaderScenePixel.hlsl` by passing `cameraForward` / `cameraRight` (or key/fill light directions derived from the camera frame) in `b0` (`ConstantBuffer`).
  - Combine existing sky/ground hemisphere ambient (~45%) + camera-offset key directional diffuse (~45%, offset ~25° up-right of view so adjacent orthogonal faces always have crisp contrast) + subtle rim/fill + Blinn-Phong metallic specular modulated by `materialIndex` (matte concrete vs brushed steel vs painted pipe).

##### 3. Architecture & GPU Design
- **Compute Compaction Routing (`code-core/ShaderSceneCull.hlsl`):**
  - Partition `SceneCullScratch::visibleIndirect` into fixed non-overlapping bucket slices (or 4 small count slots in `VisibleCount`, 16 bytes total) so one compute pass routes each surviving template into Opaque / DoubleSided / WBOIT-Transparent / Line buckets in a single dispatch wave, followed by at most 4–6 `ExecuteIndirect` calls per Viewport (skipping empty buckets via GPU count).
  - Keep `renderFlags` read directly from `Instances[InstanceSlotOf[gpuInstanceIndex]]` in `ShaderSceneCull.hlsl`—never copied into the 24-byte `IndirectCommand` template—so toggling transparency/wireframe never clones a geometry page.
- **Color & Material Table:** Expand `ConstantBuffer` (`b0`, VS+PS visible) with `float4 keyLightDir`, `float4 fillLightDir`, `float4 cameraPos`, `uint viewportDisplayMode`, `float ghostAlpha`.

##### 4. Key File Touchpoints
- `code-core/RenderScene3D.h` (`kRenderFlag*` constants, bucket slice layout)
- `code-core/RenderScene3D-DirectX12.h` & `code-core/RenderScene3D-DirectX12.cpp` (device-scope PSOs, multi-bucket `SceneCullScratch`, WBOIT offscreen targets & composite pass, `VIEW3D_TYPE` draw loop)
- `code-core/ShaderSceneCull.hlsl`, `code-core/ShaderSceneVertex_16.hlsl`, `code-core/ShaderScenePixel.hlsl` (+ new WBOIT accumulation/composite pixel shaders)
- `code-core/UserInterface.h` & `code-core/Main.cpp` (enable `VIEW3D_TYPE` split dropdown)

##### 5. Design Decisions & Open Questions
> **[DECIDED 1.1] Transparent Ordering Strategy — Weighted Blended OIT Upfront:**
> - **Decision:** Invest in **Weighted Blended OIT (WBOIT)** upfront (2 offscreen accumulation RTVs: `R16G16B16A16_FLOAT` accum + `R8_UNORM` revealage, plus a fullscreen composite pass) for artifact-free overlapping glass, ghosted assemblies, and fluid volumes.
> - **Open Architectural Review:** How WBOIT interacts with the 64-bit per-object masks (`VisibilityMask` / per-SubTab flags) in each tab still needs a dedicated walkthrough before implementation. *(Key property to verify: `ShaderSceneCull.hlsl` tests `VisibilityMask` to drop hidden objects first, then routes objects whose `renderFlags`/`packedColor` alpha is transparent OR whose SubTab bit is set in `DisplayModeMask` into the WBOIT bucket; because WBOIT accumulation is order-independent, it pairs naturally with `InterlockedAdd` compaction without sorting, and each 64-bit mask remains an independent `<= 8 B` atomic word under Invariant 2.)*
>
> **[OPEN 1.2] "Shaded + Edges" Implementation:**
> - *Option A:* Hardware wireframe PSO with slight depth bias over the solid pass (shows all tessellation triangles unless filtered).
> - *Option B:* Dedicated **feature-edge index list** emitted by generators (only sharp creases/outlines, e.g., 12 edges of a cuboid, I-beam flange edges) drawn in the Line bucket—far cleaner CAD aesthetics at modest memory cost.

##### 6. Verification
- Render a cuboid + cylinder + I-beam `LINE_MEMBER` scene: confirm adjacent 90° vertical faces have visibly distinct shading; toggle `Shaded` / `Wireframe` / `Ghost` via `VIEW3D_TYPE`; verify overlapping transparent objects composite cleanly under WBOIT at all orbit angles; verify `[gpu][cull]` telemetry shows `clones=0` when toggling display modes and `overflow=0`; verify GPU pick clicks cleanly through ghosted objects onto opaque objects behind them.

---

#### Improvement 2 — Visible 3D Work Plane, Persistent `GRID3D` Coordinate System & 3D Construction Objects

##### 1. Why & Current Gap
`Viewport::workPlane` (`code-core/Snap.h:156-164`) already drives 3D placement depth and ambient rounding, and `SNAP3D_WORKPLANE_X/Y/Z` buttons exist in the ribbon—yet **the work plane is completely invisible** in the 3D viewport, has no offset input, and cannot be aligned to a face. Meanwhile, `Commands::CREATE_GRID3D` is disabled in `AllUIControls`, `SnapKind::GridObject` exists in `Snap.h` with no 3D producer, and engineers have **zero 3D construction aids** (points, reference lines, elevation datums) to lay out a water tank foundation, column bays, or pipe-rack tiers.

##### 2. Scope & Core Features
1. **Visible Adaptive 3D Work Plane Grid (Per-Viewport, Transient):**
   - Renders an infinite-feeling faded reference grid on `Viewport::workPlane` (normal X, Y, or Z, at `workPlane.offset`) using an analytical anti-aliased grid pixel shader (screen-space `fwidth` dual-level 1-2-5 major/minor grid, distance-faded near horizon, crisp red/green/blue origin axes) — **zero CPU vertex regeneration on camera move**.
   - Wire `F7` in Scene3D to toggle work-plane grid visibility (matching Page2D `F7`).
   - Add **Work-Plane Offset** numeric control (clickable badge in Status Bar + ribbon control) and **"Set Work Plane from Picked Face / Elevation"** action.
   - Extend `SnapWorkPlane` to optionally support an **Oblique Plane** (`origin`, `normal`, `uAxis`, `vAxis`, `bool isOblique`) for sloped roofs, inclined pipe racks, and angled vessel nozzles (`snapping.md` §17).
2. **Persistent Structural/Plant `GRID3D` Object (`ObjectType::Grid3D = 40`):**
   - Mirrors `Grid2D` (`code-core/DataStorage_GRID2D.proto`) extended into 3D engineering coordinates (STAAD / Tekla / PDMS style):
     - **`origin` stored in `double`** (`originX`, `originY`, `originZ` — full plant-coordinate precision), while **all offsets/spacings are stored in `float32`** (relative to `origin`, plenty of precision), plus `rotationZRadians` and optional `Placement3D`.
     - **Dual Shape Modes (Simultaneous Storage):** Supports both **Cartesian (`X / Y / Z`)** and **Radial / Cylindrical (`R / θ / Z`)** grids (`gridShapeMode`), with **both Cartesian and Radial member variables stored simultaneously** on `GRID3D` so accidentally toggling between modes never loses previously authored data.
     - **Dual Spacing Modes Per Axis (`X`, `Y`, `Z` — and Radial/Angular):** Each axis supports two modes stored side-by-side (deliberate redundancy, acceptable because even a mega project has at most ~1,000 grid objects, to be documented explicitly in the docs):
       1. **Uniform spacing mode:** uniform step (`float32`) + bay/level count.
       2. **Varying spacing mode:** explicit **absolute offset value (`float32`) of each grid axis** from origin (e.g., X: `0, 6.0, 12.0, 16.5` m; Z: `0.0, 3.5, 7.0, 10.5` m).
     - Axis labels (`xLabels` `A, B, C, D`, `yLabels` `1, 2, 3`, `zLabels` `EL +0.000, EL +3.500, TOS +7.000`, plus radial/angular labels), `extensionM` (overhang past outer grid lines), `showVerticalColumns` (vertical grid risers at intersections), `activeLevelFilter` (show all levels or highlight one elevation).
   - **Rendering:** Emits crisp grid lines via the **3D Line Bucket** (Improvement 1), with screen-space **Grid Bubble Labels** (`A`, `1`, `EL +3.500`) projected onto the UI overlay pass so labels stay razor-sharp at any zoom and DPI without blurry 3D textures.
   - **Snapping:** `SnapPointsForObject(ObjectType::Grid3D, ...)` exports every `(X_i, Y_j, Z_k)` (or `(R_i, θ_j, Z_k)`) 3D grid intersection with `SnapKind::GridObject` (priority 11), immediately enabling exact column/beam/equipment placement!
   - **One-Click Elevation Work Plane:** Clicking a `GRID3D` elevation label (or selecting a level in Properties Pane) snaps `Viewport::workPlane` directly to that `Z` elevation.
3. **Persistent 3D Construction Objects (`ObjectType::ConstructionPoint3D = 41`, `ConstructionLine3D = 42`, `ConstructionPlane3D = 43`):**
   - **`ConstructionPoint3D`:** Exact 3D reference node (`position`, `markerSizeM`, `label`, `color`, `placement`), rendered as a 3-axis 3D crosshair; exports `SnapKind::End` / `ObjectDefined`.
   - **`ConstructionLine3D`:** Segment, ray, or extended construction axis between `p1` and `p2` (rendered dashed/stippled in cyan/amber via Line Bucket); exports `End`, `Mid`, and `Nearest`/`Intersection` snaps.
   - **`ConstructionPlane3D`:** Named translucent bounded reference plane (`origin`, `normal`, `uAxis`, `width`, `height`, `label`, `color`) drawn in the WBOIT Transparent-DoubleSided bucket with border outline; right-click → *"Align Work Plane to this Plane"*.
   - **Non-BOM / Construction Flag:** All construction objects carry a `kLifecycleFlagConstruction` bit so future BOM/Export/Analysis passes automatically skip them, and a single ribbon/shortcut toggle hides/shows all construction aids per SubTab via `VisibilityMask`.

##### 3. Persistence & Undo/Redo
- New protos: `DataStorage_GRID3D.proto`, `DataStorage_CONSTRUCTION_POINT3D.proto`, `DataStorage_CONSTRUCTION_LINE3D.proto`, `DataStorage_CONSTRUCTION_PLANE3D.proto` (all with field 20 `Placement`).
- Full `PropertyID` registration so engineers can edit uniform steps, absolute offset lists (`"0, 6, 12, 16.5"`), elevation strings (`"0, 3.5, 7"`), mode switches, labels, and colors live in the Properties Pane with full Undo/Redo.

##### 4. Key File Touchpoints
- `code-core/CommonNamedNumbers.h` (ObjectType 40–43, `IsGeometry3DObjectType` update)
- `code-core/डेटा-सामान्य-3D.h` & `code-core/डेटा-सामान्य-3D.cpp` (structs, `GetGeometry`, `encode`/`decode`, `PropertyTable`)
- `code-core/DataStorage.cpp` (`GeometryForObject`, `PlacementForObject`, `WorldMatrixForObject`, `SnapPointsForObject`)
- `code-core/RenderScene3D-DirectX12.cpp` + new `ShaderWorkPlaneGridVertex.hlsl` / `ShaderWorkPlaneGridPixel.hlsl`
- `code-core/Snap.h`, `code-core/UserInterface.h`, `code-core/UserInterface.cpp` (enable `CREATE_GRID3D`, add construction commands & projected bubble overlay)

##### 5. Design Decisions & Open Questions
> **[DECIDED 2.1] `GRID3D` Coordinate Precision:**
> - **Decision:** `origin` is stored in **`double`**; all axis offsets/spacings are stored in **`float32`** (sufficient precision relative to origin; vertices emitted in `float32` local coordinates + `Placement3D`).
>
> **[DECIDED 2.2] `GRID3D` Cartesian + Radial & Uniform + Varying Offsets:**
> - **Decision:** Support **both Cartesian (`X/Y/Z`) and Radial/Cylindrical (`R/θ/Z`)** modes with **both sets of member variables kept simultaneously** so accidental mode flips never lose prior data. Also support **two spacing modes on every axis (X, Y, Z and Radial/Angular)**: *uniform spacing* vs *varying absolute offset values per grid axis*, accepting deliberate storage redundancy (even mega projects carry at most ~1,000 grid objects). Document these rules explicitly in the user/architecture docs.

##### 6. Verification
- Create a 3×3×3 `GRID3D` (6 m bays, 3.5 m stories) and flip to Radial mode and back → verify zero data loss, grid lines + screen-space `A..D`, `1..4`, `EL +0..+7` bubbles render crisply; snap `LINE_MEMBER` columns and beams to 3D grid intersections and verify exact coordinates in Properties Pane; save/reload `.bha` via `validations/bha_roundtrip` and confirm 100% fidelity + Undo/Redo.

---

#### Improvement 3 — Orthographic Projection, Standard & Isometric Views, Interactive 3D ViewCube & Clipping Box

##### 1. Why & Current Gap
`code-core/RenderScene3D-DirectX12.cpp:476` hardcodes `XMMatrixPerspectiveFovLH` only. Sixteen camera/view buttons in `code-core/UserInterface.h:620-645` (`VIEW_PROJECTION`, `VIEW_ISOMETRIC`, `VIEW_TOP/BOTTOM/FRONT/BACK/LEFT/RIGHT`, `CREATE_TEMP_CLIP`, `DELETE_TEMP_CLIP`) are already defined with command IDs but disabled (`isEnabled = false`). Furthermore, users have no corner **XYZ Orientation Triad / ViewCube**, making it easy to lose spatial orientation while orbiting, and no way to slice open a dense plant or tank interior.

##### 2. Scope & Core Features
1. **Perspective ↔ Orthographic Camera (`code-core/RenderScene3D.h`):**
   - Extend `CameraState` with `bool isOrthographic = false;` and `float orthoHalfHeight = 6.0f;`.
   - When toggling between Perspective and Ortho, compute `orthoHalfHeight = distance(position, target) * tan(fov * 0.5f)` (and vice versa) so the framed object stays the **exact same size on screen** with zero visual jump!
   - Update mouse-wheel zoom, pan speed, `ZoomSceneToExtents`, `Scene3DBuildProjection` (ray origin shifts per pixel instead of diverging from eye!), and `ShaderSceneCull.hlsl` LOD `focalPixels` formula so picking, snapping, and LOD work seamlessly in orthographic mode.
2. **Standard & Isometric View Presets + Smooth Camera Interpolation:**
   - Wire `VIEW_TOP` (+Z), `VIEW_BOTTOM` (-Z), `VIEW_FRONT` (-Y), `VIEW_BACK` (+Y), `VIEW_LEFT` (-X), `VIEW_RIGHT` (+X), and `VIEW_ISOMETRIC` split dropdown (`ISO-1..ISO-4` + `ISO-5..8` bottom corners).
   - Add Numpad / hotkeys (e.g., `Numpad 7/1/3` Top/Front/Right, `Numpad 5` Ortho toggle, `Numpad 0` Iso) and brief ~180 ms ease-out slerp transition between view presets (instant snap if user starts dragging).
3. **Interactive Corner 3D Orientation Triad & Clickable ViewCube:**
   - Render a crisp, fixed-pixel-size (~84×84 logical px) 3D orientation gizmo in the top-right corner of the 3D scene viewport (inside the scene area, left of the Properties Pane when open), using the existing depth-disabled overlay pattern from `Selection3D`'s rotation cube (`CubeVertex`/`CubePixel`).
   - Shows color-coded **X (Red) / Y (Green) / Z (Blue)** axes + clickable cube faces (`+X / -X / +Y / -Y / +Z / -Z` or `TOP / BOT / FRONT / BACK / LEFT / RIGHT` strictly anchored to **X / Y / Z**), edges, and corners; hover highlights the face/corner, click smoothly transitions the camera, and dragging directly on the ViewCube orbits the scene!
   - Plant North / East mapping (which axis represents North or East, or a true-north azimuth angle) is stored as **separate scene/project metadata**, decoupled from the ViewCube's X/Y/Z axes.
4. **Interactive 3D Temporary Section / Clipping Box (`CREATE_TEMP_CLIP` / `DELETE_TEMP_CLIP`):**
   - Per-Viewport `ClipBox3D { bool enabled; XMFLOAT3 minW; XMFLOAT3 maxW; }` (6 axis-aligned world planes initially, expandable to 6 general `float4` planes).
   - Pass `clipMin` / `clipMax` + `clipEnabled` in `ConstantBuffer` (`b0`, VS+PS visible). `ShaderScenePixel.hlsl` and `ShaderScenePickPixel.hlsl` execute `clip()` on fragments outside the box—so **GPU picking also respects the clip box** (you can pick equipment *inside* a sliced-open water tank!).
   - Draw the clip box's 12 wireframe edges + 6 draggable face-center handles in the 3D Line/Overlay pass; dragging a face handle slides that clip plane live at 60 FPS with zero geometry edits.

##### 3. Key File Touchpoints
- `code-core/RenderScene3D.h` (`CameraState`, `ClipBox3D`)
- `code-core/RenderScene3D-DirectX12.cpp` (ortho projection matrix, clip constants, ViewCube overlay pass)
- `code-core/Selection3D-DirectX12.cpp` (ortho inverse-VP pick ray + clip-box aware picking)
- `code-core/ShaderScenePixel.hlsl`, `code-core/ShaderScenePickPixel.hlsl`, `code-core/ShaderSceneHighlightPixel.hlsl`
- `code-core/विश्वकर्मा.cpp` (`Scene3DBuildProjection` ortho ray math, standard view presets, ViewCube hit-testing, clip-face drag)
- `code-core/UserInterface.h` & `code-core/Main.cpp` (enable all Views buttons)

##### 4. Design Decisions & Open Questions
> **[DECIDED 3.1] ViewCube Face Labels & Plant North:**
> - **Decision:** Stick strictly to **X / Y / Z** on the ViewCube and triad. Which axis represents **East or North** (true-north / plant orientation) will be stored as separate scene/project metadata rather than baked into the ViewCube face labels.

##### 5. Verification
- Switch between Perspective and Orthographic while inspecting a 10 m column grid: verify zero jump in framing size, accurate picking & snapping in Ortho Top/Front/Iso views, clickable ViewCube rotation, and slicing a closed cylinder/cuboid with `CREATE_TEMP_CLIP` to pick an object hidden inside it.

---

#### Improvement 4 — Multi-Point Interactive 3D Creation, Live 3D Ghost Preview & 3D Direct Numerical Input

##### 1. Why & Current Gap
In `code-core/विश्वकर्मा.cpp:2644-2669`, `HandlePrimitive3DPlacementInput` currently drops a **single fixed-default-size object on a single left click**, with no preview and no way to specify endpoints, dimensions, or lengths during placement—forcing users to drop a random-sized beam and then manually type all coordinates into the Properties Pane. Meanwhile, Page2D already has live amber preview and `DirectNumericOverlaySnapshot` (`code-core/विश्वकर्मा.h:150-162`), which **already allocates `slotCount = 3` and `hoverZ` specifically for Scene3D**, waiting to be wired up!

##### 2. Scope & Core Features
1. **Multi-Point Interactive Creation State Machine (Per-Tab, Engineering Thread):**
   - **Axis-shaped 2-click tools** (`LINE_MEMBER`, `PIPE`, `CYLINDER`, `CONE`, `FRUSTUM_OF_CONE`, `TEE`, `FLANGE`, `ConstructionLine3D`):
     - Click 1: `p1` (snapped to 3D object/grid/work plane).
     - Move cursor: live 3D preview stretches from `p1` to current snapped `p2` (with live length & ΔX/ΔY/ΔZ readout).
     - Click 2: commits object at exact `(p1, p2)` with `TransactionCommit`! For `LINE_MEMBER` / `PIPE`, optionally chain `p2` as the next `p1` (continuous member drawing until `Esc` or right-click).
   - **Box / Footprint-then-Height 3-click tools** (`CUBOID`, `PYRAMID`, `FRUSTUM_OF_PYRAMID`):
     - Click 1: base corner 1 on work plane → Click 2: base corner 2 (live footprint rectangle) → Click 3: height along work-plane normal (live extruded box).
   - **Center + Radius 2-click tools** (`SPHERE`, `TORUS`, `ELLIPSOID`, `ELBOW`):
     - Click 1: center → Click 2: radius (and second radius / sweep angle where applicable).
2. **Live 3D Amber Ghost Preview (Zero-Clone Overlay):**
   - Lightweight lock-free double-buffered preview mesh channel (`Scene3DPreviewChannel`, mirroring Page2D's RCU live preview) rendered in the translucent amber + wireframe Line bucket after the main scene pass—never touches `GeometryPage`s or `InstanceArena` until final commit.
3. **3D Direct Numerical Input (Extending Page2D's Proven Channel):**
   - Populate `tab.directNumericOverlay` with `slotCount = 3` (`X`, `Y`, `Z` or `dX`, `dY`, `dZ`, or `Length` along active direction vector).
   - Typing digits while placing immediately opens the floating input pill near the cursor:
     - Absolute: `10.5, 4.0, 3.5` + `Enter`
     - Relative from anchor: `@0, 0, 3.5` + `Enter` (e.g., exact 3.5 m vertical column!)
     - Distance-along-ray: while hovering along an axis/ortho/snap direction, type `6.0` + `Enter` to commit a point **exactly 6.0 m along the cursor direction**!
     - `Tab` cycles between `X / Y / Z` (or `Length / Azimuth / Elevation`) fields.
4. **Per-Operation Axis Lock (`X`, `Y`, `Z`) & `Space` Repeat (`snapping.md` Stage 10 & 13):**
   - Pressing `X`, `Y`, or `Z` while placing/dragging locks the cursor ray onto the line through the anchor parallel to world X, Y, or Z (with a crisp colored infinite guide line in the 3D Line bucket); pressing the same key again unlocks.
   - Pressing `Shift+X / Shift+Y / Shift+Z` locks movement to the plane perpendicular to that axis (YZ / XZ / XY plane through the anchor).
   - Pressing `Space` repeats the last committed 2D or 3D command.

##### 3. Key File Touchpoints
- `code-core/विश्वकर्मा.h` (`Scene3DCreationState`, `Scene3DPreviewChannel`)
- `code-core/विश्वकर्मा.cpp` (multi-point state machine, `X/Y/Z` axis constraint math, 3D numeric parser, `Space` repeat)
- `code-core/RenderScene3D-DirectX12.cpp` (render transient preview mesh + axis-lock guide line)
- `code-core/UserInterface.cpp` (verify 3-slot pill rendering for `DirectNumericOverlaySnapshot`)

##### 4. Verification
- Draw a 4-column, 4-beam steel portal frame solely with `CREATE_LINE_MEMBER` + 3D Grid snaps + `@0,0,4.0` vertical entry + `X`/`Y` axis locks: verify zero clicks into Properties Pane needed, exact coordinates on every member, clean live preview throughout, and 1-step Undo per member.

---

#### Improvement 5 — 3D Multi-Selection, Window/Crossing Marquee, GPU Snap Broad-Phase & Interactive 3D Transform Gizmo

##### 1. Why & Current Gap
Currently:
- `code-core/विश्वकर्मा.cpp:1788-1790` explicitly clears `selectedObjectIds` on every pick (`// Single-select`)—there is no Shift-add, Ctrl-toggle, or box marquee selection in Scene3D.
- The **zero-clone `Placement3D` move data path is shipped**, yet there is **no interactive Move/Rotate/Copy/Mirror/Array tool or 3D Gizmo**, and **`Placement3D` rotation has never been exercised**.
- `Scene3DGatherObjectSnaps` (`code-core/विश्वकर्मा.cpp:1523`) scans all `storageObjects3D` in O(n) on the CPU on every hover (`snapping.md` Stage 9 is unbuilt), which will stall hover snapping on 100k+ models.

##### 2. Scope & Core Features
1. **3D Multi-Selection, Box Marquee & Discipline Filters:**
   - `Shift+Click`: add to `selectedObjectIds`; `Ctrl+Click`: toggle membership; `Ctrl+A`: select all visible in active SubTab; `Esc`: clear selection.
   - **Window vs Crossing Box Marquee (Left-Drag on empty viewport space when not orbiting, or dedicated marquee trigger):**
     - Left-to-Right drag (solid blue box): **Window select** (only objects whose world AABB projects wholly inside the marquee).
     - Right-to-Left drag (dashed green box): **Crossing select** (any object touched by the frustum or appearing in the GPU ID-buffer region readback!).
   - Wire `SELECT_ANYTHING`, `SELECT_PIPING`, `SELECT_BEAMCOLUMNS`, `SELECT_REINFORCEMENT`, `SELECT_TEMPLATES` (`AllUIControls` Common → Select) as latched selection filter masks.
2. **GPU Pick Broad-Phase for 3D Snapping (`snapping.md` Stage 9):**
   - Reuse `PickPassContext` (made **per-monitor/render-thread** to fix the multi-window risk noted in `snapping.md` §18!) with a 25×25 px hover readback box returning up to 16 unique `gpuInstanceIndex` hits under the cursor.
   - `Scene3DGatherObjectSnaps` calls `SnapPointsForObject` **only on those ≤16 GPU-hit objects** (plus active `GRID3D` / construction objects), reducing 3D hover snap cost from O(N) to O(1) even at 10M objects!
3. **Interactive 3D Transform Gizmo & 3D Transform Tools (Move, Rotate, Copy, Mirror, 3D Array):**
   - **Screen-Space-Constant 3D Gizmo Overlay** (rendered depth-disabled at selection centroid, using the `CubeRootSignature` overlay pipeline):
     - **Translate Mode (`G` / `EDIT_MOVE`):** 3 RGB axis arrows (`X/Y/Z`) + 3 planar drag squares (`XY/YZ/XZ`) + center free-drag on work plane.
     - **Rotate Mode (`R` / `EDIT_ROTATE`):** 3 RGB rotation rings (`X/Y/Z` axes) with live angular wedge & degree readout (snap to 5°/15° increments with `Shift`, or type exact angle via Direct Numeric Input).
   - **Hot-Drag Zero-Clone Execution:**
     - During drag, emit transform-only `MODIFY` commands every mouse move (writing only the 64-byte `InstanceRecord` + 4-byte `InstanceSlotOf` redirect—zero page clones, 60+ FPS even when dragging 1,000 objects!).
     - Commit ONE consolidated `TransactionBegin` / `TransactionCommit` on mouse-up (so dragging 200 frames produces 1 clean Undo step, never 200!).
   - **First Real Exercise of `Placement3D` Quaternion Rotation:**
     - Build `RotateSelectedSceneObjects(tab, pivotWorld, axisWorld, angleRad)` updating `placement.orientation` + orbiting `placement.origin` about `pivotWorld`. Explicitly test and verify the Property Pane's world↔authored inverse transform and `SnapPointsForObject` rotation composition!
   - **3D Copy (`EDIT_COPY`), 3D Mirror (`EDIT_MIRROR` across plane/axis), and 3D Linear/Polar Array:**
     - Enable `EDIT_MOVE`, `EDIT_ROTATE`, `EDIT_COPY`, `EDIT_MIRROR` to work seamlessly in **both** Page2D and Scene3D depending on the active SubTab type.

##### 3. Key File Touchpoints
- `code-core/Selection3D-DirectX12.h` & `code-core/Selection3D-DirectX12.cpp` (25×25 snap broad-phase readback, box marquee ID readback, Gizmo mesh & draw pass)
- `code-core/विश्वकर्मा.cpp` (multi-select, marquee, `RotateSelectedSceneObjects`, Gizmo ray-axis/ray-plane hit testing, O(1) GPU-filtered `Scene3DGatherObjectSnaps`)
- `code-core/UserInterface.h` & `code-core/Main.cpp` (wire `SELECT_*` filter toggles + 3D transform commands)

##### 4. Verification
- Select 500 objects via Right-to-Left crossing box → drag along +X with Gizmo arrow → confirm `[gpu][cull]` / copy-thread stats report **0 geometry page clones** → rotate 45° around Z → confirm Properties Pane shows accurate rotated world coordinates and `SnapPointsForObject` snaps to rotated corners → `Ctrl+Z` restores exact pre-drag state in 1 step.
- Verify 3D hover snapping remains < 1 ms CPU time on a 100,000-object generated structural scene.

---

#### Improvement 6 — New Structural 3D Object Types: `SLAB_PLATE_3D`, `BOLT_GROUP_3D`, `CURVED_MEMBER_3D` & `LINE_MEMBER` Enhancements

##### 1. Why & Current Gap
In `code-core/डेटा-संरचना.h:47-84` and `code-core/UserInterface.h:655-674`, `LINE_MEMBER` is the ONLY implemented structural 3D type! Meanwhile `PLANER_2D`, `STRUCTURAL_CURVED_MEMBER`, `CONCRETE_SLAB_POLY/RECT`, `LINE_ELEMENT_WALL`, `PLATE_RECTANGULAR/POLYGONAL`, `GRATING_POLY`, and `BOLT_GROUP_RECT/CIRCULAR` are all stubbed or disabled. You cannot model a concrete water tank floor slab, tank walls, steel base plates, pipe-rack walkways/gratings, or bolted connections without these.

##### 2. Scope & Core Features
1. **`SLAB_PLATE_3D` (`ObjectType::SlabPlate3D = 44` — realizes `PLANER_2D`):**
   - One unified, rock-solid planar-solid object serving **Concrete Slabs, Structural Walls, Steel Plates (base/gusset/stiffener), and Gratings**, distinguished by `uint8_t elementKind` (`ConcreteSlab = 0, Wall = 1, SteelPlate = 2, Grating = 3, ChequeredPlate = 4`).
   - **Data Model:**
     - Local plane frame: `origin` (`Point3F`), `normal` (`Point3F`), `uAxis` (`Point3F`).
     - `thickness` (meters), `offsetAlignment` (`Top / Center / Bottom` along normal—so engineers specify "TOS EL +7.000, 200 mm down" naturally!).
     - `outerContour[]` (2D polygon points in `(u, v)` plane coordinates, supporting concave polygons via ear-clipping triangulation!).
     - `openings[][]` (zero or more inner 2D cutout polygons—crucial for tank manholes, pipe penetrations, and stairwells!).
     - `materialGrade` (`c_string`, e.g., `"M30"`, `"IS2062 E250"`), `color`, `Placement3D`.
   - **Wires 6 Ribbon Buttons at Once:** `CONCRETE_SLAB_RECT`, `CONCRETE_SLAB_POLY`, `LINE_ELEMENT_WALL` (2-point vertical wall creator generating a vertical `SLAB_PLATE_3D`!), `PLATE_RECTANGULAR`, `PLATE_POLYGONAL`, `GRATING_POLY`.
   - **Snapping:** Exports all top/bottom contour corners (`End`), edge midpoints (`EdgeMid`), top/bottom face centers (`FaceCenter`), and opening centers (`Center`).
2. **`BOLT_GROUP_3D` (`ObjectType::BoltGroup3D = 45` — Instanced!):**
   - Wires `BOLT_GROUP_RECT` and `BOLT_GROUP_CIRCULAR` (flange bolt circles + baseplate anchor bolt grids!).
   - **Data Model:** `origin`, `normal`, `uAxis`, `patternKind` (`Rectangular` vs `Circular`), `rows`, `cols`, `pitchX`, `pitchY` (or `boltCount`, `pcdDiameter`, `startAngleDeg`), `boltDiameterMm` (M12..M48 standard catalog), `gripLengthM`, `includeNut`, `includeWasher`, `color`, `Placement3D`.
   - **GPU Efficiency:** Emits instanced sub-parts or compact low-poly hexagonal prisms (and ties into Primitive Library expansion in Improvement 7 so 50,000 bolts consume minimal VRAM).
   - **Snapping:** Exports group center (`Center`) and individual bolt-axis start/end centers (`ObjectDefined`).
3. **`CURVED_MEMBER_3D` (`ObjectType::CurvedMember3D = 46` — realizes `STRUCTURAL_CURVED_MEMBER`):**
   - Circular-arc structural beam/ring-beam (essential for circular water-tank ring beams and dome tension rings!) sweeping any `SteelProfileCatalog` profile (`profileId`) along a 3D circular arc (`center`, `normal`, `startPoint`, `sweepAngleRadians`, `rollAngleDegrees`, `segments`).
4. **`LINE_MEMBER` Schema v4 Engineering Upgrades:**
   - Add explicit **`rollAngleDegrees`** (STAAD `BETA` angle), **`startOffsetM` / `endOffsetM`** (clear-span cutbacks from column faces), and **`cardinalPoint`** (Center / Top-Center / Bottom-Center / Left / Right so beams align flush at Top-of-Steel!).
   - Wire `LINE_ELEMENT_COLUMN` (vertical 1-click/2-click helper defaulting to I-section/column orientation) and `LINE_ELEMENT_BEAM` (horizontal helper defaulting to Top-of-Steel alignment) onto `LINE_MEMBER`.

##### 3. Key File Touchpoints
- `code-core/CommonNamedNumbers.h` (ObjectType 44–46, `kGeometry3DLineMemberSchemaVersion = 4`)
- `code-core/डेटा-संरचना.h` & `code-core/डेटा-संरचना.cpp`
- New protos: `DataStorage_SLAB_PLATE3D.proto`, `DataStorage_BOLT_GROUP3D.proto`, `DataStorage_CURVED_MEMBER3D.proto`, plus update `code-core/DataStorage_LINE_MEMBER.proto`
- `code-core/DataStorage.cpp`, `code-core/PropertyID.h`, `code-core/PropertyPane.cpp`, `code-core/UserInterface.h`

##### 4. Verification
- Model a complete elevated water-tank staging frame: concrete raft slab with pipe opening (`SLAB_PLATE_3D`), steel base plates + anchor `BOLT_GROUP_3D`, rolled columns & beams (`LINE_MEMBER` with `rollAngleDegrees = 90°` and Top-of-Steel alignment), and circular ring beam (`CURVED_MEMBER_3D`). Verify Properties Pane editing, Undo/Redo, and 100% `.bha` round-trip.

---

#### Improvement 7 — New Piping 3D Object Types: `REDUCER_3D`, `VALVE_3D`, Connected `PIPE_RUN` Routing & Global Primitive Library Expansion

##### 1. Why & Current Gap
The Roadmap explicitly targets **"100,000 objects in Piping"** and **"Pumping System Piping Design"** for the Water Tank POC. Today `code-core/डेटा-पाइप.h` implements `PIPE`, `ELBOW`, `TEE`, and `FLANGE`, while `REDUCER`, `VALVE`, and `PIPE_SPOOL` are empty stubs. Worse, placing a pipeline today means manually placing disconnected primitives, and only Sphere/Cuboid/Cylinder are in `PrimitiveLibraryTable`—so 100,000 pipes/cones/flanges still allocate bespoke vertex pages!

##### 2. Scope & Core Features
1. **`REDUCER_3D` (`ObjectType::Reducer3D = 47`):**
   - Parametric Concentric & Eccentric pipe reducer: `p1`, `p2`, `od1`, `id1`, `od2`, `id2`, `isEccentric`, `flatSideAxis` (flat-bottom for pipe racks / flat-top for pump suction to prevent air pockets!), `colorOuter/Inner/Cap`, `Placement3D`.
   - Exports exact port-center snap points (`SnapKind::ObjectDefined`) at `p1` and `p2` (with port normal direction metadata for auto-alignment!).
2. **`VALVE_3D` (`ObjectType::Valve3D = 48`, wires `CREATE_VALVE`):**
   - Parametric industrial valve generator supporting 5 core types via `uint8_t valveKind`:
     - `Gate` (body + flanges + bonnet + stem + handwheel)
     - `Globe` (spherical body + flanges + bonnet + handwheel)
     - `Ball` (compact body + quarter-turn lever handle)
     - `Butterfly` (wafer/lug disc body + gear/lever operator)
     - `Check` (swing/lift body + flow-direction arrow boss)
   - Fields: `p1`, `p2` (face-to-face), `outsideDiameter`, `insideDiameter`, `flangeOD`, `endType` (`Flanged / ButtWeld / SocketWeld`), `operatorType` (`Handwheel / Lever / Gear / MOV`), `stemDirectionAngleDeg` (orient handwheel for operator access!), `tagName` (e.g., `"XV-101"`), `colorBody`, `colorOperator`, `Placement3D`.
   - Exports exact inlet/outlet port snaps (`SnapKind::ObjectDefined`) + handwheel top center (`ObjectDefined`, useful for clearance checks!).
3. **Standardized Piping Port Snapping & Interactive Connected `PIPE_RUN` Routing (`CREATE_PIPING`):**
   - Define a lightweight `PipingPort3D { XMFLOAT3 position; XMFLOAT3 outwardNormal; float outerDiameter; float innerDiameter; }` query helper for `PIPE`, `ELBOW`, `TEE`, `FLANGE`, `REDUCER_3D`, `VALVE_3D`, and equipment nozzles.
   - **Smart Routing Mode (`Commands::CREATE_PIPING`):**
     - Click start port (auto-inherits `OD/ID` from clicked nozzle/flange/pipe!) → click successive 3D waypoints (with Ortho / X-Y-Z locks / Direct Numeric lengths) → live 3D preview shows straight `PIPE` runs with automatic tangent `ELBOW`s (1.5D LR or 1D SR bend radius) at every corner!
     - On `Enter` / double-click, commits the entire connected run of `PIPE` + `ELBOW` objects inside a **single Undo transaction**!
4. **Global Primitive Library Expansion (`code-core/RenderScene3D.h`):**
   - Extend `PrimitiveLibraryTable` (currently 3 shapes: Sphere, Cuboid, Cylinder, ~160 KB total) with:
     - `kPrimitiveShapeCone` (8 LODs)
     - `kPrimitiveShapeHollowCylinder` (outer wall + inner bore + ring end caps, 8 LODs—note: wall thickness ratio quantized or outer-shell + cap pair so `PIPE` and `CHS` `LINE_MEMBER`s become instanced!)
     - `kPrimitiveShapeHexPrism` (bolts, nuts, HEX `LINE_MEMBER`s)
   - Unlocks **100,000+ piping segments & bolts** at a fraction of bespoke VRAM, with automatic GPU per-frame screen-space LOD via `ShaderSceneCull.hlsl`!

##### 3. Key File Touchpoints
- `code-core/CommonNamedNumbers.h` (ObjectType 47–48)
- `code-core/डेटा-पाइप.h` & `code-core/डेटा-पाइप.cpp` (`REDUCER_3D`, `VALVE_3D`, `PipingPort3D` queries)
- New protos: `DataStorage_REDUCER3D.proto`, `DataStorage_VALVE3D.proto`
- `code-core/RenderScene3D.h` & `code-core/RenderScene3D-DirectX12.cpp` (expanded `PrimitiveLibraryTable`)
- `code-core/विश्वकर्मा.cpp` (`CREATE_PIPING` interactive multi-segment router)

##### 4. Design Decisions & Open Questions
> **[DECIDED 7.1] Pipe Specification / NPS Catalog:**
> - **Decision:** Store direct metric **`OD / ID`** values for now. In the future, once ASME code licensing is sorted out, embed a compile-time pipe size catalog using the same CSV-embedder pipeline as `SteelProfileCatalog.h`.

##### 5. Verification
- Route a multi-bend suction & discharge pipeline between two elevations with `CREATE_PIPING`, insert an eccentric `REDUCER_3D` and a flanged gate `VALVE_3D` snapped directly to pipe ends, verify exact port alignment and single-step Undo.
- Benchmark 100,000 instanced `PIPE` + `CUBOID` + `BOLT` objects: verify VRAM usage stays well below bespoke baseline and FPS remains smooth with GPU LOD active.

---

#### Improvement 8 — Process Equipment & General 3D Modeling: `VESSEL_TANK_3D`, `PUMP_3D` & `EXTRUDE_REVOLVE_3D` (Water Tank POC Completion!)

##### 1. Why & Current Gap
The Roadmap's guiding star is **"Water Tank / पानी टंकी"**: *Water Tank and Pumping 3D Modeling*. Currently `code-core/डेटा-स्थिर-मशीन.h` and `code-core/डेटा-गतिशील-मशीन.h` contain only empty placeholder structs (`VERTICAL_VESSEL_3D`, `HORIZONTAL_VESSEL_3D`, `PUMP_3D`), and there is no general-purpose **2D-profile-to-3D solid** tool (`CREATE_SWIPE2D` / `CREATE_DISC` are disabled).

##### 2. Scope & Core Features
1. **`VESSEL_TANK_3D` (`ObjectType::VesselTank3D = 49` — wires `CREATE_VVESSEL3D` & `CREATE_HVESSEL3D`):**
   - Covers cylindrical & rectangular water tanks, vertical pressure vessels, drums, and horizontal separators with one clean parametric schema:
     - `orientationKind` (`Vertical` / `Horizontal`), `shellShape` (`Cylindrical` / `Rectangular`).
     - `diameterM` (or `widthM, depthM`), `tanToTanLengthM`, `wallThicknessM`.
     - `bottomHeadKind` / `topHeadKind`: `Flat`, `Conical` (with `coneHeightM`), `Ellipsoidal2to1`, `Torispherical`, `Hemispherical`, `OpenTop`.
     - `supportKind`: `None`, `Skirt` (`skirtHeightM`), `Legs` (`legCount`, `legHeightM`), `Saddles` (for horizontal vessels).
     - Embedded **`nozzles[]`** (up to 16 parametric nozzles per vessel: `name` e.g. `"N1-INLET"`, `placementZone` Shell/TopHead/BottomHead, `elevationOrOffsetM`, `azimuthDeg`, `projectionM`, `nozzleOD`, `flangeOD`).
   - **Snapping:** Exports base center, tangent-line centers, AND every nozzle's exact flange-face center (`SnapKind::ObjectDefined`)—so `CREATE_PIPING` (Improvement 7) snaps directly onto tank inlet/outlet/overflow/drain nozzles!
2. **`PUMP_3D` (`ObjectType::Pump3D = 50` — wires `CREATE_PUMP3D`):**
   - Parametric industrial centrifugal pump skid (`EndSuction` / `Inline` / `VerticalTurbine`):
     - `baseplateLength/Width/Height`, `motorLength/Diameter`, `casingDiameter/Width`, `suctionOD/FlangeOD/Offset`, `dischargeOD/FlangeOD/Height`, `rotationZRadians`, `tagName` (e.g., `"P-101A"`), `Placement3D`.
   - **Snapping:** Exports skid anchor corners (`End`), pump centerline (`Center`), and exact **Suction & Discharge nozzle flange centers** (`SnapKind::ObjectDefined`) for zero-gap piping hookup.
3. **`EXTRUDE_REVOLVE_3D` (`ObjectType::ExtrudeRevolve3D = 51` — wires `CREATE_SWIPE2D` & `CREATE_DISC`):**
   - General-purpose parametric 3D solid from a closed 2D profile (`profilePoints[]` in local `(u, v)` + optional bulge/arc flags):
     - `mode = Extrude`: sweeps profile along `extrudeHeightM` with optional `taperAngleDeg` and `twistAngleDeg` (immediately covers polygonal prisms, discs, custom concrete pedestals, equipment skids, and custom architectural moldings!).
     - `mode = Revolve`: revolves profile around local axis by `revolveAngleDeg` (360° or partial) with configurable radial segments (covers custom tank domes, bells, hoppers, nozzles, and turned mechanical parts!).
   - **2D-to-3D Bridge:** Allow picking an existing closed `Polyline2D` / `Polygon2D` / `Rectangle2D` / `Circle2D` (from any Page2D in the same tab) or sketching directly on the 3D Work Plane to generate the profile!

##### 3. Key File Touchpoints
- `code-core/CommonNamedNumbers.h` (ObjectType 49–51)
- `code-core/डेटा-स्थिर-मशीन.h`, `code-core/डेटा-गतिशील-मशीन.h`, `code-core/डेटा-सामान्य-3D.h` + corresponding `.cpp` files
- New protos: `DataStorage_VESSEL_TANK3D.proto`, `DataStorage_PUMP3D.proto`, `DataStorage_EXTRUDE_REVOLVE3D.proto`
- `code-core/DataStorage.cpp`, `code-core/PropertyID.h`, `code-core/PropertyPane.cpp`

##### 4. Verification
- **End-to-End Guiding Star POC Test:** Build a complete **Elevated Water Tank & Pumping Station** in a single `.bha` file using `GRID3D`, `SLAB_PLATE_3D` foundation + platform, `LINE_MEMBER` + `CURVED_MEMBER_3D` + `BOLT_GROUP_3D` tower, `VESSEL_TANK_3D` (cylindrical tank with conical roof & 3 nozzles), two `PUMP_3D` units (duty + standby), and connected `PIPE` / `ELBOW` / `TEE` / `REDUCER_3D` / `VALVE_3D` / `FLANGE` piping—all snapped nozzle-to-nozzle, saved to `.bha`, reopened cleanly, and sliced open with `CREATE_TEMP_CLIP`!

---

#### Improvement 9 — Theme System (Light/Dark + Background Overrides), Ribbon Overflow Fix, SVG Icon Completion & Tooltips

##### 1. Why & Current Gap
- `website/content/software/theme.md` is fully designed but unimplemented; `code-core/UserInterface.cpp` still contains ~160 hardcoded ABGR color literals, and Tab 0's `Settings` view (`code-core/ApplicationTab.cpp:41`) is a placeholder.
- Multiple comments in `code-core/UserInterface.h:596-606` explicitly warn that the `Views` subgroup on `General3D` **overflows past the right edge of 1080p monitors**, making buttons unreachable!
- Over 35 active/planned Scene3D buttons in `AllUIControls` still display placeholder `'x'` instead of SVG icons.
- There are **no hover tooltips** (even though Phase 4D in `UserInterface.h` planned them) and **no translucent pill backdrop** behind 3D/2D snap hover labels (flagged in `Roadmap.md` for legibility over dark or matching-color geometry).

##### 2. Scope & Core Features
1. **Complete Theme System (`theme.md` Phases 1–4):**
   - **Phase 1 (Zero-behavior-change tokenization):** Move `struct UIColors` from `UserInterface.h` to `code-core/colors.h` and migrate all hardcoded hex literals in `UserInterface.cpp`, `PropertyPane.cpp`, and `ApplicationTab.cpp` to semantic `UIColors` fields.
   - **Phase 2–3 (Palettes & Render Integration):** Add `kUIColorsLight` and `kUIColorsDark`, Scene3D dark/light sky-horizon gradients, luminance-keyed Page2D pure-black↔pure-white vertex shader remap (`backgroundIsDark`, pinned `0` for `PrinterController`), `DWMWA_USE_IMMERSIVE_DARK_MODE` title bar sync, `WM_SETTINGCHANGE` (`ImmersiveColorSet`) live System theme follow, and RTT recreation via `RestartRenderThreads` so optimized clear values match.
   - **Phase 4 (Settings Persistence & UI):** Persist theme mode (`System / Light / Dark`) + optional `#RRGGBB` Scene3D/Page2D background overrides in `%LOCALAPPDATA%\Mission Vishwakarma\Settings.txt` (key=value, preserving unknown keys), and replace Tab 0's `Settings` placeholder with a clean interactive Settings page!
2. **Ribbon Horizontal Scroll & Narrow-Window Handling:**
   - When `topRibbonLayout.totalContentWidthPx > viewportWidth`, render sleek left/right chevron scroll buttons at the ribbon edges and support **mouse-wheel scrolling when hovering over the ribbon** (using `UITopRibbonLayout::scrollOffsetPx`, which already exists in `code-core/UserInterface.h:801`!).
   - Ensures every single button in `General3D`, `Intelligent3D`, `Snap3D`, and `Views` is 100% reachable even on 1366×768 or half-screen split windows.
3. **SVG Icon Completion Sweep:**
   - Author clean, minimal engineering SVG icons in `website/static/SVGIcons/` and register them in `code-core/SVGIconManifest.h` for every enabled Scene3D, Intelligent3D, Views, Construction, and Transform command (zero `U'x'` icons left on any enabled button!).
   - Ensure monochrome stroke SVGs tint cleanly against both Light and Dark themes.
4. **Delayed Hover Tooltips & Snap Hover Pill Backdrop:**
   - Track hovered ribbon/sidebar control ID + `hoverSinceMs`; after 500 ms, draw a crisp themed floating tooltip card below the ribbon showing: **Localized Command Name**, **Shortcut badge** (e.g., `F3`, `Ctrl+Z`, `Space`), and a **1-line action hint**.
   - Add a **rounded translucent pill backdrop + 1 px subtle border** behind 2D and 3D snap hover labels (`Endpoint`, `Member End`, `Grid`, `Nozzle`) so text is effortlessly readable over bright sky, dark geometry, or matching colors.

##### 3. Key File Touchpoints
- `code-core/colors.h`, `code-core/UserInterface.h`, `code-core/UserInterface.cpp`, `code-core/UserInterface-DirectX12.cpp`
- `code-core/ApplicationTab.cpp` (Tab 0 Settings UI), `code-core/Main.cpp` (`WM_SETTINGCHANGE`, `Settings.txt` load/save)
- `code-core/Shader2D_LineVertex.hlsl`, `code-core/Shader2D_CurveVertex.hlsl`, `code-core/Shader2D_TextVertex.hlsl`
- `code-core/SVGIconManifest.h` + `website/static/SVGIcons/`

##### 4. Verification
- Toggle Light / Dark / System themes at runtime (including with both Scene3D and Page2D open across 2 monitors): verify zero D3D12 debug-layer clear-value warnings, pure-black 2D lines invert cleanly to white on dark canvas while Print stays black-on-white, and settings survive app restart.
- Resize window to 1024 px wide: verify ribbon scrolls smoothly via chevrons/wheel to reach `Views` buttons; verify tooltips appear cleanly after 500 ms without clipping off screen edges.

---

#### Improvement 10 — Scene3D Productivity HUD: 3D Measure Tool, Right-Click Context & Snap Palette, Status Bar & Properties/Tree Polish

##### 1. Why & Current Gap
Even with great geometry and rendering, daily CAD engineering lives in micro-workflows: checking a clearance between a pipe and a beam, changing the work-plane elevation without hunting the ribbon, overriding a snap mode mid-command, picking a steel section from 512 profiles without memorizing IDs, and seeing what the active tool expects next. Currently:
- There is no **3D Measure / Inquiry tool**.
- Right-clicking in Scene3D has no context menu or quick snap palette (`snapping.md` Stage 6).
- The bottom status bar (`UI_STATUS_BAR_HEIGHT_MM`) shows basic info but lacks interactive Work Plane elevation control, active snap/ortho/grid toggle pills, and rich 3D tool guidance.
- Selecting a `LINE_MEMBER` profile in Properties Pane requires editing a raw designation/ID instead of browsing a searchable family→section dropdown (`SteelProfileCatalog.h` has 512 profiles across 9+ families!).

##### 2. Scope & Core Features
1. **Interactive 3D Measure & Inquiry Tool (`Commands::MEASURE_3D`):**
   - **Point-to-Point Distance:** Click `P1` → hover/click `P2` (using full 3D object/grid snapping). Draws a crisp temporary callout line + orthogonal `ΔX / ΔY / ΔZ` projection legs in the 3D Line bucket and a floating pill displaying:
     - Total 3D distance `D`, horizontal distance `D_XY`, `ΔX`, `ΔY`, `ΔZ`, and inclination slope angle `θ`.
   - **3-Point Angle Mode:** Click `Vertex` → `P1` → `P2` to display exact included 3D angle in degrees.
   - **Object-to-Object Minimum Clearance (Phase 2 of Measure):** Click two objects (e.g., a `PIPE` and a `LINE_MEMBER`) to report center-to-center and approximate surface-to-surface clearance.
   - One-click copy of measured values to clipboard; `Esc` clears transient measurement graphics.
2. **Context-Sensitive Right-Click Menu & Quick Snap Palette (`snapping.md` Stage 6):**
   - Short right-click (distinguished from right-drag pan/orbit by `< 4 px` movement threshold!) opens a clean themed popup at the cursor:
     - **Idle (nothing selected):** Repeat Last Command (`Space`), Set Work Plane (`Z=0` / Pick Face / Enter Offset), Fit All (`Zoom Max`), Projection Toggle (`Ortho/Persp`), Quick Snap Overrides.
     - **Objects Selected:** Move (`G`), Rotate (`R`), Copy, Hide Selected, Hide Unselected (Isolate), Show All Hidden, Zoom Focus, Delete (`Del`).
     - **Mid-Command (placing/routing):** Finish / Close, Undo Last Point, Axis Lock (`X / Y / Z`), One-Shot Snap Override (`End`, `Mid`, `Center`, `Nozzle/Object`, `Grid`, `None`), Cancel (`Esc`).
3. **Upgraded Interactive Status Bar (Bottom 5 mm Band):**
   - Left: **Active Tool Prompt & Key Hints** (e.g., *"Line Member: Click end point  [Tab: Numeric | X/Y/Z: Lock | Space: Repeat | Esc: Cancel]"*).
   - Center: **Live Snapped Cursor Coordinates** `X: 12.000  Y: 6.000  Z: +3.500 m` (zero flicker, lock-free snapshot).
   - Right (Clickable Interactive Pills):
     - **Work Plane Pill:** `WP: XY @ Z = +3.500 m` — click to type a new offset inline or cycle X/Y/Z!
     - **Mode Pills:** `SNAP (F3)` | `ORTHO (F8)` | `GRID (F7)` | `ORTHO/PERSP` — clickable toggles showing live latched state even when the user is on a different ribbon tab!
     - **Selection Counter:** `14 selected` (click to open/focus Properties Pane).
4. **Properties Pane & Frameless Data Tree 3D Polish:**
   - **Steel Profile Searchable Picker (Properties Pane):** For `LINE_MEMBER` and `CURVED_MEMBER_3D`, render a family filter (`ISMB / ISMC / ISA / W / IPE / HEA / CHS / SHS / RECT...`) + searchable designation dropdown backed by `SteelProfileCatalog.h`, plus inline parametric inputs (`h, b` / `D`) when a parametric family is selected.
   - **Color Swatch & Opacity Row:** Add a compact clickable color swatch + preset engineering discipline swatches (Steel Blue, Piping Green, Safety Yellow, Concrete Gray, Equipment Orange) + opacity `%` slider wired to `packedColor` alpha (Improvement 1).
   - **Frameless Data Tree Ergonomics:** Preserve the locked frameless floating aesthetic while adding:
     - Subtle per-container **Visibility / Composed indicator dot** (showing which `Scene3D` containers are composed into the active SubTab, with 1-click compose/uncompose toggle in addition to drag-and-drop).
     - Hover highlight pill and object count badge (`Structure (1,240)`).

##### 3. Key File Touchpoints
- `code-core/UserInterface.h` & `code-core/UserInterface.cpp` (right-click popup menu component, upgraded interactive status bar, measure pill)
- `code-core/PropertyPane.h` & `code-core/PropertyPane.cpp` (searchable `SteelProfileCatalog` dropdown, color swatch + opacity control)
- `code-core/विश्वकर्मा.cpp` (`MEASURE_3D` tool, right-click short-tap vs drag discrimination, clickable status bar actions)
- `code-core/ListOfCommands.h` (`MEASURE_3D` command ID + translations)

##### 4. Verification
- Measure diagonal between two `GRID3D` intersections `(0,0,0)` and `(6,8,3.5)`: confirm readout displays exact `D = 10.595 m`, `D_XY = 10.000 m`, `ΔX = 6.000`, `ΔY = 8.000`, `ΔZ = 3.500`, and clears on `Esc`.
- Right-click drag orbits normally; short right-click opens context menu; click `WP: XY @ Z = 0.000 m` pill in status bar → type `3.5` + `Enter` → confirm visible 3D work plane jumps to `Z = 3.5 m` immediately.
- Change a `LINE_MEMBER` profile via the Properties Pane searchable picker → verify live 3D cross-section update and Undo/Redo.

---

#### Cross-Cutting Checklist for Every New 3D Object Type (Improvements 2, 6, 7, 8)

To prevent drift across subsystems, every new persisted 3D type (`ObjectType 40..51`) MUST update these 9 places in the same PR/commit:
1. **`code-core/CommonNamedNumbers.h`:** Add `ObjectType` enum value, include in `IsGeometry3DObjectType()`, add `DefaultSchemaVersionForObjectType()` and `ObjectTypeDisplayName()`.
2. **Domain Header/Source (`डेटा-*.h/.cpp`):** Define struct inheriting `META_DATA` with `Placement3D placement`, `Randomize()`, `GetGeometry()`, `encode()`, `decode()`, and static `PropertyTable`.
3. **Protobuf Schema (`DataStorage_<TYPE>.proto` + `DataStorageCodec.cpp`):** Proto3 message with `Placement placement = 20;`, wired into `DataStorageCodec` encode/decode switch.
4. **Central 3D Dispatches (`code-core/DataStorage.cpp`):** Add case to **all four** switches: `GeometryForObject`, `PlacementForObject`, `WorldMatrixForObject`, and `SnapPointsForObject`.
5. **Properties Pane (`code-core/PropertyID.h` & `code-core/PropertyPane.cpp`):** Register any new `PropertyID`s, verify live edit + Yellow/Red engineering draft validation (e.g., `OD > ID`, `thickness > 0`).
6. **Undo/Redo (`code-core/TransactionLog.cpp`):** Confirm snapshot encode/decode restore works for create, property edit, transform, and soft-delete.
7. **Ribbon 8-File Pipeline (`.agents/skills/ribbon-command/SKILL.md`):** `ListOfCommands.h`, CSV + `UserInterfaceTranslationCompiler.py`, `UserInterface.h` (`isEnabled = true`), SVG icon + `SVGIconManifest.h`, `Main.cpp` dispatch.
8. **Interactive Creation & Preview (`code-core/विश्वकर्मा.cpp`):** Register multi-point placement flow + amber preview.
9. **Persistence Verification (`validations/bha_roundtrip`):** Add at least one fixture instance and verify 100% round-trip pass!

#### Recommended 4-Milestone Rollout Sequence

| Milestone | Improvements Included | Why Bundle Together |
|---|---|---|
| **M1 — Scene3D Visual & Grid Foundation** | **#1** (Draw Buckets & Shading) + **#2** (Work Plane, `GRID3D`, Construction 3D) + **#9 Phase 1** (Color Tokenization) | Establishes the 3D Line/WBOIT-Transparent PSOs, makes the 3D workspace immediately legible with crisp lighting and a visible 3D grid/work plane, and de-risks UI theming early. |
| **M2 — True 3D CAD Interaction** | **#3** (Ortho/Std Views, ViewCube, Clip Box) + **#4** (Multi-Point Creation, Preview, 3D Numeric) + **#5** (Multi-Select, Marquee, GPU Snap, 3D Gizmo) | Transforms Scene3D from a viewer + 1-click toy into a real, fast, precision 3D CAD modeler at 100k+ scale. |
| **M3 — Water Tank POC & 100k Piping** | **#6** (Structural 3D) + **#7** (Piping 3D + Primitive Library) + **#8** (Vessel/Tank, Pump, Extrude/Revolve) | Delivers the complete multi-disciplinary **Water Tank & Pumping Station** 3D modeling workflow and hits the **100,000 objects in Piping** milestone. |
| **M4 — Complete Polish & Ergonomics** | **#9 Phases 2–4** (Light/Dark Theme, Ribbon Scroll, SVG Sweep, Tooltips) + **#10** (3D Measure, Context Palette, Status Bar, Profile Picker) | Polishes daily usability, visual cohesion across Light/Dark themes, and 1080p/multi-monitor ergonomics before wider alpha/beta testing. |
