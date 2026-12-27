"""Generate the .bha fixtures the save/load round-trip test loads.

    python validations/bha_roundtrip/make_fixtures.py

Writes into SampleFiles/ (gitignored). Re-run any time; every file is rewritten from scratch and
the content is deterministic, so a fixture regenerated on another machine is byte-comparable.

WHY THESE FIXTURES EXIST. The 2D object-model migration (2Drendering.md, "The 2D object model")
moves the nine Cad2D*RecordCPU types onto META_DATA and, later, into the arena. Its risk list names
the hazard plainly: that migration runs through the save/load
path, "where a defect corrupts user files silently rather than crashing". A drawing that still
LOOKS right after a reload is not evidence. These files plus check_roundtrip.py are the oracle
that says so. The identity half has since landed with these staying green throughout; the
residency half has not.

WHAT IS DELIBERATELY IN THEM. Each fixture targets a field step 3 touches:

  01_every_type        one of all nine 2D record types, so no type is migrated untested.
  02_asset_instance    the container/generator SPLIT. An asset member's parent is its
                       Asset2DInsert, not the Page2D it is drawn on, and the file stores only
                       ONE parent id -- the loader rebuilds the split from the stored parent's
                       TYPE. That reconstruction is the single most breakable thing in step 3,
                       because containerMemoryId and parentObjectId were exactly the two fields
                       that became memoryIDContainer and memoryIDGenerator.
  03_two_pages         two Page2D containers in one file, so a migration that loses track of
                       which page an object belongs to shows up as objects on the wrong sheet
                       rather than as a crash.
  04_edge_values       negative and very large coordinates, a 2-point and a many-point
                       polyline, a soft-deleted row, zero-valued fields that proto3 ELIDES
                       entirely, and non-ASCII text. Zero-elision matters: a field the encoder
                       omits and a field written as zero must decode identically.
  05_mixed_2d_3d       2D geometry beside a Scene3D container, so the 3D half is proven
                       untouched by a 2D-only migration.
  90_known_defect_*    NOT part of the suite -- a quarantined reproducer. See its own comment
                       and the README; RunRoundTrip.ps1 skips 90_ unless asked for it.

Fixtures are small on purpose. This harness answers "is it correct", not "is it fast" -- the
performance question already has its own numbers in 2Drendering.md.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bha   # noqa: E402

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SAMPLE_DIR = os.path.join(REPO_ROOT, "SampleFiles")

BLACK = 0xFF000000
RED = 0xFF0000FF
PAPER_MM = 2          # Cad2DPrintThicknessMode::PaperMM
SCREEN_PIXEL = 1      # Cad2DPrintThicknessMode::ScreenPixel


def rgba12_from_abgr8(abgr):
    r8 = (abgr >> 0) & 0xFF
    g8 = (abgr >> 8) & 0xFF
    b8 = (abgr >> 16) & 0xFF
    a8 = (abgr >> 24) & 0xFF
    return (((r8 << 4) | (r8 >> 4)) |
            (((g8 << 4) | (g8 >> 4)) << 12) |
            (((b8 << 4) | (b8 >> 4)) << 24) |
            (((a8 << 4) | (a8 >> 4)) << 36))


def abgr8_from_rgba12(rgba12):
    r8 = (rgba12 >> 4) & 0xFF
    g8 = (rgba12 >> 16) & 0xFF
    b8 = (rgba12 >> 28) & 0xFF
    a8 = (rgba12 >> 40) & 0xFF
    return r8 | (g8 << 8) | (b8 << 16) | (a8 << 24)


def pack_rgba12(r12, g12, b12, a12=4095, meta=0):
    return ((r12 & 0xFFF) | ((g12 & 0xFFF) << 12) |
            ((b12 & 0xFFF) << 24) | ((a12 & 0xFFF) << 36) |
            ((meta & 0xFFFF) << 48))


def page(name, width=841.0, height=594.0, active_layer_index=0):
    return {"name": name, "width_mm": width, "height_mm": height,
            "default_print_thickness": 0.25, "default_print_thickness_mode": PAPER_MM,
            "default_line_type": 0, "default_color_rgba12": rgba12_from_abgr8(BLACK),
            "active_layer_index": active_layer_index}


def line(x1, y1, x2, y2, weight=0.25, mode=PAPER_MM, color=BLACK,
         line_type=0, layer_index=0, property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(color) if color_rgba12 is None else color_rgba12
    c8 = color if color_rgba12 is None else abgr8_from_rgba12(color_rgba12)
    return {"x1": x1, "y1": y1, "x2": x2, "y2": y2,
            "line_weight": weight, "line_weight_mode": mode, "color_abgr": c8,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def polyline(points, weight=0.25, color=BLACK, line_type=0, layer_index=0, property_mode=0,
             is_closed=0):
    return {"points": [{"x": x, "y": y} for x, y in points],
            "line_weight": weight, "line_weight_mode": PAPER_MM, "color_abgr": color,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": rgba12_from_abgr8(color),
            "is_closed": 1 if is_closed else 0}


def polygon(cx, cy, radius, sides=6, rotation=45.0, color=BLACK,
            line_type=0, layer_index=0, property_mode=0):
    return {"line_segment_count": sides, "center_x": cx, "center_y": cy, "radius": radius,
            "rotation_degrees": rotation, "line_weight": 0.25,
            "line_weight_mode": PAPER_MM, "color_abgr": color,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": rgba12_from_abgr8(color)}


def rectangle(cx, cy, width, height, rotation=0.0, color=BLACK,
              line_type=0, layer_index=0, property_mode=0):
    return {"center_x": cx, "center_y": cy, "width": width, "height": height,
            "rotation_radians": rotation, "line_weight": 0.25,
            "line_weight_mode": PAPER_MM, "color_abgr": color,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": rgba12_from_abgr8(color)}


def rectangle_corners(x1, y1, x2, y2, rotation=0.0, color=BLACK,
                      line_type=0, layer_index=0, property_mode=0):
    return {"control_point_type": 1, "corner1_x": x1, "corner1_y": y1,
            "corner2_x": x2, "corner2_y": y2,
            "rotation_radians": rotation, "line_weight": 0.25,
            "line_weight_mode": PAPER_MM, "color_abgr": color,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": rgba12_from_abgr8(color)}


def point2d(x, y, size_px=5.0, color=BLACK, layer_index=0, property_mode=0):
    return {"x": x, "y": y, "size_px": size_px, "color_abgr": color,
            "layer_index": layer_index, "property_mode": property_mode,
            "color_rgba12": rgba12_from_abgr8(color)}


def circle(cx, cy, radius, color=BLACK, line_type=0, layer_index=0, property_mode=0):
    return {"center_x": cx, "center_y": cy, "radius": radius, "line_weight": 0.25,
            "line_weight_mode": PAPER_MM, "color_abgr": color,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": rgba12_from_abgr8(color)}


def ellipse(cx, cy, rx, ry, rotation=0.0, color=BLACK,
            line_type=0, layer_index=0, property_mode=0):
    return {"center_x": cx, "center_y": cy, "radius_x": rx, "radius_y": ry,
            "line_weight": 0.25, "line_weight_mode": PAPER_MM, "color_abgr": color,
            "rotation_radians": rotation, "line_type": line_type,
            "layer_index": layer_index, "property_mode": property_mode,
            "color_rgba12": rgba12_from_abgr8(color)}


def arc(cx, cy, rx, ry, sx, sy, ex, ey, rotation=0.0, color=BLACK,
        line_type=0, layer_index=0, property_mode=0):
    return {"center_x": cx, "center_y": cy, "radius_x": rx, "radius_y": ry,
            "start_x": sx, "start_y": sy, "end_x": ex, "end_y": ey, "line_weight": 0.25,
            "line_weight_mode": PAPER_MM, "color_abgr": color, "rotation_radians": rotation,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": rgba12_from_abgr8(color)}


def text(x, y, body, height=5.0, rotation=0.0, justification=0, color=BLACK,
         layer_index=0, property_mode=0):
    return {"x": x, "y": y, "text_height_cu": height, "rotation_radians": rotation,
            "color_abgr": color, "font": 0, "justification": justification,
            "x_offset_cu": 0.0, "y_offset_cu": 0.0, "text": body,
            "layer_index": layer_index, "property_mode": property_mode,
            "color_rgba12": rgba12_from_abgr8(color)}


def layer2d(name, layer_index=0, thickness=0.25, mode=PAPER_MM, line_type=0,
            color_rgba12=None, is_visible=1, is_locked=0):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"name": name, "layer_index": layer_index, "print_thickness": thickness,
            "print_thickness_mode": mode, "line_type": line_type,
            "color_rgba12": c12, "is_visible": is_visible, "is_locked": is_locked}


def dimension2d(kind, p1x, p1y, p2x, p2y, dim_x, dim_y, text_override="",
                thickness=0.25, mode=PAPER_MM, line_type=0, layer_index=0,
                property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"kind": kind, "p1_x": p1x, "p1_y": p1y, "p2_x": p2x, "p2_y": p2y,
            "dim_line_x": dim_x, "dim_line_y": dim_y,
            "text_height_cu": 3.5, "arrow_size_cu": 2.5, "text_override": text_override,
            "print_thickness": thickness, "print_thickness_mode": mode,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def leader2d(points, body, thickness=0.25, mode=PAPER_MM, line_type=0,
             layer_index=0, property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"points": [{"x": x, "y": y} for x, y in points], "text": body,
            "text_height_cu": 3.5, "arrow_size_cu": 2.5,
            "print_thickness": thickness, "print_thickness_mode": mode,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def hatch2d(loops, pattern=1, scale=1.0, angle_deg=0.0, ox=0.0, oy=0.0,
            layer_index=0, property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"loops": [{"points": [{"x": x, "y": y} for x, y in lp]} for lp in loops],
            "pattern": pattern, "pattern_scale": scale, "pattern_angle_deg": angle_deg,
            "origin_x": ox, "origin_y": oy, "print_thickness": 0.25,
            "print_thickness_mode": PAPER_MM, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def nurbs2d(cps, knots=(), degree=3, is_closed=0, line_type=0, layer_index=0,
            property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"control_points": [{"x": x, "y": y, "weight": w} for x, y, w in cps],
            "knots": list(knots), "degree": degree, "is_closed": 1 if is_closed else 0,
            "print_thickness": 0.25, "print_thickness_mode": PAPER_MM,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def grid2d(ox, oy, x_spacings, y_spacings, x_labels="A,B,C,D", y_labels="1,2,3",
           bubble_radius=400.0, extension=1200.0, text_height=350.0, bubble_sides=0x0F,
           line_type=4, layer_index=0, property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"origin_x": ox, "origin_y": oy, "rotation_radians": 0.0,
            "x_spacings": list(x_spacings), "y_spacings": list(y_spacings),
            "x_labels": x_labels, "y_labels": y_labels,
            "bubble_radius_cu": bubble_radius, "extension_cu": extension,
            "text_height_cu": text_height, "bubble_sides": bubble_sides,
            "print_thickness": 0.25, "print_thickness_mode": PAPER_MM,
            "line_type": line_type, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def revcloud2d(points, arc_length=15.0, bulge_ratio=0.5, is_closed=1, invert_bulge=0,
               layer_index=0, property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"points": [{"x": x, "y": y} for x, y in points],
            "arc_length_cu": arc_length, "bulge_ratio": bulge_ratio,
            "is_closed": 1 if is_closed else 0, "invert_bulge": 1 if invert_bulge else 0,
            "print_thickness": 0.25, "print_thickness_mode": PAPER_MM,
            "line_type": 0, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def table2d(x, y, rows, cols, col_widths, row_heights, cells, merges=(),
            header_rows=1, layer_index=0, property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"x": x, "y": y, "rotation_radians": 0.0, "row_count": rows, "col_count": cols,
            "default_col_width_cu": 30.0, "default_row_height_cu": 8.0,
            "text_height_cu": 3.5, "cell_padding_cu": 1.5,
            "header_row_count": header_rows, "table_flags": 0,
            "col_widths": list(col_widths), "row_heights": list(row_heights),
            "merges": [{"row": r, "col": c, "row_span": rs, "col_span": cs} for r, c, rs, cs in merges],
            "cells": list(cells), "print_thickness": 0.25, "print_thickness_mode": PAPER_MM,
            "line_type": 0, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def paragraph2d(x, y, body, box_width=60.0, text_height=3.5, show_border=1,
                layer_index=0, property_mode=0, color_rgba12=None):
    c12 = rgba12_from_abgr8(BLACK) if color_rgba12 is None else color_rgba12
    return {"x": x, "y": y, "text_height_cu": text_height, "rotation_radians": 0.0,
            "box_width_cu": box_width, "line_spacing_factor": 1.25, "border_padding_cu": 1.5,
            "font": 0, "justification": 0, "show_border": 1 if show_border else 0,
            "text_utf8": body, "print_thickness": 0.25, "print_thickness_mode": PAPER_MM,
            "line_type": 0, "layer_index": layer_index,
            "property_mode": property_mode, "color_rgba12": c12}


def array2d(kind=0, rows=2, cols=3, sx=25.0, sy=25.0, angle_deg=0.0,
            polar_count=6, cx=0.0, cy=0.0, total_deg=360.0, step_deg=60.0,
            use_step=0, rotate_items=1, proto_count=1, cent_x=0.0, cent_y=0.0):
    return {"array_kind": kind, "rows": rows, "cols": cols,
            "spacing_x_cu": sx, "spacing_y_cu": sy, "angle_deg": angle_deg,
            "polar_count": polar_count, "polar_center_x_cu": cx, "polar_center_y_cu": cy,
            "polar_total_angle_deg": total_deg, "polar_step_angle_deg": step_deg,
            "polar_use_step_angle": use_step, "polar_rotate_items": rotate_items,
            "prototype_count": proto_count,
            "prototype_centroid_x_cu": cent_x, "prototype_centroid_y_cu": cent_y}


# -------------------------------------------------------------------------------------------
# 01 -- one of every 2D record type, on a single page.
# -------------------------------------------------------------------------------------------

def fixture_every_type():
    true_12bit = pack_rgba12(0x123, 0xABC, 0xDEF, 0xFFF, 0)
    return [
        (1, None, "Page2D", page("Every Type", active_layer_index=1)),
        (11, 1, "Layer2D", layer2d("Hidden Layer", layer_index=1, thickness=0.35,
                                   line_type=1, color_rgba12=true_12bit, is_visible=1, is_locked=0)),
        (2, 1, "Line2D", line(0.0, 0.0, 100.0, 50.0, line_type=2, layer_index=1,
                              property_mode=(1 | (1 << 3) | (1 << 6)), color_rgba12=true_12bit)),
        (3, 1, "Polyline2D", polyline([(0.0, 0.0), (50.0, 25.0), (100.0, 0.0), (150.0, 40.0)])),
        (14, 1, "Polyline2D", polyline([(10.0, 10.0), (60.0, 10.0), (40.0, 55.0)],
                                       layer_index=1, is_closed=1)),
        (4, 1, "Polygon2D", polygon(200.0, 100.0, 40.0, sides=6)),
        (5, 1, "Circle2D", circle(300.0, 100.0, 25.0)),
        (6, 1, "Ellipse2D", ellipse(400.0, 100.0, 50.0, 25.0, rotation=0.7853981633974483)),
        (7, 1, "Arc2D", arc(500.0, 100.0, 30.0, 30.0, 530.0, 100.0, 500.0, 130.0)),
        (8, 1, "Text2D", text(0.0, 200.0, "Every Type Fixture")),
        (9, 1, "Rectangle2D", rectangle(120.0, 220.0, 80.0, 40.0, rotation=0.25)),
        (24, 1, "Rectangle2D", rectangle_corners(15.0, 260.0, 95.0, 310.0, rotation=0.1)),
        (10, 1, "Point2D", point2d(240.0, 220.0, size_px=6.0)),
        (12, 1, "Dimension2D", dimension2d(2, 0.0, 0.0, 100.0, 50.0, 50.0, 75.0, text_override="111.8")),
        (13, 1, "Leader2D", leader2d([(100.0, 50.0), (130.0, 80.0), (160.0, 80.0)], "Note A")),
        (15, 1, "Hatch2D", hatch2d([[(0.0, 0.0), (40.0, 0.0), (40.0, 30.0), (0.0, 30.0)],
                                    [(10.0, 10.0), (10.0, 20.0), (20.0, 20.0), (20.0, 10.0)]],
                                   pattern=1, scale=1.5, angle_deg=45.0, ox=0.0, oy=0.0)),
        (16, 1, "Nurbs2D", nurbs2d([(0.0, 0.0, 1.0), (20.0, 40.0, 1.0),
                                    (60.0, 40.0, 1.5), (80.0, 0.0, 1.0)],
                                   knots=[0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 1.0],
                                   degree=3, is_closed=0)),
        (17, 1, "Grid2D", grid2d(100.0, -50.0, [5000.0, 5000.0, 6000.0], [5000.0, 5000.0])),
        (18, 1, "RevCloud2D", revcloud2d([(200.0, 200.0), (280.0, 200.0), (280.0, 250.0), (200.0, 250.0)])),
        (19, 1, "Table2D", table2d(320.0, 260.0, 2, 2, [30.0, 40.0], [8.0, 10.0],
                                   ["Item", "Qty", "Bolt", "12"],
                                   merges=[(0, 0, 1, 1)])),
        (20, 1, "Paragraph2D", paragraph2d(420.0, 260.0, "Line 1\nLine 2 wrapped note.")),
        (21, 1, "Array2D", array2d(kind=0, rows=2, cols=3, sx=25.0, sy=20.0,
                                   proto_count=1, cent_x=500.0, cent_y=300.0)),
        (22, 21, "Circle2D", circle(500.0, 300.0, 4.0)),
        (23, 21, "Circle2D", circle(525.0, 300.0, 4.0)),
    ]


# -------------------------------------------------------------------------------------------
# 02 -- the container/generator split, which is what step 3 is most likely to break.
#
# Row 2 is the hidden MASTER definition; its members (4, 5) hang off the DEFINITION.
# Rows 6, 7 are a placed instance's members and hang off the INSERT (3), NOT off the page.
# Row 8 is an ordinary page object, so both linkages exist side by side in one file.
# -------------------------------------------------------------------------------------------

def fixture_asset_instance():
    return [
        (1, None, "Page2D", page("Asset Instance")),
        # Definitions are TAB-level and carry no parent: BuildRowsFromTab writes
        # `row.parentId = 0; // Definitions are tab-level; no page owns them.`, and the master
        # members below hang off the definition rather than off any page. Giving this row the
        # page as its parent is what an earlier version of this fixture did, and the round trip
        # correctly reported the parent coming back as None.
        (2, None, "Asset2DDefinition", {"asset_number": 1, "base_x": 10.0, "base_y": 10.0}),
        (3, 1, "Asset2DInsert", {"definition_id": 2, "x": 300.0, "y": 200.0,
                                 "scale_x": 2.0, "scale_y": -1.0, "rotation_degrees": 30.0}),
        (4, 2, "Line2D", line(0.0, 0.0, 20.0, 0.0)),        # master member
        (5, 2, "Circle2D", circle(10.0, 10.0, 5.0)),        # master member
        (6, 3, "Line2D", line(300.0, 200.0, 340.0, 200.0)),  # placed member
        (7, 3, "Circle2D", circle(320.0, 190.0, 10.0)),      # placed member
        (8, 1, "Line2D", line(0.0, 400.0, 100.0, 400.0, color=RED)),  # plain page object
    ]


# -------------------------------------------------------------------------------------------
# 03 -- two containers, so page membership is provable rather than assumed.
# -------------------------------------------------------------------------------------------

def fixture_two_pages():
    return [
        (1, None, "Page2D", page("Sheet One", 841.0, 594.0)),
        (2, None, "Page2D", page("Sheet Two", 420.0, 297.0)),
        (3, 1, "Line2D", line(0.0, 0.0, 10.0, 10.0)),
        (4, 1, "Circle2D", circle(50.0, 50.0, 5.0)),
        (5, 2, "Line2D", line(0.0, 0.0, 20.0, 20.0, color=RED)),
        (6, 2, "Text2D", text(10.0, 10.0, "Sheet Two")),
        (7, 2, "Polyline2D", polyline([(0.0, 0.0), (5.0, 5.0), (10.0, 0.0)])),
    ]


# -------------------------------------------------------------------------------------------
# 04 -- values chosen to break a careless migration rather than to look like a drawing.
# -------------------------------------------------------------------------------------------

def fixture_edge_values():
    return [
        (1, None, "Page2D", page("Edge Values")),
        # All-zero line: proto3 elides EVERY field, so the payload blob is empty. A decoder that
        # treats "no fields" as "no record" loses this row silently.
        (2, 1, "Line2D", {"x1": 0.0, "y1": 0.0, "x2": 0.0, "y2": 0.0, "line_weight": 0.0,
                          "line_weight_mode": 0, "color_abgr": 0}),
        # Large-magnitude and negative coordinates: CPU side is double, GPU side is float32,
        # so this is where a migration that narrows a field shows up.
        (3, 1, "Line2D", line(-1234567.891, -9876543.21, 1234567.891, 9876543.21)),
        (4, 1, "Circle2D", circle(-500.5, -250.25, 0.001)),
        # Minimum-length and long polylines.
        (5, 1, "Polyline2D", polyline([(0.0, 0.0), (1.0, 1.0)])),
        (6, 1, "Polyline2D", polyline([(float(i), float(i * i % 97)) for i in range(64)])),
        # Non-ASCII, in the one type with a heap member. (The EMPTY string is fixture 90 --
        # the application's save path skips empty text, so it is not a round-trip case.)
        (8, 1, "Text2D", text(10.0, 10.0, "अभियान विश्वकर्मा — 2D")),
        # A soft-deleted row. The loader filters lifecycle_state != 0, so this must NOT come
        # back as live geometry, and a re-save must not resurrect it either.
        (9, 1, "Line2D", line(1.0, 1.0, 2.0, 2.0), 1, 1),
        # Non-default enum and a fully saturated colour.
        (10, 1, "Line2D", line(5.0, 5.0, 6.0, 6.0, weight=3.5, mode=SCREEN_PIXEL,
                               color=0xFFFFFFFF)),
        # Polygon at the clamp boundaries the renderer applies (3 and 16 segments).
        (11, 1, "Polygon2D", polygon(100.0, 100.0, 10.0, sides=3, rotation=0.0)),
        (12, 1, "Polygon2D", polygon(200.0, 100.0, 10.0, sides=16, rotation=359.9)),
    ]


# -------------------------------------------------------------------------------------------
# 05 -- 2D beside a Scene3D container, so a 2D-only migration is provably 2D-only.
# -------------------------------------------------------------------------------------------

def fixture_mixed_2d_3d():
    return [
        (1, None, "Scene3D", {"name": "Model"}),
        (2, None, "Page2D", page("Drawing")),
        (3, None, "Folder", {"name": "Documents", "short_code": "DOC"}),
        (4, 2, "Line2D", line(0.0, 0.0, 100.0, 0.0)),
        (5, 2, "Text2D", text(0.0, 10.0, "Plan")),
        (6, 2, "Arc2D", arc(50.0, 50.0, 20.0, 20.0, 70.0, 50.0, 50.0, 70.0)),
    ]


# -------------------------------------------------------------------------------------------
# 90 -- KNOWN DEFECT REPRODUCER, not part of the round-trip suite. See the README.
#
# DecodeText2D ends `return !text.text.empty();`, so ONE Text2D row carrying an empty string
# makes LoadBhaIntoTab fail outright and the whole project file becomes unopenable. The save
# path already takes the opposite view -- BuildRowsFromTab skips empty text rather than failing
# -- so the two halves disagree about the same degenerate record.
#
# Not reachable from this application's own save today, which is why it is quarantined here
# rather than left failing in fixture 04: nothing the app writes can contain such a row. It is
# still worth keeping, because the response is disproportionate (one bad row costs the entire
# file) and because a third-party writer or a future import path could produce one.
# -------------------------------------------------------------------------------------------

def fixture_empty_text():
    return [
        (1, None, "Page2D", page("Empty Text")),
        (2, 1, "Line2D", line(0.0, 0.0, 10.0, 10.0)),
        (3, 1, "Text2D", text(0.0, 0.0, "")),
    ]


FIXTURES = [
    ("01_every_type.bha", fixture_every_type),
    ("02_asset_instance.bha", fixture_asset_instance),
    ("03_two_pages.bha", fixture_two_pages),
    ("04_edge_values.bha", fixture_edge_values),
    ("05_mixed_2d_3d.bha", fixture_mixed_2d_3d),
    ("90_known_defect_empty_text.bha", fixture_empty_text),
]


def main():
    if not os.path.isdir(SAMPLE_DIR):
        os.makedirs(SAMPLE_DIR)
    for name, build in FIXTURES:
        path = os.path.join(SAMPLE_DIR, name)
        rows = build()
        bha.write(path, rows)
        readback = bha.read(path)
        assert len(readback) == len(rows), "%s: wrote %d rows, read %d" % (
            name, len(rows), len(readback))
        live = sum(1 for row in readback.values() if row.lifecycle_state == 0)
        print("%-24s %2d rows (%d live)  %6d bytes" % (
            name, len(rows), live, os.path.getsize(path)))
    print("\nFixtures in %s" % SAMPLE_DIR)


if __name__ == "__main__":
    main()
