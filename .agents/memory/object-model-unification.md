---
name: object-model-unification
description: "2D/3D object-model unification: id.md & 2Drendering.md are the specs; Steps 0, 1, 2, 3A (META_DATA) and 3B (World2D/DynamicBlob arena residency + mutex-free decoupled GPU pipeline) are ALL shipped"
metadata: 
  node_type: memory
  type: project
  originSessionId: f24e80ae-570b-4a96-900b-0d01c14f4018
  modified: 2026-11-28T09:30:00.000Z
---

**The specs are `website/content/software/id.md` and `website/content/software/2Drendering.md`. Read them before touching the object model.** Do not
re-derive their content into memory — this file holds only what the repo does not.

## Status, 2026-11-28 (ALL STEPS 0, 1, 2, 3A, 3B SHIPPED)

- **Step 3(A) Identity — DONE.** All nine `Cad2D*RecordCPU` types derive `META_DATA`, `Cad2DKindOf` retired in favour of `dataType`.
- **Step 3(B) Residency & Decoupling — DONE.** All nine 2D types allocate directly in the CPU RAM arena (`new (tabNo, ArenaPageType::World2D)` with `PrecommitPages` for bulk operations — NO template `ArenaBlockPool<T>` and NO per-`ObjectType` pages).
  - 2nd-level `ArenaPageType` (`General`, `Logical`, `World3D`, `World2D`, `DynamicBlob`, `IdList`) sits in `CHUNK_METADATA` orthogonal to `memoryGroupNo == tabNo`, so `Optional64::MemoryGroupOf(this)` and `notifyTabClosed(tabNo)` still work unchanged.
  - `Cad2DPolylineRecordCPU::points` (`ArenaPoint2DArray`), `Cad2DTextRecordCPU::text` (`ArenaUtf8Text`), and `Optional64` all allocate via `AllocateDynamicBlob` into `ArenaPageType::DynamicBlob` with a 16-byte self-describing `DynamicBlobHeader { ownerMemoryID, slotKind, slotSubIndex, allocatedSize }` (Option A). All nine 2D structs are `static_assert(std::is_trivially_destructible_v<...>)`.
  - `DATASETTAB::storageObjects2D` (sorted by `memoryID`, guarded under `_DEBUG`, searched in `O(log N)` by `FindGeometryObject2D` & `ResolveObject`) replaced all 9 vectors and `recordIndex`.
  - `RenderPage2D-DirectX12` is fully decoupled from `डेटा-सामान्य-2D.h` with **zero mutexes** in the 2D copy/render pipelines; live tool preview publishes via lock-free RCU (`activePreview` retired behind `gSafeRetireFence`).
  - Application Tab **Stats** view reports live per-`ArenaPageType` 4 MB chunk counts (verified returning to 0 on tab close).
  - **One small deferred item:** `LoadYyyIntoTab` into an already-populated live tab clears `storageObjects*` and GPU pages (`EnqueueCad2DClearTab`) but leaves old arena chunks committed until tab close (cannot safely call `notifyTabClosed` while the tab's engineering thread is live without a quiesce barrier).

## The migration technique that worked — reusable

1. **Build the oracle first** ([[yyy-roundtrip-harness]]), before touching anything.
2. **Pilot ONE type end to end**, then do the rest. The pilot is what reveals the shape.
3. **A phased migration needs an accessor bridge.** Generic code (lambdas taking `auto&`) can name
   neither spelling while types are half-migrated. Getters/setters overloaded on `const META_DATA&`
   versus each unmigrated type phase themselves: migrating a type = change the struct, delete its
   overloads. Delete the bridge when the last type lands.
4. **Let MSVC locate the concrete renames**, then apply them at the exact (line, column) it reports,
   right-to-left per line so earlier edits do not shift later columns. **Fix the GENERIC sites by
   hand FIRST** or the renamer rewrites them and silently breaks the unmigrated types — this bit
   twice during the pilot.
5. **The END of a phased migration is easier than the middle**: once all types want the same rename,
   over-renaming generic code stops being a hazard. Pilot = 56 renames needing constant nursing;
   the other eight = 234 renames, 2 rounds, unattended.
6. **Watch for semantics no compiler checks.** "0 means unassigned" stopped being expressible once
   META_DATA's constructor issued ids: every `== 0` sentinel went unreachable, and three lambdas
   that set the id to 0 for later assignment had to take one eagerly instead.

## Decisions Ram settled in conversation — closed, not up for re-litigation

- One object model, **no META_DATA2D**. References store `memoryID`, never a raw pointer.
  Directories per tab, tab 0 as the shared catalog. Reverse lookup out of scope.
- **KEEP the `RenderPage2D.*` file names.** Ram proposed renaming back to `MemoryManagerGPU2D.*`
  "for consistency with 3D" and withdrew it on the evidence: `MemoryManagerGPU*` is the shared GPU
  foundation, `RenderScene3D*` is the 3D renderer, `RenderPage2D*` is its 2D peer — the current
  names already ARE the consistent pair. He renamed away from MemoryManagerGPU2D himself in 22883d6.
- **PART 2 of `डेटा-सामान्य-2D.h` stays** (the dead 18-type schema): it carries layers, line types,
  indexed colour and draw order that the shipped records lack. Merging is per-field, with step 3.
- The 2D debug/stress keys are now `#ifdef _DEBUG` as a whole block; the `c` camera reset stays out.

## Still true and worth not re-discovering

- **No working memoryID→object index exists anywhere** — resolution is a linear scan, and only 2 of
  the "12 linear scan sites" are actual id lookups; the other ten are legitimate full traversals.
  `राम::id2MemoryMap`, `MemoryIDMap` and `ReferenceID` are three dead mechanisms for that same job.
  This is exactly what the next session builds.
- **`storageObjects3D` is sorted by memoryId** (append-only + monotonic ids), guarded by a `_DEBUG`
  `[3d][warn]` at the append sites. The `.yyy`-load site has still never executed.
- **A third append site exists**, `FlushGeneratedGeometryBatch`, with no sortedness check.
- **2D's render layer structurally depends on the 2D object model** because CommandToCopyThread2D
  carries records and the copy thread generates geometry; 3D's carries pre-baked vertices. That
  command is now **912 bytes** (was 736 before the records gained META_DATA).

## Driving the app by script — traps that all fail silently

- `ShowWindow(SW_MAXIMIZE)` does NOT maximise this window (Chrome-style frameless, handles its own
  sizing). `MoveWindow(h, 0, 0, 1920, 1040, TRUE)` works. `SW_RESTORE` actively un-maximises.
- `SetForegroundWindow` alone silently fails and the click lands in whatever app is foreground. Use
  the AttachThreadInput sandwich, re-assert before EVERY click, abort if the check fails.
- The console holds ~25 lines and heartbeats push diagnostics off within a minute — capture in the
  SAME PowerShell call as the action. Never `GetPixel` over a full screen; use LockBits.
- **The app hangs during GPU/UI init when only ONE monitor is present** (never reaches "Hello....").
  Cost a whole debugging session. See [[dev-machine-monitors]].

Related: [[yyy-roundtrip-harness]], [[properties-pane-plan]], [[undo-redo-design]],
[[snapping-ambient-grid]], [[yyy-file-inspection]], [[commandline-build]], [[user-working-style]].
