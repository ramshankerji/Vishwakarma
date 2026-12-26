---
title: "2D Drawings"
weight: 20000
layout: "section"
---
Here we deal with 2D Drawings. 2D drawings have traditionally been just a digital version of a sheet of paper, and subsequently many disciplines developed conventions to encode domain-specific information through their own practices.

In Vishwakarma, every `Page2D` is an infinite GPU-accelerated parametric CAD surface (`1.0` ComputerUnit = `1 mm`, lower-left origin). Strokes and curves are rendered analytically so lines, circles, arcs, and ellipses stay crisp at any zoom level with true **Print Thickness** (model-space CU, screen-space px, and paper-space mm) and shader-evaluated **Linetypes** (`Solid`, `Dashed`, `Center`, `Hidden`, `DashDot`, `Dotted`, `Phantom`).

## Navigation
- **Pan:** Hold middle mouse button and drag.
- **Zoom:** Scroll mouse wheel (zooms around cursor).
- **Zoom Max / Focus / Window:** Use the View ribbon group to fit all objects, fit the current selection, or pick two opposite corners to zoom into a region.

## Selection
- **Click:** Select the nearest object under the cursor (clicking empty space clears selection). Clicking any member of an `Asset2D` instance selects the whole instance.
- **Ctrl+Click:** Toggle objects in or out of the current selection.
- **Window Box (Left-to-Right drag):** Blue solid rectangle — selects objects strictly **enclosed** inside the box.
- **Crossing Box (Right-to-Left drag):** Green dashed rectangle — selects objects **crossing** or enclosed by the box.
- **Select All (`Ctrl+A`):** Selects all live objects on the active `Page2D`.
- **Single-Rectangle Text Selection:** Clicking or boxing a `Text2D` object hits its single rotated bounding rectangle (no per-character hit-testing) and highlights selected text in deep blue.

## Creation Tools (2D General → Create)
- **Line** (`CREATE_LINE`): Chained line segments with live amber rubber-band preview. Press `Esc` to exit.
- **Polyline** (`CREATE_POLYLINE`): Multi-segment polyline updated live as you click vertices. Press `C` to close (`isClosed = 1`) or `Enter` / right-click to finish open.
- **Polygon** (`CREATE_POLYGON`): Regular polygon defined by center and radius.
- **Rectangle** (`CREATE_RECTANGLE`): Dedicated parametric rectangle (`Center`, `Width`, `Height`, `Rotation`), picked by two opposite corners.
- **Point** (`CREATE_POINT`): Dedicated 2D drafting/reference point marker (`×`), placed with a single click.
- **Layer** (`CREATE_LAYER2D`): Adds a new `Layer2D` on the active `Page2D` and opens its properties in the Properties Pane.
- **Circle** (`CREATE_CIRCLE`): Defined by center and radius.
- **Arc** (`CREATE_ARC`): Elliptical/circular CCW arc defined by center, start point, and end point.
- **Ellipse** (`CREATE_ELLIPSE`): Defined by center, major radius, and minor radius.
- **NURBS / Spline** (`CREATE_NURBS`): Smooth free-form curve with **Control Vertices** and **Fit Points** creation modes (press `C` to close, `Enter`/right-click to finish). Preserves continuous linetype dash phase along the curve.
- **Hatch** (`CREATE_HATCH`): Solid (default **35% opacity**) and patterned fills (`ANSI31`, `ANSI32`, `Cross`, `DiagCross`, `Horizontal`, `Vertical`, `Dots`). Supports both **Select Closed Entities** (with automatic island nesting; `Enter`/right-click commits) and **Pick Internal Point** (automatic closed face detection).
- **Grid 2D** (`CREATE_GRID2D`): Structural axis grid with spacing lists (e.g. `"5000, 5000, 6000"`), labels (`"A,B,C,D"` / `"1,2,3"`), configurable bubble radius/extension/sides, and 1-click placement. Grid intersections are snappable via **`SNAP2D_GRID_OBJECT`**.
- **Revision Cloud** (`CREATE_CLOUD`): Outward-normalized circular scallop arcs in **Rectangular**, **Polygonal**, or **Freehand** drag modes.
- **Text** (`CREATE_TEXT`): MSDF vector text anchored at a clicked point (Noto Sans). Type directly, `Enter` to commit.
- **Paragraph / Special Text** (`CREATE_SPECIALTEXT`): Multi-line word-wrapped text box — click anchor and width, then type inline (`Enter` = newline, `Ctrl+Enter` or `Esc` = commit). Optional 4-line border.
- **Table** (`CREATE_TABLE`): Engineering schedule/title-block grid with Tool Settings dimensions, header double rule, word-wrapped cells, and 1-click placement. Edit individual cell contents from the Properties Pane (`TableActiveRow`, `TableActiveCol`, `TableCellText`).
- **Dimension** (`CREATE_DIMENSION`): Linear (horizontal/vertical auto-inferred) and Aligned (`Shift`) dimensions with extension lines, chevron arrowheads, and live measurement labels.
- **Radius Dimension** (`CREATE_RADIUS`): Click a circle or arc (or pick center + circumference) and place the `"R <value>"` label.
- **Leader** (`CREATE_LEADER`): Separate annotation object — pick arrow tip and elbow/landing vertices, then press `Enter` or right-click to type the callout text (`Enter` commits).
- **Array** (`CREATE_ARRAY`): Parametric associative **Rectangular** or **Polar** array generator over the current selection. Re-edit rows, columns, spacing, counts, and angles live from the Properties Pane.
- **Create / Insert Asset 2D** (`CREATE_ASSET2D`, `INSERT_ASSET2D`): Bundle a selection into a reusable block definition and stamp scaled/rotated instances onto any `Page2D`.

