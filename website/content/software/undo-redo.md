---
title: "Undo and Redo"
weight: 100111
---
This page is the Design Document for the Undo/Redo subsystem and the local transaction log it is
built on. To be referred by AI for coding as well as humans. **Status (2026-12-04): Phases 0–6 are
SHIPPED and manually verified** (local per-tab undo/redo, delete/restore, 3D & 2D mutations,
creates, bulk imports, ribbon UI & keyboard shortcuts). **Phase 7** (network collaboration
`outboxQueue`) is deferred until the collaboration layer lands; sections marked as locked are
settled decisions, and sections marked **OPEN** are still under debate and must not be treated as
settled by an implementer.

The central claim of this document: **every user mutation passes through one capture chokepoint**
(`TransactionBegin` / `RecordObjectChange` / `TransactionCommit`). From that single chokepoint we
feed **two decoupled consumers (Option N2, §8.0)**: a per-tab local `undoRing` (pure local UX,
read in reverse by Ctrl+Z and forward by Ctrl+Y) and, *only when connected to a collaboration
session*, a separate `outboxQueue` (which remains `nullptr` in solo/local editing). Building one
capture pipeline keeps one serialization format, one version-guard model, and zero duplicate
encoding, while letting solo design shops run with zero network overhead and 1,000-user
corporations queue arbitrary offline edits without ever colliding with local undo eviction.

## 0. Scope of this iteration

In scope: a per-tab, RAM-only local transaction log (Option M2 contiguous slabs, RAM-governed);
undo/redo of property edits, 3D placement moves, in-place 2D transforms, object creation (including
completed multi-click `Polyline2D` and `Text2D`), object deletion, and bulk imports; the ribbon
buttons (1st tab group, with minimalist SVG icons) and Ctrl+Z / Ctrl+Y / Delete routing.

Out of scope, deliberately: persisting the undo log to the `.yyy` file (the `object_undo_log` table
specified in `storage.md` §14.10 is **not** implemented by this work), and the network `outboxQueue`
transport itself (which stays `nullptr` until Phase 7). The undo history is born when a tab opens
and dies when it closes. Saving a file (manual or future 5-minute AutoSave) does not clear it. The
capture chokepoint and immutable `afterSlab` payload layout are nevertheless designed so Phase 7's
`outboxQueue` can attach directly without reshaping `undoRing` (§7, §8).

## 1. What the code looks like today

These facts about the existing code drive every decision below. Re-verified against the source
after the 10M GPU plan and Step 3A/3B 2D Arena unification (2026-11-28).

**1.1 Both worlds now share one unified arena model.** 3D geometry (`ArenaPageType::World3D`),
logical containers (`ArenaPageType::Logical`), and all nine 2D `Cad2D*RecordCPU` types
(`ArenaPageType::World2D`, with variable-length polyline points and UTF-8 text in
`ArenaPageType::DynamicBlob`) all derive from `META_DATA`, live in the `राम` CPU RAM arena under
the tab's `memoryGroupNo`, and are indexed in `tab.storageObjects3D`, `tab.storageLogicalObjects`,
and `tab.storageObjects2D` — all kept strictly sorted by `memoryID` for `O(log N)` lookup via
`ResolveObject` / `FindGeometryObject3D` / `FindGeometryObject2D`.

The engineering thread is the **sole writer** of CPU truth in both worlds. The earlier
`cpuRecordsMutex` and copy-thread 2D CPU record ingestion path no longer exist:
`CommandToCopyThread2D` now carries only GPU-baked parametric records (`UpsertLine`,
`UpsertMultiLine`, `UpsertCurve`, `AppendText`, `RebuildContainerText`, `HideObject`,
`SetSelection`). Consequently, there is **no 2D CPU ingestion race** — undo/redo mutates the
arena object directly on the engineering thread and ships the matching GPU command, identical in
structure to 3D.

**1.2 Delete & restore reuse the existing GPU copy paths (shipped in Phase 4).** `Commands::EDIT_DELETE`
(`ACTION_TYPE::DELETE_SELECTED = 30041`) drives soft-delete in both worlds without adding any new
GPU copy command types: on 3D it pushes `CommandToCopyThreadType::REMOVE` (handled by
`RenderScene3D-DirectX12.cpp` with `tabRes.registry` cleanup and fence-gated retirement of
`gpuInstanceIndex` / `instanceSlot`); on 2D it pushes `CommandToCopyThread2DType::HideObject` and
`RebuildContainerText` (`RenderPage2D-DirectX12.cpp`). Restore / redo-of-create re-submits `ADD` /
`Upsert*` under the exact same `memoryID` (§6, §9).

**1.3 Unified Protobuf Encode/Decode lives in `DataStorageCodec.h/.cpp` (shipped in Phase 0).**
Every 3D geometry struct exposes public `encode()` / `decode()` members beside its geometry code
(`डेटा-सामान्य-3D.cpp`, `डेटा-पाइप.cpp`, `डेटा-संरचना.cpp`) — including 3D `placement`. The 3
logical codecs (`Folder`/`Page2D`/`Scene3D`) and 9 2D codecs (`Line2D`..`Asset2DInsert`) were
lifted out of `DataStorage.cpp` into `DataStorageCodec.h/.cpp`, exposing one uniform
`VishwakarmaStorageCodec::EncodeObjectPayload` / `DecodeObjectPayload` dispatcher shared by both
`.yyy` persistence and `TransactionLog.cpp`.

One important boundary in those codecs: **`memoryIDContainer` and `memoryIDGenerator` are NOT
stored inside the protobuf payload** (in `.yyy`, they live in `object_store` columns rather than
the blob). Because `Cad2DCreateAssetFromSelection` mutates `memoryIDGenerator` when re-parenting
selected shapes onto an `Asset2DInsert`, `OBJECT_CHANGE_RECORD` captures `generatorIdBefore` /
`generatorIdAfter` explicitly (§3).

**1.4 The arena never frees individual objects, and `isDeleted` is a unified soft flag on
`META_DATA` (`डेटा.h:249`).** Both 3D and 2D objects inherit `META_DATA::isDeleted` and
`META_DATA::dataVersion` (`डेटा.h:248`). Because `राम` reclaims memory at tab close via
`notifyTabClosed` (`MemoryManagerCPU.h:358`) rather than per-object free:

> Undo of a create, and redo of a delete, need **no stored payload at all** — only a list of
> object ids and an `isDeleted` flag flip. Only *update* transactions carry before/after bytes.

That single observation is what makes a 50,000-object DXF import cheap to undo. The same fact
still has two edges:
- **Undo payloads live on the CRT heap, owned by their ring slot** (§2.5), not in `राम`, so
  eviction actually reclaims the 256 MB payload budget over a long session.
- **Decoding an updated `Polyline2D` or `Text2D`** calls `setPoints()` / `setText()`, which
  allocates a fresh `DynamicBlob` in `राम` (`ArenaPageType::DynamicBlob`). The old blob stays
  dead in the page until future `DynamicBlob` compaction or tab close — the same accepted cost
  as soft-deleted objects (§6.4).

**1.5 Bulk imports are synchronous on the engineering thread.** `VishwakarmaExtension.exe` runs
out-of-process, but `RunQueuedStdImport` / `RunQueuedDxfImport` block until the parsed model is
returned, and `ImportSYNCFileIntoTab` (`विश्वकर्मा.cpp:1890`) / `ImportDxfFileIntoTab`
(`विश्वकर्मा.cpp:1990`) materialise every object in one loop on the engineering thread. An import
is therefore an ordinary transaction — begin before the loop, commit after (§6.5). A worker crash
returns null before anything is materialised, so no transaction is left open.

**1.6 Keyboard shortcuts are mapped on the engineering thread, not in WndProc.** WndProc pushes
raw `KEYDOWN` into the per-tab `userInputQueue` and already suppresses that push while a UI text
field has focus (`uiKeyboardCaptureCount != 0`, `Main.cpp:1370`, `1410`). The engineering
thread's `KEYDOWN` switch (`विश्वकर्मा.cpp:2678`) does the mapping, with modifier state already
tracked in `tab.isCtrlDown` etc. Ctrl+Z, Ctrl+Y, and Delete follow this exact route and inherit
text-field suppression for free.

