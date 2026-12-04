---
name: properties-pane-plan
description: "Properties pane (implemented 2026-07-05) — the design rules new object types must follow, plus two include-order traps"
metadata:
  node_type: memory
  type: project
  originSessionId: 06246d65-142e-4980-b3a6-9fd8e0da449e
  modified: 2026-08-02T00:16:39.797Z
---

Right-side properties pane, designed and implemented 2026-07-05. Architecture doc:
`website/content/software/propertiesPane.md`. Code: `code-core/PropertyPane.{h,cpp}`.

**Rules to follow when adding an object type's fields:**
- Compile-time descriptor table per ObjectType using typed **get/set accessor function pointers**,
  not `offsetof` — the shapes are not standard-layout (META_DATA + derived both declare members).
  No virtuals; META_DATA layout is frozen.
- Show raw stored struct fields, not derived values (no computed orientation/length) — **amended
  2026-08-02**: POINT fields are now composed to world space, because objects gained a placement and
  the stored coordinates became authored space. Scalars (radius, diameter, parameters) are still raw;
  a rigid placement never touches them. Do not "simplify" this back to raw display — a moved object
  would then report where it was drawn. Read via `ReadPropertyValuesForDisplay`, write via
  `ApplyPropertyValueFromDisplay`; which field triples are points is declared per TYPE
  (`pointGroupFirstField[]`), and an edit to one world component rewrites all three authored ones.
  See [[hot-drag-placement-design]]. If the parked local-space refactor lands, this layer should be
  DELETED rather than maintained.
- Authoritative validation runs on the engineering thread (`isfinite`, inclusive `[minValue, maxValue]`,
  enum/integer/string rules, and per-type cross-field validator). The UI thread performs syntax-only
  parsing and displays the engineering thread's lock-free `draftVerdictPacked` (Normal / Yellow
  `PartialValid` / Red `AllInvalid` or syntax error).
- float↔text is a **single** round-trip format — fast_float for parsing, `std::to_chars` shortest for
  formatting (`Float` kind formats `static_cast<float>(v)` to avoid double noise digits).
- Text-edit state is owned by the UI/render thread; drafts and commits flow to the engineering thread
  through `DATASETTAB::propertyPane->commandQueue` (`PropertyEditCommand`), and snapshots flow back
  via `PropertyPaneSnapshotChannel` (Option T2 — render thread never acquires `storageObjectsMutex`).
- `storageObjectsMutex` and `toCopyThreadMutex` are never nested (matches AppendObjectToTab).
- Object IDs display as 13-char Crockford Base32 via `code-core/CrockfordBase32.h` (Ram's header-only
  lib; decode tolerates i/l/o).
- Input swallowing happens both WndProc-side (`IsClientPointOverRightOverlay`) and engineering-side
  as backup; mouse wheel over the right overlay now scrolls the pane instead of zooming the scene.
- Commit path dispatches batched 3D `CommandToCopyThreadType::MODIFY`, 2D `EnqueueCad2DGpuCommandBatch`
  / `Cad2DRebuildContainerTextForGpu`, and logical sub-tab title sync inside one Undo transaction.

**Two traps that cost real time:**
- `GeometryForObject` lives in DataStorage.cpp's **anonymous namespace**. It was lifted to external
  linkage (close/reopen the anon namespace around just it) and declared in डेटा-सामान्य-3D.h.
  AppendObjectToTab stayed internal — don't duplicate either. Same trap bit again in 2026-08:
  `DefaultSchemaVersionForObjectType` was file-local there, so object creation could not reach it and
  hardcoded its own version, mislabelling LINE_MEMBER. Fixed by moving it to CommonNamedNumbers.h as
  `constexpr` (it is pure). **Before duplicating a helper out of that anon namespace, check whether
  it belongs in a header instead.**
- **M_PI include-order trap**: डेटा-सामान्य-3D.h does `#define _USE_MATH_DEFINES` / `#include <cmath>`
  then `constexpr float M_PI=...`. This only compiles if `<math.h>` was already pulled in (via
  DirectXMath in डेटा.h) *before* that define. A new TU must `#include "डेटा.h"` first — a bare
  `#include <cmath>` does NOT fix it on MSVC.

**`void*` RETIRED (2026-12-04):** Accessors now take `const META_DATA*` / `META_DATA*` across both
3D and 2D (all nine `Cad2D*RecordCPU` types derive `META_DATA`). They still traffic in `double`
because Page2D ComputerUnits are millimetres (0.005 mm grid precision requires double).

**v2 Architecture SHIPPED (Steps 0–5, 2026-12-05, see `website/content/software/propertiesPane.md`):**
- **P2 Global Semantic `PropertyID` (`uint32_t`, `code-core/PropertyID.h`)**: zero per-instance RAM
  cost (lives in static descriptor tables only); RAM-only/derived = `0`; P1 & P3 rejected.
- **U2 Multi-Selection**: Common section on top (exact `PropertyID` intersection) + collapsible
  Per-Type sections below (auto-collapsed when > 3 types); `<varies>` short-circuited on first
  mismatch; partial-apply on batch edits (valid applied in one Undo txn, invalid skipped;
  Yellow = `PartialValid`, Red = `AllInvalid`/syntax error via lock-free `draftVerdictPacked`).
- **D1 Compile-Time Tables + Placement C**: plain structs + function pointers (no templates);
  22 registered tables across `डेटा-सामान्य-3D.cpp` (8), `डेटा-पाइप.cpp` (3: Elbow/Tee/Flange),
  `डेटा-संरचना.cpp` (1: LineMember), `डेटा-सामान्य-2D.cpp` (7: Line/Polyline/Polygon/Circle/
  Ellipse/Arc/Text — ALL editable + Undo/Redo wired!), and `PropertyPane.cpp` (3 logical: Folder,
  Page2D, Scene3D). O(1) lookup in `FindPropertyTable`. `Optional64` `isSet`/`unset` hooks wired.
- **T2 Snapshot Publishing + Offline Validation**: engineering thread builds & publishes
  `PropertyPaneSnapshot` via `DATASETTAB::propertyPane` (`PropertyPaneSnapshotChannel`); render
  thread reads lock-free in steady state and never takes `storageObjectsMutex` (`Cad2DReadPaneSelection`,
  `kPropertyCommitUIAction`, and `MODIFY_OBJECT_PROPERTY` retired). Vertical mouse-wheel scrolling +
  scrollbar thumb shipped.

Ids/assets: `Commands::PROPERTIES_PANE = 3150246791`; UITextID labels 1400–1484 in
`code-miscellaneous/UserInterfaceTranslation.csv` (regenerate with `UserInterfaceTranslationCompiler.py`
and normalize CRLF -> LF). fast_float include is `fast_float/fast_float.h`.
Related: [[ribbon-command-recipe]], [[line-member-object]], [[commandline-build]].