## Modification Commands (2D General → Modify)
All edits run as atomic **Undo / Redo** transactions (`Ctrl+Z` / `Ctrl+Y`). Press `Delete` to remove selected objects (cascading through `Asset2D` instances).

- **Copy / Move** (`EDIT_COPY`, `EDIT_MOVE`): Two clicks define the displacement vector (Copy duplicates, Move edits in place).
- **Offset** (`EDIT_OFFSET`): Two clicks define offset distance and side (inside/outside for closed shapes, left/right for lines and polylines).
- **Mirror** (`EDIT_MIRROR`): Two clicks define the mirror axis line (creates mirrored copy).
- **Rotate** (`EDIT_ROTATE`): Three clicks — center, reference direction, target direction.
- **Scale** (`EDIT_SCALE`): Three clicks — base point, reference point, target point (scales in place).
- **Trim** (`EDIT_TRIM`): Click the portion of a line, polyline, rectangle, polygon, circle, or arc to remove against the selected cutting edges (or all geometry when nothing is selected). Hover shows an amber preview of the segment to be removed.
- **Extend** (`EDIT_EXTEND`): Click near the end of a line, open polyline, or arc to extend it to the nearest boundary edge. Hover shows an amber preview of the extension.
- **Fillet** (`EDIT_FILLET`): Click two lines to round their corner with a tangent arc (set `Radius (CU)` in the right-side Tool Settings pane; `0` joins at a sharp corner).
- **Chamfer** (`EDIT_CHAMFER`): Click two lines to bevel their corner (set `Dist 1 (CU)` and `Dist 2 (CU)` in the right-side Tool Settings pane; `0` joins at a sharp corner).
- **Stretch** (`EDIT_STRETCH`): Select a crossing window (drag or two clicks), then pick base and destination points to stretch enclosed vertices and NURBS control points (wholly enclosed objects move rigidly).
- **Explode** (`EDIT_EXPLODE`): Unpacks `Asset2D` instances and `Array2D` generators into independent objects, and explodes polylines, polygons, rectangles, hatches, NURBS curves, grids, revision clouds, tables, paragraphs, dimensions, and leaders into basic primitives.

## Direct Numerical Input & Status Coordinates
While any point-accepting 2D creation or transform tool is active (excluded: Trim, Extend, Fillet, Chamfer, literal text typing, and idle select), start typing directly to open a floating input pill beneath the cursor:
- **Start typing (`0-9`, `-`, `+`, `.`, `,`, `#`, `@`, `<`):** shows the pill immediately; hides on `Enter` or `Esc`.
- **Relative vs Absolute:** relative (`dX, dY`) by default once an anchor point is placed; absolute (`X, Y`) on the first point. Type `#` to force absolute or `@` to force relative.
- **Multi-slot & Polar:** press `,` to lock the current slot and advance (`X → Y`), `Tab` to switch slots, or `<` to enter Polar mode (`Length < Angle°`, CCW from `+X`).
- **Single-value shortcuts + `Enter`:**
  - **Line / Polyline / Dimension / RadiusDim / Leader / Move / Copy / Offset:** distance along cursor/ortho ray (respects `F8` Ortho).
  - **Circle / Polygon / Arc (step 1):** radius along cursor/ortho ray.
  - **Ellipse (step 1 / step 2):** `Rx` / `Ry`.
  - **Arc (step 2):** sweep end angle in degrees CCW from `+X`.
  - **Rectangle (step 1):** width (keeps cursor height).
  - **Rotate (step 1):** angle in degrees CCW (commits directly).
  - **Scale (step 1):** positive scale factor (commits directly).
- **Two-stage `Esc`:** first `Esc` clears typed numbers and restores cursor preview; second `Esc` cancels the active tool.
- **Bottom Status Bar:** continuously shows live cursor coordinates on the right (`X, Y` in `Page2D`; `X, Y, Z` in `Scene3D`).

## Snapping & Grid
- **`F3`:** Toggle master object snaps (End, Mid, Center, Quadrant, Intersection, Insertion, Perpendicular, Tangent, Nearest).
- **`F7`:** Toggle ambient grid display and grid snap.
- **`F8`:** Toggle Ortho direction lock.

## Layers, Data Tree & Styling Origins
Expand any `Page2D` node in the left Data Tree to browse organizing folders — **Layers**, **Lines**, **Polylines**, **Polygons**, **Rectangles**, **Points**, **Circles**, **Ellipses**, **Arcs**, **Texts**, **Dimensions**, **Leaders**, **Assets**, **Hatches**, **NURBS**, **Grids**, **Rev Clouds**, **Paragraphs**, **Tables**, and **Arrays**. Folders are collapsed by default so large drawings stay responsive; click a layer to edit its visibility, lock state, color, linetype, and print thickness, or click any object to select it.

Every 2D object stores its own **12-bit-per-channel RGBA color** (48-bit color + 16-bit metadata persisted in `.bha`), **Line Type**, and **Print Thickness**, plus a compact `propertyMode` origin selector per property: `ByUser`, `ByLayer`, `ByGenerator`, `ByPage2D`, or `ByFile`. Inherited properties always preserve the object's stored value on disk.

## Properties Pane
Select any 2D object, layer, or `Page2D` (or multiple objects) to inspect and live-edit coordinates, dimensions (`Width`, `Height`, `Radius`), rotation, text content/height/justification, dimension overrides, color, linetype, print thickness, thickness mode, and origin modes in the right-side Properties Pane.

## Planned (Roadmap)
- **Table & Layout Polish:** Interactive table cell-merge UI, indexed color palettes, and explicit draw order.
- **Intelligent 2D (P&ID / SLD):** Parametric Vessels, Heat Exchangers, Filters, Pumps, Air Coolers, Compressors, Pipes, and Instruments with embedded editable engineering parameters.
