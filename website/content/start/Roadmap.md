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

> Consolidated from internal planning notes (`Vishwakarma_Development_Plan_Analysis.md`, `UIImprovements.md`, and `release-plan.md`). Verified against `HEAD` (`620839d`, 2026-12-26). Terminology matches current code: `.bha` (not `.yyy`), `.in` (not `.zzz`), `JantarExtension.exe` (compiled from `VishwakarmaExtension.cpp`), `Ed448` via wolfSSL (not `Ed25519`). Items already accomplished in code have been removed (with brief notes where partially implemented).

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
  - `website/content/software/extensions.md` and `website/content/software/security.md` — AppContainer + Job Object sandboxing and signed extension manifests (note: those docs still mention `VishwakarmaExtension.exe`/`Ed25519`; current code uses `JantarExtension.exe` and `Ed448`/wolfSSL).
- **Collaboration, server & cross-platform**:
  - `website/content/software/undo-redo.md` (Phase 7 & OPEN §8.1, §8.3, §13), `website/content/software/server.md`, and `website/content/software/storage.md` (§3, §5, §10, §15) — `outboxQueue`, FlatBuffers sync, `.in` project authority, and headless `VishwakarmaServer`.
  - `website/content/software/apple.md` — macOS & iOS Metal 3 port and engineering/rendering header decoupling.

### Remaining Developments to Plan

1. **Incremental `.bha` Persistence (Option S1) & 5-Minute AutoSave** (`storage.md` §4.1, §16, §20)
   - Add `tab.dirtyObjectIds` populated from `TransactionCommit`, `ExecuteUndo`, and `ExecuteRedo`.
   - Replace `DELETE FROM object_store` + full re-insert on Save / AutoSave of an open `.bha` (`code-core/DataStorage.cpp:1382`) with incremental SQLite `INSERT ... ON CONFLICT(object_id) DO UPDATE` (`UPSERT`) and `UPDATE object_store SET lifecycle_state = 1 WHERE object_id = ?` for soft-deletes of already-persisted rows (keeping "Save As" as full export). *(Already done on full save: `BuildRowsFromTab` at `DataStorage.cpp:994` already skips `isDeleted && persistedId == 0` and writes `lifecycle_state = 1` for already-persisted soft-deleted rows.)*
   - Add a 5-minute AutoSave timer without clearing the local undo ring (`TransactionSource::AutoSaveCommit = 2` is already declared in `code-core/TransactionLog.h:54` but unused).
   - Persist and reload `object_version` into `META_DATA::dataVersion` (`code-core/डेटा.h:249`), plus add the remaining `object_store` integrity/sync columns (`payload_size`, `payload_crc32c`, `payload_hash`, `schema_hash`, `create_seq`, `change_seq`, `last_writer_transaction_id`). Today `object_store` (`DataStorage.cpp:114–125`) only has `object_id`, `parent_id`, `object_type`, `schema_version`, `lifecycle_state`, `data`.
   - Freeze the remaining shared enum registries recommended in `storage.md` §20 (`relation_type`, `operation_type`, `transaction_kind`, `reference_resolution_status`, `permission_mask`, mounted file role, `load_policy`, `mount_state`) across C++, Protobuf, FlatBuffers, and SQLite. *(Already in `code-core/CommonNamedNumbers.h`: `ObjectType` through `Array2D = 39` and 4-state `LifecycleState`.)*

