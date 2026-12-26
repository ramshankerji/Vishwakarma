---
title: "2D Drawings"
weight: 20000
layout: "section"
---
Here we deal with 2D Drawings. 2D drawings have traditionally been just a digital version of a sheet of paper, and subsequently many disciplines developed conventions to encode domain-specific information through their own practices.

In Vishwakarma, every `Page2D` is an infinite GPU-accelerated parametric CAD surface (`1.0` ComputerUnit = `1 mm`, lower-left origin). Strokes and curves are rendered analytically so lines, circles, arcs, and ellipses stay crisp at any zoom level with true lineweights (model-space, screen-space, and paper-space mm).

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
- **Polyline** (`CREATE_POLYLINE`): Multi-segment polyline updated live as you click vertices.
- **Polygon** (`CREATE_POLYGON`): Regular polygon defined by center and radius.
- **Rectangle** (`CREATE_RECTANGLE`): Dedicated parametric rectangle (`Center`, `Width`, `Height`, `Rotation`), picked by two opposite corners.
- **Point** (`CREATE_POINT`): Dedicated 2D drafting/reference point marker (`×`), placed with a single click.
- **Circle** (`CREATE_CIRCLE`): Defined by center and radius.
- **Arc** (`CREATE_ARC`): Elliptical/circular CCW arc defined by center, start point, and end point.
- **Ellipse** (`CREATE_ELLIPSE`): Defined by center, major radius, and minor radius.
- **Text** (`CREATE_TEXT`): MSDF vector text anchored at a clicked point (Noto Sans). Type directly, `Enter` to commit.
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
- **Explode** (`EDIT_EXPLODE`): Unpacks `Asset2D` instances into independent objects, and explodes standalone polylines, polygons, and rectangles into individual `Line2D` segments.

## Snapping & Grid
- **`F3`:** Toggle master object snaps (End, Mid, Center, Quadrant, Intersection, Insertion, Perpendicular, Tangent, Nearest).
- **`F7`:** Toggle ambient grid display and grid snap.
- **`F8`:** Toggle Ortho direction lock.

## Properties Pane
Select any 2D object (or multiple objects) to inspect and live-edit coordinates, dimensions (`Width`, `Height`, `Radius`), rotation, text content/height/justification, color, lineweight, and lineweight mode in the right-side Properties Pane.

## Planned (Roadmap)
- **Engineering Annotation:** Dimensions, Leaders, Radii, and Special Text / Paragraphs.
- **Styling & Structure:** Linetypes (dashed/centre/hidden), Layers, explicit draw order, and Tables.
- **Advanced Geometry & Modify:** NURBS splines, Hatches / solid fills, Revision Clouds, Arrays, 2D Grids, Fillet, Chamfer, and Stretch.
- **Intelligent 2D (P&ID / SLD):** Parametric Vessels, Heat Exchangers, Filters, Pumps, Air Coolers, Compressors, Pipes, and Instruments with embedded editable engineering parameters.
