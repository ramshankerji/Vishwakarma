---
name: undo-redo-design
description: "Undo/redo design doc updated 2026-12-03 with locked Options M2/N2, RAM-governed ring, Option A Polyline/Text2D & .yyy save rules (website/content/software/undo-redo.md); Phases 0–7 still unimplemented"
metadata: 
  node_type: memory
  type: project
  originSessionId: 93e534da-436e-4728-ab2b-f178e59744df
---

Design doc at `website/content/software/undo-redo.md` (Hugo weight 100111), with SVG diagrams
`website/content/software/undo-redo-memory-layout.svg` and `undo-redo-lifecycle-network.svg`.
**Status: nothing is implemented yet.** Phases 0–7 are pending.

Locked design decisions (2026-12-03):

- **Option M2 (Per-transaction contiguous CRT heap slabs, OUT of `राम`):** Each `TRANSACTION_RECORD`
  owns at most 3 heap allocs (`changes[]`, `beforeSlab[]`, `afterSlab[]`); `OBJECT_CHANGE_RECORD`
  (56 B) stores `uint32_t` slab offsets/lengths. `insert` & `soft_delete` store **0 B** payload;
  only `update` stores before/after Protobuf blobs (Option M3 compact deltas deferred to future).
- **RAM-governed growable ring:** Dynamically doubles slot table (`64 -> 128 -> ...`) on the owning
  engineering thread; eviction is governed by `undoTotalHeapBytes` (counting `changes[]` + slabs)
  against a system-RAM-derived budget — no artificial 128-edit ceiling.
- **Option N2 (Separate `outboxQueue`, null in solo):** Local `undoRing` is pure on-PC UX and evicts
  freely; `outboxQueue` is allocated only when connected (Phase 7, with future on-disk spillover for
  long offline sessions). **Option N3 (server-backed undo) is rejected** due to ~200 ms RTT latency
  (e.g. New York <-> Delhi).
- **Polyline2D & Text2D (Option A):** Multi-click `Polyline2D` and keystroke `Text2D` commit as 1
  `insert` transaction when the user finishes the tool (ESC / Enter / tool switch).
- **`.yyy` Save & 5-min AutoSave (Option A):** Skip writing `isDeleted == true && persistedId == 0`;
  objects with `persistedId != 0` write `lifecycle_state = 1` on undo and flip back to `0` on redo.
- **UI & Selection:** Undo/Redo/Delete live in the **1st ribbon tab group** with minimalist SVG icons.
  Undoing a deletion restores objects **unselected**.
- **Focus-safe `isCtrlDown`:** `ACTION_TYPE::SYNC_MODIFIERS = 9` clears modifiers on `WM_KILLFOCUS`
  and tab loss, and syncs live OS modifiers on `WM_SETFOCUS` and tab gain.
- **5 audited 3D/UI `isDeleted` sites for Phase 4:** Data Tree (`UserInterface.cpp:1787-1806`),
  Properties Pane (`UserInterface.cpp:2200`), 3D Zoom-to-Extents (`विश्वकर्मा.cpp:1465`), 3D
  Hide/Show (`विश्वकर्मा.cpp:1577`), 3D Translate (`विश्वकर्मा.cpp:1644`), 3D ModifyProperty (`912`).
- **Open items (Phase 7):** conflict cursor policy (skip-past vs stop-at-barrier, §8.1), authority
  rejection conflict resolution (future per-entity-type, per-property conflict mechanism, §8.3), and
  §13 ForeignReference proxy orphan handling (proxies live in `storageLogicalData`).