2. **Snapping Remaining Stages & Interaction Polish** (`snapping.md` §15, §19)
   - **Stage 5**: Persist `snapMask2D` and `snapMask3D` into `.bha` files (schema fields, file default, and propagation rule). Currently they are in-memory atomics on `DATASETTAB` (`code-core/विश्वकर्मा.h:307–308`).
   - **Stage 9**: Implement the GPU pick broad-phase for 3D snapping to replace the current `O(n)` CPU scan over `storageObjects3D` in `Scene3DGatherObjectSnaps` (`code-core/विश्वकर्मा.cpp:1523–1532`).
   - **Interaction polish**: Add ribbon text-box input for explicit 3D work-plane offset (`Viewport::workPlane.offset`, `code-core/Snap.h:163`), map `Space` to repeat the last active command (only `F3`/`F7`/`F8` are bound in `विश्वकर्मा.cpp:3213–3215`), and build the right-click snap palette, per-operation `X`/`Y`/`Z` axis constraints, Parallel snap, and Snap-from-object. *(Already done: `SnapGrid2D` visible grid lines, `F3`/`F7`/`F8`, and `SNAP3D_WORKPLANE_X/Y/Z` radio buttons.)*

3. **Inter-Object References, `ForeignReference` Proxy & Tombstones** (`id.md` §3.1, §4.2, §5–§8; `storage.md` §8, §9, §14.3, §14.5, §17)
   - Add general domain inter-object reference fields (plain 64-bit `memoryID` in RAM / same-file `persistedId` on disk, following `Asset2DInsert::definitionObjectId`).
   - Add `ObjectType::ForeignReference` (after `Array2D = 39` in `CommonNamedNumbers.h:52`, outside `IsGeometry3DObjectType`) and the tab's fourth sorted directory `storageLogicalData`, wired into `ResolveObject` (`विश्वकर्मा.h:424`, which currently searches `storageObjects3D`, `storageObjects2D`, and `storageLogicalObjects`).
   - Implement authored proxies (`fileAlias >= 2`, persisted as ordinary `object_store` rows) backed by the `external_file` table and per-mounted-file `resolutionEpoch` invalidation.
   - Implement eager RAM-only repair proxies (`fileAlias == 0`, created during load Phase 2 and asserted never written to disk) plus the three-branch save path so unresolved references round-trip their original IDs unchanged.
   - Implement `object_tombstone` lookup (with depth cap and cycle guard for `replacement_object_id` chains) and widen `META_DATA::isDeleted` (`bool`, `डेटा.h:250`) to the 4-state `LifecycleState` enum once tombstone retention ships. *(Already done: `VishwakarmaStorage::LifecycleState` with all 4 states exists in `CommonNamedNumbers.h:55–60`, and `object_store.lifecycle_state` already enforces `CHECK (lifecycle_state BETWEEN 0 AND 3)` at `DataStorage.cpp:123`.)*
   - Settle open decisions in `id.md` §8 (when a local catalog `.bha` is safe to mount, mounted-catalog version-skew policy) and `undo-redo.md` §13 (authored-proxy orphan handling on undo).

4. **Theme System (Light / Dark & Background Overrides)** (`theme.md`, `code-core/colors.h`)
   - **Phase 1**: Move `struct UIColors` from `code-core/UserInterface.h:327` into `code-core/colors.h` and replace hardcoded UI and canvas color literals (150 hex literal matches in `code-core/UserInterface.cpp` alone, plus literals in other UI/render files) with theme fields.
   - **Phases 2–4**: Implement `kUIColorsLight` / `kUIColorsDark` (today only `uiLightDefaultColors` and `uiActiveColors` exist in `UserInterface.cpp:127`), luminance-keyed Page2D black↔white shader remap (`backgroundIsDark`), `RestartRenderThreads` RTT recreation for updated clear values, `%LOCALAPPDATA%\Mission Vishwakarma\Settings.txt` persistence, and the Tab 0 Settings UI (still a placeholder at `ApplicationTab.cpp:41`).

5. **Microsoft Store (MSIX) Distribution** (`release.md`)
   - Gate off the self-updater in `code-core/SoftwareUpdate.cpp` (compiled into the v2 `Jantar.exe`/`Mantar.exe` launchers; `Main.cpp:786–790` only delegates via `g_hostApi`) when packaged (`GetCurrentPackageFullName == ERROR_SUCCESS`).
   - Add `AppxManifest.xml` (`runFullTrust`, 4-part version mapped from commit count) and Store PNG tile assets exported from `code-core/logo.svg`.
   - Add MSIX staging & `makeappx.exe pack` packaging to `code-miscellaneous/GenerateRelease.ps1`, add `*.msix` / `*.msixupload` to `.gitignore`, and validate with Windows App Certification Kit (WACK).

