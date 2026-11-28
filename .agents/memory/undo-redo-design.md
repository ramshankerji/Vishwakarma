---
name: undo-redo-design
description: "Undo/redo design doc updated 2026-11-28 to post-Step-3B unified arena state (website/content/software/undo-redo.md); Phases 0–7 still unimplemented"
metadata: 
  node_type: memory
  type: project
  originSessionId: 93e534da-436e-4728-ab2b-f178e59744df
---

Design doc at `website/content/software/undo-redo.md` (Hugo weight 100111), refreshed 2026-11-28
against the post-Step-3B codebase. **Status: nothing is implemented yet.** Phases 0–7 are pending.

Key current-codebase facts (post 10M GPU plan + Step 3A/3B):

- **Unified arena model — no 2D ingestion race anymore.** All 3D, Logical, and 9 2D `Cad2D*RecordCPU`
  types inherit `META_DATA` (`dataVersion`, `isDeleted`, `memoryIDContainer`, `memoryIDGenerator`),
  live in `राम` (`World3D` / `World2D` / `Logical` + `DynamicBlob`), and are owned directly by the
  engineering thread (`storageObjects3D` / `storageObjects2D` / `storageLogicalObjects`). No
  `cpuRecordsMutex`, no copy-thread CPU insertion, and **no new GPU copy commands needed** (`REMOVE`
  in 3D at `RenderScene3D-DirectX12.cpp:1566`; `HideObject` / `RebuildContainerText` in 2D at
  `RenderPage2D-DirectX12.cpp:900,913` already exist).
- **No delete operation exists yet.** `Commands::EDIT_DELETE` + `ACTION_TYPE::DELETE_SELECTED = 30041`
  (`UNDO = 30039`, `REDO = 30040`, next after `SNAP_SET_WORKPLANE = 30038`) are Phase 4. Asset2D
  insert delete cascades to its members via `memoryIDGenerator` (`डेटा.h:225-229`).
- **3D codecs are already `.encode()`/`.decode()` members** (`डेटा-सामान्य-3D.cpp`, `डेटा-पाइप.cpp`,
  `डेटा-संरचना.cpp`, including 3D `placement`). Only the 3 logical + 9 2D codecs remain in
  `DataStorage.cpp:247-609`. Phase 0 lifts those into a unified `EncodeObjectPayload`/`DecodeObjectPayload`.
- **`memoryIDGenerator` is NOT in protobuf payloads** — `OBJECT_CHANGE_RECORD` must store
  `generatorIdBefore` / `generatorIdAfter` so undoing `Cad2DCreateAssetFromSelection` restores it.
- **Identity across redo:** Redo/restore ALWAYS preserves the original `memoryID` (soft-delete flip
  in place); remote inserts allocate local `memoryID` mapped to authority `persistedId`.
- **Network-child & session rules:** §7 locked to Option C (always capture, defer network work);
  §8 documents remote deltas (never enter `undoRing`), `sessionEditable` read-only/permission/24h
  gating, provisional→permanent `persistedId` remap, and authority rejection suffix rollback.
- **Open items:** Phase 7 conflict cursor policy (skip-past vs stop-at-barrier, §8.1) and §13
  ForeignReference proxy orphan handling.
