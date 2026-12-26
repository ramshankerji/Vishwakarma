---
title: "2D Rendering"
weight: 100107
---
This page is the design document for the Page2D renderer — the classic, traditional CAD surface.
It began as a ChatGPT-drafted specification and has since been rewritten against what was actually
built. Subsequently, extensively modified manually by Ram to fully synchronize with application architecture. 
**What is here is either as-built or an open decision; the speculative first draft has been
removed.** Read it before touching the 2D renderer.

The premise has held: this is a **GPU parametric renderer**, not a CPU tessellator. The CPU stores
CAD objects and uploads compact primitive records; the GPU expands strokes and computes
anti-aliased coverage. The payload is CAD primitive records, never pre-built triangle geometry.

## Conventions that stuck

Decided for the first pass, and still true. These are settled — treat them as constraints, not
preferences.

1. **`1.0` ComputerUnit is `1 mm`.** CPU-side Page2D coordinates are `double`; the GPU records are
   `float32` (see *Precision*, which is the one part of this that is not finished).
2. **Lower-left origin**, matching the intended print-layout child coordinate system.
3. **The canvas is infinite**, not a paper sheet preview — dulled white, black default geometry.
4. **One `memoryID` generator** for the whole application. There is no separate 2D id space.
5. **Lineweight is day-0 behaviour**, not a later refinement. One line segment is one instance,
   the vertex shader expands `SV_VertexID` 0..5 into two triangles, and the pixel shader computes
   coverage — so cost is proportional to segments, not to pixels covered.
6. **Text height is in ComputerUnits**, so text zooms with the drawing and can vanish when zoomed
   far out. That is correct CAD behaviour. Font `0` is Noto Sans.
7. **2D shaders are prefixed `Shader2D_`** and built through the existing `FxCompile` pattern.
8. **All 2D rendering code lives in** `RenderPage2D.h/.cpp` and `RenderPage2D-DirectX12.h/.cpp`.
   The eleven `Cad2D*RecordCPU` engineering records do **not**: they live in `डेटा-सामान्य-2D.h`,
   because they are the object model, not a rendering concern.

## What is built

**Page2D is a flat structure.** Each 2D element is owned by exactly one Page2D — or by another 2D
container such as a P&ID, SLD or 3D-to-2D sheet. Elements appear in the hierarchy and open in their
own sub-tab on double click. Unlike the 3D world, a VRAM page belongs to exactly one container.

The renderer is a **parallel subsystem**, deliberately not merged into the 3D triangle pipeline. It
currently draws straight into the existing scene RTT; a dedicated CAD render target and separate
composition pass were deferred and have not been built.

### The GPU record ABI

Four fixed-stride, self-contained streams. Colour and lineweight are inline — there is no
attribute-index indirection, no layer table and no z-order field.

| Record | Size | Carries |
|---|---:|---|
| `Cad2DLineGPURecord` | 32 B | two endpoints, lineweight + mode (bits 0..7 thickness mode, 8..15 linetype, **16..31 cumulative dash phase `× 2048`**), colour, `flags` |
| `Cad2DCurveGPURecord` | 64 B | centre, two radii, start/end, rotation, curve type, `flags` |
| `Cad2DFillGPURecord` | 64 B | triangle vertices `(x0,y0)-(x1,y1)-(x2,y2)`, pattern origin, scale, angle, lineweight, pattern + mode, colour, `flags` |
| `Cad2DTextVertex` | 24 B | position, UV, colour, atlas index |

The `flags` word is load-bearing and is what the paging section below is built on: `kCad2DSelectedFlag`
makes the vertex shader override the stroke colour, and `kCad2DHiddenFlag` collapses the quad to
zero area. Both are single aligned 4-byte stores into a published page. Glyph quads have no flags
word, which is why text is the exception throughout.

Binding is small: `b0` view constants plus one root SRV holding the current page's record buffer,
per draw. Text additionally binds the monitor's UI SRV heap and the sampler heap. Drawing is one
`ExecuteIndirect` per page, with the **Fill** pass drawn **before** Lines, Curves, and Text so
strokes and annotations always read cleanly over solid/patterned hatches.

### Option A Engineering Drawing Primitives (Schema Catalog v11)

All seven new `ObjectType` values (`33..39`) live in `ArenaPageType::World2D` (with variable-length
payloads in `ArenaPageType::DynamicBlob` using `DynamicBlobSlotKind` `6..13`), preserve the
1-GPU-class-per-object paging invariant, and are persisted in `.bha` schema catalog v11:

- **`Array2D` (`ObjectType::Array2D = 39`, `CREATE_ARRAY`):** Parametric associative generator
  owning its prototype and copied members via `memoryIDGenerator = array.memoryID` (rectangular or
  polar modes). Live Properties Pane edits trigger `Cad2DRegenerateArray2D`; `EDIT_EXPLODE` detaches
  members; `Delete` cascades through all array members.
- **`Hatch2D` (`ObjectType::Hatch2D = 33`, `CREATE_HATCH`):** Non-associative stored boundary
  loops rendered on the new `Cad2DPageKind::Fill` GPU stream (`Shader2D_Fill{Vertex,Pixel}.hlsl`)
  with CPU ear-clipping and hole-bridging. Supports both *Select Closed Entities* (auto island
  nesting) and *Pick Internal Point* (PSLG intersection splitting + minimal CCW face extraction).
  Solid fills default to **35% opacity** (`colorRGBA12` alpha); patterns include `ANSI31`, `ANSI32`,
  `Cross`, `DiagCross`, `Horizontal`, `Vertical`, and `Dots` with zoom-out SDF fade.