6. **Extension Worker Hardening (AppContainer & Job Objects)** (`extensions.md`, `security.md`)
   - Sandbox `JantarExtension.exe` (source `code-core/VishwakarmaExtension.cpp`, launched via plain `CreateProcessW` at `code-core/ExtensionCommunications.cpp:283`) inside a Windows AppContainer with an enclosing Job Object (`KILL_ON_JOB_CLOSE`) and block child-process spawning at the OS level. *(Already done in-process: networking/registry/winapi modules removed and `nt` process-creation primitives scrubbed in `VishwakarmaExtension.cpp:18–27`.)*
   - Add Ed448 signed-manifest verification and capability enforcement (using the existing wolfSSL Ed448 setup from commit `092bf5e`).
   - Security follow-ups (P3a/P3b): DPAPI wrapping for `InstallationKey.pem`, `staged.json` re-verification, and a Telemetry Opt-Out UI.

7. **Direct Support Chat in Application Tab (View 4)** (`support.md`, `tabs.md`)
   - Build `SupportRequests.h/.cpp` with a 60-second polling thread against `https://mv-server.ramshanker.in/api/support/sync` authenticated via the existing **Ed448** installation keypair (`code-core/AccountManager.h:7–35`).
   - Replace the Tab 0 View 4 placeholder (`code-core/ApplicationTab.cpp:42`) with the rolling chat UI and add the Django `/api/support/sync` endpoint and developer inbox.

8. **Headless `VishwakarmaServer`, `.in` Schema & FlatBuffers Sync** (`server.md`, `storage.md` §3, §10–§12, §14–§15)
   - Create `VishwakarmaServer.vcxproj` linking the graphics-free core (`DataStorage.cpp`, `DataStorageCodec.cpp`, `AccountManager.cpp`, `MemoryManagerCPU.h`).
   - Implement the `.in` administrative schema (`project_folder`, `mounted_bha`, `mounted_in`, `principal`, `permission_rule`, `project_admin_transaction_log`, `project_audit_summary`) and remaining `.bha` sync/audit tables (`transaction_log`, `object_change_log`, `audit_summary`, `sync_checkpoint`, `schema_catalog`, `object_type_registry`, `object_schema_version`). *(Already done: `schema_catalog_hash` and `schema_catalog_version` keys in `file_info`, `DataStorage.cpp:193–196`.)*
   - Implement FlatBuffers sync transport, authority permanent-ID assignment (`[2^42, 2^48)`) with local-band (`[2^40, 2^41)`) renumbering (`id.md` §4.2), local `.bha` virtual-server mode, and the embedded HTTP(S) admin web module. *(Already done: client-side `[2^40, 2^41)` local-band ID minting and `[2^32, 2^48)` bounds checks in `ID.h:12–36`, `CommonNamedNumbers.h`, and `DataStorage.cpp:118–119`.)*

9. **Undo/Redo Phase 7 (Collaboration) & Deferred Undo Work** (`undo-redo.md` §6.3, §8, §10, §13; `storage.md` §4.1 Option S2)
   - Attach `outboxQueue` (currently `nullptr` in `code-core/TransactionLog.h:201`, with optional on-disk spillover during the 24-hour offline grace window) and feed synthesised forward inverse transactions from `ExecuteUndo`/`ExecuteRedo`.
   - Implement remote-delta `persistedId ↔ memoryID` apply on `todoCPUQueue`, remote/live `guardVersion` refusal UX (local mismatch check already exists at `TransactionLog.cpp:108–112`), and drive `DATASETTAB::sessionEditable` to `false` for read-only / permission-denied / 24-hour grace expiry (`STALE - RELOAD REQUIRED`). *(Already done: `sessionEditable` atomic in `विश्वकर्मा.h:380` is already enforced by `TransactionLog.cpp:73, 337, 347`, `UserInterface.cpp:1192+`, and `विश्वकर्मा.cpp:2145`.)*
   - Settle **OPEN §8.1** (conflict cursor policy: skip-past vs stop-at-barrier) and **OPEN §8.3** (authority rejection conflict resolution: LIFO rollback vs per-entity-type, per-property merge).
   - Future optional work: logical container (`Folder`/`Page2D`/`Scene3D`) deletion design pass (`undo-redo.md` §6.3) and compact property/transform deltas (Option M3, if profiling justifies it).

