---
title: "Right Side Properties Pane"
weight: 100109
---
This page is the Design Document for the right-side icon bar, the object properties pane, and the
first editable text-field UI element. To be referred by AI for coding as well as humans.

> **Status (2026-12-05 — v2 SHIPPED):** The original MVP sections below are preserved as historical
> record. The **v2 architecture** at the bottom of this page (*Global `PropertyID`, Multi-Selection,
> and Streaming Snapshots*, Steps 0–5) is **implemented and active**, superseding the MVP's `void*`
> accessors, `fieldIndex`, `Cad2DReadPaneSelection`, `kPropertyCommitUIAction` /
> `MODIFY_OBJECT_PROPERTY`, read-only Page2D tables, and single-selection-only limits.

The feature: a vertical icon bar occupies the right **8mm** of the screen (below the top ribbon).
It initially holds a single icon-only "Properties" button. Clicking it opens a **64mm** wide
properties pane immediately to the left of the icon bar. When an object is selected in the 3D
scene, the pane shows Object Type, Object ID (64-bit, shown as 13-character Crockford Base32),
and the object's stored geometric fields, each in an editable text field. Typing a new numeric value and pressing Enter
routes the change through the engineering thread, which updates the field and issues a geometry
MODIFY command to the GPU copy thread.

## Locked design decisions

1. **Raw stored fields.** The pane shows exactly what the struct stores — Sphere: `Center X/Y/Z,
   Radius`; Cylinder: `P1 X/Y/Z, P2 X/Y/Z, Radius`; etc. Edits map 1:1 to memory, no
   derived-field inverse mapping. Derived rows (center + orientation vector + length) are a
   documented future extension; the descriptor format reserves room for them.

   ***Amended August 2026 — point fields are no longer raw.*** Objects gained a rigid **placement**
   (origin + quaternion) so that moving one costs no geometry regeneration; see the *Object
   placement* section of `graphics.md`. The consequence for this pane is that a struct's
   stored coordinates became **authored** space — where the object was drawn — while the user cares
   about where it *is*. Showing them raw would make a moved sphere report its original position.

   So the rule now splits:

   - **Point components** (`Center X/Y/Z`, `P1`/`P2`, `Apex`, `Bottom/Top Center`, …) are composed
     to world space on read and solved back to authored space on write. This *is* the
     derived-field inverse mapping the original decision ruled out — it was unavoidable once
     position stopped being stored directly, and it is deliberately confined to points.
   - **Scalars** (`Radius`, diameters, section parameters) remain exactly raw. A rigid placement
     cannot change a length, so there is nothing to convert.

   Two properties of the write path are load-bearing. An edit to **one** world component rewrites
   **all three** authored components, because under a rotation each authored component depends on
   all three world ones — writing only the edited axis would silently skew the object. And which
   field triples are points is declared **per type** (`pointGroupFirstField[]` on
   `PropertyTypeDescriptor`), not inferred from "the first three fields are a point" — true of
   every table today, and exactly the assumption that breaks silently on the first table that puts
   a scalar first.

   Cross-field validators are unaffected: they only ask whether two points coincide (which a rigid
   transform preserves) and compare scalars, so they return the same verdict in either space.

   **This layer is expected to be deleted, not extended.** If the generators later move to a
   canonical local frame — shape around the origin, position entirely in the placement, endpoints
   kept as the stored truth for axis-defined types — then every type's stored fields become its
   world truth again and the conversion disappears. Treat its removal as the acceptance test for
   that refactor.
2. **Overlay, not viewport shrink.** The icon bar and pane draw on top of the 3D scene like the
   rest of the UI overlay. Scene rendering, GPU picking and placement math stay untouched; input
   over the bar/pane is swallowed before it reaches the engineering thread's scene handling.
   Migrating to a shrunk viewport is a follow-up phase (touches
   `GetVisibleSceneViewportForTab`, scene viewport/scissor, pick targets, 2D page rendering).
3. **Compile-time descriptor tables** describe which fields each object type exposes — the same
   philosophy as the `AllUIControls[]` giant array in `UserInterface.h`. One generic pane
   renderer + one generic apply function; supporting a new type = adding one table. Fields are
   addressed through **typed get/set accessor function pointers, not `offsetof`** — the shape
   structs are not standard-layout (both `META_DATA` and the derived shapes declare data
   members), so `offsetof` on them is only conditionally supported by compilers. No virtual
   functions on the data structs — not because a vtable pointer would corrupt anything (it
   would not; see the note below), but because it costs 8 bytes on every object in a model that
   may hold millions of them, and buys nothing a per-type function-pointer table does not.