- **`Nurbs2D` (`ObjectType::Nurbs2D = 34`, `CREATE_NURBS`):** Curvature-adaptive Cox–de Boor
  subdivision into `Cad2DLineGPURecord` with zero-ABI-growth 16-bit cumulative dash phase packed into
  bits `16..31` of `lineWeightMode` (supporting up to 32 CU, beyond `Phantom`'s 22 CU period).
  Supports both CV and centripetal Fit-Point creation (solving to canonical CVs + knots on commit),
  `EDIT_STRETCH` CV editing, Trim/Extend cutting edges, and `EDIT_EXPLODE` to a single `Polyline2D`.
- **`Grid2D` (`ObjectType::Grid2D = 35`, `CREATE_GRID2D`) & `RevCloud2D` (`ObjectType::RevCloud2D = 36`, `CREATE_CLOUD`):**
  - `Grid2D` emits 24-segment solid `Line` bubble rings + centered MSDF labels (`Default` `Center`
    linetype, structural mm defaults `"5000, 5000, 6000"` / `"5000, 5000"`, `"A,B,C,D"` / `"1,2,3"`).
    Exports grid intersections as `SnapKind::GridObject` (enabled in `kDefaultSnapMask2D` with
    latched `SNAP2D_GRID_OBJECT` ribbon toggle). `EDIT_EXPLODE` produces `Line2D` + analytic
    `Circle2D` + `Text2D`.
  - `RevCloud2D` supports Rectangular, Polygonal, and Freehand creation with outward-normalized
    analytic circular scallop arcs via `CommandToCopyThread2DType::UpsertMultiCurves`.
    `EDIT_EXPLODE` produces `Arc2D` records.
- **`Paragraph2D` (`ObjectType::Paragraph2D = 38`, `CREATE_SPECIALTEXT`) & `Table2D` (`ObjectType::Table2D = 37`, `CREATE_TABLE`):**
  - `Paragraph2D` is a dedicated multi-line word-wrapped text object (own Data Tree folder
    `Paragraphs`) with 2-click anchor + width placement, inline typing (`Enter` = newline,
    `Ctrl+Enter`/`Esc` = commit), and optional 4-line border.
  - `Table2D` (`Commands::CREATE_TABLE = 3812459107`) uses Tool Settings + 1-click placement,
    header double bottom rule, word-wrapped cell text, `.bha`-persisted cell `merges`, and
    Properties-Pane cell editing (`TableActiveRow`, `TableActiveCol`, `TableCellText`).
  - `CREATE_BLOCK` remains untouched on the ribbon.

### Strokes

Lines, polylines and polygons all expand to line records; circles, ellipses and arcs to curve
records. **No D3D line primitives** — CAD lineweight needs real width, so a segment is expanded in
screen space perpendicular to the transformed segment and the pixel shader computes anti-aliased
coverage from the signed distance. Curves are analytic: the pixel shader evaluates distance to the
arc or ellipse, so they stay crisp at any zoom with no CPU tessellation and no flattening pass.

Lineweight has three modes, and all three ship: model-space thickness zooms with the drawing,
screen-space stays fixed in pixels, and paper-space is `mm * DPI / 25.4`.

Polylines currently draw each segment as an independent thick segment. Joins and caps are not
implemented — see *Not built yet*.

### Anti-aliasing and text

Analytic, not MSAA: coverage comes from the signed distance to the stroke edge in the pixel shader.
Text reuses the UI's MSDF atlas infrastructure rather than carrying a second text renderer.

### Direct Numerical Input & Live Coordinates

Point-accepting 2D creation and transform tools support a **beneath-cursor floating input pill**
rendered as a final pass inside `BuildUIOverlay()` (`UserInterface.cpp`), with **zero GPU page
activity per keypress**. Keystrokes mutate only engineering-thread-private state, the existing
mapped `Cad2DPreviewGpu` preview buffer, and a lock-free double-buffered `DirectNumericInputChannel`
on `DATASETTAB` until `Enter` commits through the standard `Handle*Click` (or
`ApplyTransform2DToSelection` for step-1 `Rotate` / `Scale`) handlers.

- **Visibility:** appears on the first typed key (`0-9`, `-`, `+`, `.`, `,`, `#`, `@`, `<`) and
  hides on `Enter` or `Esc`. The bottom status bar continuously displays right-aligned live cursor
  coordinates (`X, Y` in `Page2D`; `X, Y, Z` in `Scene3D`).
- **Coordinate frames:** relative (`dX, dY`) by default when the active tool holds an anchor;
  absolute (`X, Y`) on the first point. `#` forces absolute; `@` forces relative.
- **Navigation & polar:** `,` locks the current slot (locking live value if empty) and advances
  (`X → Y`); `Tab` switches slots; `<` switches to polar mode (`Len < Ang°` CCW from `+X`).
- **Single-value shortcuts:** radius for Circle/Polygon/Arc step 1; `Rx`/`Ry` for Ellipse steps
  1/2; angle (deg) for Arc step 2; width for Rectangle step 1; distance along cursor/ortho ray for
  Line/Polyline/Dimension/RadiusDim/Leader/Move/Copy/Offset; angle (deg CCW) for Rotate step 1 and
  scale factor (`> 0`) for Scale step 1 (both commit directly using `(1, 0)` reference).
- **2-stage `Esc`:** first `Esc` clears numeric input and restores cursor preview; second `Esc`
  cancels the active tool. Literal text entry (`Text2D` after anchor, `Leader2D` text mode)
  bypasses numeric capture. `Enter` is handled strictly in `ACTION_TYPE::KEYDOWN`.

## Page2D memory paging — as built

Shipped 2026-08-25, as step 2 of the object-model sequencing recorded further down this page under
*The 2D object model*. That section carries the surrounding migration; this one is the renderer-side
account: what the mechanism is, what each operation costs, and the measured before and after.

The first pass deferred optimisation, and correctly. This is the work that came due when the
deferral ran out.

### The problem it removed

Before paging, one `Cad2DPageGPU` was one whole Page2D container, so there was no paging at all —
just a buffer per container that had to be correct in full. Every drained copy-thread batch
therefore rebuilt **every container of the tab from scratch**. Appending one line to an N-object
sheet paid seven O(N) stages: seven `objectId -> index` hash maps rebuilt, a fresh id set, two full
deep copies of the record vectors, a full re-expansion into GPU records, a full re-upload, and the
retirement of every page of every container. The first three stages held `cpuRecordsMutex`, so the
engineering thread blocked behind them.

And a **selection click paid exactly the same price**, on a batch carrying no geometry at all: the
only way to re-stamp the selection flags was to rebuild the drawing that carried them.

Measured on a 1,000,111-line sheet, Debug x64: appending five lines cost **3,386 ms, four million
record touches and 30.5 MB re-uploaded**. The five lines themselves are 160 bytes. A selection click
on the same sheet cost 3,437 ms. Frame rate, meanwhile, held at 34-60 FPS with the million lines on
screen — **paging is a write-path problem, not a draw-path one**, which is worth stating plainly
because section 7 below assumes the opposite.

### The page model

**A page is (container, class, 1 MB).** The three classes are the three GPU record streams: line
records at 32 B, curve records at 64 B, and text glyph quads at 24 B vertices plus indices. So a
line page holds 32,768 records, a curve page 16,384, and a million-line sheet is about 32 pages.
1 MB was chosen so that compaction copies stay cheap and a small Page2D wastes little; 4 MB
(mirroring the 3D `GeometryPage`) and chained doubling were both considered.

**The load-bearing simplification is that no object emits more than one class.** Lines, polylines
and polygons all expand to line records; circles, ellipses and arcs to curve records; text to glyph
quads. An object therefore lives in exactly one page, its GPU location is one run
`{page, firstRecord, count}`, and there are no multi-page objects to reconcile. The filler enforces
the other half of that: **an object never straddles a page** — the tail page takes as many
consecutive objects as fit and the remainder opens a new one — because modify and delete have to
reach every record of an object from that single entry.

**2D barely needs page clones, and that is the non-obvious part.** The 3D side clones a geometry
page on every change because its objects are variable-size and its argument buffer holds one command
per object. A 2D page holds fixed-stride records and **one** indirect command whose `InstanceCount`
is the record count. That changes what is safe to mutate in place:

| Operation | Mechanism | Cost |
|---|---|---|
| **Append** | write records into the unpublished tail `[count, capacity)`, which no drawing frame reads; fence; then patch `InstanceCount` — one aligned 4-byte store whose old and new values are both valid | O(k). No clone, no new snapshot |
| **Modify** | append the new records, then set `kCad2DHiddenFlag` on the old run — `flags` is a 4-byte aligned field the vertex shader already reads | O(1) |
| **Delete** | the hide store alone | O(1) |
| **Select / deselect** | `kCad2DSelectedFlag` store, one staged word per object | 4 bytes |
| **Compaction** | GPU-to-GPU copy of the survivors into a fresh page | O(1 page) |

`kCad2DHiddenFlag` is what makes a modify O(1): the vertex shader collapses a hidden record's quad
to zero area, so the old geometry leaves the drawing without anything being moved or rebuilt. The
hide is issued **after** the new records' fence wait, beside the `InstanceCount` patch, not before
it. Both orderings are correct; this one is kinder to the eye. Hiding first blanks the old records
while the new ones are still uncounted, so a modify flashes a one-frame **hole**; hiding after
leaves the object drawn where it was until the patch lands, so it reads as a one-frame lag.

**Text is the one exception, throughout.** Glyph quads carry no flags word, so a text object is
never hidden and never registered, and a text modify re-lays-out its container's **text pages only**
— leaving the line and curve pages of the same container, and the selection flags on them,
untouched.

### Compaction

Append-plus-hide leaves the superseded records resident. They still occupy their slot **and** cost a
vertex-shader invocation apiece, because `InstanceCount` cannot skip them — the shader can only make
them draw nothing. So each page counts its holes, and once a quarter of its **capacity** is holes,
its next touch packs it: a fresh page, the survivors copied in, the stale page retired.

Three properties are worth knowing:

- **Packing stages zero bytes.** The survivors are already in VRAM, correct down to their selection
  flags, so packing is a `CopyBufferRegion` per contiguous run of survivors — nothing is re-expanded
  from the CPU records, nothing goes through the upload ring, and no lock is taken. That is why the
  measurements below report `packed=` separately from `staged=`.
- **The packed page goes back in the stale one's slot**, not at the end of the list. Otherwise every
  object on a page would jump the draw order because some *other* object on it was edited.
- **A page with no survivors is retired outright**, with no replacement. That is the only path that
  gives memory back.

The threshold is measured against capacity rather than fill, so a nearly-empty page is left alone:
90 holes among 100 records waste 2.8 KB and are not worth a 1 MB page copy, while 8,192 holes in a
line page are worth exactly that. Compaction runs **first** in a batch, before that batch's hides
and appends, so the same batch's appends can land in the room it just freed — which is the mechanism
that keeps a repeatedly-edited object inside one page. Holes made by a batch are packed by the next
one: the threshold is a bound, not a promise of immediacy.

### Measured, before and after

Debug x64, one Page2D holding **1,000,111 line records** on a 10 CU grid. The event is the same
throughout — five lines appended — and each row is one `[cad2d][perf]` line from the copy thread.

| After | cmds | indexed | copied | expanded | staged | pages | time |
|---|---:|---:|---:|---:|---:|---:|---:|
| baseline, no paging | 5 | 2,000,222 | 2,000,150 | 1,000,162 | 32,004,096 B | 1 built | 3,386 ms |
| persistent record index | 5 | **5** | **0** | 1,000,352 | 32,010,240 B | 1 built | 921 ms |
| paged GPU store | 5 | 5 | 0 | **5** | **164 B** | **+0 / -0** | **1.29 ms** |
| **arena + decoupled mutex-free GPU pipeline** | 5 | **0** | **0** | **5** | **164 B** | **+0 / -0** | **0.99 ms** |

The record index removed four million record touches and 2.5 seconds of the 3.4: `indexed` stopped
depending on the drawing's size at all and became the command count. Paging removed what was left.
Step 3(B) then moved all 2D objects into the CPU RAM arena (`ArenaPageType::World2D`) and decoupled
the copy thread from the CPU object model completely — removing `recordIndex`, `cpuRecordsMutex`,
and all CPU record copies from the copy thread (`indexed=0`, `copied=0`). Five appended lines on
top of a 1,000,000-line sheet expand five records, stage 164 bytes — 160 of parametric line records
plus the 4-byte `InstanceCount` patch that publishes them — and touch no page, no snapshot, and no
mutex, in **0.991 ms**. Against the baseline that is **~3,400x faster and 195,000x less staged**.

Interactive editing, measured on sheets of 1,000,000–2,000,000 lines (Debug x64):

| Event | cmds | expanded | staged | pages | flags | time |
|---|---:|---:|---:|---:|---:|---:|
| Selection click, 2M sheet | 1 | 0 | **4 B** | +0 / -0 | 1 | **0.51 ms** |
| Click selecting nothing | 1 | 0 | 0 B | +0 / -0 | 0 | 0.075 ms |
| 1,000 objects modified (on 1M sheet) | 1,000 | 1,000 | 36,004 B | +0 / -0 | 1,000 | **18.2 ms** (eng 12.2 ms) |
| 100,032 objects modified | 100,032 | 100,032 | 3,601,096 B | +3 / -0 | 100,032 | 1,310 ms |
| 100,000 lines appended (copy thread) | 100,000 | 100,000 | 3,200,052 B | +3 / -0 | 0 | 384–524 ms |

`staged=36004` is the whole of what a thousand edits costs: 32,000 bytes of new line records, 4,000
of hide flag words, and the 4-byte patch that publishes them. The compaction closes the loop — nine
rounds of 1,000 modifies put 9,000 holes in a 32,768-record page, and the next batch read
`pages=+1/-1 packed=1/1760 holes=0`: one page built, one retired, 1,760 records moved by GPU copy,
holes back to zero, in 10.5 ms. Moving *every* line at once instead leaves full pages holding
nothing alive, and those are handed back outright: `pages=+0/-3 packed=3/0`.

Loading a `.bha` was further improved in Step 3(B): `DataStorage::LoadBhaIntoTab` pre-commits
`ArenaPageType::World2D` pages up front, allocates each 2D object directly into the arena in
monotonic `memoryID` order (appending straight to `storageObjects2D` with **0 ms copy-thread
blocking**), resolves parent links in place, and hands the whole batch to the GPU copy queue once.
Measured end-to-end on a 102,001-object file (100k lines + 1k polylines + 1k texts, Debug x64):
**11.09 s** including app launch, DX12 initialisation, full arena load, GPU upload, and full `.bha`
re-save.

### One known behaviour change

Draw order within a container moved from "all lines, then all polylines, then all polygons" to
**insertion order**, and a modified object is appended like a new one, so **editing an object moves
it to the front of the overlap order**. Invisible for opaque strokes on white; real if coloured 2D
geometry overlaps, where dragging an object can change what it hides. Accepted. The fallback, if it
ever matters, is to keep per-class ordering *within* a page rather than across the container.

### What this step did not do

Named as decisions rather than left as omissions: no per-page frustum reject on draw (pages make
it cheap, but it stays deferred — see *Not built yet*); no eviction of inactive containers' pages, which stay
resident; no spatial index, so the CPU hit-test, snapping-candidate and zoom-to-extents scans are
all still O(N); and no user-facing 2D delete, though the hidden-flag and hole plumbing a delete needs is
now complete. (`CommandToCopyThread2D`'s old 912-byte seven-record layout was retired in Step 3(B) —
it now carries a pure GPU union payload of parametric `Cad2DLineGPURecord` / `Cad2DCurveGPURecord`
records or MSDF text quads.)

Unexercised rather than decided: the printing path, which was updated for per-kind pages and
compiles but has not been run against a paged drawing; compaction of a **curve** page, since only
line pages were ever driven past the threshold; and a pixel diff bracketing a single compaction
event. There is also one unreproduced crash on record — seen twice, both times after the window had
been **minimised** for about a minute with a large 2D drawing loaded — whose leading hypothesis is
that a monitor which stops presenting stops advancing its fence, so nothing deferred is ever freed.

## Selection and hit testing — as built

Selection ships, and it did **not** take the GPU picking path this page originally proposed. What
is in service is a CPU hit test that produces an id, plus a 4-byte GPU store that draws the
highlight. The reason the GPU-picking argument lost is not that CPU picking turned out to be fast —
it is that the highlight never needed a pass of its own, so the only thing a pick shader would have
bought is the hit test itself.

**Picking — CPU, analytic, per record type.** `Cad2DHandleSelectionClick` (`RenderPage2D.cpp`)
converts the click to ComputerUnits, takes a **6-pixel tolerance divided by the current zoom** so the
pick radius is constant on screen at any zoom, and walks the active tab's `storageObjects2D` under
`storageObjectsMutex` computing a true distance per type — point-to-segment for lines, polyline spans,
polygon edges and rectangle edges, point-to-point for `Point2D`, point-to-circle for circles,
point-to-ellipse for ellipses, sweep-checked `DistPointToArc2D` for arcs, and a single rotated
bounding rectangle (`ComputeText2DObb`, no per-character testing) for `Text2D`. Nearest inside
tolerance wins. Thin geometry and lineweight are handled by the tolerance being a screen-space
constant, which is the property this section wanted compute picking for.

**Box / marquee selection & `Ctrl+A` (CPU).** Left-dragging beyond 4 px with no active tool arms a
marquee (`TabCad2DStorage::marqueeActive`, drawn by `UserInterface.cpp`): left-to-right selects
objects strictly **enclosed** in the blue solid window box, and right-to-left selects objects
**crossing** or enclosed in the green dashed crossing box. `Ctrl+Click` / `Ctrl+Drag` extends the
selection; `Ctrl+A` (`Cad2DSelectAll`) selects all live geometry on the active `Page2D`.

**Asset instances select as a unit.** If the hit record's `memoryIDGenerator` names an
`Asset2DInsert`, the click expands to every record sharing that generator, across all nine geometry
types. A placed asset therefore behaves as one object to the user without being one object in
storage. Marquee crossing selects an insert if any member crosses; window selects it if all live
members are enclosed.

**Highlight — one 4-byte store per object for lines/curves, rebuild for text.** The hit ids go into
`TabCad2DStorage::selectedObjectIds` and are shipped by value in a
`CommandToCopyThread2DType::SetSelection` command to the copy thread. The copy thread diffs that
snapshot against its own copy-thread-private `stampedSelection` (taking **no mutex at all**) and
writes `kCad2DSelectedFlag` into the `flags` word of each affected object's GPU records. The line and
curve vertex shaders read the bit and override the stroke colour. Glyph quads carry no flags word,
so `Cad2DCommitSelectionChange` triggers `Cad2DRebuildContainerTextForGpu` only when a `Text2D`
object enters or leaves the selection, baking `kCad2DSelectedColorABGR` (`0xFFA6260Du`) into its
selected glyph vertices.

## Phase 1 drafting additions — as built (2026-12-26)

All Phase 1 drafting logic lives in `RenderPage2D.cpp` (with codecs and Properties Pane descriptors
in `डेटा-सामान्य-2D.cpp` per Placement C, and a 9-line point-marker branch in
`Shader2D_LineVertex.hlsl`):

- **Dedicated `Rectangle2D` (ObjectType 28) & `Point2D` (ObjectType 29):** `Cad2DRectangleRecordCPU`
  (`centerX, centerY, width, height, rotationRadians`, schema v1) expands to four `Cad2DLineGPURecord`
  edges; `Cad2DPointRecordCPU` (`x, y, sizePx, colorABGR`, schema v1) emits two line records with
  `lineWeightMode = 10u / 11u` that `Shader2D_LineVertex.hlsl` expands into a zoom-independent
  screen-space `×` marker. Placed in a dedicated ribbon column between Line and Circle. `.bha`
  `schema_catalog_version` bumped to `9`.
- **Core Modify tools (CPU, undoable transactions):**
  - **`EDIT_EXPLODE` (`Cad2DExplodeSelection`):** unpacks `Asset2DInsert` membership (clearing
    `memoryIDGenerator` and soft-deleting the insert) and explodes standalone `Polyline2D`,
    `Polygon2D`, and `Rectangle2D` objects into individual `Line2D` segments.
  - **`EDIT_SCALE` (`Cad2DTransformKind::Scale`):** 3-click reference scale (base, reference, target)
    sharing the `Cad2DTransformKind` preview and apply pipeline, including scaled `Text2D` height
    and offsets.
  - **`EDIT_TRIM` / `EDIT_EXTEND`:** CPU intersection engine (`CollectTrimExtendBoundariesLocked`,
    closed-form segment/conic & circle-circle intersections with ellipse sampling fallback) trimming
    or extending against the pre-selected cutting/boundary edges (or all live page geometry when
    none are selected), with amber hover previews of the exact removed or extended span.

The flag word is staged **once per object**, not once per record — every record of an object carries
the same flags — so selecting a 16-segment polygon stages 4 bytes, not 64. Because the copy thread
diffs rather than rebuilds, a click that moves the selection from one container to another correctly
un-highlights the container it left. Measured on a 2,000,000-line sheet, a selection click reads
`staged=4 B pages=+0/-0 flags=1 in 0.51 ms`; a click that selects nothing short-circuits before the
command list is opened at all, at 0.075 ms.

**What is still O(N), deliberately.** The hit test itself scans `storageObjects2D` for the active
container. That is a spatial-index problem rather than a paging one and was out of scope by decision,
along with the equivalent scans behind snapping candidates and zoom-to-extents. The properties pane
is no longer among them: under v2 T2 snapshot publishing (`propertiesPane.md`), the engineering
thread resolves selected 2D ids via `FindGeometryObject2D` (`O(log N)` binary search on
`storageObjects2D` with zero extra index memory) and publishes a double-buffered
`PropertyPaneSnapshot` whenever selection or `dataVersion` changes; the render thread never touches
`storageObjects2D` or `storageObjectsMutex` (`Cad2DReadPaneSelection` is retired).

**Not implemented, and no longer obviously wanted:** the `R32_UINT` ID target and the pick compute
shader this section proposed. The case that would still earn them is hover-highlight at interactive
rates over a very dense drawing, where the CPU scan above is the thing in the way.

## Live tool preview — as built

Before this, clicking the first point of a line and moving the mouse showed *nothing*: the entity
appeared only when the closing click enqueued it. Every armed tool now draws what the next click
would commit, updating with the cursor.

**The rule the design is built around: the preview must be the thing that lands.** That is not a
slogan, it is what decides the split.

- The engineering thread BUILDS AND CONVERTS it, using the same `Compute*CreationParams` /
  `Transform*Geometry` math and the same `ToGpu*Record` / `Append*LineRecords` /
  `AppendTextGeometry` converters that feed the committed copy queue. There is still only one copy
  of the geometry math and one copy of the GPU conversion — both live in `RenderPage2D.cpp`.
- What travels between the engineering thread and the render threads is a `Cad2DPreviewGpu` buffer
  holding parametric GPU records (`Cad2DLineGPURecord` start/end coordinates, `Cad2DCurveGPURecord`
  analytic curve params, and MSDF text quads) — never line/curve vertices, and never engineering
  arena pointers. `RenderPage2D-DirectX12` never touches the 2D object model at all.

**Publishing — lock-free RCU.** Same contract as the snap hover marker: engineering thread writes,
render threads read, one frame stale, one direction, and a click never reads it back. It is
published from inside `Cad2DPublishHoverAndPreview` off the *same* `Cad2DResolveSnap` call that
publishes the marker — one resolve, two publications. `LBUTTONDOWN` re-arms the coalesced hover
request so the band re-publishes immediately after a click instead of waiting for the next move.

Publishing uses a lock-free RCU pointer exchange (`std::atomic<Cad2DPreviewGpu*> activePreview`,
no `previewMutex` on any render thread). The engineering thread writes into a recycled buffer from
`freePreviews` (reclaimed once `gSafeRetireFence` passes the retirement fence), publishes with
`memory_order_release`, and retires the previous pointer. Render threads load `activePreview` with
`memory_order_acquire` and `memcpy` directly into their per-frame upload buffer — zero locks, zero
stalls, zero `MemoryID` burns on mouse moves.

**Drawing.** Deliberately not a page. The paging allocator, the placement bookkeeping and the
ExecuteIndirect argument buffer exist for records that persist; a preview is rewritten every mouse
move and thrown away. So it goes into a small per-window mapped upload buffer — `FRAMES_PER_RENDERTARGETS`
slots indexed by `frameIndex`, exactly like the render textures, because one shared slot would let
this frame's `memcpy` overwrite records the previous frame is still reading — and draws with a plain
`DrawInstanced(6, N)`. Same PSOs, same shaders, same 6-vertex quad expansion the pages get, minus
the indirect buffer a one-frame draw has no use for. Budget and cap: 4096 lines, 1024 curves, 1024
glyphs per window per frame. Lines and curves truncate at the cap; text is dropped whole, because
its indices are absolute into the vertex array and half a glyph run is not a drawable thing.

It draws after all committed lines and curves and *before* the text pass, which owns the rest of
`RenderPage2D` and exits early on an atlas that is not ready — a rubber band must not depend on the
font. Preview text repeats those prerequisites locally for the same reason.

**Colour is the one place the preview deliberately differs from what lands.** Everything is built to
commit, in the drawing's own black, and then recoloured to amber (`kCad2DPreviewColorABGR`). Black
would be honest and useless: mid-drag the user has to be able to tell an entity that is not in the
drawing yet from one that is, and from a selected one (deep blue).

**What each tool shows.**

| Tool | After | Preview |
| --- | --- | --- |
| Line | 1st click | the segment, previous point → cursor |
| Polyline | any click | only the segment being dragged — the earlier ones are already committed, since the polyline is upserted under one objectId on every click |
| Polygon / Circle | centre | the shape at the cursor's radius |
| Ellipse | centre | rubber band (it is picking radiusX) |
| Ellipse | + radiusX | the ellipse |
| Arc | centre | rubber band (it is picking radius and sweep start together) |
| Arc | + start | the arc, start → cursor angle |
| Move / Copy / Offset | 1st click | the whole selection where it would land |
| Mirror | 1st click | the mirrored copy, plus the axis being dragged |
| Rotate | centre | rubber band (it is picking the direction to measure FROM) |
| Rotate | + direction | the rotated selection, plus the arm being swung |

Multi-click tools show a rubber band at the steps where the entity is not yet determined, rather
than nothing: the distance being picked is exactly what the user is looking at. The two transforms
whose defining line the cursor controls — Mirror's axis, Rotate's arm — keep that line on screen
alongside the transformed geometry, because the geometry alone leaves it invisible.

**Transform preview scales cleanly.** `BuildTransform2DPreviewGpu` resolves only the selected IDs
in `O(|selected| log N)` via `FindGeometryObject2D` (`storageObjects2D`), so the old 100,000-record
skip cap (`kCad2DTransformPreviewMaxRecords`) is gone.

**Not previewed:** asset insert (the instance under the cursor before the placing click) and text
creation, which needs no preview because the draft is already upserted on every keystroke.

**Untested:** the text half of a transform preview. It is implemented and it is reachable — an
asset instance's selection expands to include its text records — but 2D text cannot be selected by
clicking, because `Cad2DHandleSelectionClick` hit-tests lines, polylines, polygons, circles,
ellipses and arcs and never `Text2D`. That gap predates this work.

## Precision — NOT implemented

Only the CPU half is done. Page2D coordinates are `double` end to end on the CPU, but **the GPU
records hold absolute `float32` model coordinates** and `Cad2DViewConstants::viewCenterCU` is
`float` too. This is a live limitation, not a theoretical one: it is what bounds how far a
large-coordinate DXF can be zoomed into before strokes visibly quantise.

**The chosen fix is page-local coordinates: a double-precision origin per page on the CPU, float
locals on the GPU, and the view constant carrying the camera origin so the shader works in rebased
space.** It aligns with the page architecture that now exists, which is what makes it the right
option. A high/low float pair, and fixed-point integer coordinates, were both considered and
rejected as more shader work for no better result at CAD zoom levels.

## Not built yet

Listed with what each would take, because the reasoning is worth keeping even where the code is not
written. Nothing here is blocking; each is a feature, not a debt.

**Polyline joins, caps and linetypes.** Today every segment is an independent quad, which overlaps
correctly for opaque strokes but shows at corners. Proper joins need the vertex shader to fetch
`p[i-1]`, `p[i]`, `p[i+1]` and compute miter/bevel/round locally. Linetypes want cumulative distance
along the polyline, evaluated in the shader.

**Hatches.** Two separate problems. *Pattern hatches*: render the boundary into a stencil or
coverage mask, draw a procedural pattern over the bounding box in model space
(`frac(dot(p, direction) / spacing)`), and clip by the mask — compact, zoom-independent and very
CAD-like, with boundary clipping as the hard part. *Solid fills*: start with stencil/mask clipping
rather than building a polygon triangulator, since CPU tessellation is explicitly not wanted.
A `HATCH` ribbon command id exists with nothing behind it.

**NURBS.** Do not attempt analytic pixel evaluation. The CPU uploads control points, weights, knots
and degree; a compute pass flattens adaptively against the current model-to-screen transform into a
transient segment buffer and generates indirect args; the existing thick-line renderer draws the
result. Subdivision must be **screen-error** based — stop when projected deviation is under 0.25 px
— not model-error based. Cubic Bézier is the easier first target, with NURBS spans converted to
rational Bézier spans on the CPU. A `NURBS` ribbon command id exists with nothing behind it.

**GPU culling and tile binning.** There is no compute pass anywhere in the 2D path. Paging made the
cheap version cheap — a per-page bounding box and a frustum reject on draw — and that is the thing
to do first. Full tile binning (32×32 or 64×64 tiles, compute assigning primitives to tiles) is a
scale answer for very dense drawings and should wait for a drawing that needs it.

**A dedicated CAD render target.** 2D currently draws into the scene RTT. A separate target would
allow composing 2D over 3D, and multi-view/multi-window composition of the same Page2D.

**Eviction of inactive containers' pages.** They stay resident today.

*(User-facing 2D delete, Asset2D insert cascade, and full 2D Undo/Redo shipped in 2026-12-04; see `undo-redo.md`.)*

## Known constraints worth remembering

- **The 2D render layer is now decoupled from the 2D object model** (resolved in Step 3(B), matching
  the 3D architecture): `RenderPage2D.h` and `RenderPage2D-DirectX12.{h,cpp}` no longer include
  `डेटा-सामान्य-2D.h`. The engineering thread converts 2D objects into parametric GPU records
  (`Cad2DLineGPURecord`, `Cad2DCurveGPURecord`, `Cad2DTextVertex`) and submits pure GPU commands
  with zero mutexes in the copy or render pipelines.
- **`डेटा-सामान्य-2D.h` still holds an earlier, unbuilt 2D schema** alongside the live records. It
  carries layers, line types, indexed colour palettes and explicit draw order — none of which the
  shipped records have — plus `DIMENSION`, `LEADER`, `TABLE` and a true `RECTANGLE`. Neither
  generation is a superset of the other, so merging is a per-field decision, not a refactor.

## The 2D object model — one model, and the migration that made it one

**Moved here from `id.md` in August 2026**, when that page was narrowed to ids and references only.
This is the record of how the 2D world's engineering records became the same kind of object as the
3D world's — first identity (3A), then arena residency and pipeline decoupling (3B). Identity,
references and resolution are `id.md`'s subject; residency, arena page types, sizes and the record
types are this page's.

**Status — COMPLETE (Steps 0, 1, 2, 3A, and 3B shipped).** All nine 2D record types derive
`META_DATA`, live in the CPU RAM arena under `ArenaPageType::World2D` (with variable-length
polyline points, UTF-8 text, and `Optional64` blocks in `ArenaPageType::DynamicBlob`), are indexed
by `DATASETTAB::storageObjects2D` and reachable by `ResolveObject`, and are completely decoupled
from `RenderPage2D-DirectX12` with zero mutexes in the 2D copy and render pipelines.

### The question, and the answer

3D engineering objects derive `META_DATA` and are allocated out of the CPU RAM arena (`राम`, in
`MemoryManagerCPU.h`). The nine Page2D record types originally did neither: they were plain structs
living by value in `std::vector` members of `TabCad2DStorage`.

That split cost twice. The Properties Pane originally had to widen its whole accessor contract to
`void*` because the two worlds had no common base (`propertiesPane.md`, retired 2026-12-04 once all
nine 2D types derived `META_DATA`), and `snapping.md` §14
was about to plan a second candidate gatherer for the same reason — there was no one type to
dispatch on.

**Answered in full (Option D).** All nine 2D types derive `META_DATA`, are trivially destructible,
and are allocated directly in the CPU RAM arena (`new (tab.tabNo, ArenaPageType::World2D)`), behind
the tab's sorted `storageObjects2D` directory.

### What 2D records are today — arena objects with 2nd-level page-type isolation

Every 2D object lives in a 4 MB `CPU_RAM_4MB` arena chunk tagged with `ArenaPageType::World2D` and
owned by `memoryGroupNo == tab.tabNo`. Rather than creating per-`ObjectType` pages (which would
fragment badly once thousands of object types exist), the arena adds a **2nd-level `ArenaPageType`
dimension** orthogonal to `tabNo`:

| `ArenaPageType` | Holds |
|---|---|
| `Logical` | `FOLDER`, `PAGE2D`, `SCENE3D` |
| `World3D` | 3D engineering primitives and members |
| `World2D` | All nine `Cad2D*RecordCPU` types |
| `DynamicBlob` | Variable-length `ArenaPoint2DArray`, `ArenaUtf8Text`, and `Optional64` blocks |
| `IdList` | Reserved for future arena-backed ID lists |
| `General` | Default fallback for untagged `new (tabNo)` allocations |

Three architectural properties make this fast and safe:

1. **Direct per-object allocation + bulk `PrecommitPages`.** `राम` maintains a lock-free
   `activeChunks[MV_MAX_TABS][kArenaPageTypeCount]` fast-path table (no `unordered_map` on the hot
   path). Bulk producers (`Cad2DGenerateBulkLines`, `.bha` load, DXF import) call
   `cpu.PrecommitPages(tabNo, ArenaPageType::World2D, expectedBytes)` upfront so 1,000,000 objects
   bump-allocate in ~70 ms without page-allocation stalls or template pool wrappers.
2. **Option A self-describing `DynamicBlob` headers (16 B).** Every `DynamicBlob` allocation is
   preceded by `DynamicBlobHeader { ownerMemoryID, slotKind, slotSubIndex, allocatedSize }` so
   individual `DynamicBlob` pages can be compacted independently in `O(1 page)` by resolving
   `ownerMemoryID` through the tab's directory — zero cross-page full-tab scans.
3. **Trivially destructible 2D structs.** `Cad2DPolylineRecordCPU::points` (`ArenaPoint2DArray`)
   and `Cad2DTextRecordCPU::text` (`ArenaUtf8Text`) store `{chunkIndex, offset, size}`
   (`ByteArrayData`) pointing into `DynamicBlob`. All nine 2D structs are
   `static_assert(std::is_trivially_destructible_v<...>)` — closing a tab calls
   `cpu.notifyTabClosed(tabNo)`, which decommits every chunk across all page types in ~12 ms with
   zero per-object destructors and zero CRT heap leaks.

Per-tab storage mirrors 3D (`id.md` §3.4–3.5): `DATASETTAB::storageObjects2D` holds
`StoredObject2D { objectType, memoryId, META_DATA* }` in strictly monotonic `memoryID` order (with
`_DEBUG` sortedness checks), searched in `O(log N)` by `FindGeometryObject2D` and `ResolveObject`.
Two tiny secondary pointer lists (`assetDefinitions2D`, `textObjects2D`) avoid scanning all 2D
geometry when rendering the Insert Asset dropdown or rebuilding container MSDF text.

### `Optional64` — built, and now reachable from 2D

Real code in `OptionalProperties.h`, in the vcxproj, and now verified on 2D arena objects (though no
shipped Page2D primitive declares optional properties yet — they arrive with intelligent P&ID / SLD
types).

**40 bytes inline, and 0 arena bytes until something is set.** Allocation is lazy: `x` and `y` stay
null until the first `set`. The schema is declared through an x-macro list per type, generating the
enumerators, the byte-size table, `has/get/set/unset` and a schema hash.

`Optional64` derives its owning tab from `this` via `राम::MemoryGroupOf(this)` and routes all three
allocations (`OptionalFixedX`, `OptionalDynY`, `OptionalDynProp`) through
`cpu.AllocateDynamicBlob(..., ownerMemoryID, slotKind, slotSubIndex)` into
`ArenaPageType::DynamicBlob`. Because `memoryGroupNo == tabNo` was preserved untouched (page type is
a separate field in `CHUNK_METADATA`, not a different group), `Optional64` stayed 40 bytes and works
identically on 3D and 2D arena objects:

- Fixed and dynamic properties on a 2D arena object land in the owning tab's `DynamicBlob` pages,
  carry `ownerMemoryID == object->memoryID` in their 16-byte `DynamicBlobHeader`, and decommit
  cleanly on `notifyTabClosed(tabNo)`.

### Measured sizes and arena throughput

Compiled against the real headers, x64 MSVC (`/O2`):

```text
META_DATA base                              64 B   (was 56 before step 1)
arena per-allocation overhead                8 B   (16 B DynamicBlobHeader for DynamicBlob)
Optional64                                  40 B   (inline; 0 arena bytes until a property is set)

2D CPU records — arena-resident (ArenaPageType::World2D), trivially destructible, zero CRT heap
  Cad2DLineRecordCPU       112               Cad2DArcRecordCPU              152
  Cad2DCircleRecordCPU     104               Cad2DPolylineRecordCPU          88  (was 112 + vector heap)
  Cad2DEllipseRecordCPU    120               Cad2DTextRecordCPU             128  (was 160 + string heap)
  Cad2DPolygonRecordCPU    120               Cad2DAssetDefinitionRecordCPU   88
                                             Cad2DAssetInsertRecordCPU      112

3D arena objects (ArenaPageType::World3D), for scale
  SPHERE 128    CYLINDER 160    CUBOID 152
```

Bulk 1,000,000 `Cad2DLineRecordCPU` benchmark against the real arena (`/O2`):

- `PrecommitPages(tab, World2D, 1M * 112 B)`: **64.72 ms**
- 1,000,000 `new (tab, ArenaPageType::World2D) Cad2DLineRecordCPU()`: **70.31 ms** (**70.3 ns/object**)
- Resident arena memory: **29 × 4 MB chunks = 116 MB** (strictly `World2D`)
- `cpu.notifyTabClosed(tab)`: **11.75 ms** → **0 chunks left**

### Why residency mattered

**Optional properties on intelligent 2D objects** (P&ID, SLD, PFD, interlock diagrams) without
inventing a parallel 2D optional-property mechanism, **unified `ResolveObject` / `storageObjects2D`**
without a ~50 MB `recordIndex` hash map, **instant O(chunks) tab teardown** with zero CRT heap
fragmentation, and **accurate live memory accounting** in the Application Tab's Stats view.

### The options, and which one landed

Four were weighed: **A** leave the split; **B** a common identity POD header; **C** a separate
`META_DATA2D` (rejected outright); **D** full unification — 2D deriving `META_DATA` and living in
the arena behind a sorted directory.

**Option D has now shipped in full** across Step 3(A) (identity) and Step 3(B) (direct per-object
arena residency in `ArenaPageType::World2D` + `DynamicBlob` + mutex-free decoupled GPU pipeline).

### Sequencing — complete

**Step 0 — `Optional64`. DONE.** Built, routed to `ArenaPageType::DynamicBlob` with
`DynamicBlobHeader`, and verified on both 3D and 2D arena objects.

**Step 1 — parenthood. DONE.** `memoryIDContainer` is the container and `META_DATA::memoryIDGenerator`
is the owner in both worlds (`META_DATA` = 64 B, static_asserted; no `persistedGeneratorId`).

**Step 2 — page the Page2D world. DONE.** 1 MB per-(container, class) VRAM pages, O(1) append/modify/
delete/select, GPU-to-GPU compaction.

**Step 3 — migrate the 2D object model. DONE (both 3A Identity and 3B Residency).**

- *(A) Identity — DONE.* All nine `Cad2D*RecordCPU` types derive `META_DATA`.
- *(B) Residency & Decoupling — DONE.* All nine types allocate directly in
  `ArenaPageType::World2D` (with `PrecommitPages` for bulk paths); `points` and `text` live in
  `ArenaPageType::DynamicBlob` with 16 B self-describing `DynamicBlobHeader`s; `storageObjects2D`
  replaces the nine vectors and `recordIndex`; `RenderPage2D-DirectX12` is decoupled from
  `डेटा-सामान्य-2D.h` with **zero mutexes** in the copy and render pipelines; live preview uses
  lock-free RCU (`activePreview`); and the Application Tab **Stats** view reports per-`ArenaPageType`
  4 MB chunk counts live (verified climbing to 30 `World2D` + 1 `DynamicBlob` chunks at 1M lines and
  returning to 0 across all page types on tab close).

### Risks — retired / remaining

- **Page2D surface area** — *RETIRED.* Both identity (3A) and residency/decoupling (3B) landed with
  `validations/bha_roundtrip` passing 5/5 throughout and 0 compiler warnings.
- **Silent save/load corruption** — *RETIRED.* Verified by `validations/bha_roundtrip` (5/5) plus a
  102,001-object `.bha` live round-trip benchmark.
- **Bulk arena allocation throughput** — *RETIRED.* `PrecommitPages` + lock-free `activeChunks`
  allocates 1,000,000 2D lines in 70.3 ms (70.3 ns/obj) and reclaims them in 11.75 ms.
- **Arena defragmentation at scale** — *OPEN (future work).* `DefragmentRAMChunks` is not yet
  wired for live compaction of long-edited tabs, though Option A's 16 B `DynamicBlobHeader`
  (`ownerMemoryID`, `slotKind`, `slotSubIndex`) puts the self-describing back-link in place so
  `DynamicBlob` pages can be compacted independently in `O(1 page)` without scanning the tab.

### Incidental findings — status

- **`CommandToCopyThread2D` 912 B bloat — RESOLVED.** Now carries a pure GPU union payload
  (`Cad2DLineGPURecord` 32 B / `Cad2DCurveGPURecord` 64 B) instead of seven simultaneous CPU records
  and no longer burns `MemoryID`s on construction.
- **Application Tab Stats view under-reporting — RESOLVED.** 2D objects now live in the CPU arena,
  and the Stats view displays the live per-`ArenaPageType` breakdown (`Logical`, `World3D`,
  `World2D`, `DynamicBlob`, `General`).
- **`RenderPage2D-DirectX12` object-model coupling — RESOLVED.** Geometry conversion moved to
  `RenderPage2D.cpp` on the engineering thread; `RenderPage2D.h` and `RenderPage2D-DirectX12.{h,cpp}`
  no longer include `डेटा-सामान्य-2D.h`, matching the 3D pipeline.
- **`डेटा-सामान्य-2D.h` legacy unbuilt schema — STILL PRESENT.** Kept alongside the live records
  until layers, linetypes, dimensions, leaders, and tables are merged per-field.

### Settled — do not re-litigate

1. **No `META_DATA2D`.** One object model. The dividing line is containment, not dimensionality —
   `id.md` §2.4.
2. **2D types may now declare `Optional64` properties.** Both prerequisites (arena residency under
   `memoryGroupNo == tabNo` and `ResolveObject` lookup) are satisfied.
3. **2D uses `id.md`'s sorted per-tab directory (`storageObjects2D`) unchanged.** No second id
   mechanism, no separate 2D id space, no hash-map `recordIndex`.
4. **No per-`ObjectType` arena pages and no template block pools.** 2nd-level isolation is by
   coarse `ArenaPageType` (`Logical`, `World3D`, `World2D`, `DynamicBlob`, `IdList`), with
   `PrecommitPages` for bulk operations.

## GPU Tesselation Pros and cons
### Pros

| Advantage                   | Result                                                             |
| --------------------------- | ------------------------------------------------------------------ |
| Compact CAD records         | Much less memory than permanent tessellated triangles              |
| GPU culling + indirect draw | Scales to huge drawings                                            |
| Analytic strokes            | Crisp zooming, excellent lineweight control                        |
| Shared D3D12 architecture   | Reuses Our queues, fences, render threads, RTT flow               |
| Compute curve expansion     | NURBS/arcs can adapt to current zoom                               |
| Good CAD plotting model     | Screen-space, model-space, and paper-space widths are all possible |

### Cons
| Problem                                | Impact                                                        |
| -------------------------------------- | ------------------------------------------------------------- |
| Much harder than CPU tessellation      | More shaders, more debug complexity                           |
| Hatches are difficult                  | Boundary clipping, holes, islands, pattern phase              |
| NURBS are difficult                    | Adaptive GPU subdivision needed                               |
| Precision needs planning               | Float32 is not enough for large CAD coordinates               |
| Picking/snapping needs separate system | Rendering and selection are not automatically solved together |
| Many PSOs                              | Requires careful batching by primitive type/style             |
| GPU synchronization complexity         | UAV barriers, resource states, counters, indirect args        |

## MVP-TODO

Tracking the remaining work needed to take Page2D from a fast GPU rendering foundation to a fully
usable 2D CAD drafting module. As items ship, they are removed from this list and folded into the
as-built sections above. User-facing documentation lives at `website/content/2D/_index.md`
(`https://mv.ramshanker.in/2d/`).

*(Phase 1 — marquee selection + `Ctrl+A`, `Text2D` selection/highlight + `Arc2D` sweep fix,
dedicated `Rectangle2D` & `Point2D`, and CPU `EDIT_EXPLODE` / `EDIT_SCALE` / `EDIT_TRIM` /
`EDIT_EXTEND` — shipped 2026-12-26 and moved into the body above.)*

*(Phase 2 core — 12-bit `uint64_t` `colorRGBA12` on CPU/`.bha` with compact 8-bit GPU upload,
`propertyMode` (`ByUser` / `ByLayer` / `ByGenerator` / `ByPage2D` / `ByFile`) inheritance,
Print Thickness naming, shader-only linetypes packed into `lineWeightMode` bits 8..15 evaluated in
Computer Units with zero GPU record growth, `Layer2D` + Page2D Data Tree virtual organizing folders,
`Dimension2D` (linear horizontal/vertical, aligned, radius), `Leader2D`, `EDIT_FILLET`, and
`EDIT_CHAMFER` with right-side tool-settings pane — shipped 2026-12-26; `.bha` schema catalog v10.)*

*(Option A engineering drawing suite — `Polyline2D::isClosed`, `EDIT_STRETCH` (including NURBS CV
editing), `Array2D` (1B parametric associative arrays), `Hatch2D` + `Cad2DPageKind::Fill` GPU pass
(2A), `Nurbs2D` + 16-bit cumulative dash phase (3A), `Grid2D` + `SnapKind::GridObject` &
`RevCloud2D` + `UpsertMultiCurves` (4A), and `Paragraph2D` & `Table2D` (5B, `CREATE_BLOCK` left
untouched) — shipped 2026-12-26; `.bha` schema catalog v11; Data Tree widened to 5-bit shift / 21
categories; verified 5/5 in `validations/bha_roundtrip`.)*

### Phase 2 — Real Engineering Drawings (Remaining)
1. **Part 2 Schema Merge (Remaining):** indexed color palettes, explicit draw order, interactive table cell-merge UI.
2. **`Polyline2D` enhancement (`LWPOLYLINE` parity — no new `ObjectType`):** add per-vertex arc bulges and segment widths directly to `Polyline2D` for filleted profiles, road alignments, and DXF `LWPOLYLINE` round-trips.
3. **Additional `Dimension2D` subtypes (`Cad2DDimensionKind`):** Angular, Diameter (`Ø`), Arc Length, and Ordinate (X/Y datum) dimensions.
4. **Construction Lines (`XLINE` / `RAY`):** infinite and half-infinite drafting/projection guide lines.
5. **Wipeout / background mask (attribute on `Text2D` / `Paragraph2D` — no new `ObjectType`):** background-colored mask attribute on text objects to hide underlying geometry without trimming it.

### Phase 3 — Large-Drawing & Visual Polish
6. **Page-local `double` origin rebasing:** eliminate `float32` stroke quantisation when zoomed into large-coordinate DXFs.
7. **Polyline joins & caps:** vertex-shader miter/bevel/round joins.
8. **Per-page frustum culling** (and later GPU compute tile binning).
9. **Spatial index:** accelerate CPU hit-testing, marquee selection, snapping candidates, and zoom-to-extents beyond linear O(N) scans.
10. **Dedicated CAD render target:** allow composing 2D over 3D and multi-window views cleanly.
11. **Asset2D insert live preview:** show ghost instance under the cursor before the placing click.
12. **Inactive-container VRAM eviction & CPU arena defragmentation** (`DefragmentRAMChunks`).
13. **Unexercised / open verification items:** printing against paged 2D buffers, curve-page compaction, and the unreproduced minimise-for-1-minute crash with large 2D drawings loaded.

### Deferred (Very Late Stage)
- **Block Attributes (`ATTDEF` / `ATTRIB`):** deferred until Python-scripting-based templates are enabled.

### NOT-TO-DO (By Design)
- **Paper-Space `VIEWPORT`s:** not supported by design (very-very late stage implementation, if ever).
- **Niche / legacy DXF 2D entities:** `SOLID` / `TRACE` (no native type), `MLINE`, `TOLERANCE`, `REGION`, and `OLE2FRAME` will not be supported.
