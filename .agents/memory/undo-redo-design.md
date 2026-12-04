---
name: undo-redo-design
description: "Undo/redo Phases 0–6 SHIPPED & manually verified (2026-12-04); Option M2 (64 B record), RAM-governed ring, Option N2 outboxQueue=nullptr, Delete+restore, 3D/2D/import wiring; Phase 7 collaboration & OPEN items remain"
metadata: 
  node_type: memory
  type: project
  originSessionId: 93e534da-436e-4728-ab2b-f178e59744df
---

Design doc at `website/content/software/undo-redo.md` (Hugo weight 100111), with SVG diagrams
`website/content/software/undo-redo-memory-layout.svg` and `undo-redo-lifecycle-network.svg`,
plus incremental SQLite persistence options S1–S3 in `website/content/software/storage.md` §4.1.

**Status (2026-12-04): Phases 0–6 SHIPPED & verified** (Debug x64 0 warnings, `.yyy` round-trip
5/5 PASS, manual in-app testing confirmed excellent by Ram). **Phase 7** (collaboration
`outboxQueue`, live remote deltas, conflict policy) is deferred until the network layer lands.

As-built architecture & locked invariants:

- **Phase 0 (`code-core/DataStorageCodec.h/.cpp`):** Unified `EncodeObjectPayload` /
  `DecodeObjectPayload` across all 15 3D, 3 Logical, and 9 2D types + `Asset2DInsert` helpers;
  `DataStorage.cpp` calls this directly.
- **Phase 1 (`code-core/TransactionLog.h/.cpp`, `ConstantsApplication.h`):** Option M2 contiguous
  CRT heap slabs (OUT of `राम`): `OBJECT_CHANGE_RECORD` is `static_assert`ed at **64 bytes (1
  cache line)** with explicit `uint32_t reserved = 0`; `TRANSACTION_RECORD` owns at most 3 heap
  buffers (`changes[]`, `beforeSlab[]`, `afterSlab[]`). `insert` (1) & `soft_delete` (4) store
  **0 B** payload; only `update` (2) stores before/after Protobuf slabs + `generatorIdBefore/After`.
  Lazy-init power-of-2 doubling ring (`MV_UNDO_INITIAL_RING_CAPACITY = 64`) governed by
  `undoRamBudgetBytes = clamp(10% physical RAM, 256 MB, 2 GB)` via `GlobalMemoryStatusEx`.
  Option N2: `outboxQueue = nullptr` in solo mode (Option N3 server-backed undo rejected for RTT).
- **Phases 2–6 (UI, Shortcuts, 3D/2D/Delete/Create/Import):**
  - `Commands::EDIT_UNDO = 1842915037`, `EDIT_REDO = 2719384605`, `EDIT_DELETE = 3648192053`;
    `ACTION_TYPE::UNDO = 30039`, `REDO = 30040`, `DELETE_SELECTED = 30041`; 3-slot column in 1st
    tab group (`Common -> Organize`) with minimalist SVGs; `ControlRuntimeEnabled` greys Undo/Redo
    at history ends, when `!sessionEditable`, and on Application Tab.
  - Focus-safe modifiers (`ACTION_TYPE::SYNC_MODIFIERS = 9`), modal-tool cancel-first before
    Undo/Redo/Delete, Ctrl+Z/Y/Delete on engineering-thread `KEYDOWN`.
  - Wired: 3D `ModifyObjectProperty`, `TranslateSelectedSceneObjects`, interactive primitives,
    user logical creates, 3D & 2D delete (`Asset2DInsert` + members cascade; restored objects stay
    **unselected**), 2D Move/Rotate/Copy/Offset/Mirror, 2D creates (Option A deferred 1-tx commit
    for `Polyline2D` & `Text2D`), `Cad2DCreateAssetFromSelection` (`dataVersion++`),
    `Cad2DInstantiateAsset`, and `ImportSYNCFileIntoTab` / `ImportDxfFileIntoTab` (1 tx each).
  - `.yyy` save skips `isDeleted && persistedId == 0`; load calls `ClearTransactionLog`. All
    audited 3D/UI/2D readers filter `isDeleted`.
- **Remaining / OPEN (Phase 7 & future):**
  - Phase 7 network collaboration (`outboxQueue`, remote deltas, `sessionEditable` gates).
  - OPEN §8.1 conflict cursor policy (skip-past vs stop-at-barrier).
  - OPEN §8.3 authority rejection conflict resolution (future per-entity-type, per-property merge).
  - OPEN §13 ForeignReference proxy orphan handling (once reference fields exist).
  - Future incremental `.yyy` persistence (`storage.md` §4.1 Option S1 `dirtyObjectIds` + WAL
    `UPSERT` → S2 unified sink with Phase 7) and Option M3 compact transform/property deltas.