4. **UI/render thread owns text-edit state** (focus, buffer, caret). Keystrokes never mutate
   engineering data. The engineering thread receives the committed value on Enter. The protocol
   additionally reserves a *draft-value* message so that future engineering-side validation
   (e.g. "length may not exceed 50m") can run while the user types — see
   [Draft validation (future)](#draft-validation-future). A minimal geometric validator ships
   with the MVP, not only in the future — see [MVP validation](#mvp-validation-commit-time-not-future-only).
5. **Number/text conversion (single format):** text→float parsing uses **fast_float**
   (`code-external/fast_float` git submodule, header-only); float→text uses `std::to_chars`
   shortest round-trip form. One format for both display and edit — the seeded string parses
   back to the identical bits, so clicking a field and pressing Enter without typing is a
   value-level no-op. No separate display vs edit formatting layer.
6. **Object ID display:** the 64-bit `memoryID` renders as its fixed 13-character Crockford
   Base32 form via `vishwakarma::crockford_base32::EncodeUInt64` (`CrockfordBase32.h`,
   header-only). `TryDecodeUInt64` already tolerates i/l/o typos, ready for future ID
   search/entry fields.

## UI geometry (all sizes in mm, converted per-monitor DPI like the top ribbon)

```text
              |<--- 64mm --->|<-8mm->|
  ------------+--------------+-------+
              | PROPERTIES   | I     |   <- both start below topUITotalHeightPx
   3D         | PANE         | C     |
   VIEWPORT   | (open/close) | O     |
              |              | N     |
              |              | S     |
  ------------+--------------+-------+
```

- New constants in `UserInterface.h`: `UI_RIGHT_ICONBAR_WIDTH_MM = 8.0f`,
  `UI_RIGHT_PANE_WIDTH_MM = 64.0f`. Vertical extent: from `topRibbonLayout.topUITotalHeightPx`
  to window bottom.
- Icon bar buttons are square, `UI_ICON_SIZE_MM` icons centered in the 8mm column, stacked from
  the top. Only one button for now: **Properties**.
- Pane rows use the standard 2.5mm text (`UI_TEXT_HEIGHT_MM`), `UI_BUTTON_HEIGHT_MM`-tall rows:
  label on the left ~24mm, value field on the right ~36mm, 2mm padding.
- Colors reuse `UIColors` (pane background = `actionGroupBackground`, field background =
  distinct light rectangle, focused field border = `0xFF3399FF` accent already used by the data
  tree).

## Components and ownership

### 1. Properties icon + pane visibility (render thread, per window)

- `SingleUIWindow` gains `bool rightPaneOpen = false;` (same class of UI-only state as
  `activeDropdownAction`). Toggled directly in the immediate-mode hit test — no engineering
  round-trip, because it changes nothing but UI.
- Properties icon: add `Commands::PROPERTIES_PANE = <random 10-digit id>` to `ListOfCommands.h`,
  a `UITextID` entry ("Properties" — not "Settings", which would imply app preferences), and an
  `icon_<id>_properties_pane.svg` in `website/static/SVGIcons` + one line in
  `SVGIconManifest.h` (sliders/list glyph rather than a gear). The icon renders via the existing
  `PushIcon`/`iconGlyphLookup` path — no new atlas work.
- The click is *not* pushed to `g_actionQueue`; it only flips `rightPaneOpen`. (We still record
  usage statistics via `ImprovementData::RecordRibbonAction` for parity with ribbon buttons.)

### 2. Property descriptor tables (compile time, shared)

New header `PropertyPane.h` (API-agnostic, like `DataTreeView.h`):

```cpp
enum class PropertyFieldKind : uint8_t { Real /*, Int, Text, Derived... future*/ };

struct PropertyFieldDescriptor {
    UITextID  labelStringID;         // e.g. UITextID::Radius, UITextID::CenterX
    double (*get)(const void*);      // typed accessors — see the layout note below
    void   (*set)(void*, double);    // engineering thread only. nullptr = READ-ONLY field.
    PropertyFieldKind kind;          // MVP: Real only
    uint8_t   fieldIndex;            // Stable per-type index, used in the edit protocol.
    bool      mustBePositive;        // MVP validation hint (radii, diameters).
};

struct PropertyTypeDescriptor {
    VishwakarmaStorage::ObjectType objectType;
    const PropertyFieldDescriptor* fields;
    uint8_t fieldCount;
    // Optional cross-field rule (nullptr if none), e.g. PIPE inside < outside diameter,
    // CYLINDER p1 != p2. The same function serves commits now and drafts later.
    bool (*validate)(const META_DATA* object, uint8_t fieldIndex, float newValue);
};

extern const PropertyTypeDescriptor kPropertyTables[]; // Sphere, Cylinder, Cone, Torus,
                                                       // Ellipsoid, Pipe, FrustumOfCone ...
```

- **Why accessors, not `offsetof`:** the shape structs are *not* standard-layout — both the
  base `META_DATA` and the derived shapes declare data members, and C++ only guarantees
  `offsetof` for standard-layout types (on others it is "conditionally supported", i.e. a
  compiler-layout coupling rather than a language guarantee — a real concern with GCC/Clang
  ports planned). Each accessor is a tiny stateless lambda that decays to a function pointer:
  `[](const META_DATA* o){ return static_cast<const SPHERE*>(o)->radius; }` — fully portable,
  no casts at the call site, and type-checked at compile time.
- **Why not virtual `GetProperties()`:** an earlier revision of this document claimed a vtable
  pointer "would break" `META_DATA`'s layout. That was overstated and is corrected here.
  Nothing memcpys or reinterprets these objects, `static_cast<SPHERE*>(metaData)` works
  unchanged with virtuals present, and the custom `operator new(size, memoryGroupNo)` is
  unaffected. Standard-layout is lost either way, because both the base and the derived shape
  declare data members — that is the rule that bites, and no member removal restores it. The
  real objections to virtuals are (a) 8 bytes of vptr on every object across millions of instances,
  and (b) reach: `decode` is a *factory* (the object does not exist yet when you need to dispatch),
  so the type switch survives regardless. A per-type descriptor table avoids per-instance vptr
  overhead cleanly.
- Types whose geometry is a vertex list (`PYRAMID`, `PARALLELEPIPED`, `FRUSTUM_OF_PYRAMID`) get an
  **empty field table** in the MVP — the pane shows Type + ID only. Editing individual vertices is
  a future extension (repeating row groups).
- Reading a field for display: `fields[i].get(object)`. Writing (engineering thread only):
  `fields[i].set(object, value)`.

**Amendment (2026-08-22) — the pane now serves Page2D too (and 2026-12-04: `void*` retired).**
When Page2D support first landed, `Cad2D*RecordCPU` types did not yet derive from `META_DATA`, so
accessors were temporarily widened to `void*`. Once 2D object-model unification landed (all nine
`Cad2D*RecordCPU` types now derive `META_DATA`), the `void*` escape hatch was retired and accessors
narrowed back to `const META_DATA*` / `META_DATA*` — one type-safe interface across 3D, 2D, and
Logical objects. Two Page2D notes remain:

- **Accessors traffic in `double`, not `float`.** Page2D ComputerUnits are millimetres, so a drawing
  1.2 km across is 1.2e6 mm where float32 spacing is 0.125 mm. Measured in the running app at a
  0.005 mm ambient grid step, the pane reads `-5075.295` where a float32 would have shown
  `-5075.294921875` — and an edit would have committed that perturbation back into the record.
  The 3D setters narrow to `float` on store, which is honest: that IS the stored width there.
  The commit transport was always a `double` (`p3 = double value bits`), so only the descriptor
  and display layers changed.
- **Page2D tables are read-only in the MVP**: every `set` is `nullptr`,
  `ApplyPropertyValueFromDisplay` refuses a write, and the pane renders those rows as static
  label/value pairs rather than text fields. Wiring 2D writes is Phase 2 of the v2 architecture
  below.

Covered types are `LINE2D`, `CIRCLE2D`, `ELLIPSE2D` and `ARC2D`. `POLYLINE2D`, `POLYGON2D` and
`TEXT2D` fall through to Type + ID for the same reason as the vertex-list solids: a variable-length
point list (or a string) does not fit a fixed field table. 2D tables declare **no point groups** —
a 2D record has no placement to undo, because a hit on an asset member selects the whole instance,
so the single-object path only ever sees a plain page object already in page coordinates.

### 3. Rendering the pane (render thread, in `RenderUIOverlay`)

Order of work inside the existing function, after the data-tree block:

1. Draw the 8mm icon bar background + Settings button (hover/pressed tints like
   `PushInteractiveRect`).
2. If `window.rightPaneOpen`, draw the 64mm pane background.
3. Snapshot the selection **of whichever world the view is showing**. The two keep entirely
   separate sets and nothing joins them: 3D in `tab.selection.selectedObjectIds` under
   `selectedMutex`, Page2D in `tab.cad2d->selectedObjectIds` under `selection2DMutex`. Reading the
   3D set while a Page2D view was active is what made a selected 2D line report
   "0 objects selected" (fixed 2026-08-22). `Cad2DReadPaneSelection` does the 2D half and returns
   false when the view is not a Page2D at all, which is the signal to fall back to the 3D path;
   it returns true with `count == 0` for a genuinely empty 2D selection, which is a different
   thing and must not silently fall through.
4. If exactly one object is selected, find its `StoredGeometryObject3D` in
   `tab.storageObjects3D` under `*tab.storageObjectsMutex` and, still under that lock, copy out:
   `objectType`, `memoryID`, and the ≤ N floats named by the type's descriptor table into a
   small stack array. Lock is held for microseconds; this is the same lock/copy discipline the
   data tree uses each frame.
   - *Torn-read note:* the engineering thread mutates fields without this mutex today. A torn
     float read would only mis-display for one frame, but for correctness the plan makes the
     engineering thread take `storageObjectsMutex` for the few stores of a property apply
     (see §5) — cheap and removes the race entirely.
5. Render rows: `Object Type` (via `VishwakarmaStorage::ObjectTypeDisplayName`), `Object ID`
   as its 13-character Crockford Base32 form (`vishwakarma::crockford_base32::EncodeUInt64`
   from `CrockfordBase32.h` — fixed width, no ambiguous I/L/O characters), then one label +
   text field per descriptor.
   Multi-selection or empty selection shows a static "0 / N objects selected" line (field
   editing for multi-select is out of scope).
6. Selection change (different `memoryID` than last frame) cancels any in-progress edit.

### 4. The text field element (new reusable UI element)

State lives in a small per-window struct (`SingleUIWindow.textEditState`):

```cpp
struct UITextEditState {
    uint64_t focusedFieldKey = 0; // 0 = none. Key = hash(objectId, fieldIndex) — or the
                                  // control's stable id for future ribbon/search reuse.
    char32_t buffer[32] = {};     // Numeric entry never needs more.
    uint8_t  length = 0;
    uint8_t  caret = 0;
    uint64_t editingObjectId = 0; // Guard: commit only to the object the edit started on.
};
```

Behaviour (immediate mode, evaluated every frame in the pane renderer):

- **Click on a field** → focus it and seed the buffer from the currently displayed value
  (caret at end, full-text implicitly "selected" is a nicety we skip in MVP).
- **Number text conversion (single format):** the displayed/seeded string is produced by
  `std::to_chars` in its default shortest-round-trip form; parsing uses
  `fast_float::from_chars` (`code-external/fast_float` git submodule, header-only, faster and
  locale-independent vs `strtod`). Round-trip means the seeded string parses back to the
  identical float bits — an untouched Enter can never silently alter the stored value.
- **While focused**, the field renders the buffer instead of the live value, plus a blinking
  caret (`GetTickCount64()/500 % 2`, same idiom as the 2D text tool).
- **Character source:** `UIInput.textInputThisFrame[32]` already exists and is reset each
  frame by the render thread — but WndProc never fills it. Change in `Main.cpp WM_CHAR`:
  *in addition to* queueing to the tab, append the char into
  `currentWindow->uiInput.textInputThisFrame` (main thread and render thread already share
  `uiInput` under the existing snapshot-per-frame discipline). Accepted chars for numeric
  fields: `0-9 . - + e E`, Backspace (`\b`), Escape, Enter (`\r`).
- **Focus routing / suppression:** while `focusedFieldKey != 0`, the engineering thread must
  not interpret those keystrokes as shortcuts ('P' creates a pyramid today!). Add
  `std::atomic<uint64_t> uiKeyboardCaptureCount{0}` (or a bool) on `SingleUIWindow`; WndProc
  checks it and simply *does not queue* `WM_CHAR`/`WM_KEYDOWN` printable keys to the tab while
  a UI field has focus. Modifier tracking (`SyncModifiersForWindow`) continues unaffected.
- **Escape** → revert buffer, drop focus. **Click elsewhere** → drop focus without committing
  (MVP; commit-on-blur is a later UX decision).
- **Enter** → parse with `fast_float::from_chars`, then run the shared MVP validator (below)
  against the field snapshot. If parse or validation fails, flash the field red and keep
  focus. If it succeeds, push the commit action (below) and drop focus. The pane keeps
  rendering the *old* live value until the engineering thread's apply lands (1–2 frames) —
  acceptable and honest: the field shows engineering truth, not UI hope.

This element is deliberately generic (`UITextEditState` + accepted-charset parameter) so the
ribbon `SEARCH_BOX` (`ctrl.type == 3`, currently a dead rectangle) can adopt it later.

### 5. Edit protocol: UI → engineering → copy thread

A committed edit must carry: tab, 64-bit object id, field index, and a double value —
`UIActionEntry {uint32 id; uint64 p1; uint64 p2}` cannot hold all of that.
**Decision: extend `UIActionEntry` with one more `uint64_t p3`** rather than heap-allocating a
payload (the `IMPORT_STD_FILE` heap-pointer precedent works but is overkill for 3 words, and a
pointer would leak if a tab dies with queued actions). All existing `PushUIAction` call sites
keep working via the default argument.

```cpp
// UserInterface.h
constexpr uint32_t kPropertyCommitUIAction = 0xE0000020u; // UI action id namespace
// Encode (render thread):  p1 = (uint64_t(tabIndex) << 8) | fieldIndex
//                          p2 = objectMemoryId
//                          p3 = std::bit_cast<uint64_t>(double(value))
// Decode (main thread):    tabIndex   = uint32_t(p1 >> 8)  — REJECT if >= MV_MAX_TABS;
//                          fieldIndex = uint8_t(p1 & 0xFF) — forwarded as-is; the
//                          engineering thread bounds-checks it against the resolved type's
//                          fieldCount (the object type is unknown until resolution there).

// UserInputProcessing.h
MODIFY_OBJECT_PROPERTY = 30022, // ACTION_TYPE. objectId = memoryID, x = fieldIndex,
                                // auxValue = std::bit_cast<uint64_t>(double value).
```

`ACTION_DETAILS` transport: add one `uint64_t auxValue = 0;` field (the struct is an internal
queue element, not persisted; growing it is free — today it carries no value payload beyond
`objectId`). `PushSystemTodoToTab` keeps its current shape and gains the trailing default:
`PushSystemTodoToTab(DATASETTAB*, ACTION_TYPE, int x = 0, int y = 0, int delta = 0,
uint64_t objectId = 0, uint64_t auxValue = 0)` — all existing call sites compile unchanged.

Flow:

1. Render thread (Enter pressed):
   `PushUIAction(kPropertyCommitUIAction, p1, p2, p3)`.
2. Main thread `ProcessPendingUIActions()`: route to
   `PushSystemTodoToTab(&allTabs[tabIndex], ACTION_TYPE::MODIFY_OBJECT_PROPERTY, fieldIndex,
   0, 0, objectMemoryId, valueBits)`.
3. Engineering thread `todoCPUQueue` handler `ModifyObjectProperty(myTab, objectId,
   fieldIndex, value)`. **Lock discipline: the two mutexes are taken strictly one after the
   other, never nested** — matching `AppendObjectToTab` and `RegisterGeneratedGeometryElement`,
   which never hold `storageObjectsMutex` and `toCopyThreadMutex` simultaneously. Nesting them
   would create a deadlock ordering hazard, and holding `storageObjectsMutex` through geometry
   generation would stall the render thread, which takes it every frame:
   - find the `StoredGeometryObject3D` by `memoryId` (linear scan, same as elsewhere);
   - look up the type's `PropertyTypeDescriptor`; bounds-check `fieldIndex`;
   - re-run the MVP validator against live values (authoritative gate); on rejection, drop the
     commit — the UI thread pre-validated, so this only fires on races or bugs;
   - under `*myTab->storageObjectsMutex`: `fields[i].set(object, value)` and
     `object->dataVersion++` — nothing else; release the lock;
   - with **no lock held**, regenerate: `GeometryData geo; GeometryForObject(objectType,
     object, geo);` — this helper already exists in `DataStorage.cpp` doing exactly this
     switch over all 11 types; declare it in a header and reuse it, do not write a second copy;
   - push `{CommandToCopyThreadType::MODIFY, std::move(geo), object->memoryID, myTab->tabID,
     object->memoryIDContainer}` under `toCopyThreadMutex` alone, then
     `toCopyThreadCV.notify_one()`.
4. Copy thread: **already handles MODIFY** (in-place when it fits, grow/ADD path otherwise).
   Nothing to build here.
5. Next frame the pane re-reads the stored field and displays the applied value.

### MVP validation (commit-time, not future-only)

Raw-field editing can still poison `GetGeometry()` — a NaN center, a zero radius — so a
minimal geometric validator ships with Phase D. It is one pure function over the descriptor
tables, reused verbatim by the future draft channel:

- **All fields:** reject NaN and ±Inf (`std::isfinite`).
- **Fields flagged `mustBePositive`** (radii, diameters, torus radii): reject values `<= 0`.
- **Per-type cross-field rules** via `PropertyTypeDescriptor::validate`:
  `PIPE` inside diameter < outside diameter; `CYLINDER` / `PIPE` / `FRUSTUM_OF_CONE` axis end
  points must not coincide after the edit; `TORUS` minor radius < major radius.
- The **UI thread runs the same checks before pushing the commit** (it holds the field
  snapshot), so rejection feedback is immediate — red flash, keep focus. The **engineering
  thread re-runs them against live values** as the authoritative gate and silently drops
  failures. One function, two call sites, no divergence.

### 6. Input swallowing over the bar/pane (fixes click-through)

Today WndProc queues every mouse event to the tab, and the engineering thread issues a GPU pick
for any left-click not over the top UI. With an overlay pane, clicks on the pane would also
select/deselect objects underneath — the classic click-through bug. Guard on **both sides of
the queue**:

- `SingleUIWindow` gains `std::atomic<uint32_t> rightOverlayWidthPx{0}` — written once per
  frame by the render thread (8mm, or 72mm when open, DPI-scaled). Both guards below read it.
- **WndProc side (primary):** `Main.cpp` already suppresses tab-queueing for UI regions via
  `IsClientPointOverTopRibbon` and `IsClientPointOverDataTree`. Add the sibling
  `IsClientPointOverRightOverlay(window, pt)` — x within `rightOverlayWidthPx` of the client
  right edge, y below the ribbon — and skip queueing clicks and wheel events to the tab when
  it hits, exactly like the existing data-tree paths.
- **Engineering-thread side (backup):** in the `LBUTTONDOWN` / placement / 2D handlers, ignore
  scene interaction when `input.x >= viewportWidth - rightOverlayWidthPx` (helper
  `IsOverRightOverlay(tab, x)` that resolves the window the same way
  `GetVisibleSceneViewportForTab` does). This covers events already sitting in the queue when
  the pane opens, and any future non-WndProc input source. Mouse wheel over the pane likewise
  skips the camera-zoom path (the pane will want wheel-scrolling once content exceeds the
  window height — MVP just swallows it).

## Draft validation (future — designed for, not built now)

Per the locked decision, edit state stays on the UI thread, but drafts can flow to engineering:

- On each buffer change (or throttled to ~10 Hz), the render thread pushes
  `kPropertyDraftUIAction` with the same payload as a commit. The engineering thread runs the
  *validation* half of `ModifyObjectProperty` only (no store, no MODIFY command) and writes the
  verdict into a small per-tab `std::atomic<uint64_t> propertyDraftVerdict` (packed: field key +
  ok/fail + reason enum). The render thread reads it next frame and tints the field
  red/normal. Enter then sends the normal commit, which re-validates authoritatively.
- Because drafts and commits travel the same route and are validated by the same function,
  there is no divergence between "what looked valid while typing" and "what commit accepts".

## Phased build order

| Phase | Deliverable | Verify |
|---|---|---|
| A | Icon bar + Properties SVG + `rightPaneOpen` toggle, empty pane, both input guards of §6 | Bar renders at 8mm on 96/144 DPI; icon toggles pane; clicks/wheel over pane no longer pick/deselect/zoom the 3D scene |
| B | Descriptor tables (accessors) + read-only pane rows | Select sphere/cylinder in 3D → Type, Base32 ID and correct live values appear; values track `Randomize()`d objects; multi/empty selection shows count line |
| C | Text field element + WndProc `WM_CHAR` routing + keyboard capture flag | Click field → type → caret/backspace/escape behave; 'P' no longer spawns pyramids while typing; seeded string is `to_chars` round-trip form |
| D | Commit path (`p3`, `MODIFY_OBJECT_PROPERTY`, validator, `ModifyObjectProperty`, MODIFY push) | Edit sphere radius + Enter → geometry visibly changes; pane re-reads applied value; `NaN`, `-1` radius, `inf` rejected with red flash; untouched Enter is a value no-op; undo/redo explicitly out of scope |

## Explicit non-goals of this iteration

- Multi-select editing, vertex-list editing (CUBOID/PYRAMID families), derived fields
  (orientation vector / length), units display & conversion, pane scrolling, commit-on-blur,
  undo/redo integration, persistence of `rightPaneOpen`, localization of new labels beyond
  registering `UITextID`s, and the viewport-shrink layout. Each is listed so it is a conscious
  cut, not an oversight.

  *Of these, one arrived early and not by choice:* the world↔authored conversion for point fields
  (see the amendment to decision 1) is a derived-field inverse mapping, forced by object placement
  rather than adopted as a feature. Orientation-vector and length rows remain out of scope.

## Open questions (defaults chosen, change before implementation if desired)

1. **Where the Properties icon sits when more right-bar icons arrive:** stacked from top,
   Properties stays first.
2. **Pane state per window vs per tab:** per window (matches `activeDropdownAction`); switching
   tabs keeps the pane open and simply shows the new tab's selection.
3. **Friendlier display formatting** (fixed decimals per unit category) may come later — if it
   does, the *edit seed* must stay the `to_chars` round-trip string; only the at-rest display
   may be shortened.

---

## Next iteration (v2 architecture): Global `PropertyID`, Multi-Selection, and Streaming Snapshots

*Decided 2026-12-04. Supersedes the earlier unimplemented "proto-numbered property descriptors"
draft (now recorded below as rejected Option P1).*

RAM layout and storage layout remain strictly segregated (`storage.md` §1 & §12): runtime objects
are handwritten, arena-resident C++ structs inheriting `META_DATA` + `Optional64`, while `.proto`
messages exist strictly for SQLite persistence and Undo/Redo payload snapshots. The v2 Properties
Pane architecture introduces a **global semantic `PropertyID` (`uint32_t`)**, multi-type selection
editing, and a decoupled engineering-to-render snapshot pipeline.

### 1. Property Identity Scheme — Option P2 (LOCKED)

Every system-built persisted property is assigned a permanent global integer ID in
`enum class PropertyID : uint32_t`.

- **Zero per-instance RAM cost (critical invariant):** `PropertyID` is **never** stored inside
  `META_DATA` or any derived object instance. It lives exclusively in the static compile-time
  `PropertyFieldDescriptor` tables (`.rdata`, once per class). Ten million objects carry **zero**
  extra bytes for property IDs.
- **RAM-only / derived properties:** Properties that exist only in RAM (transient display/debug
  fields or computed read-only values such as Length or Area) do not need a persisted ID and use
  `PropertyID::None = 0`.
- **Cross-type semantic matching:** `Line2D` and `Circle2D` both declare `PropertyID::LineWeight`,
  `PropertyID::LineWeightMode`, and `PropertyID::Color`. Integer equality immediately identifies
  common properties across heterogeneous selections without inspecting `.proto` files or strings.
- **Multi-subsystem reuse:** The same `PropertyID` space also prepares future Undo Option M3
  (property-level deltas: `(objectId, PropertyID, oldVal, newVal)`) and Phase 7 per-entity-type,
  per-property conflict resolution (`undo-redo.md` §8.0), while letting `Optional64` keep its
  build-local bit indices (`OptionalProperties.h`).
- **Immutability rule:** Once a `PropertyID` is assigned, **never renumber or reuse it**; only
  append new IDs inside the appropriate band.

#### `PropertyID` Numeric Band Allocation (Authoritative Registry)

This document is the base specification for `PropertyID` band assignments (mirrored in C++ by
`enum class PropertyID : uint32_t`):

| Range | Band | Purpose / Examples |
|---|---|---|
| `0` | **Transient / None** | RAM-only, derived, or non-persisted display rows (`PropertyID::None`). Never written to logs or sync deltas. |
| `1 – 999` | **Common / Identity / Visual / Styling** | Shared across 2D, 3D, and Logical objects: `Name` (1), `ShortCode` (2), `Layer` (3), `Color` (4), `LineWeight` (5), `LineWeightMode` (6), `LineType` (7), `DrawOrder` (8), `Opacity` (9). |
| `1000 – 1999` | **Core Geometry (2D & 3D)** | Shared geometric primitives: `CenterX/Y/Z` (1001–1003), `Point1X/Y/Z` (1010–1012), `Point2X/Y/Z` (1013–1015), `StartX/Y` (1020–1021), `EndX/Y` (1022–1023), `ApexX/Y/Z` (1030–1032), `BaseCenterX/Y/Z` (1033–1035), `BottomCenterX/Y/Z` (1036–1038), `TopCenterX/Y/Z` (1039–1041), `Radius` (1050), `RadiusX/Y/Z` (1051–1053), `MajorRadius` (1054), `MinorRadius` (1055), `BottomRadius` (1056), `TopRadius` (1057), `SizeX/Y/Z` (1060–1062), `RotationX/Y/Z` (1070–1072), `SegmentCount` (1080). |
| `2000 – 2999` | **2D Annotation & Assets** | `TextContent` (2001), `TextHeight` (2002), `TextJustification` (2003), `TextFont` (2004), `TextOffsetX/Y` (2005–2006), `AssetDefinitionId` (2020), `AssetScaleX/Y` (2021–2022). |
| `3000 – 3999` | **3D Surface / Face Colors** | `ColorBase` (3001), `ColorTop` (3002), `ColorIncline` (3003), `ColorOuter` (3004), `ColorInner` (3005), `ColorCap` (3006), `ColorFace` (3007), `ColorRim` (3008), `ColorBore` (3009), `ColorMain` (3010). |
| `4000 – 4999` | **Piping & Fittings** | `OutsideDiameter` (4001), `InsideDiameter` (4002), `BendRadius` (4003), `SweepAngle` (4004), `MainOutsideDiameter` (4010), `MainInsideDiameter` (4011), `BranchAngle` (4012), `BranchLength` (4013), `BranchOutsideDiameter` (4014), `BranchInsideDiameter` (4015), `FlangeOuterDiameter` (4020), `BoreDiameter` (4021), `RaisedFaceDiameter` (4022), `RaisedFaceProjection` (4023), plus future piping specs/insulation/line numbers. |
| `5000 – 5999` | **Structural** | `ProfileId` (5001), `SectionParameter1` (5002), `SectionParameter2` (5003), plus future material grades & end releases. |
| `6000 – 999,999` | **Reserved Discipline Bands** | Allocated in 1,000-ID blocks per engineering discipline (Equipment, Mechanical, Electrical, Instrumentation, Civil, HVAC, etc.) as the catalog grows to 1,000+ classes and 10,000+ properties. |
| `1,000,000+` | **Future Custom / User / Extension Properties** | Reserved so company-defined or extension properties never collide with system-built IDs. |

#### Rejected Identity Options (Documented so we do not re-open the debate)

- **Option P1 — Per-Type Local `.proto` Field Numbers (*Rejected*):**
  - *Idea:* Set `propertyID = field number` inside `DataStorage_<TYPE>.proto` and unroll composite
    `Point3F`/`Color4F` messages into flat scalars.
  - *Pros:* Compile-time `static_assert` against protoc-generated constants; 1-byte wire tags.
  - *Cons:* Protobuf field numbers are per-message local (`Line2D.line_weight = 5` vs
    `Circle2D.line_weight = 4` vs `Polygon2D.line_weight = 6`), so they **cannot** identify shared
    properties across mixed types during multi-selection. Also forced breaking all existing `.yyy`
    files and collided with the `Placement = 20` convention on types like `Tee`.
- **Option P3 — Global `PropertyID` Also Used as `.proto` Wire Tag (*Rejected*):**
  - *Idea:* Use the global `PropertyID` enum values directly as `.proto` field numbers in every
    message (e.g., `float line_weight = 5;` or `double radius = 1050;`).
  - *Pros:* One single integer across RAM descriptors, UI, Undo, `.proto`, and Sync.
  - *Cons:* Protobuf tags `>= 16` cost 2 bytes on wire (`>= 2048` cost 3 bytes) instead of 1 byte,
    inflating persisted BLOBs across 10M–1B objects; breaks all existing `.yyy` files; and still
    forces unrolling composite `Point3F`/`Color4F` messages.

### 2. Multi-Selection & Mixed-Type UI — Option U2 (LOCKED)

When multiple objects are selected (e.g., 1 `Line2D` + 1 `Circle2D`, or 500 Lines + 300 Circles):

1. **Header:** Displays total count and per-type breakdown (e.g., `2 objects (Line2D: 1, Circle2D: 1)`).
2. **Common Properties section (top):** The intersection of `PropertyID`s exposed by **all**
   selected types (e.g., `LineWeight`, `LineWeightMode`, `Color`, future `Layer`).
   - If every selected object holds the same value for a property, display that value.
   - If two or more objects differ, display `"<varies>"` (short-circuited on the first mismatch).
   - Editing a common property applies to all matching selected objects inside **one** Undo
     transaction (`TransactionBegin` → per-object `RecordObjectChange` → `TransactionCommit`).
3. **Per-Type Collapsible Sections (below):** One section per distinct selected type showing that
   type's remaining non-common properties (e.g., `Line2D (1)` with `P1/P2`, `Circle2D (1)` with
   `Center/Radius`).
   - Auto-expanded when `<= 3` distinct types are selected; auto-collapsed when `> 3` distinct types
     are selected so large heterogeneous selections stay compact.
4. **Scrolling:** Vertical mouse-wheel and scrollbar support when rows exceed pane height.

### 3. Compile-Time Descriptor Architecture — Option D1 (LOCKED)

- Keep plain compile-time descriptor tables (`PropertyFieldDescriptor`, `PropertyTypeDescriptor`)
  using typed `const META_DATA*` / `META_DATA*` function pointers — **no template metaprogramming
  jungle**. Tables must stay immediately readable and editable by domain/civil engineers even as
  the system scales to 1,000+ classes and 10,000+ properties.
- Replace linear table search with an O(1) lookup array indexed by `ObjectType` as class count
  grows.
- Expand `PropertyFieldKind` and introduce a compact tagged `PropertyValue` covering `Bool`,
  `Int64`, `Uint64`, `Float`, `Double`, `Enum`, `ColorABGR`, `Utf8String`, and `ObjectRef`, plus
  an `isSet` flag for `Optional64` integration.
- **Unified edit path:** One engineering-thread apply function resolves targets via `ResolveObject`
  (serving 3D, 2D, and Logical uniformly) and dispatches the appropriate GPU update (`MODIFY` for
  3D, `EnqueueCad2D*` upsert for 2D).
- **Placement C — Per-Domain `.cpp` Ownership (LOCKED 2026-12-04):** Both RAM↔Storage Protobuf
  codecs (`encode()`/`decode()`) and compile-time D1 property descriptor tables live in their
  owning domain `.cpp` files (`डेटा-सामान्य-3D.cpp`, `डेटा-सामान्य-2D.cpp`, `डेटा-पाइप.cpp`,
  `डेटा-संरचना.cpp`, and future discipline files). Data `.h` headers stay lean and free of `.pb.h`,
  `PropertyPane.h`, and UI label dependencies (preventing full-project rebuild blasts when a UI
  label changes). `DataStorageCodec.cpp` and `PropertyPane.cpp` remain thin central
  dispatchers/registries, keeping merge conflicts near zero across engineering disciplines as the
  catalog scales to 1,000+ classes.

### 4. Thread-Safe Snapshot Publishing — Option T2 (LOCKED)

- **Engineering thread owns snapshot construction:** Whenever selection or relevant object data
  changes, the engineering thread builds a compact `PropertyPaneSnapshot` (header summary, Common
  rows, Per-Type sections, values / `"<varies>"`) and publishes it to the render thread via
  double-buffering / atomic swap on `DATASETTAB`.
- **Render thread never acquires `storageObjectsMutex`** for the Properties Pane. It renders
  strictly from the latest published snapshot.
- **Advantages:** Eliminates render-thread/engineering-thread lock contention, guarantees zero
  frame drops even when selecting 100k–1M objects, and allows future chunked/time-sliced streaming
  of giant selections on the engineering thread without changing the UI renderer.
- **Discarded alternative — Option T1 (Render-thread cache under `storageObjectsMutex`):**
  Rejected because reading live engineering storage from the render thread couples UI frame pacing
  directly to engineering-thread locks.

### 5. Validation & Batch Failure Policy (LOCKED)

- **Partial apply on batch edits:** When a property edit targets N selected objects and some fail
  validation (for example, setting `OutsideDiameter = 0.05` across 10 `PIPE` objects where 1 pipe
  has `InsideDiameter = 0.08`), the engineering thread **applies the change to all valid objects**
  in one Undo transaction and **skips the invalid objects**.
- **Authoritative validation runs off the render thread (engineering thread / future offline worker):**
  The UI thread only performs basic input syntax parsing; semantic, cross-field, and multi-object
  rules run on the engineering thread (the UI snapshot does not even hold every individual object's
  values during multi-selection). Because **T2** double-buffers snapshots between the engineering
  and render threads, heavy engineering validations (catalog lookups, clash checks, piping spec
  tables, or giant multi-object batches) can run asynchronously / offline on a dedicated validation
  worker thread in the future without ever compromising UI frame responsiveness.
- **Planned visual validation states (via draft-validation verdict channel):**
  - **Normal / Accent border:** All target objects valid.
  - **Yellow background:** Partial validity / warning (e.g., valid for some selected objects,
    skipped on others).
  - **Red background:** Validation failing (no target object accepts the value).

### 6. Incremental Phased Rollout *(Steps 0–5 SHIPPED 2026-12-05)*

| Step | Deliverable | Status |
|---|---|---|
| **0** | Retire `void*` → `META_DATA*`; apply **Placement C** (move 2D codecs into `डेटा-सामान्य-2D.cpp` and move all property descriptor tables to per-domain `.cpp` files) | **SHIPPED** — Debug x64 0 warnings, `.yyy` round-trip 5/5 PASS |
| **1** | Add `PropertyID` (`enum class PropertyID : uint32_t` in `PropertyID.h`), O(1) `FindPropertyTable`, inclusive `[minValue, maxValue]` bounds, and migrate all tables & edit protocol to `PropertyID` | **SHIPPED** |
| **2** | Add `PropertyFieldKind` (`Real`, `Float`, `Int`, `Uint`, `Bool`, `Enum`, `ColorABGR`, `Utf8String`), `PropertyEnumOption`, `getString`/`setString`; expose full editable 2D tables (`Line2D`, `Polyline2D`, `Polygon2D`, `Circle2D`, `Ellipse2D`, `Arc2D`, `Text2D`) with live `LineWeight`/`LineWeightMode`/`Color` + Undo/Redo + `Cad2DBuildGpuCommandForObject` / `Cad2DRebuildContainerTextForGpu` upserts | **SHIPPED** |
| **3** | Implement **T2** `PropertyPaneSnapshotChannel` on `DATASETTAB` (engineering thread publishes double-buffered `PropertyPaneSnapshot`; render thread reads lock-free in steady state, never touching `storageObjectsMutex`; `Cad2DReadPaneSelection` retired) + vertical mouse-wheel scrolling and scrollbar thumb | **SHIPPED** |
| **4** | Implement **U2** multi-selection (Common section via `PropertyID` intersection + collapsible Per-Type sections auto-collapsed above 3 distinct types, `"<varies>"` short-circuited on first mismatch, partial-apply batch commit inside one Undo transaction via `PropertyEditCommand` queue; `kPropertyCommitUIAction` / `MODIFY_OBJECT_PROPERTY` retired) | **SHIPPED** |
| **5** | Engineering-thread draft validation verdicts (`draftVerdictPacked` lock-free atomic: Normal / **Yellow** `PartialValid` / **Red** `AllInvalid` or syntax error) + remaining domain tables (`Elbow`, `Tee`, `Flange` in `डेटा-पाइप.cpp`; `ProfileId` on `LineMember`; Logical `Folder`, `Page2D`, `Scene3D` driven by Data Tree clicks with live sub-tab title sync) + `Optional64` `isSet`/`unset` (`"<unset>"`) descriptor hooks | **SHIPPED** |