**1.7 Ribbon runtime state hook (`ControlRuntimeEnabled`, shipped in Phase 2).** `AllUIControls[]`
is `constexpr` (`UserInterface.h`) and `ctrl.isEnabled` is static. Following the
`SnapControlLatched(*ribbonTab, ctrl.action)` pattern in `UserInterface.cpp`, Phase 2 added a
sibling `ControlRuntimeEnabled(*ribbonTab, ctrl.action)` helper consulted by the hover, click,
icon, and text paths — greying out Undo/Redo at history ends, when `!sessionEditable`, and on the
Application Tab.

## 2. Locked design decisions

1. **One chokepoint, two decoupled consumers (Option N2).** Every user mutation to engineering data
   passes through `TransactionBegin` / `RecordObjectChange` / `TransactionCommit` on the engineering
   thread. No mutation site writes an object field without an open transaction. The chokepoint writes
   to the tab's local `undoRing` and, when a collaboration session is attached (Phase 7), also hands
   a forward entry to a separate `outboxQueue` — which stays `nullptr` in local/solo mode (§8.0).
   The sole sanctioned exclusions are `Cad2DAutoGenerateDemoContent`, `Cad2DGenerateBulkLines`,
   `Cad2DModifyBulkLines`, and the debug/stress hotkeys (`विश्वकर्मा.cpp` `#ifdef _DEBUG` block),
   which bypass the log so dev scaffolding never floods the undo ring.