10. **Deferred Arena Cleanup & Apple Platform Port** (`object-model-unification.md`, `apple.md`)
    - Add a CPU arena quiesce barrier in `DataStorage::LoadBhaIntoTab` (`code-core/DataStorage.cpp:1402`) when loading into an already-populated live tab so old CPU arena chunks are de-committed immediately instead of waiting until tab close. *(Already done for GPU 2D pages: `EnqueueCad2DClearTab(tab.tabID)` at `DataStorage.cpp:1459`.)*
    - Execute the `apple.md` header-decoupling audit and replace the 3-line stub `code-core/MemoryManagerGPU-Metal.h` with the full Metal 3 / AppKit / UIKit platform layer for macOS and iOS.

### Pre-Alpha Release Checklist & Other Deferred Work

*(Moved from `release-plan.md` — non-blocking items already covered above are not repeated.)*

- **Debug latest 2D entities (`620839d`)**: Test and debug newly added `Hatch2D`, `Array2D`, `Nurbs2D`, `Table2D`, `Grid2D`, `Paragraph2D`, and `RevCloud2D`.
- **Tab 0 placeholder text (`code-core/ApplicationTab.cpp:39–44`)**: Update `Launcher` / `Docs` placeholder copy to guide first-time pre-alpha users (`+` tab / Ribbon, `https://mv.ramshanker.in` docs, pre-alpha status & sample files). *(Quick-action bar `New Project` / `Open .bha` / `Import DXF` / `Import STD` is already wired at `ApplicationTab.cpp:386–398`.)*
- **Pre-release smoke test & publish**:
  - Push `main` and rebuild **Release** (`Jantar`, `JantarExtension`, `JantarSetup`).
  - Run a live **1-monitor** Windows Release smoke test: fresh install (check AGPLv3 License & Privacy Policy dialog), create 3D + 2D objects → Properties Pane edit → Undo/Redo/Delete → Save/Close/Reopen `.bha`, import one `.dxf` and one `.std`, minimize for 2+ minutes with a large 2D/3D scene loaded → restore cleanly (no `0x0000087d` crash), and test clean uninstall.
  - Republish `stable` release (and/or tag `v0.1.0-prealpha`) — `GenerateRelease.ps1` already embeds the Pre-Alpha Notice, SmartScreen note, untrusted-file warning, and unverified steel catalog disclaimer.
- **Deferred (non-blocking for pre-alpha)**:
  - Wire up remaining disabled ribbon buttons (`AllUIControls[]` in `UserInterface.h` — safely grayed out today).
  - Replace remaining Tab 0 placeholders (`Profile`, `Settings`, `Support`, `Peer Chat`, `Common Geometry` in `ApplicationTab.cpp`).
  - Direct click-selection of `Text2D` (currently editable via Properties Pane / Asset / Undo).
  - 3D `holeBytes` page compaction & CPU large-pool per-tab tracking.

### UI Design Decisions & Deferred Items

*(Moved from `UIImprovements.md` — horizontal ribbon overflow Option A, Launcher quick actions, and alpha-blended `actionIconDisabled = 0x59FFFFFF` are already shipped.)*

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
- **Action**: Move `struct UIColors` (`UserInterface.h:327`) into `colors.h` and migrate hardcoded color literals (150 hex matches in `UserInterface.cpp` alone, plus other UI/render files) to `UIColors` fields.