2. **Optimistic local-first commit.** Every user action mutates local RAM state immediately and
   unconditionally in every writable mode — solo, offline, or connected. Committing to the upstream
   authority is asynchronous via `outboxQueue`; the user is never blocked waiting for the authority.
   Disconnected editing is not a special mode; it is simply an `outboxQueue` that has not drained yet
   (`storage.md` §5's 24-hour grace period bounds it, with optional on-disk spillover in future).
3. **Version-guarded undo.** Each change record stores `guardVersion` (§3, §5). An undo that
   would overwrite a version it does not recognise is refused, and the user is told why. Undo
   never silently discards another author's work. This reuses the
   `current_object_version == base_object_version` rule from `storage.md` §10.3 rather than
   inventing a second conflict model.
4. **Protobuf payloads now (M3a); compact deltas later (M3b).** Before/after state is captured as
   protobuf bytes using the existing object codecs (§1.3). One byte format for the undo log, the
   `.yyy` file, and future network transport. Schema-versioned for free. Compact per-property /
   transform deltas (Option M3) are a planned future optimization once profiling justifies them.
5. **RAM only, per tab, CRT heap contiguous slabs — explicitly OUT of `राम` (Option M2).** The undo
   transaction log lives **outside the `राम` arena** on the CRT heap. Each `TRANSACTION_RECORD` owns
   at most three contiguous heap allocations (`changes[]`, `beforeSlab[]`, `afterSlab[]`). Keeping
   the log out of `राम` is what keeps memory **bounded, not infinitely growing**: `राम` cannot free
   individual allocations until tab close, whereas CRT heap slabs are reclaimed immediately via
   `delete[]` on eviction, redo-branch discard, and tab close. Engineering objects themselves stay in
   the arena. Nothing is written to disk.
6. **One user gesture, one transaction.** A ribbon click, a committed property edit, a 3D
   placement move, a completed modal 2D transform, a completed multi-click `Polyline2D` or `Text2D`
   draft (§4), or a delete is exactly one undo step, however many objects it touched. A bulk import
   is likewise **one** transaction, undone as a single lot. Export is *not* a transaction: it mutates
   nothing.
7. **View state and selection are not undoable.** Camera position, Page2D pan/zoom, selection,
   sub-tab open/close, pane toggles, snap settings, and per-viewport hide/show visibility masks are
   not engineering data and never enter the log. In particular, **undoing an object deletion restores
   the objects as unselected** — it does not add them back to the selection list.
8. **Redo is cleared by new local gestures only.** Committing a new *user-initiated* transaction
   while `undoCursor > 0` discards the redo stack. Two things explicitly do **not** clear it: the
   inverse transaction an undo pushes to `outboxQueue` when connected (§5), and incoming remote
   deltas (rule 9). No undo trees, no branching history.
9. **Remote deltas never enter the undo ring.** Changes published by the authority on behalf of
   other authors are applied to local state (via `todoCPUQueue` on the engineering thread) but are
   not undoable here. Ctrl+Z operates on *my* gestures only; another author's change can only be
   reversed by editing it, which creates a new transaction of mine (§8).
10. **`.yyy` Save & 5-minute AutoSave rule for soft-deleted objects.** On local `.yyy` save (and
    future 5-minute AutoSave), an object with `isDeleted == true && persistedId == 0` is **skipped**
    — an object created and undone before ever reaching disk must not waste an ID or write a junk
    row. Once Save / AutoSave has written a live object and assigned it a `persistedId != 0`, a
    later undo writes that existing row as `lifecycle_state = 1` (`SoftDeleted`), and a subsequent
    redo flips it back to `lifecycle_state = 0` (`Live`) under the **exact same `persistedId`**.
    See `storage.md` §4.1 (Options S1–S3) for how incremental SQLite WAL `UPSERT` persistence plugs
    into this same `TransactionCommit` / `ExecuteUndo` / `ExecuteRedo` chokepoint without rewriting
    large files.

## 3. Data structures & memory characteristics

![Undo/Redo In-Memory Data Structures & Action Memory Profiles](/software/undo-redo-memory-layout.svg)

### 3.1 What we store for each action type (Locked)

Because `राम` never frees individual objects and `META_DATA::isDeleted` is a unified soft flag on
every 3D, 2D, and Logical object (§1.4), the three engineering action types have very different
memory footprints:

| Action type | `operationType` | Payload bytes stored | Metadata stored (`OBJECT_CHANGE_RECORD`) | Undo / Redo mechanics |
| --- | :---: | --- | --- | --- |
| **Object Created** | `1` (`insert`) | **0 B** (no slabs allocated) | `objectId`, `containerMemoryId`, `objectType`, `world`, `guardVersion` (64 B/obj = 1 cache line) | Undo: `isDeleted = true` + GPU `REMOVE`/`HideObject`. Redo: `isDeleted = false` + GPU `ADD`/`Upsert` (**same `memoryID`**). A 50,000-object DXF import uses 3.2 MB metadata and **0 B** payload. |
| **Object Deleted** | `4` (`soft_delete`) | **0 B** (no slabs allocated) | Same 64 B/obj | Undo: `isDeleted = false` + GPU restore (**same `memoryID`**, remains **unselected**). Redo: `isDeleted = true` + GPU remove/hide. Deleting 10,000 objects uses 640 KB total. |
| **Object Property / Geometry Modified** | `2` (`update`) | **Variable** (`beforeSlab` + `afterSlab` Protobuf bytes) | Same + `generatorIdBefore` / `generatorIdAfter` (outside protobuf) + `(beforeOffset, beforeSize, afterOffset, afterSize)` | Undo: `Decode(before)` + restore `memoryIDGenerator` + `dataVersion++` + GPU `MODIFY`/`Upsert`. Redo: same with `after`. *Note:* decoding updated `Polyline2D` / `Text2D` allocates a fresh `DynamicBlob` in `राम`; the superseded blob waits for compaction or tab close (§6.4). |

### 3.2 Memory storage options evaluated (M1–M4)

Four heap/arena layouts were weighed for storing undo records and `UPDATE` payloads:

- **Option M1 — Per-object heap buffers (superseded draft):** Each `OBJECT_CHANGE_RECORD` owns raw
  `std::byte* beforePayload` and `afterPayload` allocated with `new[]`. Simple, but moving 100,000
  objects triggers **200,001 CRT heap allocations and frees**, fragmenting the heap and adding 16 B
  of pointer overhead per record.
- **Option M2 — Per-transaction contiguous CRT heap slabs (LOCKED for v1):** Each
  `TRANSACTION_RECORD` owns at most **3 contiguous heap allocations**: `changes[]`, `beforeSlab[]`,
  and `afterSlab[]`. Every `OBJECT_CHANGE_RECORD` stores compact `uint32_t` offsets and sizes into
  those slabs. Moving 100,000 objects performs **3 allocations total**, frees in O(1) via `delete[]`,
  walks cache-sequentially during undo/redo, and keeps the log strictly **out of `राम`** so evicted
  history returns RAM to the OS/CRT immediately rather than accumulating until tab close.
- **Option M3 — Property/transform delta patches (PLANNED FUTURE OPTIMIZATION):** Instead of
  serializing full-object Protobuf blobs for `UPDATE`, record only changed fields or compact
  transform deltas (e.g., 3D `Placement3D` translation/rotation or 2D affine delta — avoiding
  re-encoding a 10,000-vertex polyline twice), keying property deltas on the global `PropertyID`
  registry (`PropertyID.h`, `propertiesPane.md`). Deferred until after v1 ships and profiling
  identifies real memory hotspots.
- **Option M4 — Single pre-allocated circular byte arena (REJECTED for v1):** One fixed circular
  byte buffer per tab eliminates `malloc`/`free`, but pre-reserves memory even for idle tabs and
  complicates independent lifetime management if `afterSlab` is shared with `outboxQueue`.

### 3.3 Struct layouts (Option M2)

Two records, mirroring `transaction_log` and `object_change_log` from `storage.md` §14.7–14.8 so
the eventual persisted form is a field-for-field subset:

```cpp
// One entry per changed object within a transaction (64 bytes = 1 cache line, trivially copyable;
// static_assert'ed in code-core/TransactionLog.h).
struct OBJECT_CHANGE_RECORD {
    uint64_t objectId = 0;           // memoryID (never reassigned across undo/redo — §9).
    uint64_t containerMemoryId = 0;  // memoryIDContainer (0 for Asset2DDefinition / root logicals).
    uint64_t generatorIdBefore = 0;  // memoryIDGenerator before the edit (storage.md §14.8 parent_id_before).
    uint64_t generatorIdAfter = 0;   // memoryIDGenerator after the edit  (storage.md §14.8 parent_id_after).
    uint64_t guardVersion = 0;       // dataVersion the next traversal (undo or redo) must find on
                                     // the live object. Written at commit as the post-edit version;
                                     // re-stamped by every undo/redo application (§5).

    // Offsets and lengths into TRANSACTION_RECORD::beforeSlab / afterSlab (Option M2).
    // All zero for insert (1) and soft_delete (4) — see §3.1.
    uint32_t beforeOffset = 0;
    uint32_t beforeSize = 0;
    uint32_t afterOffset = 0;
    uint32_t afterSize = 0;

    uint16_t objectType = 0;         // VishwakarmaStorage::ObjectType for Encode/Decode dispatch.
    uint8_t  operationType = 0;      // storage.md §14.8: 1=insert 2=update 4=soft_delete.
                                     // 3=move and 8=restore are reserved; re-parenting travels via
                                     // generatorIdBefore/After on update records.
    uint8_t  world = 0;              // 0 = 3D geometry, 1 = 2D record, 2 = Logical object.
    uint32_t reserved = 0;           // Explicit zero padding to 64-byte cache-line size.
};

// One entry per user gesture (at most 3 contiguous CRT heap buffers total).
struct TRANSACTION_RECORD {
    uint64_t transactionSeq = 0;     // Provisional, tab-local, monotonic. Outbox correlation handle.
    uint64_t commitTimeMs = 0;       // GetTickCount64(). Display and diagnostics only, never ordering.
    uint32_t commandId = 0;          // Commands:: enum value, for "Undo Move" / diagnostics.
    uint16_t transactionKind = 1;    // storage.md §14.7: 1=user_edit 3=import 5=delete ...
    uint16_t reserved = 0;

    OBJECT_CHANGE_RECORD* changes = nullptr; // Contiguous heap array (alloc #1).
    std::byte* beforeSlab = nullptr;         // Packed before-protobuf bytes for updates (alloc #2; null if no updates).
    std::byte* afterSlab = nullptr;          // Packed after-protobuf bytes for updates  (alloc #3; null if no updates).
    uint32_t changeCount = 0;
    uint32_t beforeSlabBytes = 0;
    uint32_t afterSlabBytes = 0;

    uint64_t TotalHeapBytes() const {
        return static_cast<uint64_t>(changeCount) * sizeof(OBJECT_CHANGE_RECORD)
             + beforeSlabBytes + afterSlabBytes;
    }
};
```

On `DATASETTAB`, a **RAM-governed** ring wrapped in `TransactionLogState undoLog;` (lazy-allocated
on first commit, dynamically doubled on the owning engineering thread when full, never capped by an
artificial 128-edit ceiling; eviction is governed by RAM budget configured via `MV_UNDO_*`
constants in `ConstantsApplication.h`):

```cpp
// Embedded on DATASETTAB (code-core/TransactionLog.h + विश्वकर्मा.h):
struct TransactionLogState {
    TRANSACTION_RECORD* undoRing = nullptr;
    uint32_t undoRingCapacity = 0;   // 0 until first commit, then power of 2 (64, 128, 256, ...).
    uint32_t undoRingHead = 0;       // Next slot to write (physical slot = index & (cap - 1)).
    uint32_t undoRingCount = 0;      // Live entries, <= undoRingCapacity.
    uint32_t undoCursor = 0;         // Entries undone but not yet re-done, counted back from head.
    uint64_t undoTotalHeapBytes = 0; // Sum of TotalHeapBytes() across all live ring entries (changes[] + slabs).
    uint64_t undoRamBudgetBytes = MV_UNDO_RAM_BUDGET_MIN_BYTES; // Set at tab init to clamp(10% RAM, 256 MB, 2 GB).
    uint64_t nextTransactionSeq = 1; // Monotonic per-tab sequence handle.

    // Separate network collaboration outbox (Option N2, §8.0). Always nullptr in local/solo mode.
    NetworkOutboxQueue* outboxQueue = nullptr;
    OpenTransactionState openTx;     // Active staging buffers while a transaction is open.
};

// Published UI atomics on DATASETTAB:
TransactionLogState undoLog;
std::atomic<bool> canUndo{ false };
std::atomic<bool> canRedo{ false };
// False when a connected network-child tab is read-only, permission-denied, or past the 24h
// offline grace period (storage.md §4-6). Always true in solo local editing; gates undo/redo
// and future edit commands uniformly (§8).
std::atomic<bool> sessionEditable{ true };
```

**Bounds and RAM-governed eviction (LOCKED).** Eviction is governed by **actual RAM consumption**
(`undoTotalHeapBytes`, counting **both** payload slabs and `changes[]` metadata arrays) against a
per-tab budget of **`undoRamBudgetBytes = clamp(10% of total physical RAM, 256 MB, 2 GB)`**
(queried at tab init via `GlobalMemoryStatusEx`, falling back to `256 MB` if the query fails)
rather than a small fixed slot count:
- **Small edits scale deep:** 2,000 single-line edits occupy only ~500 KB, so the ring doubles its
  slot table (`64 → 128 → 256 → …`) and keeps all of them undoable.
- **Large edits stay bounded:** When `undoTotalHeapBytes > undoRamBudgetBytes`, the oldest
  transaction at `tail = head - count` is evicted (`delete[]`ing its `changes`, `beforeSlab`, and
  `afterSlab`) until back under budget. Because `outboxQueue` is decoupled (Option N2), the local
  `undoRing` **always evicts freely** and never deadlocks behind an unacked network frontier.
- **Oversized transactions:** A single transaction larger than `undoRamBudgetBytes` still commits —
  it evicts all older entries and becomes the sole reachable undo step.
- **Redo discard arithmetic:** When a new local gesture commits while `undoCursor > 0` (§2.8), the
  slots in `[head - undoCursor, head)` are freed (`delete[]`), `undoRingHead -= undoCursor`,
  `undoRingCount -= undoCursor`, `undoCursor = 0`, `undoTotalHeapBytes` is decremented at every
  free, and only then is the new entry written.

**Ownership and threading.** The ring is written and read *only* by that tab's engineering thread.
No mutex is required for the ring itself. The UI thread never touches it; it posts
`ACTION_TYPE::UNDO` / `REDO` into `todoCPUQueue` like every other command, and reads the published
`canUndo` / `canRedo` / `sessionEditable` atomics to grey out the ribbon buttons.

**`dataVersion` is already present on every 3D, 2D, and Logical object.** All types derive from
`META_DATA`, which initialises `uint64_t dataVersion = 1` (`डेटा.h:248`). No existing data
structure needs new fields for undo/redo.

## 4. The chokepoint

```cpp
// All four run on the engineering thread that owns the tab (code-core/TransactionLog.h).
void TransactionBegin(DATASETTAB& tab, Commands commandId,
                      TransactionKind transactionKind = TransactionKind::UserEdit);
void RecordObjectChange(DATASETTAB& tab, uint64_t objectId, TransactionOpType operationType,
                        VishwakarmaStorage::ObjectType objectType);
void TransactionCommit(DATASETTAB& tab);   // Empty transactions are dropped, not committed.
void TransactionAbort(DATASETTAB& tab);    // Modal gesture cancelled by ESC.
```

Timing rules, by operation:

- **update (`2`):** `RecordObjectChange` is called **before** the mutation, while the live object
  still holds its old state: it encodes `beforePayload` and captures `generatorIdBefore` there and
  then. There is no way to accidentally record a "before" that is already modified.
- **soft_delete (`4`):** called **before** flipping `isDeleted = true` (or before the loop). No
  payloads are stored — only the object id, type, container, and `guardVersion` stamped at commit.
- **insert (`1`):** called **after** the arena object is constructed and registered in
  `storageObjects3D` / `storageObjects2D` / `storageLogicalObjects` under its final `memoryID`.
  Because 2D objects are now allocated directly in `राम` by the engineering thread, their
  `memoryID` is known immediately — no return-value plumbing through `EnqueueCad2D*` is needed.
  No payloads are stored.
- Calling `RecordObjectChange` twice for the same `objectId` inside one transaction is a no-op
  the second time: the first capture wins, and `TransactionCommit` encodes the final after-state.
  One change record per object per transaction.

`TransactionCommit` walks its open change list, encodes `afterPayload` and `generatorIdAfter` for
*update* records from the now-mutated arena objects, stamps each record's `guardVersion` with the
object's post-edit `dataVersion`, commits the slot to `undoRing`, and refreshes `canUndo` /
`canRedo`.

**Version-bump responsibility.** Every update and soft-delete site leaves `dataVersion` incremented
before `TransactionCommit` runs (`ModifyObjectProperty`, `TranslateSelectedSceneObjects`,
`ApplyTransform2DToSelection`, `Cad2DCreateAssetFromSelection`, and the 3D/2D delete sites). Insert
sites already start at `dataVersion = 1` from `META_DATA`.

**Multi-click `Polyline2D` & keystroke `Text2D` creation (Option A — LOCKED & SHIPPED).** Both
tools upsert live into the arena on click 2 / keystroke 1 and update in place on every subsequent
vertex click or character (`HandlePolylineCreationClick`, `HandleTextCreationChar`). Rather than
flooding the undo ring with per-vertex or per-keystroke transactions, **1 completed Polyline or 1
completed Text2D commits as exactly 1 `insert` transaction when the user finishes the tool** (ESC,
Enter, or switching tools via `CommitPendingPolylineDraft` / `CommitPendingTextDraft`), matching
rule §2.6 ("one user gesture, one transaction"). Pressing Ctrl+Z while drafting cancels/finalizes
the tool first so no dangling unlogged object is left behind.

Wired mutation sites (all shipped in Phases 2–6):

| Site | File | Transaction shape |
| --- | --- | --- |
| `ModifyObjectProperty` | `विश्वकर्मा.cpp` | 1 update (3D). |
| `TranslateSelectedSceneObjects` | `विश्वकर्मा.cpp` | N updates (3D placement). |
| `ApplyTransform2DToSelection` (Move, Rotate) | `RenderPage2D.cpp` | N updates (2D). |
| `DeleteSelectedObjects` (`DeleteSelected3DObjects` + `Cad2DDeleteSelectedObjects`) | `विश्वकर्मा.cpp` + `RenderPage2D.cpp` | N soft_deletes (3D geometry + 2D shapes/asset inserts with member cascade). |
| `ApplyTransform2DToSelection` (Copy, Offset, Mirror) | `RenderPage2D.cpp` | N inserts (2D); sources untouched. |
| `CreatePrimitiveGeometryElement` / `RegisterGeneratedGeometryElement` | `विश्वकर्मा.cpp` | 1 insert per interactive 3D primitive (or joins an open import tx; auto-random & debug stress keys do not open a tx and stay excluded). |
| `CREATE_LOGICAL_OBJECT` (`CreateLogicalElement`) | `विश्वकर्मा.cpp` | 1 insert (user-triggered Folder / Page2D / Scene3D; initial default-tab setup excluded). |
| `Cad2DHandleInput` creation paths | `RenderPage2D.cpp` | 1 insert per completed 2D shape (incl. deferred 1-tx commit on `Polyline2D`/`Text2D` completion). |
| `Cad2DInstantiateAsset` | `RenderPage2D.cpp` | 1 insert for the `Asset2DInsert` + N inserts for its member copies (standalone or joins open DXF import tx). |
| `Cad2DCreateAssetFromSelection` | `RenderPage2D.cpp` | Mixed: inserts (definition, hidden masters, insert) + updates (`memoryIDGenerator` re-parent on sources + `dataVersion++`). |
| `ImportSYNCFileIntoTab` / `ImportDxfFileIntoTab` | `विश्वकर्मा.cpp` | 1 transaction, N inserts, begin/commit around the materialisation loop (§1.5, §6.5). |
| `Cad2DAutoGenerateDemoContent`, `Cad2DGenerateBulkLines`, `Cad2DModifyBulkLines`, debug stress keys | `RenderPage2D.cpp`, `विश्वकर्मा.cpp` | **Excluded.** Debug/benchmark scaffolding, not user data. |

## 5. Executing an undo

Undo pops the transaction at `undoRingHead - undoCursor - 1`, walks its changes **in reverse
order**, and applies the inverse of each (Redo walks `undoRingHead - undoCursor` **forward**):

| operationType | Undo does | Redo does |
| --- | --- | --- |
| insert (`1`) | `isDeleted = true`, `dataVersion++`; 3D: push `REMOVE`. 2D: push `HideObject` (or `RebuildContainerText` for `Text2D`). | `isDeleted = false`, `dataVersion++`; 3D: re-`ADD` same `memoryID`. 2D: `Cad2DEnqueueObjectForGpu(..., false)` (or `RebuildContainerText`). |
| update (`2`) | `DecodeObjectPayload(beforePayload)` + restore `memoryIDGenerator = generatorIdBefore`, `dataVersion++`; 3D: regenerate geometry + push `MODIFY`. 2D: `Cad2DEnqueueObjectForGpu(..., true)` (or `RebuildContainerText`). | Same with `afterPayload` + `generatorIdAfter`. |
| soft_delete (`4`) | `isDeleted = false`, `dataVersion++`; 3D: re-`ADD` same `memoryID`. 2D: `Cad2DEnqueueObjectForGpu(..., false)` (or `RebuildContainerText`). | `isDeleted = true`, `dataVersion++`; 3D: push `REMOVE`. 2D: push `HideObject` (or `RebuildContainerText`). |

Reverse order matters within a transaction: `Cad2DCreateAssetFromSelection` creates a definition,
hidden masters, an insert, and then re-parents source shapes onto that insert. Undoing in reverse
un-parents the source shapes *before* hiding the insert and definition.

**The version guard, both directions.** Before applying a change record (either direction),
compare the live object's `dataVersion` against the record's `guardVersion`. On refusal the
transaction is rejected, the user is told why, and the cursor handles the conflict per §8. On
success the apply *bumps* the live `dataVersion` (versions are history — they never decrement)
and **re-stamps `guardVersion` with the version it just produced**, which is exactly what the
opposite traversal must find. Without the re-stamp, redo would have no valid guard: undo bumps
the version, so the commit-time value could never match again. In single-user linear undo the
guard always matches by construction — locally it acts as a consistency check that catches bugs.
It becomes a live conflict gate the moment a peer connects (§8), and costs one plain integer
comparison either way.

**3D apply path.** Undo/redo of a 3D update decodes the payload (which includes `placement`) under
a brief `storageObjectsMutex` lock, bumps `dataVersion`, regenerates `GeometryData` via
`GeometryForObject`, and pushes `CommandToCopyThreadType::MODIFY`. Undo of a 3D insert (or redo
of delete) flips `isDeleted = true` and pushes `REMOVE`; redo of a 3D insert (or undo of delete)
flips `isDeleted = false` and re-pushes `ADD` with the **same `memoryID`** (§9).

**2D apply path.** Because the engineering thread owns `storageObjects2D` directly in `राम`
(§1.1), every 2D undo/redo mutates the arena object under a brief `storageObjectsMutex` lock and
ships the matching GPU command on the existing FIFO queue:
- *Lines / Polylines / Polygons / Circles / Ellipses / Arcs:* `HideObject` on soft-delete /
  insert-undo; `Cad2DEnqueueObjectForGpu(..., isModify=false)` on restore / insert-redo;
  `Cad2DEnqueueObjectForGpu(..., isModify=true)` on update.
- *Text2D:* track dirty text containers across the transaction and call
  `Cad2DRebuildContainerTextForGpu(tab, container)` **once per affected container** at the end of
  the transaction (not once per text object, so undoing a 5,000-text DXF import does 1 rebuild
  instead of 5,000).
- *Asset2DDefinition / Asset2DInsert:* CPU-only (never drawn on GPU directly); flipping
  `isDeleted` or decoding their payload updates CPU truth with no GPU command needed.
- **Batching GPU commands:** an undo/redo touching N objects enqueues all 3D/2D GPU commands under
  one queue lock so the copy thread drains the entire undo step in a single batch without
  mid-undo flicker.

**Bookkeeping that must follow every delete / undo-of-create / restore:**
- Remove deleted IDs from 3D selection (`tab.selection`) and 2D selection (`selectedObjectIds`
  under `selection2DMutex`, plus `EnqueueCad2DSelectionSnapshot`).
- **Restored objects stay unselected (§2.7 — LOCKED):** Undoing an object deletion restores the
  object to the model and GPU, but does **not** add it back to the selection list.
- Every reader of `storageObjects3D`, `storageLogicalObjects`, and `storageObjects2D` skips
  `obj->isDeleted` (shipped across `RenderPage2D.cpp`, Data Tree builder & Properties Pane in
  `UserInterface.cpp`, and 3D Zoom-to-Extents, Hide/Show, `TranslateSelectedSceneObjects`, and
  `ModifyObjectProperty` in `विश्वकर्मा.cpp`).

**Undo is itself a transaction, but not a logged one.** An undo does not push a new entry onto the
ring; it moves `undoCursor`. When `outboxQueue != nullptr` (connected collaboration mode, Option
N2), the undo *is* pushed to `outboxQueue` as a synthesised forward transaction — a new update /
soft_delete / restore whose payload happens to be an older state — because peers have no concept of
our local cursor (§8). That publication does **not** clear the redo stack (§2.8); only a new local
gesture does.

## 6. Delete and restore (shipped in Phase 4)

Undo of a create requires a delete path, which was built alongside undo/redo in Phase 4.

**6.1 The command.** `Commands::EDIT_UNDO = 1842915037`, `Commands::EDIT_REDO = 2719384605`, and
`Commands::EDIT_DELETE = 3648192053` map to `ACTION_TYPE::UNDO = 30039`, `REDO = 30040`, and
`DELETE_SELECTED = 30041` (`UserInputProcessing.h`), wired through the standard 8-file ribbon
recipe: `ListOfCommands.h`, `UserInterfaceTranslation.csv` + compiled pair, `AllUIControls[]`
(**placed as a 3-slot column in the 1st tab group `Common → Organize`**), minimalist SVG icons +
`SVGIconManifest.h`, dispatch in `ProcessPendingUIActions` (`Main.cpp`), and handlers in the
`todoCPUQueue` loop (`विश्वकर्मा.cpp`). The Delete key, Ctrl+Z, and Ctrl+Y are mapped in the
engineering thread's `KEYDOWN` switch (`विश्वकर्मा.cpp`) — *not* in WndProc — inheriting
`uiKeyboardCaptureCount` text-field suppression automatically, with `tab.isCtrlDown` kept
focus-synchronised on `WM_KILLFOCUS` / `WM_SETFOCUS` and tab switches via
`ACTION_TYPE::SYNC_MODIFIERS`.

**6.2 The mechanics.**
- **3D:** set `obj->isDeleted = true; obj->dataVersion++;`, clear from `tab.selection`, push
  `CommandToCopyThreadType::REMOVE`. The copy thread handler (`RenderScene3D-DirectX12.cpp:1566`)
  already soft-deletes the page slot, releases `gpuInstanceIndex` and `instanceSlot` into their
  fence-gated zombie queues, erases `tabRes.registry.indexOfMemoryId[id]`, and clears
  `hiddenInstanceMasks` — leaving everything clean for a later `ADD` under the same `memoryID`.
- **2D:** set `obj->isDeleted = true; obj->dataVersion++;`, remove from `selectedObjectIds`, push
  `HideObject` for lines/curves and `Cad2DRebuildContainerTextForGpu` once per container with
  deleted `Text2D`. GPU page compaction (`RenderPage2D-DirectX12.cpp:1328`) already packs out
  hidden runs automatically once holes reach 25% of page capacity.

**6.3 Scope of v1 delete: geometry + Asset2D inserts only.**
- `EDIT_DELETE` applies to selected 3D geometry objects and selected 2D records on the active
  `Scene3D` / `Page2D`.
- **Asset2D insert cascade:** per `डेटा.h:225–229`, members of a placed asset belong to their
  insert via `memoryIDGenerator`. Deleting a selected `Asset2DInsert` (or any member belonging to
  it) soft-deletes the `Asset2DInsert` and all its live members together in **one** transaction,
  leaving the `Asset2DDefinition` and its hidden masters untouched so other inserts and future
  placements keep working.
- **Logical containers** (`Folder`, `Page2D`, `Scene3D`) are **not deletable in v1**: deleting a
  container implies cascade semantics (children, open sub-tabs, viewports) that deserve their own
  design pass. Linear undo never needs container deletion: a container's children were created
  after it, so undo always reaches them first.

**6.4 Consequence: soft-deleted objects (and superseded `DynamicBlob`s) accumulate.** Nothing is
freed from `राम` until tab close. A long session of create-then-undo leaves dead objects in
`World3D`/`World2D` pages and superseded blobs in `DynamicBlob` pages (GPU memory *is* reclaimed
via page compaction and zombie-slot recycling). This is an accepted cost of the arena design,
bounded by tab close in RAM and addressed on disk by `storage.md` §9 lifecycle compaction
(`tombstone_retained` → `purged_stub`).

**6.5 Bulk import as one transaction.** Because imports are synchronous on the engineering thread
(§1.5), `ImportSYNCFileIntoTab` and `ImportDxfFileIntoTab` wrap their materialisation loop in one
`TransactionBegin` / `TransactionCommit`. Since an import is insert-only, its undo record carries
no payloads — only `N × sizeof(OBJECT_CHANGE_RECORD)`. Undoing a 50,000-object DXF flips
`isDeleted = true` in RAM and sends one batched `HideObject` + (at most) one
`RebuildContainerText` per Page2D.

## 7. Solo and connected sessions: one capture path

**Locked (Option C + Option N2).** Three options were evaluated for how much of the transaction
protocol runs when no peer is connected: (A) always everything, (B) a solo fast path that skips
capture, (C) always capture, defer only the network work. **Option C + Option N2 is adopted:**

- **Always:** full local transaction capture — protobuf slabs (`beforeSlab`/`afterSlab`),
  `generatorIdBefore`/`After`, `guardVersion`, `undoRing` entry. One code path, no
  solo/collaborative divergence bug surface.
- **Only when a collaboration session exists (`outboxQueue != nullptr`):** `outboxQueue` is
  allocated and receives forward entries from `TransactionCommit`, `ExecuteUndo`, and `ExecuteRedo`,
  and `guardVersion` + `sessionEditable` act as live collaboration gates (§8). In solo/local editing
  `outboxQueue` remains **`nullptr`** — zero network allocations, zero ack-frontier overhead. This
  serves both single-engineer design shops and 1,000-engineer enterprises cleanly from one codebase.

**The sequence-number rule.** While solo, the tab assigns `transactionSeq` locally and
monotonically — it is an outbox correlation handle, nothing more. The authority is the only body
that may assign real `transaction_seq` values (`storage.md` §10.1), delivered in the accept
message alongside the client's provisional handle. Any code comparing local sequence values across
a connect boundary is wrong. Likewise, `META_DATA::dataVersion` starts at `1` today; when the
load/connect layer arrives it must be seeded from the persisted `object_version` so guards and
authority checks speak the same numbers.

## 8. What changes when peers connect (and network-child rules)

![Undo/Redo Execution Pipeline & Network Client Options](/software/undo-redo-lifecycle-network.svg)

### 8.0 Network client architecture options evaluated (N1–N3)

Three designs were weighed for how a network client stores local undo history alongside the
collaboration outbox:

- **Option N1 — Unified ring + ack frontier (SUPERSEDED):** One fixed ring serves both local undo
  and the network outbox, pinning unacked entries against eviction. **Flaw:** couples UI undo depth
  to offline outbox depth (an offline user making more edits than the ring capacity deadlocks
  against the ack frontier), and synthesised Ctrl+Z inverse transactions still require a side queue
  because Ctrl+Z moves `undoCursor` instead of pushing to `undoRing`.
- **Option N2 — Decoupled local `undoRing` + separate `outboxQueue` (LOCKED):** Local `undoRing`
  is pure on-PC UX and evicts freely under RAM budget. When connected to a server or virtual-server
  host, a separate `outboxQueue` is allocated on the tab (`nullptr` in solo mode); `TransactionCommit`,
  `ExecuteUndo`, and `ExecuteRedo` push lightweight forward entries to `outboxQueue` (sharing/copying
  only the `after` state — never wasting outbox RAM on `beforeSlab`). For long offline sessions
  (within the 24-hour grace period), `outboxQueue` can grow freely and in future spill to a local
  on-disk journal so offline work is never limited by RAM or undo-ring depth.
- **Option N3 — Server-backed undo via `object_undo_log` (REJECTED):** Keeping only authored
  `transaction_id`s on the client and asking the server to invert via `storage.md` §14.10 fails
  completely offline and imposes a full network round-trip on every Ctrl+Z (~200 ms RTT when a
  server in New York serves a client in Delhi — unacceptable for interactive CAD). Server-side
  `object_undo_log` remains a future audit/cross-session recovery table, never the interactive
  Ctrl+Z path.

### 8.1 Remote deltas and the version guard

Walking the motivating example: a beam is at 3 m. I move it to 5 m; my client records
`{objectId, update, guardVersion: 8}` (the post-edit version) and publishes the transaction. A
peer moves it 5 m → 6 m; the authority commits their change as version 9 and publishes the delta,
which my client applies on the engineering thread via `todoCPUQueue` — **without logging it to
`undoRing` (§2.9) and without clearing my redo stack (§2.8)**. I now press Ctrl+Z.

My change record expects `dataVersion == 8`. The live object is version `9`. `9 != 8`, so the
guard fires and **the undo is refused**. The user is told why (e.g., *"Cannot undo: BEAM-104 was
changed by another user."*). Forcing 3 m would silently destroy the peer's work; applying an
inverse delta (−2 m → 4 m) would invent an engineering dimension nobody chose or reviewed.

**OPEN (Phase 7 policy choice):** When the guard refuses a transaction, two cursor policies are
possible:
- **Skip-past** (original draft): mark that transaction non-undoable and let the cursor step past
  it so earlier unrelated gestures stay undoable.
- **Stop-at-barrier**: halt undo at the conflicted transaction so an earlier gesture cannot undo
  underneath a peer-modified dependent object.
Not needed until Phase 7 (in solo mode the guard never fails); keep the decision open until the
collaboration layer lands.

When the guard *passes* — the common case where nobody else touched my objects — the undo is
published to the authority as an ordinary **forward transaction** (carrying `base_object_version`
and the restored state / `soft_delete` / `restore`). Peers have no notion of my local cursor; once
accepted, the undo is recorded in the shared audit trail as a normal committed change.

### 8.2 Network-originated actions and ID mapping

Network packets carry **persistent IDs** (`persistedId`, permanent band `[2^42, 2^48)` in
`id.md` §4 / `storage.md` §7.2), never another client's session `memoryID`.
- On a **remote `insert`**, this client allocates a local `memoryID = MemoryID::next()`, inserts
  the arena object, and binds `persistedId ↔ memoryID` in the tab's session map.
- On a **remote `update` / `soft_delete` / `restore`**, this client resolves
  `persistedId → local memoryID → META_DATA*` and applies it on the engineering thread.
- When my own **local `insert`** is accepted by the authority, the authority assigns a permanent
  `persistedId` replacing my provisional `[2^40, 2^41)` id (`storage.md` §7.2). Because
  `OBJECT_CHANGE_RECORD` keys off **session `memoryID`** (not `persistedId`), the client updates
  `obj->persistedId` in place and **zero entries in `undoRing` need rewriting**.

### 8.3 Operating as a network child: when undo is NOT valid

In `storage.md` §3, a **network child** is a client connected to a central `.zzz` model server or
subscribed to a local `.yyy` virtual-server host (never acting as a secondary server). Because a
network child is never authoritative, an undo is always an **optimistic proposal of a forward
inverse transaction**, and may be invalid for four reasons:

1. **Read-only / Permission denied (`storage.md` §4, §6.2):** If the user lacks write permission
   on the mounted `.yyy` / folder — or permissions are revoked mid-session by the `.zzz` server —
   undo is invalid because even an undo requires writing a new forward transaction to the
   authority. `tab.sessionEditable` flips to `false`, `canUndo` / `canRedo` grey out, and any
   queued undo is refused with a clear reason.
2. **Peer modification / tombstone (`storage.md` §9, §10.3):** Caught locally by
   `live.dataVersion != guardVersion` (or at the authority if the object was concurrently edited,
   locked, or compacted past `soft_deleted` into `tombstone_retained`).
3. **Authority rejection in flight (OPEN — Phase 7 conflict resolution policy):** Even when local
   checks pass, a synthesised undo (or any optimistic local edit) can lose a race at the authority.
   How the client processes authority rejection is **deliberately kept OPEN** for Phase 7: a
   baseline LIFO suffix rollback of unacked local transactions is one candidate, alongside a future
   **per-entity-type, per-property conflict resolution mechanism** (keyed on `(ObjectType,
   PropertyID)` from `PropertyID.h` / `propertiesPane.md`) so safe non-overlapping
   engineering edits can be resolved cleanly rather than discarded wholesale.
4. **Offline 24-hour grace expiry (`storage.md` §5):** While disconnected within the 24-hour grace
   period, local edits and undo/redo continue optimistically — local `undoRing` evicts freely by
   RAM budget while `outboxQueue` retains the unsent forward work (with optional local on-disk
   spillover in future so offline work is bounded safely). Once the grace period expires
   (`STALE - RELOAD REQUIRED`), `tab.sessionEditable` becomes `false` and undo/redo are blocked
   alongside edits until reconnect/reload.

**Deferred to the collaboration work, not solved here:** the outbox transport itself, 24-hour
disconnect timer mechanics, seeding `dataVersion` from persisted `object_version` on load/connect,
and the network-originated delta / `REJECT_TRANSACTION` queue handlers.

## 9. Hazards

**Object identity across redo.** Redo of a create (and undo of a delete) **must reuse the original
`memoryID`**, never allocate a fresh one from `MemoryID::next()`. Subsequent entries in the redo
stack, `Asset2DInsert` members (`memoryIDGenerator`), containers (`memoryIDContainer`), and
future references (`id.md` §3, §5) all address the original `memoryID`. Because arena objects are
soft-deleted in place, reusing `memoryID` is natural and keeps `storageObjects3D` /
`storageObjects2D` strictly sorted.

**`memoryIDGenerator` is outside the protobuf payload.** `Encode*` / `Decode*` serialize geometry
and style fields only — not `memoryIDContainer` or `memoryIDGenerator`. `OBJECT_CHANGE_RECORD`
must capture `generatorIdBefore` / `generatorIdAfter` explicitly, or undoing
`Cad2DCreateAssetFromSelection` will leave source shapes pointing at a soft-deleted
`Asset2DInsert`.

**Asset2D transactions are multi-object and order-sensitive.** `Cad2DCreateAssetFromSelection`
creates a definition, hidden masters, an insert, and re-parents source records in one gesture.
Undo must walk changes in strict reverse order (§5), and Phase 4 delete of an `Asset2DInsert` must
collect both the insert and every live member whose `memoryIDGenerator == insertId`.

**Copy-thread ordering (and why the old 2D ingestion race is gone).** Step 3B moved 2D CPU truth
onto the engineering thread, eliminating the old copy-thread CPU vector race. GPU commands still
flow over FIFO queues (`commandToCopyThreadQueue` for 3D, `CommandToCopyThread2D` queue for 2D),
so undo must push the *exact* GPU command matching the transition (`REMOVE` vs `ADD` vs `MODIFY`
in 3D; `HideObject` vs `Upsert*` vs `RebuildContainerText` in 2D). Pushing `MODIFY` for an object
already `REMOVE`d on the 3D copy thread is a no-op that leaves the screen stale.

**The engineering thread is the sole writer, and must stay so.** `undoRing` is lock-free precisely
because only one thread touches it. Any future network delta, permission revocation, or rejection
rollback must be posted onto `todoCPUQueue`, never executed from the network or extension thread.

**Modal gestures and undo must not interleave.** If `UNDO`, `REDO`, or `DELETE_SELECTED` arrives
while a modal gesture is armed or mid-flight (a 2D creation tool, 2D transform, 3D primitive
placement, or zoom-window), cancel the gesture first (`TransactionAbort` + existing cancel
functions, identical to ESC) and only then execute the action.

**Ctrl+Z / Delete during text editing & focus changes.** WndProc already gates `KEYDOWN` on
`uiKeyboardCaptureCount != 0` (`Main.cpp:1370`, `1410`). Keep Ctrl+Z, Ctrl+Y, and Delete on the
engineering-thread `KEYDOWN` route (`विश्वकर्मा.cpp:2678`) so shortcuts can never fire while
typing in a properties field or text box. To prevent `tab.isCtrlDown` from sticking if focus leaves
the window or switches tabs while Ctrl is held, `WM_KILLFOCUS` clears modifiers, `WM_SETFOCUS`
re-syncs live OS modifier state, and tab switches clear the tab losing focus and set live modifiers
on the tab gaining focus via `ACTION_TYPE::SYNC_MODIFIERS`.

**Runtime ribbon button greying.** `AllUIControls[]` is `constexpr` (`UserInterface.h`).
`ControlRuntimeEnabled(*ribbonTab, ctrl.action)` sits alongside `SnapControlLatched` in
`UserInterface.cpp` so Undo/Redo visibly disable and ignore clicks when `canUndo`/`canRedo` is
false, when `!sessionEditable`, or on the Application Tab.

**`isDeleted` ghosts across readers.** Every new reader of `storageObjects3D`,
`storageLogicalObjects`, and `storageObjects2D` must skip `obj->isDeleted`. All existing 2D readers
(`RenderPage2D.cpp`), UI readers (Data Tree builder in `UserInterface.cpp`),
and engineering readers (Zoom-to-Extents, Hide/Show, `TranslateSelectedSceneObjects`, and the
unified Properties Pane `CollectActivePropertyTargets` / `ProcessPropertyEditCommands` path across
3D, 2D, and Logical objects in `विश्वकर्मा.cpp`) filter `isDeleted`.

**No runtime `assert()`.** Match the codebase convention: runtime invariant checks in
`TransactionLog` use `#ifdef _DEBUG` tagged `std::cout` warnings (`[undo][warn] ...`), never
`assert()`.

**RAM-governed eviction (decoupled from `outboxQueue`).** Because `outboxQueue` is separate
(Option N2), local `undoRing` eviction depends strictly on `undoTotalHeapBytes` (counting both
`changes[]` and payload slabs) against `undoRamBudgetBytes`, and never stalls behind unacked
network transactions.

## 10. Implementation phases

Each phase is independently buildable and verifiable. **Phases 0–6 shipped and passed Debug x64
(0 warnings), `.yyy` round-trip (5/5), and manual in-app verification on 2026-12-04.**

| Phase | Status | Work | Verify |
| --- | :---: | --- | --- |
| **0** | **SHIPPED** | Lifted the 3 Logical + 9 2D `Encode*`/`Decode*` codecs out of `DataStorage.cpp`'s anonymous namespace into `DataStorageCodec.h/.cpp` with unified `EncodeObjectPayload` / `DecodeObjectPayload` across all 3D, 2D, and Logical types. Zero behaviour change. | Debug x64 0 warnings; `validations/yyy_roundtrip/RunRoundTrip.ps1` **5/5 PASS**. |
| **1** | **SHIPPED** | `TransactionLog.h/.cpp`: Option M2 `OBJECT_CHANGE_RECORD` (**64 B = 1 cache line**, `static_assert`ed, slab offsets, `generatorIdBefore`/`After`), `TRANSACTION_RECORD` (`changes[]` + `beforeSlab[]` + `afterSlab[]`), dynamically growable RAM-governed ring (`TransactionLogState undoLog`) + `canUndo`/`canRedo`/`sessionEditable` + `outboxQueue = nullptr` on `DATASETTAB`, chokepoint API, `ExecuteUndo`/`ExecuteRedo`, RAM-budget eviction + redo-discard logic, tab-close & `.yyy`-load cleanup. | Verified via Debug x64 build + ring/eviction/leak stress verification (0 leaks) + full in-app testing. |
| **2** | **SHIPPED** | Wired `ModifyObjectProperty` and `TranslateSelectedSceneObjects`. Added `Commands::EDIT_UNDO` / `EDIT_REDO`, `ACTION_TYPE::UNDO = 30039` / `REDO = 30040`, ribbon buttons in the **1st tab group** + minimalist SVG icons + `ControlRuntimeEnabled` hook, and Ctrl+Z / Ctrl+Y in engineering-thread `KEYDOWN` with modal-tool cancel-first guard. | Manual in-app verification passed (3D property edit, move, greying at history ends, text-field suppression). |
| **3** | **SHIPPED** | Wired 2D in-place transforms (`Move` and `Rotate`) in `ApplyTransform2DToSelection` with batched GPU re-enqueue (`Upsert*` / `RebuildContainerText`). | Manual in-app verification passed (mixed 2D Move/Rotate undo & redo in 1 step). |
| **4** | **SHIPPED** | Delete + restore (§6): `Commands::EDIT_DELETE`, `ACTION_TYPE::DELETE_SELECTED = 30041`, ribbon button (1st tab group) + minimalist SVG icon + Delete-key mapping, `DeleteSelectedObjects` (`DeleteSelected3DObjects` + `Cad2DDeleteSelectedObjects` with Asset2D insert+members cascade), selection cleanup (restored objects remain **unselected**), skip `isDeleted && persistedId == 0` on `.yyy` save (`DataStorage.cpp`), and `isDeleted` filters across all audited 3D/UI readers. | Manual in-app verification passed + `.yyy` round-trip **5/5 PASS**. |
| **5** | **SHIPPED** | Create transactions: interactive 3D primitives (`CreatePrimitiveGeometryElement` / `RegisterGeneratedGeometryElement`), user `CREATE_LOGICAL_OBJECT`, 2D interactive creation (`Cad2DHandleInput`, with completed `Polyline2D`/`Text2D` committing as 1 `insert` transaction on tool finish — Option A), 2D `Copy`/`Offset`/`Mirror`, `Cad2DInstantiateAsset`, `Cad2DCreateAssetFromSelection` (inserts + `generatorIdBefore`/`After` updates + `dataVersion++`). | Manual in-app verification passed (all 3D & 2D creates, multi-vertex Polyline, Text2D, Asset2D create/instantiate). |
| **6** | **SHIPPED** | Bulk import as one transaction (§6.5): wrapped `ImportSYNCFileIntoTab` and `ImportDxfFileIntoTab` in `TransactionBegin` / `TransactionCommit` (with `Cad2DInstantiateAsset` & `Cad2DCreateAssetDefinitionFromImported` joining the open import tx). | Manual in-app verification passed (single Ctrl+Z undoes whole import; Ctrl+Y restores). |
| **7** | **DEFERRED** | Collaboration gates (deferred until network layer): attach separate `outboxQueue` (Option N2, with optional future on-disk spillover), live `guardVersion` refusal UX, synthesised undo publication to `outboxQueue`, remote-delta `persistedId ↔ memoryID` apply path, `sessionEditable` read-only / permission / 24h-expiry gating, and authority-rejection conflict policy (OPEN — §8.3). | Two-client conflict, read-only refusal, and authority-rejection conflict tests. |

## 11. Explicit non-goals

Listed so each is a conscious cut rather than an oversight: persistence of the undo log across
sessions (`object_undo_log` stays unimplemented; Option N3 server-backed undo is rejected for
interactive Ctrl+Z due to RTT latency); the network `outboxQueue` transport itself (stays `nullptr`
through Phases 0–6); compact per-property/transform deltas (Option M3, planned future optimization);
undo trees or branching history; selective / out-of-order undo of an arbitrary older transaction;
cross-tab undo; delete of logical containers (§6.3); merging adjacent transactions; undo of view
state, visibility, snap settings, or selection; and automatic property-level merge of conflicting
concurrent edits in v1 (deferred to Phase 7 per-entity-type conflict design).

## 12. Where the code lives (as-built, Phases 0–6)

| File | Phase | Role |
| --- | --- | --- |
| `code-core/DataStorageCodec.h` / `.cpp` | 0 | Shared `VishwakarmaStorageCodec::EncodeObjectPayload` / `DecodeObjectPayload` across all 15 3D, 3 Logical, and 9 2D types, plus `EncodeAsset2DInsert` / `DecodeAsset2DInsert` and `ClampedPolygonLineSegmentCount`. |
| `code-core/DataStorage.cpp` | 0, 1, 4 | Calls `DataStorageCodec.h` (~600 lines & 26 `.pb.h` includes removed); calls `ClearTransactionLog` on `.yyy` load; skips `isDeleted && persistedId == 0` rows (`shouldSkipUnsavedDeleted`) in `BuildRowsFromTab`. |
| `code-core/TransactionLog.h` / `.cpp` | 1 | Option M2 `OBJECT_CHANGE_RECORD` (64 B = 1 cache line, `static_assert`ed), `TRANSACTION_RECORD` (`changes[]` + `beforeSlab[]` + `afterSlab[]`), `TransactionLogState` (dynamically growable RAM-governed ring + `outboxQueue = nullptr`), chokepoint API, atomic `ExecuteUndo` / `ExecuteRedo` with `guardVersion` check & re-stamp, RAM-budget eviction & redo-branch discard. |
| `code-core/ConstantsApplication.h` | 1 | `MV_UNDO_INITIAL_RING_CAPACITY = 64`, `MV_UNDO_RAM_BUDGET_MIN_BYTES = 256 MB`, `MV_UNDO_RAM_BUDGET_MAX_BYTES = 2 GB`, `MV_UNDO_RAM_BUDGET_PERCENT = 10`. |
| `code-core/विश्वकर्मा.h` | 1 | `DATASETTAB` embeds `TransactionLogState undoLog` + `canUndo` / `canRedo` / `sessionEditable` atomics. |
| `code-core/डेटा.h` | — | **No change.** `META_DATA::dataVersion`, `isDeleted`, `memoryIDContainer`, `memoryIDGenerator` already exist and are inherited by all 3D, 2D, and Logical types. |
| `code-core/RenderScene3D-DirectX12.cpp` | — | **No change.** The existing `REMOVE` handler is fence-safe and reused as-is. |
| `code-core/RenderPage2D-DirectX12.h` / `.cpp` | — | **No change.** Existing `HideObject`, `Upsert*`, and `RebuildContainerText` handle delete, restore, and update on the 2D GPU path. |
| `code-core/विश्वकर्मा.cpp` | 1,2,4,5,6 | `InitTransactionLogForTab` / `ClearTransactionLog` on engineering-thread start/teardown; wired `ModifyObjectProperty`, `TranslateSelectedSceneObjects`, `CreatePrimitiveGeometryElement` / `RegisterGeneratedGeometryElement`, user `CREATE_LOGICAL_OBJECT`, `DeleteSelected3DObjects` / `DeleteSelectedObjects`, `ImportSYNCFileIntoTab`, `ImportDxfFileIntoTab`; Ctrl+Z / Ctrl+Y / Delete in `KEYDOWN`; modal-tool cancel-first dispatch in `todoCPUQueue`; `isDeleted` filters in Zoom-to-Extents, Hide/Show, Translate, and ModifyProperty. |
| `code-core/RenderPage2D.h` / `.cpp` | 1,3,4,5,6 | Exposed `Cad2DBuildGpuCommandForObject` & `Cad2DDeleteSelectedObjects`; wired `ApplyTransform2DToSelection` (Move/Rotate updates + Copy/Offset/Mirror inserts), 2D delete with Asset2D insert+members cascade (restored objects remain unselected), 2D shape creates (incl. Option A deferred 1-tx commit via `CommitPendingPolylineDraft` / `CommitPendingTextDraft`), `Cad2DCreateAssetFromSelection`, `Cad2DInstantiateAsset` & `Cad2DCreateAssetDefinitionFromImported` (standalone or joining open DXF import tx). |
| `code-core/UserInputProcessing.h` | 2,4 | `ACTION_TYPE::UNDO = 30039`, `REDO = 30040`, `DELETE_SELECTED = 30041` (alongside `SYNC_MODIFIERS = 9` for focus-safe Ctrl tracking). |
| `code-core/ListOfCommands.h` | 2,4 | `Commands::EDIT_UNDO = 1842915037`, `EDIT_REDO = 2719384605`, `EDIT_DELETE = 3648192053`. |
| `code-core/UserInterface.h` | 2,4 | `AllUIControls[]` 3-slot column for Undo, Redo, Delete in the **1st tab group** (`Common → Organize`). |
| `code-core/UserInterface.cpp` | 2,4 | `ControlRuntimeEnabled` alongside `SnapControlLatched` honouring `canUndo`/`canRedo`/`sessionEditable` (and disabling on Application Tab); `isDeleted` filters in Data Tree builder and 3D Properties Pane. |
| `code-miscellaneous/UserInterfaceTranslation.csv` + `code-core/UserInterfaceTranslationCompiled.h/.cpp` | 2,4 | Added Undo, Redo, and Delete `UITextID` rows and regenerated compiled translations (373 strings across 46 languages). |
| `code-core/SVGIconManifest.h` + `website/static/SVGIcons/icon_{1842915037_edit_undo,2719384605_edit_redo,3648192053_edit_delete}.svg` | 2,4 | Minimalist Undo, Redo, and Delete SVG icons registered in sorted order (234 total embedded icons). |
| `code-core/Main.cpp` | 2,4 | `ProcessPendingUIActions` dispatch for `EDIT_UNDO`, `EDIT_REDO`, `EDIT_DELETE`. |
| `code-core/Vishwakarma.vcxproj` / `.filters` | 0,1 | Registered `DataStorageCodec.h/.cpp` and `TransactionLog.h/.cpp`. |

## 13. OPEN — undo of a foreign reference, and proxy orphans

**OPEN. Not settled, and an implementer must not assume either answer.** Added 2026-08-27, from the
reference design in `id.md` §5.

A **ForeignReference proxy** is how one object refers to an object in another file: the referring
field holds a plain id, and for a foreign target that id names a small proxy object carrying the
target's file alias and id (`id.md` §5.1, §5.3). Two properties make it an undo question rather
than an `id.md` question:

1. **A proxy is an ordinary `META_DATA` object**, in the tab's `storageLogicalData` directory
   (`id.md` §3.5, §5.3). So creating one is an ordinary **insert** and falls under §2.1's chokepoint
   rule like any other.
2. **Proxies are shared by fan-in.** One proxy serves every referrer that names the same foreign
   target — ten members made from one catalogue profile share one proxy (`id.md` §5.2).

The unresolved question is what an undo does with the shared object:

> Authoring a foreign reference may create a proxy, or may attach to one that already exists.
> Undoing that gesture must remove the proxy **only if no other referrer still names it** —
> otherwise undoing one member's profile assignment silently breaks the other nine.

Three candidate answers, none chosen:

- **Never remove.** Undo reverts the referring field only; the proxy is left behind. Always
  correct, never breaks a sibling, and leaks one small object per abandoned target. Consistent with
  §6.4's already-accepted position that soft-deleted objects accumulate.
- **Refcount at the proxy.** Exact, and it makes undo of a create symmetric with every other
  insert. But it adds a mutable count to a shared object, which the transaction log then has to
  capture and restore like any other field — and a refcount that drifts is a use-after-free class
  of bug in a system that has none today.
- **Scan referrers on undo.** No stored state; the undo path asks whether any live object still
  names the proxy. Correct and cheap at the scale where it matters (one directory scan, and
  `id.md` §3.6 already accepts linear referrer scans), but it puts an O(n) step inside an undo.

**What is already settled and constrains the answer:** a repair proxy (`fileAlias == 0`) is
RAM-only and never persisted (`id.md` §5.3), so it is never part of a transaction at all — this
question concerns **authored** proxies only. And `id.md` §8 defers proxy orphan collection
generally; undo simply reaches the problem before delete does, which is why it is recorded here
rather than there.

Not blocking: nothing in Phases 0–6 creates a foreign reference, because no reference field exists
in the object model yet (`id.md` §3.1). This becomes live the first time one does.
