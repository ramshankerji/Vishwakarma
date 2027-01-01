# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
""".dxf importer — high-throughput streaming binary-POD Vishwakarma extension.

Zero protobuf runtime, zero whole-drawing RAM buffering:
  - Receives unframed raw file bytes over stdin (4 MiB chunks) from the host's
    concurrent sender thread.
  - Parses TABLES and BLOCKS, then streams ENTITIES straight into packed C POD
    staging buffers (vishwakarma_api.HostChannel) on the fly while maintaining
    a 4-float running bounding box.
  - Sends layers + a 16-byte RecenterOffset frame at EOF; the C++ host applies
    the recenter translation inline during World2D arena materialization.
"""

from __future__ import annotations

import math
import re
import sys
import traceback
from collections import Counter
from typing import Dict, List, Optional, Tuple

import vishwakarma_api as vk
import InteroperabilityWithDXFFile as dxf

ARC_TESSELLATION_STEP = math.pi / 18.0  # 10 degrees per segment on bulge arcs
MIN_SEGMENT_LENGTH = 1e-9
FALLBACK_TEXT_HEIGHT = 2.5

DEGENERATE_SCALE_TOL = 1e-9
MAX_BLOCK_RECURSION_DEPTH = 16
MAX_ARRAY_CELLS = 100_000

JUSTIFY_GRID = ((0, 1, 2),
                (3, 4, 5),
                (6, 7, 8))

PROP_BY_USER = 0
PROP_BY_LAYER = 1

THICKNESS_MODEL_CU = 0
THICKNESS_SCREEN_PX = 1
THICKNESS_PAPER_MM = 2

LT_SOLID = 0
LT_DASHED = 1
LT_CENTER = 2
LT_HIDDEN = 3
LT_DASHDOT = 4
LT_DOTTED = 5
LT_PHANTOM = 6

HATCH_SOLID = 0
HATCH_ANSI31 = 1
HATCH_ANSI32 = 2
HATCH_CROSS = 3
HATCH_DIAGCROSS = 4
HATCH_HORIZONTAL = 5
HATCH_VERTICAL = 6
HATCH_DOTS = 7

DIM_LINEAR_HORIZONTAL = 0
DIM_LINEAR_VERTICAL = 1
DIM_ALIGNED = 2
DIM_RADIUS = 3

COLOR_BLACK_ABGR = 0xFF000000

Style4 = vk.Style4


# ---------------------------------------------------------------------------
# Autodesk AutoCAD 256-Color ACI Palette + TrueColor -> ABGR (0xAABBGGRR)
# ---------------------------------------------------------------------------

def _rgb_to_abgr(r: int, g: int, b: int) -> int:
    return 0xFF000000 | ((b & 0xFF) << 16) | ((g & 0xFF) << 8) | (r & 0xFF)


def _build_aci_abgr_table() -> Tuple[int, ...]:
    table = [COLOR_BLACK_ABGR] * 256
    base_1_9 = (
        (255, 0, 0),      # 1: Red
        (255, 255, 0),    # 2: Yellow
        (0, 255, 0),      # 3: Green
        (0, 255, 255),    # 4: Cyan
        (0, 0, 255),      # 5: Blue
        (255, 0, 255),    # 6: Magenta
        (0, 0, 0),        # 7: White/Black (crisp black on light Page2D canvas)
        (128, 128, 128),  # 8: Dark gray
        (192, 192, 192),  # 9: Light gray
    )
    for idx, (r, g, b) in enumerate(base_1_9, start=1):
        table[idx] = _rgb_to_abgr(r, g, b)

    hues: List[Tuple[float, float, float]] = []
    for k in range(4):
        hues.append((1.0, k * 0.25, 0.0))
    for k in range(4):
        hues.append((1.0 - k * 0.25, 1.0, 0.0))
    for k in range(4):
        hues.append((0.0, 1.0, k * 0.25))
    for k in range(4):
        hues.append((0.0, 1.0 - k * 0.25, 1.0))
    for k in range(4):
        hues.append((k * 0.25, 0.0, 1.0))
    for k in range(4):
        hues.append((1.0, 0.0, 1.0 - k * 0.25))

    values = (255, 204, 153, 127, 76)
    for h_idx, (hr, hg, hb) in enumerate(hues):
        base = 10 + h_idx * 10
        for v_idx, v in enumerate(values):
            table[base + v_idx * 2] = _rgb_to_abgr(
                int(round(hr * v)), int(round(hg * v)), int(round(hb * v)))
            table[base + v_idx * 2 + 1] = _rgb_to_abgr(
                int(round((hr * 0.5 + 0.5) * v)),
                int(round((hg * 0.5 + 0.5) * v)),
                int(round((hb * 0.5 + 0.5) * v)))

    grays = (
        (51, 51, 51), (91, 91, 91), (132, 132, 132),
        (173, 173, 173), (214, 214, 214), (255, 255, 255),
    )
    for idx, (r, g, b) in enumerate(grays, start=250):
        table[idx] = _rgb_to_abgr(r, g, b)
    return tuple(table)


ACI_ABGR = _build_aci_abgr_table()


def aci_to_abgr(aci: int) -> int:
    idx = abs(aci)
    return ACI_ABGR[idx] if 1 <= idx <= 255 else COLOR_BLACK_ABGR


def true_color_to_abgr(rgb24: int) -> int:
    return _rgb_to_abgr((rgb24 >> 16) & 0xFF, (rgb24 >> 8) & 0xFF, rgb24 & 0xFF)


def map_linetype(name: str) -> int:
    upper = name.strip().upper()
    if not upper or upper in ('CONTINUOUS', 'BYLAYER', 'BYBLOCK'):
        return LT_SOLID
    if 'PHANTOM' in upper:
        return LT_PHANTOM
    if 'CENTER' in upper:
        return LT_CENTER
    if 'DASHDOT' in upper or 'DIVIDE' in upper or 'LINE_DOT' in upper or 'DASH_DOT' in upper:
        return LT_DASHDOT
    if 'HIDDEN' in upper:
        return LT_HIDDEN
    if 'DASH' in upper:
        return LT_DASHED
    if 'DOT' in upper:
        return LT_DOTTED
    return LT_SOLID


def map_lineweight(lw_hundredths_mm: int) -> Tuple[float, int]:
    if lw_hundredths_mm > 0:
        return max(0.05, min(5.0, lw_hundredths_mm / 100.0)), THICKNESS_PAPER_MM
    return 1.0, THICKNESS_SCREEN_PX


def map_hatch_pattern(name: str, solid_fill: bool) -> int:
    upper = name.strip().upper()
    if solid_fill or upper == 'SOLID':
        return HATCH_SOLID
    if upper == 'ANSI31':
        return HATCH_ANSI31
    if upper == 'ANSI32':
        return HATCH_ANSI32
    if upper in ('ANSI37', 'NET', 'CROSS', 'SQUARE', 'GRID'):
        return HATCH_CROSS
    if upper in ('ANSI38', 'DIAGCROSS', 'AR-B816', 'AR-BRSTD', 'CLAY'):
        return HATCH_DIAGCROSS
    if upper in ('LINE', '_USER', 'HORIZ', 'HORIZONTAL', 'DASH'):
        return HATCH_HORIZONTAL
    if upper in ('VERT', 'VERTICAL'):
        return HATCH_VERTICAL
    if upper in ('DOTS', 'AR-CONC', 'AR-SAND', 'EARTH', 'GRAVEL'):
        return HATCH_DOTS
    return HATCH_ANSI31


def pack_property_mode(color_src: int, lt_src: int, lw_src: int) -> int:
    return (color_src & 7) | ((lt_src & 7) << 3) | ((lw_src & 7) << 6)


# ---------------------------------------------------------------------------
# Layer Registry + Cached Pre-Packed Style4 Resolver
# ---------------------------------------------------------------------------

class LayerRegistry:
    """Assigns non-zero worker layer keys and caches prepacked Style4 tuples."""

    def __init__(self, doc: dxf.DxfDocument):
        self.doc = doc
        self.key_by_name: Dict[str, int] = {}
        self.color_by_name: Dict[str, int] = {}
        self.hidden_names: set = set()
        self.records: List[Tuple[int, str, int, int, float, int, bool, bool]] = []
        self._style_cache: Dict[tuple, Style4] = {}
        self._next_key = 1
        self.sync_from_doc()

    def sync_from_doc(self) -> None:
        for name, layer in self.doc.layers.items():
            if name not in self.key_by_name:
                self._register_layer(name, layer)
        if '0' not in self.key_by_name:
            self._register_layer('0', dxf.Layer(name='0'))

    def _register_layer(self, name: str, layer: Optional[dxf.Layer]) -> int:
        if name in self.key_by_name:
            return self.key_by_name[name]
        key = self._next_key
        self._next_key += 1
        if layer is None:
            color_abgr = COLOR_BLACK_ABGR
            lt = LT_SOLID
            thick, thick_mode = 1.0, THICKNESS_SCREEN_PX
            visible = (name != '*ADSK_CONSTRAINTS')
            locked = False
        else:
            color_abgr = true_color_to_abgr(layer.true_color) if layer.true_color is not None else aci_to_abgr(layer.color)
            lt = map_linetype(layer.linetype)
            thick, thick_mode = map_lineweight(layer.lineweight)
            visible = (not layer.is_off) and (not layer.is_frozen) and (name != '*ADSK_CONSTRAINTS')
            locked = layer.is_locked

        self.key_by_name[name] = key
        self.color_by_name[name] = color_abgr
        if not visible:
            self.hidden_names.add(name)
        self.records.append((key, name[:63], color_abgr, lt, thick, thick_mode, visible, locked))
        return key

    def ensure(self, name: str) -> int:
        clean = name or '0'
        key = self.key_by_name.get(clean)
        if key is not None:
            return key
        return self._register_layer(clean, self.doc.layers.get(clean))

    def resolve_style(self, entity: dxf.Entity,
                      inherited_layer: str = '',
                      byblock_color: Optional[int] = None) -> Style4:
        ckey = (entity.layer, entity.color, entity.true_color, entity.linetype,
                entity.lineweight, inherited_layer, byblock_color)
        cached = self._style_cache.get(ckey)
        if cached is not None:
            return cached

        eff_layer = inherited_layer if (entity.layer == '0' and inherited_layer) else (entity.layer or '0')
        layer_key = self.ensure(eff_layer)

        if entity.true_color is not None:
            color_abgr = true_color_to_abgr(entity.true_color)
            color_src = PROP_BY_USER
        elif entity.color == 256:
            color_abgr = self.color_by_name.get(eff_layer, COLOR_BLACK_ABGR)
            color_src = PROP_BY_LAYER
        elif entity.color == 0:
            if byblock_color is not None:
                color_abgr = byblock_color
                color_src = PROP_BY_USER
            else:
                color_abgr = self.color_by_name.get(eff_layer, COLOR_BLACK_ABGR)
                color_src = PROP_BY_LAYER
        else:
            color_abgr = aci_to_abgr(entity.color)
            color_src = PROP_BY_USER

        lt_name = entity.linetype.strip().lower()
        if not lt_name or lt_name in ('bylayer', 'byblock'):
            lt_val = LT_SOLID
            lt_src = PROP_BY_LAYER
        else:
            lt_val = map_linetype(entity.linetype)
            lt_src = PROP_BY_USER

        if entity.lineweight in (-1, -2):
            thick, thick_mode = 1.0, THICKNESS_SCREEN_PX
            lw_src = PROP_BY_LAYER
        else:
            thick, thick_mode = map_lineweight(entity.lineweight)
            lw_src = PROP_BY_USER

        prop_mode = pack_property_mode(color_src, lt_src, lw_src)
        flags = vk.pack_style_flags(prop_mode, lt_val, thick_mode, has_color=True, has_style=True)
        res: Style4 = (color_abgr, layer_key, flags, thick)
        if len(self._style_cache) < 32768:
            self._style_cache[ckey] = res
        return res

    def explicit_insert_color(self, entity: dxf.Entity,
                              inherited_byblock: Optional[int] = None) -> Optional[int]:
        if entity.true_color is not None:
            return true_color_to_abgr(entity.true_color)
        if entity.color == 0:
            return inherited_byblock
        if entity.color == 256:
            return None
        return aci_to_abgr(entity.color)


# ---------------------------------------------------------------------------
# Text cleanup & wrapping
# ---------------------------------------------------------------------------

_MTEXT_UNICODE_RE = re.compile(r'\\U\+([0-9A-Fa-f]{4})')
_MTEXT_CONTROL_RE = re.compile(r'\\[ACFHPQTWacfhpqtw][^;\\{}]*;')
_MTEXT_STACK_RE = re.compile(r'\\S([^;]*);')
_MTEXT_SINGLE_RE = re.compile(r'\\[LlOoKkNX~]')
_TEXT_SPECIAL_RE = re.compile(r'%%(.)')

_TEXT_SPECIAL = {'d': '°', 'D': '°', 'p': '±', 'P': '±', 'c': 'Ø', 'C': 'Ø', '%': '%'}


def decode_text_specials(value: str) -> str:
    if '%%' not in value:
        return value
    return _TEXT_SPECIAL_RE.sub(lambda m: _TEXT_SPECIAL.get(m.group(1), ''), value)


def _wrap_text_line(line: str, max_chars: int) -> List[str]:
    if max_chars <= 0 or len(line) <= max_chars:
        return [line]
    words = line.split(' ')
    out: List[str] = []
    cur = ''
    for w in words:
        if not cur:
            cur = w
        elif len(cur) + 1 + len(w) <= max_chars:
            cur = cur + ' ' + w
        else:
            out.append(cur)
            cur = w
    if cur:
        out.append(cur)
    return out or [line]


def mtext_to_lines(value: str, max_chars: int = 0) -> List[str]:
    value = value.replace('\\\\', '\x01').replace('\\{', '\x02').replace('\\}', '\x03')
    value = value.replace('\\P', '\n').replace('^I', '    ')
    value = _MTEXT_UNICODE_RE.sub(lambda m: chr(int(m.group(1), 16)), value)
    value = _MTEXT_CONTROL_RE.sub('', value)
    value = _MTEXT_STACK_RE.sub(lambda m: m.group(1).replace('^', '/').replace('#', '/'), value)
    value = _MTEXT_SINGLE_RE.sub(lambda m: ' ' if m.group(0) == '\\~' else '', value)
    value = value.replace('{', '').replace('}', '')
    value = value.replace('\x01', '\\').replace('\x02', '{').replace('\x03', '}')
    value = decode_text_specials(value)
    lines: List[str] = []
    for raw_line in value.split('\n'):
        clean = raw_line.rstrip()
        if max_chars > 0 and len(clean) > max_chars:
            lines.extend(_wrap_text_line(clean, max_chars))
        else:
            lines.append(clean)
    return lines


def mtext_plain_text(value: str) -> str:
    return ' '.join(line.strip() for line in mtext_to_lines(value) if line.strip())


# ---------------------------------------------------------------------------
# Geometry helpers
# ---------------------------------------------------------------------------

def tessellate_bulge(x1, y1, x2, y2, bulge):
    chord = math.hypot(x2 - x1, y2 - y1)
    sweep = 4.0 * math.atan(bulge)
    if chord < MIN_SEGMENT_LENGTH or abs(sweep) < 1e-6:
        yield (x1, y1, x2, y2)
        return
    radius = chord / (2.0 * math.sin(abs(sweep) / 2.0))
    center_offset = (chord / 2.0) / math.tan(sweep / 2.0)
    mid_x, mid_y = (x1 + x2) * 0.5, (y1 + y2) * 0.5
    normal_x, normal_y = -(y2 - y1) / chord, (x2 - x1) / chord
    center_x = mid_x + normal_x * center_offset
    center_y = mid_y + normal_y * center_offset

    start_angle = math.atan2(y1 - center_y, x1 - center_x)
    steps = max(2, min(180, math.ceil(abs(sweep) / ARC_TESSELLATION_STEP)))
    prev_x, prev_y = x1, y1
    for step in range(1, steps + 1):
        if step == steps:
            next_x, next_y = x2, y2
        else:
            angle = start_angle + sweep * step / steps
            next_x = center_x + radius * math.cos(angle)
            next_y = center_y + radius * math.sin(angle)
        yield (prev_x, prev_y, next_x, next_y)
        prev_x, prev_y = next_x, next_y


def polyline_to_vertices(vertices, closed):
    points = list(vertices)
    if len(points) < 2:
        return [], False
    # Fast path: no bulge on any vertex (common case).
    if all(b == 0.0 for _, _, b in points):
        out = []
        for x, y, _ in points:
            if not out or math.hypot(x - out[-1][0], y - out[-1][1]) >= MIN_SEGMENT_LENGTH:
                out.append((x, y))
        if closed and len(out) >= 2 and math.hypot(out[-1][0] - out[0][0], out[-1][1] - out[0][1]) < MIN_SEGMENT_LENGTH:
            out.pop()
        if len(out) < 2:
            return [], False
        return out, bool(closed and len(out) >= 3)

    edges = list(zip(points, points[1:]))
    if closed:
        edges.append((points[-1], points[0]))
    out = []
    for (x1, y1, bulge), (x2, y2, _) in edges:
        for sx1, sy1, sx2, sy2 in tessellate_bulge(x1, y1, x2, y2, bulge):
            if math.hypot(sx2 - sx1, sy2 - sy1) < MIN_SEGMENT_LENGTH:
                continue
            if not out:
                out.append((sx1, sy1))
            elif math.hypot(sx1 - out[-1][0], sy1 - out[-1][1]) >= MIN_SEGMENT_LENGTH:
                out.append((sx1, sy1))
            out.append((sx2, sy2))
    if closed and len(out) >= 2 and math.hypot(out[-1][0] - out[0][0], out[-1][1] - out[0][1]) < MIN_SEGMENT_LENGTH:
        out.pop()
    if len(out) < 2:
        return [], False
    return out, bool(closed and len(out) >= 3)


def text_justification(halign: int, valign: int) -> int:
    if halign == 4:
        return JUSTIFY_GRID[1][1]
    if halign in (3, 5):
        return JUSTIFY_GRID[2][1]
    row = 0 if valign == 3 else (1 if valign == 2 else 2)
    col = 2 if halign == 2 else (1 if halign == 1 else 0)
    return JUSTIFY_GRID[row][col]


def format_measurement(value: float) -> str:
    text = f'{value:.2f}'.rstrip('0').rstrip('.')
    return text if text else '0'


def _style_float(dim_style, code, default):
    if dim_style is None:
        return default
    try:
        value = float(dim_style.overrides.get(code, ''))
    except ValueError:
        return default
    return value if math.isfinite(value) and value > 0.0 else default


# ---------------------------------------------------------------------------
# GeometryBag (used ONLY for small block definitions & *D dimension blocks)
# ---------------------------------------------------------------------------

class GeometryBag:
    __slots__ = (
        'lines', 'texts', 'polygons', 'polylines',
        'circles', 'arcs', 'ellipses', 'points',
        'leaders', 'hatches', 'nurbs', 'dimensions',
    )

    def __init__(self):
        self.lines = []
        self.texts = []
        self.polygons = []
        self.polylines = []
        self.circles = []
        self.arcs = []
        self.ellipses = []
        self.points = []
        self.leaders = []
        self.hatches = []
        self.nurbs = []
        self.dimensions = []

    def extend(self, other: "GeometryBag") -> None:
        self.lines += other.lines
        self.texts += other.texts
        self.polygons += other.polygons
        self.polylines += other.polylines
        self.circles += other.circles
        self.arcs += other.arcs
        self.ellipses += other.ellipses
        self.points += other.points
        self.leaders += other.leaders
        self.hatches += other.hatches
        self.nurbs += other.nurbs
        self.dimensions += other.dimensions

    def count(self) -> int:
        return (len(self.lines) + len(self.texts) + len(self.polygons) +
                len(self.polylines) + len(self.circles) + len(self.arcs) +
                len(self.ellipses) + len(self.points) + len(self.leaders) +
                len(self.hatches) + len(self.nurbs) + len(self.dimensions))

    def empty(self) -> bool:
        return self.count() == 0

    def bbox(self):
        min_x = min_y = math.inf
        max_x = max_y = -math.inf

        def inc(x, y):
            nonlocal min_x, min_y, max_x, max_y
            if x < min_x: min_x = x
            if x > max_x: max_x = x
            if y < min_y: min_y = y
            if y > max_y: max_y = y

        for x1, y1, x2, y2, _ in self.lines:
            inc(x1, y1); inc(x2, y2)
        for t in self.texts:
            inc(t[0], t[1])
        for cx, cy, r, _, _, _ in self.polygons:
            inc(cx - r, cy - r); inc(cx + r, cy + r)
        for pts, _, _ in self.polylines:
            for px, py in pts: inc(px, py)
        for cx, cy, r, _ in self.circles:
            inc(cx - r, cy - r); inc(cx + r, cy + r)
        for cx, cy, rx, ry, _, sx, sy, ex, ey, _ in self.arcs:
            r = max(abs(rx), abs(ry))
            inc(cx - r, cy - r); inc(cx + r, cy + r); inc(sx, sy); inc(ex, ey)
        for cx, cy, rx, ry, rot, _ in self.ellipses:
            c, s = math.cos(rot), math.sin(rot)
            hx, hy = math.hypot(rx * c, ry * s), math.hypot(rx * s, ry * c)
            inc(cx - hx, cy - hy); inc(cx + hx, cy + hy)
        for px, py, _, _ in self.points:
            inc(px, py)
        for pts, _, _, _, _ in self.leaders:
            for px, py in pts: inc(px, py)
        for loops, _, _, _, _, _, _ in self.hatches:
            for lp in loops:
                for px, py in lp: inc(px, py)
        for cps, _, _, _, _ in self.nurbs:
            for px, py, _ in cps: inc(px, py)
        for p1x, p1y, p2x, p2y, dlx, dly, _, _, _, _, _ in self.dimensions:
            inc(p1x, p1y); inc(p2x, p2y); inc(dlx, dly)
        if min_x == math.inf:
            return None
        return min_x, min_y, max_x, max_y


def transform_geometry(geom: GeometryBag, tx: float, ty: float,
                       base_x: float, base_y: float,
                       sx: float, sy: float, rotation_rad: float) -> GeometryBag:
    cos_r, sin_r = math.cos(rotation_rad), math.sin(rotation_rad)
    m00, m01 = cos_r * sx, -sin_r * sy
    m10, m11 = sin_r * sx, cos_r * sy

    def xf(px: float, py: float) -> Tuple[float, float]:
        vx, vy = px - base_x, py - base_y
        return (tx + m00 * vx + m01 * vy, ty + m10 * vx + m11 * vy)

    neg_x, neg_y = sx < 0.0, sy < 0.0
    mirrored = neg_x != neg_y
    theta_eff = rotation_rad + (math.pi if (neg_x and neg_y) else 0.0)
    mirror_phi = (math.pi / 2.0) if neg_x else 0.0
    abs_x, abs_y = abs(sx), abs(sy)
    radius_scale = max(abs_x, abs_y) or 1.0
    height_scale = abs_y or 1.0

    def map_rot(r: float) -> float:
        return (2.0 * mirror_phi - r) + theta_eff if mirrored else r + theta_eff

    def map_poly_deg(a: float) -> float:
        te_deg = math.degrees(theta_eff)
        return (180.0 - 2.0 * math.degrees(mirror_phi) - a) - te_deg if mirrored else a - te_deg

    out = GeometryBag()
    for x1, y1, x2, y2, st in geom.lines:
        ax, ay = xf(x1, y1); bx, by = xf(x2, y2)
        out.lines.append((ax, ay, bx, by, st))
    for x, y, h, rot, just, txt, st in geom.texts:
        nx, ny = xf(x, y)
        out.texts.append((nx, ny, h * height_scale, map_rot(rot), just, txt, st))
    for cx, cy, r, cnt, rot, st in geom.polygons:
        ncx, ncy = xf(cx, cy)
        out.polygons.append((ncx, ncy, r * radius_scale, cnt, map_poly_deg(rot), st))
    for pts, cl, st in geom.polylines:
        out.polylines.append(([xf(px, py) for px, py in pts], cl, st))
    for cx, cy, r, st in geom.circles:
        ncx, ncy = xf(cx, cy)
        if abs(abs_x - abs_y) > 1e-6 * radius_scale:
            out.ellipses.append((ncx, ncy, r * abs_x, r * abs_y, map_rot(0.0), st))
        else:
            out.circles.append((ncx, ncy, r * radius_scale, st))
    for cx, cy, rx, ry, rot, sxp, syp, exp, eyp, st in geom.arcs:
        ncx, ncy = xf(cx, cy); nsx, nsy = xf(sxp, syp); nex, ney = xf(exp, eyp)
        if mirrored:
            nsx, nsy, nex, ney = nex, ney, nsx, nsy
        out.arcs.append((ncx, ncy, rx * abs_x, ry * abs_y, map_rot(rot), nsx, nsy, nex, ney, st))
    for cx, cy, rx, ry, rot, st in geom.ellipses:
        ncx, ncy = xf(cx, cy)
        out.ellipses.append((ncx, ncy, rx * abs_x, ry * abs_y, map_rot(rot), st))
    for x, y, sz, st in geom.points:
        nx, ny = xf(x, y)
        out.points.append((nx, ny, sz, st))
    for pts, txt, th, asz, st in geom.leaders:
        out.leaders.append(([xf(px, py) for px, py in pts], txt, th * height_scale, asz * radius_scale, st))
    for loops, ox, oy, pat, ps, pa, st in geom.hatches:
        nox, noy = xf(ox, oy)
        npa = math.degrees(map_rot(math.radians(pa)))
        out.hatches.append(([[xf(px, py) for px, py in lp] for lp in loops],
                            nox, noy, pat, ps * radius_scale, npa, st))
    for cps, ks, deg, cl, st in geom.nurbs:
        ncps = [(*xf(x, y), w) for x, y, w in cps]
        out.nurbs.append((ncps, list(ks), deg, cl, st))
    rot_deg_mod = abs(math.degrees(rotation_rad)) % 180.0
    near0 = (rot_deg_mod < 0.01 or abs(rot_deg_mod - 180.0) < 0.01)
    near90 = abs(rot_deg_mod - 90.0) < 0.01
    for p1x, p1y, p2x, p2y, dlx, dly, th, asz, kind, txt, st in geom.dimensions:
        lp1x, lp1y, lp2x, lp2y = p1x, p1y, p2x, p2y
        out_kind = kind
        if kind in (DIM_LINEAR_HORIZONTAL, DIM_LINEAR_VERTICAL):
            if near90:
                out_kind = DIM_LINEAR_VERTICAL if kind == DIM_LINEAR_HORIZONTAL else DIM_LINEAR_HORIZONTAL
            elif not near0:
                if kind == DIM_LINEAR_HORIZONTAL:
                    lp2y = lp1y
                else:
                    lp2x = lp1x
                out_kind = DIM_ALIGNED
        np1x, np1y = xf(lp1x, lp1y)
        np2x, np2y = xf(lp2x, lp2y)
        ndlx, ndly = xf(dlx, dly)
        out.dimensions.append((np1x, np1y, np2x, np2y, ndlx, ndly,
                               th * height_scale, asz * radius_scale, out_kind, txt, st))
    return out


# ---------------------------------------------------------------------------
# Sink abstraction: either streams straight to BinaryHostChannel (O(1) RAM)
# or collects into a GeometryBag (for block definitions / *D blocks).
# ---------------------------------------------------------------------------

class BagSink:
    __slots__ = ('bag',)

    def __init__(self):
        self.bag = GeometryBag()

    def line(self, x1, y1, x2, y2, st):
        self.bag.lines.append((x1, y1, x2, y2, st))

    def circle(self, cx, cy, r, st):
        self.bag.circles.append((cx, cy, r, st))

    def arc(self, cx, cy, rx, ry, rot, sx, sy, ex, ey, st):
        self.bag.arcs.append((cx, cy, rx, ry, rot, sx, sy, ex, ey, st))

    def ellipse(self, cx, cy, rx, ry, rot, st):
        self.bag.ellipses.append((cx, cy, rx, ry, rot, st))

    def polygon(self, cx, cy, r, segs, rot, st):
        self.bag.polygons.append((cx, cy, r, segs, rot, st))

    def point(self, x, y, sz, st):
        self.bag.points.append((x, y, sz, st))

    def polyline(self, pts, cl, st):
        self.bag.polylines.append((pts, cl, st))

    def text(self, x, y, h, rot, just, txt, st):
        self.bag.texts.append((x, y, h, rot, just, txt, st))

    def leader(self, pts, txt, th, asz, st):
        self.bag.leaders.append((pts, txt, th, asz, st))

    def hatch(self, loops, ox, oy, pat, ps, pa, st):
        self.bag.hatches.append((loops, ox, oy, pat, ps, pa, st))

    def nurbs(self, cps, ks, deg, cl, st):
        self.bag.nurbs.append((cps, ks, deg, cl, st))

    def dimension(self, p1x, p1y, p2x, p2y, dlx, dly, th, asz, kind, txt, st):
        self.bag.dimensions.append((p1x, p1y, p2x, p2y, dlx, dly, th, asz, kind, txt, st))

    def extend_bag(self, other: GeometryBag):
        self.bag.extend(other)


class StreamSink:
    """Streams every model-space entity directly into BinaryHostChannel's packed
    bytearray staging buffers while maintaining the exact global bounding box."""
    __slots__ = (
        'ch', 'min_x', 'min_y', 'max_x', 'max_y',
        'n_lines', 'n_texts', 'n_polygons', 'n_polylines',
        'n_circles', 'n_arcs', 'n_ellipses', 'n_points',
        'n_leaders', 'n_hatches', 'n_nurbs', 'n_dimensions',
    )

    def __init__(self, channel: vk.HostChannel):
        self.ch = channel
        self.min_x = self.min_y = math.inf
        self.max_x = self.max_y = -math.inf
        self.n_lines = self.n_texts = self.n_polygons = self.n_polylines = 0
        self.n_circles = self.n_arcs = self.n_ellipses = self.n_points = 0
        self.n_leaders = self.n_hatches = self.n_nurbs = self.n_dimensions = 0

    def include_point(self, x: float, y: float) -> None:
        if x < self.min_x: self.min_x = x
        if x > self.max_x: self.max_x = x
        if y < self.min_y: self.min_y = y
        if y > self.max_y: self.max_y = y

    def include_box(self, x0: float, y0: float, x1: float, y1: float) -> None:
        if x0 < self.min_x: self.min_x = x0
        if x1 > self.max_x: self.max_x = x1
        if y0 < self.min_y: self.min_y = y0
        if y1 > self.max_y: self.max_y = y1

    def line(self, x1, y1, x2, y2, st):
        if x1 < self.min_x: self.min_x = x1
        if x1 > self.max_x: self.max_x = x1
        if x2 < self.min_x: self.min_x = x2
        if x2 > self.max_x: self.max_x = x2
        if y1 < self.min_y: self.min_y = y1
        if y1 > self.max_y: self.max_y = y1
        if y2 < self.min_y: self.min_y = y2
        if y2 > self.max_y: self.max_y = y2
        self.ch.emit_line(x1, y1, x2, y2, st)
        self.n_lines += 1

    def circle(self, cx, cy, r, st):
        self.include_box(cx - r, cy - r, cx + r, cy + r)
        self.ch.emit_circle(cx, cy, r, st)
        self.n_circles += 1

    def arc(self, cx, cy, rx, ry, rot, sx, sy, ex, ey, st):
        r = max(abs(rx), abs(ry))
        self.include_box(cx - r, cy - r, cx + r, cy + r)
        self.ch.emit_arc(cx, cy, rx, ry, rot, sx, sy, ex, ey, st)
        self.n_arcs += 1

    def ellipse(self, cx, cy, rx, ry, rot, st):
        c, s = math.cos(rot), math.sin(rot)
        hx, hy = math.hypot(rx * c, ry * s), math.hypot(rx * s, ry * c)
        self.include_box(cx - hx, cy - hy, cx + hx, cy + hy)
        self.ch.emit_ellipse(cx, cy, rx, ry, rot, st)
        self.n_ellipses += 1

    def polygon(self, cx, cy, r, segs, rot, st):
        self.include_box(cx - r, cy - r, cx + r, cy + r)
        self.ch.emit_polygon(cx, cy, r, segs, rot, st)
        self.n_polygons += 1

    def point(self, x, y, sz, st):
        self.include_point(x, y)
        self.ch.emit_point(x, y, sz, st)
        self.n_points += 1

    def polyline(self, pts, cl, st):
        for px, py in pts:
            if px < self.min_x: self.min_x = px
            if px > self.max_x: self.max_x = px
            if py < self.min_y: self.min_y = py
            if py > self.max_y: self.max_y = py
        self.ch.emit_polyline(pts, cl, st)
        self.n_polylines += 1

    def text(self, x, y, h, rot, just, txt, st):
        self.include_point(x, y)
        self.ch.emit_text(x, y, h, rot, just, txt, st)
        self.n_texts += 1

    def leader(self, pts, txt, th, asz, st):
        for px, py in pts:
            self.include_point(px, py)
        self.ch.emit_leader(pts, txt, th, asz, st)
        self.n_leaders += 1

    def hatch(self, loops, ox, oy, pat, ps, pa, st):
        for lp in loops:
            for px, py in lp:
                if px < self.min_x: self.min_x = px
                if px > self.max_x: self.max_x = px
                if py < self.min_y: self.min_y = py
                if py > self.max_y: self.max_y = py
        self.ch.emit_hatch(loops, ox, oy, pat, ps, pa, st)
        self.n_hatches += 1

    def nurbs(self, cps, ks, deg, cl, st):
        for px, py, _ in cps:
            self.include_point(px, py)
        self.ch.emit_nurbs(cps, ks, deg, cl, st)
        self.n_nurbs += 1

    def dimension(self, p1x, p1y, p2x, p2y, dlx, dly, th, asz, kind, txt, st):
        self.include_point(p1x, p1y)
        self.include_point(p2x, p2y)
        self.include_point(dlx, dly)
        self.ch.emit_dimension(p1x, p1y, p2x, p2y, dlx, dly, th, asz, kind, txt, st)
        self.n_dimensions += 1

    def extend_bag(self, bag: GeometryBag) -> None:
        for x1, y1, x2, y2, st in bag.lines:
            self.line(x1, y1, x2, y2, st)
        for x, y, h, rot, just, txt, st in bag.texts:
            self.text(x, y, h, rot, just, txt, st)
        for cx, cy, r, cnt, rot, st in bag.polygons:
            self.polygon(cx, cy, r, cnt, rot, st)
        for pts, cl, st in bag.polylines:
            self.polyline(pts, cl, st)
        for cx, cy, r, st in bag.circles:
            self.circle(cx, cy, r, st)
        for cx, cy, rx, ry, rot, sx, sy, ex, ey, st in bag.arcs:
            self.arc(cx, cy, rx, ry, rot, sx, sy, ex, ey, st)
        for cx, cy, rx, ry, rot, st in bag.ellipses:
            self.ellipse(cx, cy, rx, ry, rot, st)
        for x, y, sz, st in bag.points:
            self.point(x, y, sz, st)
        for pts, txt, th, asz, st in bag.leaders:
            self.leader(pts, txt, th, asz, st)
        for loops, ox, oy, pat, ps, pa, st in bag.hatches:
            self.hatch(loops, ox, oy, pat, ps, pa, st)
        for cps, ks, deg, cl, st in bag.nurbs:
            self.nurbs(cps, ks, deg, cl, st)
        for p1x, p1y, p2x, p2y, dlx, dly, th, asz, kind, txt, st in bag.dimensions:
            self.dimension(p1x, p1y, p2x, p2y, dlx, dly, th, asz, kind, txt, st)

    def total_plain(self) -> int:
        return (self.n_lines + self.n_texts + self.n_polygons + self.n_polylines +
                self.n_circles + self.n_arcs + self.n_ellipses + self.n_points +
                self.n_leaders + self.n_hatches + self.n_nurbs + self.n_dimensions)


# ---------------------------------------------------------------------------
# Entity Converter (works with both StreamSink and BagSink)
# ---------------------------------------------------------------------------

class Converter:
    def __init__(self, doc: dxf.DxfDocument, layers: LayerRegistry, sink,
                 inherited_layer: str = '', byblock_color: Optional[int] = None,
                 block_cache: Optional[dict] = None, depth: int = 0):
        self.doc = doc
        self.layers = layers
        self.sink = sink
        self.inherited_layer = inherited_layer
        self.byblock_color = byblock_color
        self.block_cache = block_cache if block_cache is not None else {}
        self.depth = depth
        self.imported = Counter()
        self.skipped = Counter()

    def _style(self, e: dxf.Entity) -> Style4:
        return self.layers.resolve_style(e, self.inherited_layer, self.byblock_color)

    def add_line(self, e: dxf.Line):
        x1, y1 = e.start[0], e.start[1]
        x2, y2 = e.end[0], e.end[1]
        if math.hypot(x2 - x1, y2 - y1) < MIN_SEGMENT_LENGTH:
            self.skipped['LINE (zero length)'] += 1
            return
        self.sink.line(x1, y1, x2, y2, self._style(e))
        self.imported['LINE'] += 1

    def add_lwpolyline(self, e: dxf.LWPolyline):
        verts = e.vertices
        if e.extrusion[2] < 0.0:
            verts = [(-x, y, -b) for x, y, b in verts]
        pts, is_closed = polyline_to_vertices(verts, e.closed)
        if len(pts) < 2:
            self.skipped['LWPOLYLINE (degenerate)'] += 1
            return
        self.sink.polyline(pts, is_closed, self._style(e))
        self.imported['LWPOLYLINE'] += 1

    def add_polyline(self, e: dxf.Polyline):
        verts = [(x, y, bulge) for x, y, _z, bulge in e.vertices]
        if e.extrusion[2] < 0.0:
            verts = [(-x, y, -b) for x, y, b in verts]
        pts, is_closed = polyline_to_vertices(verts, e.closed)
        if len(pts) < 2:
            self.skipped['POLYLINE (degenerate)'] += 1
            return
        self.sink.polyline(pts, is_closed, self._style(e))
        self.imported['POLYLINE'] += 1

    def add_circle(self, e: dxf.Circle):
        if not (e.radius > 0.0 and math.isfinite(e.radius)):
            self.skipped['CIRCLE (bad radius)'] += 1
            return
        cx, cy = e.center[0], e.center[1]
        if e.extrusion[2] < 0.0:
            cx = -cx
        self.sink.circle(cx, cy, e.radius, self._style(e))
        self.imported['CIRCLE'] += 1

    def add_arc(self, e: dxf.Arc):
        if not (e.radius > 0.0 and math.isfinite(e.radius)):
            self.skipped['ARC (bad radius)'] += 1
            return
        cx, cy = e.center[0], e.center[1]
        sa_deg, ea_deg = e.start_angle, e.end_angle
        if e.extrusion[2] < 0.0:
            cx = -cx
            sa_deg, ea_deg = 180.0 - ea_deg, 180.0 - sa_deg
        sweep = (ea_deg - sa_deg) % 360.0
        st = self._style(e)
        if sweep < 1e-6 or sweep > 360.0 - 1e-6:
            self.sink.circle(cx, cy, e.radius, st)
            self.imported['ARC'] += 1
            return
        sa = math.radians(sa_deg)
        ea = math.radians(ea_deg)
        sx, sy = cx + e.radius * math.cos(sa), cy + e.radius * math.sin(sa)
        ex, ey = cx + e.radius * math.cos(ea), cy + e.radius * math.sin(ea)
        self.sink.arc(cx, cy, e.radius, e.radius, 0.0, sx, sy, ex, ey, st)
        self.imported['ARC'] += 1

    def add_ellipse(self, e: dxf.Ellipse):
        mx, my = e.major_axis[0], e.major_axis[1]
        rx = math.hypot(mx, my)
        ry = rx * abs(e.ratio)
        if not (rx > MIN_SEGMENT_LENGTH and ry > MIN_SEGMENT_LENGTH and
                math.isfinite(rx) and math.isfinite(ry)):
            self.skipped['ELLIPSE (degenerate)'] += 1
            return
        cx, cy = e.center[0], e.center[1]
        rot = math.atan2(my, mx)
        st = self._style(e)
        sweep = e.end_param - e.start_param
        if abs(sweep) >= 2.0 * math.pi - 1e-4:
            self.sink.ellipse(cx, cy, rx, ry, rot, st)
        else:
            cos_r, sin_r = math.cos(rot), math.sin(rot)
            t0, t1 = e.start_param, e.end_param
            if e.extrusion[2] < 0.0:
                t0, t1 = t1, t0
            lsx, lsy = rx * math.cos(t0), ry * math.sin(t0)
            lex, ley = rx * math.cos(t1), ry * math.sin(t1)
            self.sink.arc(
                cx, cy, rx, ry, rot,
                cx + lsx * cos_r - lsy * sin_r, cy + lsx * sin_r + lsy * cos_r,
                cx + lex * cos_r - ley * sin_r, cy + lex * sin_r + ley * cos_r, st)
        self.imported['ELLIPSE'] += 1

    def add_text(self, e: dxf.Text, label: str = 'TEXT'):
        content = decode_text_specials(e.text).strip()
        if not content:
            self.skipped[f'{label} (empty)'] += 1
            return
        rot_rad = math.radians(e.rotation)
        if e.halign in (3, 5) and e.has_align_point:
            x = (e.insert[0] + e.align_point[0]) * 0.5
            y = (e.insert[1] + e.align_point[1]) * 0.5
            if e.halign == 3:
                dx = e.align_point[0] - e.insert[0]
                dy = e.align_point[1] - e.insert[1]
                if math.hypot(dx, dy) > MIN_SEGMENT_LENGTH:
                    rot_rad = math.atan2(dy, dx)
        else:
            use_align = (e.halign != 0 or e.valign != 0) and e.has_align_point
            x, y = (e.align_point if use_align else e.insert)[:2]
        if e.extrusion[2] < 0.0:
            x = -x
        height = e.height if e.height > 0.0 else FALLBACK_TEXT_HEIGHT
        self.sink.text(x, y, height, rot_rad, text_justification(e.halign, e.valign),
                       content, self._style(e))
        self.imported[label] += 1

    def add_mtext(self, e: dxf.MText):
        height = e.height if e.height > 0.0 else FALLBACK_TEXT_HEIGHT
        max_chars = 0
        if e.ref_width > height * 2.0 and math.isfinite(e.ref_width):
            max_chars = max(8, int(e.ref_width / (height * 0.58)))
        lines = mtext_to_lines(e.text, max_chars=max_chars)
        while lines and not lines[0].strip():
            lines.pop(0)
        while lines and not lines[-1].strip():
            lines.pop()
        if not lines:
            self.skipped['MTEXT (empty)'] += 1
            return

        att = e.attachment if 1 <= e.attachment <= 9 else 1
        row_group = (att - 1) // 3
        col_group = (att - 1) % 3
        rot_rad = math.radians(e.rotation)
        st = self._style(e)

        if len(lines) == 1:
            self.sink.text(e.insert[0], e.insert[1], height, rot_rad, att - 1, lines[0].strip(), st)
            self.imported['MTEXT'] += 1
            return

        ls_factor = max(0.5, min(4.0, e.line_spacing_factor if e.line_spacing_factor > 0 else 1.0))
        line_step = height * (5.0 / 3.0) * ls_factor
        n_lines = len(lines)
        down_x, down_y = math.sin(rot_rad), -math.cos(rot_rad)

        if row_group == 0:
            start_offset = 0.0
            line_just = JUSTIFY_GRID[0][col_group]
        elif row_group == 1:
            start_offset = -0.5 * (n_lines - 1) * line_step
            line_just = JUSTIFY_GRID[1][col_group]
        else:
            start_offset = -(n_lines - 1) * line_step
            line_just = JUSTIFY_GRID[2][col_group]

        emitted = 0
        for idx, text_line in enumerate(lines):
            stripped = text_line.strip()
            if not stripped:
                continue
            d = start_offset + idx * line_step
            self.sink.text(e.insert[0] + down_x * d, e.insert[1] + down_y * d,
                           height, rot_rad, line_just, stripped, st)
            emitted += 1
        if emitted:
            self.imported['MTEXT'] += 1
        else:
            self.skipped['MTEXT (empty)'] += 1

    def _dim_sizes(self, dim_style_name: str) -> Tuple[float, float]:
        ds = self.doc.dim_styles.get(dim_style_name)
        hdr = self.doc.header
        hdr_scale = hdr.get('$DIMSCALE', 1.0)
        hdr_scale_f = float(hdr_scale) if isinstance(hdr_scale, (int, float)) and hdr_scale > 0.0 else 1.0
        dimscale = _style_float(ds, 40, hdr_scale_f)
        if dimscale <= 0.0:
            dimscale = hdr_scale_f
        hdr_txt = hdr.get('$DIMTXT', FALLBACK_TEXT_HEIGHT)
        hdr_txt_f = float(hdr_txt) if isinstance(hdr_txt, (int, float)) and hdr_txt > 0.0 else FALLBACK_TEXT_HEIGHT
        hdr_asz = hdr.get('$DIMASZ', 2.5)
        hdr_asz_f = float(hdr_asz) if isinstance(hdr_asz, (int, float)) and hdr_asz > 0.0 else 2.5
        text_height = max(1e-3, _style_float(ds, 140, hdr_txt_f) * dimscale)
        arrow_size = max(1e-3, _style_float(ds, 41, hdr_asz_f) * dimscale)
        return text_height, arrow_size

    def _dimension_text_override(self, e: dxf.Dimension) -> str:
        raw = e.text
        if not raw:
            return ''
        if not raw.strip():
            return ' '  # Explicit AutoCAD text suppression.
        cleaned = re.sub(r'\\[Xx]', ' ', raw)
        plain = mtext_plain_text(cleaned).strip()
        if not plain or plain == '<>':
            return ''  # Let native Dimension2D compute live distance.
        if '<>' in plain:
            measured = format_measurement(e.measurement) if e.measurement > 0.0 else ''
            plain = plain.replace('<>', measured).strip()
        return plain

    def add_dimension(self, e: dxf.Dimension):
        # Always map DXF DIMENSION natively to Cad2DDimensionRecordCPU (best match per kind).
        dtype = e.dim_type & 15
        text_height, arrow_size = self._dim_sizes(e.dim_style)
        text_override = self._dimension_text_override(e)
        st = self._style(e)

        d10x, d10y = e.defpoint[0], e.defpoint[1]
        d11x, d11y = e.text_midpoint[0], e.text_midpoint[1]
        d13x, d13y = e.defpoint2[0], e.defpoint2[1]
        d14x, d14y = e.defpoint3[0], e.defpoint3[1]
        d15x, d15y = e.defpoint4[0], e.defpoint4[1]

        kind = DIM_ALIGNED
        p1x, p1y, p2x, p2y, dlx, dly = d13x, d13y, d14x, d14y, d10x, d10y

        if dtype == 0:  # Rotated / Linear
            ang = e.angle % 180.0
            if ang < 0.01 or ang > 179.99:
                kind = DIM_LINEAR_HORIZONTAL
                if abs(p2x - p1x) < MIN_SEGMENT_LENGTH:
                    self.skipped['DIMENSION (degenerate)'] += 1
                    return
            elif abs(ang - 90.0) < 0.01:
                kind = DIM_LINEAR_VERTICAL
                if abs(p2y - p1y) < MIN_SEGMENT_LENGTH:
                    self.skipped['DIMENSION (degenerate)'] += 1
                    return
            else:
                rad = math.radians(e.angle)
                ux, uy = math.cos(rad), math.sin(rad)
                proj = (d14x - d13x) * ux + (d14y - d13y) * uy
                if abs(proj) < MIN_SEGMENT_LENGTH:
                    self.skipped['DIMENSION (degenerate)'] += 1
                    return
                kind = DIM_ALIGNED
                p2x = d13x + proj * ux
                p2y = d13y + proj * uy
        elif dtype == 1:  # Aligned
            kind = DIM_ALIGNED
            if math.hypot(p2x - p1x, p2y - p1y) < MIN_SEGMENT_LENGTH:
                self.skipped['DIMENSION (degenerate)'] += 1
                return
        elif dtype == 4:  # Radius
            kind = DIM_RADIUS
            p1x, p1y = d10x, d10y
            p2x, p2y = d15x, d15y
            dlx, dly = d11x, d11y
            if math.hypot(p2x - p1x, p2y - p1y) < MIN_SEGMENT_LENGTH:
                self.skipped['DIMENSION (degenerate)'] += 1
                return
        elif dtype == 3:  # Diameter -> best match Aligned across diameter with Ø prefix
            kind = DIM_ALIGNED
            p1x, p1y = d10x, d10y
            p2x, p2y = d15x, d15y
            dlx, dly = d10x, d10y
            diam = math.hypot(p2x - p1x, p2y - p1y)
            if diam < MIN_SEGMENT_LENGTH:
                self.skipped['DIMENSION (degenerate)'] += 1
                return
            if not text_override:
                text_override = '\u00D8' + format_measurement(e.measurement if e.measurement > 0.0 else diam)
        elif dtype == 6:  # Ordinate -> best match Linear along ordinate leg
            kind = DIM_LINEAR_HORIZONTAL if (e.dim_type & 64) else DIM_LINEAR_VERTICAL
            p1x, p1y, p2x, p2y, dlx, dly = d13x, d13y, d14x, d14y, d14x, d14y
            if math.hypot(p2x - p1x, p2y - p1y) < MIN_SEGMENT_LENGTH:
                self.skipped['DIMENSION (degenerate)'] += 1
                return
            if not text_override and e.measurement != 0.0:
                text_override = format_measurement(e.measurement)
        else:  # Angular (2, 5) -> best match Aligned between defpoints with degree label
            kind = DIM_ALIGNED
            if math.hypot(p2x - p1x, p2y - p1y) < MIN_SEGMENT_LENGTH:
                self.skipped['DIMENSION (degenerate)'] += 1
                return
            if not text_override and e.measurement > 0.0:
                deg = math.degrees(e.measurement) if e.measurement <= 2.0 * math.pi + 1e-6 else e.measurement
                text_override = format_measurement(deg) + '\u00B0'

        self.sink.dimension(p1x, p1y, p2x, p2y, dlx, dly, text_height, arrow_size,
                            kind, text_override, st)
        self.imported['DIMENSION'] += 1

    def add_leader(self, e: dxf.Leader):
        clean: List[Tuple[float, float]] = []
        for p in e.vertices:
            px, py = p[0], p[1]
            if not clean or math.hypot(px - clean[-1][0], py - clean[-1][1]) >= MIN_SEGMENT_LENGTH:
                clean.append((px, py))
        if len(clean) < 2:
            self.skipped['LEADER (degenerate)'] += 1
            return
        st = self._style(e)
        if e.has_arrowhead:
            ds = self.doc.dim_styles.get(e.dim_style)
            dimscale = _style_float(ds, 40, 1.0)
            arrow_size = max(1e-3, _style_float(ds, 41, 2.5) * dimscale)
            text_height = max(1e-3, _style_float(ds, 140, FALLBACK_TEXT_HEIGHT) * dimscale)
            self.sink.leader(clean, '', text_height, arrow_size, st)
        else:
            self.sink.polyline(clean, False, st)
        self.imported['LEADER'] += 1

    def add_solid(self, e: dxf.Solid):
        if len(e.corners) < 3:
            self.skipped['SOLID (degenerate)'] += 1
            return
        raw = [e.corners[0], e.corners[1], e.corners[3], e.corners[2]] if len(e.corners) >= 4 else list(e.corners)
        sign_x = -1.0 if e.extrusion[2] < 0.0 else 1.0
        loop: List[Tuple[float, float]] = []
        for c in raw:
            px, py = c[0] * sign_x, c[1]
            if not loop or math.hypot(px - loop[-1][0], py - loop[-1][1]) >= MIN_SEGMENT_LENGTH:
                loop.append((px, py))
        if len(loop) >= 2 and math.hypot(loop[-1][0] - loop[0][0], loop[-1][1] - loop[0][1]) < MIN_SEGMENT_LENGTH:
            loop.pop()
        if len(loop) < 3:
            self.skipped['SOLID (degenerate)'] += 1
            return
        self.sink.hatch([loop], loop[0][0], loop[0][1], HATCH_SOLID, 1.0, 0.0, self._style(e))
        self.imported['SOLID'] += 1

    def add_hatch(self, e: dxf.Hatch):
        if not e.loops:
            self.skipped['HATCH (no boundary loops)'] += 1
            return
        loops = e.loops
        ox, oy = e.origin
        if e.extrusion[2] < 0.0:
            loops = [[(-px, py) for px, py in lp] for lp in loops]
            ox = -ox
        pat = map_hatch_pattern(e.pattern_name, e.solid_fill)
        scale = e.pattern_scale if (math.isfinite(e.pattern_scale) and e.pattern_scale > 1e-4) else 1.0
        angle = e.pattern_angle if math.isfinite(e.pattern_angle) else 0.0
        self.sink.hatch(loops, ox, oy, pat, scale, angle, self._style(e))
        self.imported['HATCH'] += 1

    def add_spline(self, e: dxf.Spline):
        st = self._style(e)
        deg = max(1, min(7, e.degree))
        is_closed = bool(e.flags & 1)
        if len(e.control_points) >= 2:
            n = len(e.control_points)
            weights = e.weights if len(e.weights) == n else [1.0] * n
            cps = [(p[0], p[1], w if w > 0.0 else 1.0) for p, w in zip(e.control_points, weights)]
            knots = list(e.knots) if len(e.knots) >= n + deg + 1 else []
            self.sink.nurbs(cps, knots, deg, is_closed, st)
            self.imported['SPLINE'] += 1
            return
        if len(e.fit_points) >= 2:
            cps = [(p[0], p[1], 1.0) for p in e.fit_points]
            self.sink.nurbs(cps, [], deg, is_closed, st)
            self.imported['SPLINE'] += 1
            return
        self.skipped['SPLINE (degenerate)'] += 1

    def add_point(self, e: dxf.DxfPoint):
        eff_layer = self.inherited_layer if (e.layer == '0' and self.inherited_layer) else (e.layer or '0')
        if e.is_construction or eff_layer.lower() == 'defpoints' or eff_layer in self.layers.hidden_names:
            self.skipped['POINT (construction/hidden)'] += 1
            return
        self.sink.point(e.location[0], e.location[1], 5.0, self._style(e))
        self.imported['POINT'] += 1

    _HANDLERS = {
        dxf.Line: add_line,
        dxf.LWPolyline: add_lwpolyline,
        dxf.Polyline: add_polyline,
        dxf.Circle: add_circle,
        dxf.Arc: add_arc,
        dxf.Ellipse: add_ellipse,
        dxf.Text: add_text,
        dxf.MText: add_mtext,
        dxf.Dimension: add_dimension,
        dxf.Leader: add_leader,
        dxf.Solid: add_solid,
        dxf.Hatch: add_hatch,
        dxf.Spline: add_spline,
        dxf.DxfPoint: add_point,
    }

    def convert_one(self, entity: dxf.Entity) -> None:
        handler = self._HANDLERS.get(type(entity))
        if handler is not None:
            handler(self, entity)
        else:
            self.skipped[type(entity).__name__.upper()] += 1

    def convert(self, entities) -> None:
        handlers_get = self._HANDLERS.get
        for entity in entities:
            handler = handlers_get(type(entity))
            if handler is not None:
                handler(self, entity)
            else:
                self.skipped[type(entity).__name__.upper()] += 1


# ---------------------------------------------------------------------------
# Block resolution & streaming orchestration
# ---------------------------------------------------------------------------

def _is_layout_block(name: str) -> bool:
    low = name.lower()
    return low.startswith('*model_space') or low.startswith('*paper_space')


def _block_inheritance_flags(doc: dxf.DxfDocument, name: str,
                             memo: Dict[str, Tuple[bool, bool]],
                             visiting: Optional[set] = None) -> Tuple[bool, bool]:
    if name in memo:
        return memo[name]
    if visiting is None:
        visiting = set()
    block = doc.get_block(name)
    if block is None or name in visiting:
        return (False, False)
    visiting.add(name)
    uses_l0 = False
    uses_bb = False
    for e in block.entities:
        if e.layer == '0':
            uses_l0 = True
        if e.color == 0:
            uses_bb = True
        if type(e) is dxf.Insert and e.name:
            cl0, cbb = _block_inheritance_flags(doc, e.name, memo, visiting)
            if cl0 and e.layer == '0':
                uses_l0 = True
            if cbb and e.color == 0:
                uses_bb = True
        if uses_l0 and uses_bb:
            break
    visiting.discard(name)
    res = (uses_l0, uses_bb)
    memo[name] = res
    return res


def resolve_block_geometry(doc: dxf.DxfDocument, layers: LayerRegistry,
                           name: str, cache: dict,
                           inherited_layer: str = '',
                           byblock_color: Optional[int] = None,
                           visiting: Optional[set] = None,
                           depth: int = 0) -> GeometryBag:
    cache_key = (name, inherited_layer, byblock_color)
    if cache_key in cache:
        return cache[cache_key]
    if visiting is None:
        visiting = set()
    block = doc.get_block(name)
    if block is None or name in visiting or depth > MAX_BLOCK_RECURSION_DEPTH:
        return GeometryBag()

    visiting.add(name)
    bag_sink = BagSink()
    conv = Converter(doc, layers, bag_sink, inherited_layer=inherited_layer,
                     byblock_color=byblock_color, block_cache=cache, depth=depth)
    plain = [e for e in block.entities if type(e) is not dxf.Insert]
    conv.convert(plain)
    bag = bag_sink.bag

    for insert in (e for e in block.entities if type(e) is dxf.Insert):
        if not insert.name or _is_layout_block(insert.name):
            continue
        child_block = doc.get_block(insert.name)
        if child_block is None:
            continue
        child_layer = inherited_layer if (insert.layer == '0' and inherited_layer) else (insert.layer or '0')
        child_byblock = layers.explicit_insert_color(insert, byblock_color)
        child = resolve_block_geometry(
            doc, layers, insert.name, cache,
            inherited_layer=child_layer, byblock_color=child_byblock,
            visiting=visiting, depth=depth + 1)
        if not child.empty():
            base = child_block.base
            for cx, cy in array_cells(insert):
                bag.extend(transform_geometry(
                    child, cx, cy, base[0], base[1],
                    insert.x_scale, insert.y_scale, math.radians(insert.rotation)))
        for attr in insert.attribs:
            if not (attr.flags & 1):
                conv.add_text(attr, label='ATTRIB')

    visiting.discard(name)
    cache[cache_key] = bag
    return bag


def array_cells(insert: dxf.Insert):
    cols, rows = insert.col_count, insert.row_count
    if cols == 1 and rows == 1:
        yield (insert.insert[0], insert.insert[1])
        return
    if cols * rows > MAX_ARRAY_CELLS:
        yield (insert.insert[0], insert.insert[1])
        return
    rotation = math.radians(insert.rotation)
    cos_r, sin_r = math.cos(rotation), math.sin(rotation)
    for row in range(rows):
        for col in range(cols):
            ox = col * insert.col_spacing * insert.x_scale
            oy = row * insert.row_spacing * insert.y_scale
            yield (insert.insert[0] + ox * cos_r - oy * sin_r,
                   insert.insert[1] + ox * sin_r + oy * cos_r)


def run() -> None:
    channel = vk.HostChannel()
    file_name, _total_bytes, chunk_iter = channel.recv_import_stream()

    stream_sink = StreamSink(channel)
    layers: Optional[LayerRegistry] = None
    converter: Optional[Converter] = None
    block_cache: dict = {}
    inh_memo: Dict[str, Tuple[bool, bool]] = {}
    # def_id -> (asset_key, base_x, base_y, bbox)
    sent_defs: Dict[tuple, Tuple[int, float, float, Tuple[float, float, float, float]]] = {}
    next_asset_key = 1
    total_inserts = 0
    deferred: List[dxf.Entity] = []

    def ensure_ready(doc: dxf.DxfDocument) -> None:
        nonlocal layers, converter
        if layers is None:
            layers = LayerRegistry(doc)
            converter = Converter(doc, layers, stream_sink, block_cache=block_cache)
        else:
            layers.sync_from_doc()

    def process_insert(doc: dxf.DxfDocument, insert: dxf.Insert, allow_defer: bool) -> None:
        nonlocal next_asset_key, total_inserts
        assert layers is not None and converter is not None
        for attr in insert.attribs:
            if attr.flags & 1:
                converter.skipped['ATTRIB (invisible)'] += 1
            elif not attr.text.strip():
                converter.skipped['ATTRIB (empty)'] += 1
            else:
                converter.add_text(attr, label='ATTRIB')

        name = insert.name
        if not name or _is_layout_block(name):
            converter.skipped['INSERT (layout block)'] += 1
            return
        if not doc.has_block(name):
            if allow_defer:
                deferred.append(insert)
                return
            converter.skipped['INSERT (undefined block)'] += 1
            return
        if (abs(insert.x_scale) < DEGENERATE_SCALE_TOL or
                abs(insert.y_scale) < DEGENERATE_SCALE_TOL):
            converter.skipped['INSERT (degenerate scale)'] += 1
            return

        uses_l0, uses_bb = _block_inheritance_flags(doc, name, inh_memo)
        inh_layer = (insert.layer or '0') if uses_l0 else ''
        inh_byblock = layers.explicit_insert_color(insert) if uses_bb else None
        def_id = (name, inh_layer, inh_byblock)

        info = sent_defs.get(def_id)
        if info is None:
            geometry = resolve_block_geometry(
                doc, layers, name, block_cache,
                inherited_layer=inh_layer, byblock_color=inh_byblock)
            bb = geometry.bbox()
            if bb is None:
                converter.skipped['INSERT (empty block)'] += 1
                return
            blk = doc.get_block(name)
            base = blk.base if blk is not None else (0.0, 0.0, 0.0)
            key = next_asset_key
            next_asset_key += 1
            channel.send_asset_definition(key, base[0], base[1], geometry)
            info = (key, base[0], base[1], bb)
            sent_defs[def_id] = info

        key, bx, by, (min_x, min_y, max_x, max_y) = info
        sx = -insert.x_scale if insert.extrusion[2] < 0.0 else insert.x_scale
        sy = insert.y_scale
        rot_deg = insert.rotation
        theta = math.radians(rot_deg)
        cos_r, sin_r = math.cos(theta), math.sin(theta)
        ext_neg = insert.extrusion[2] < 0.0

        for cx, cy in array_cells(insert):
            px = -cx if ext_neg else cx
            channel.emit_asset_insert(key, px, cy, sx, sy, rot_deg)
            total_inserts += 1
            # Fold transformed block bbox corners into running extents for recentering.
            for corner_x, corner_y in ((min_x, min_y), (min_x, max_y), (max_x, min_y), (max_x, max_y)):
                qx = (corner_x - bx) * sx
                qy = (corner_y - by) * sy
                stream_sink.include_point(px + qx * cos_r - qy * sin_r, cy + qx * sin_r + qy * cos_r)

        converter.imported['INSERT'] += 1

    active_doc: Optional[dxf.DxfDocument] = None
    # Single-slot style cache + direct LINE fast path (collapses 9 nested calls -> 1).
    last_sk = None
    last_st: Style4 = vk.DEFAULT_STYLE4
    fast_lines = 0
    fast_min_x = fast_min_y = math.inf
    fast_max_x = fast_max_y = -math.inf
    _Line = dxf.Line
    _Insert = dxf.Insert
    _min_seg_sq = MIN_SEGMENT_LENGTH * MIN_SEGMENT_LENGTH
    _emit_line = channel.emit_line

    def on_tables_done(doc: dxf.DxfDocument) -> None:
        nonlocal active_doc
        active_doc = doc
        ensure_ready(doc)

    def on_entity_direct(entity: dxf.Entity) -> None:
        nonlocal last_sk, last_st, fast_lines, fast_min_x, fast_min_y, fast_max_x, fast_max_y
        et = type(entity)
        if et is _Line:
            x1, y1, _ = entity.start
            x2, y2, _ = entity.end
            dx = x2 - x1
            dy = y2 - y1
            if dx * dx + dy * dy < _min_seg_sq:
                converter.skipped['LINE (zero length)'] += 1  # type: ignore[union-attr]
                return
            sk = (entity.layer, entity.color, entity.true_color, entity.linetype, entity.lineweight)
            if sk == last_sk:
                st = last_st
            else:
                st = layers.resolve_style(entity)  # type: ignore[union-attr]
                last_sk = sk
                last_st = st
            if x1 < fast_min_x: fast_min_x = x1
            if x1 > fast_max_x: fast_max_x = x1
            if x2 < fast_min_x: fast_min_x = x2
            if x2 > fast_max_x: fast_max_x = x2
            if y1 < fast_min_y: fast_min_y = y1
            if y1 > fast_max_y: fast_max_y = y1
            if y2 < fast_min_y: fast_min_y = y2
            if y2 > fast_max_y: fast_max_y = y2
            _emit_line(x1, y1, x2, y2, st)
            fast_lines += 1
            return
        if et is _Insert:
            process_insert(active_doc, entity, allow_defer=True)  # type: ignore[arg-type]
        else:
            converter.convert_one(entity)  # type: ignore[union-attr]

    try:
        doc = dxf.read_dxf_chunks(chunk_iter, file_name,
                                  on_tables_done=on_tables_done,
                                  on_entity_direct=on_entity_direct,
                                  lazy_blocks=True)
    except Exception as exc:
        channel.send_result(False, f"Failed to parse '{file_name}': {exc}")
        return

    ensure_ready(doc)
    assert layers is not None and converter is not None
    if fast_lines:
        stream_sink.n_lines += fast_lines
        converter.imported['LINE'] += fast_lines
        stream_sink.include_box(fast_min_x, fast_min_y, fast_max_x, fast_max_y)

    # Resolve any forward-referenced INSERTs / DIMENSIONs (non-standard ENTITIES-before-BLOCKS).
    for ent in deferred:
        if type(ent) is dxf.Insert:
            process_insert(doc, ent, allow_defer=False)
        else:
            converter.convert_one(ent)
    # Release unreferenced raw block bytes immediately once ENTITIES + deferred inserts finish.
    doc._raw_blocks.clear()

    # Flush all geometry staging buffers, then send layers + single 16-byte recenter offset.
    channel.flush_all()
    channel.send_layers(layers.records)

    offset_x = offset_y = 0.0
    if stream_sink.min_x != math.inf:
        offset_x = -(stream_sink.min_x + stream_sink.max_x) * 0.5
        offset_y = -(stream_sink.min_y + stream_sink.max_y) * 0.5
        if offset_x != 0.0 or offset_y != 0.0:
            channel.send_recenter(offset_x, offset_y)

    page_total = stream_sink.total_plain()
    total = page_total + len(sent_defs) + total_inserts
    imported_str = ', '.join(f'{n} {c}' for n, c in converter.imported.most_common())
    skipped_str = ', '.join(f'{n} {c}' for n, c in sorted(
        (converter.skipped + doc.discarded_counts).items()))
    ps_total = sum(doc.paper_space_counts.values())
    ps_str = ', '.join(f'{n} {c}' for n, c in doc.paper_space_counts.most_common())

    channel.send_log(
        f"Parsed '{file_name}': {len(layers.records)} layers, {page_total} Page2D elements "
        f"(lines={stream_sink.n_lines}, texts={stream_sink.n_texts}, polygons={stream_sink.n_polygons}, "
        f"polylines={stream_sink.n_polylines}, circles={stream_sink.n_circles}, arcs={stream_sink.n_arcs}, "
        f"ellipses={stream_sink.n_ellipses}, points={stream_sink.n_points}, leaders={stream_sink.n_leaders}, "
        f"hatches={stream_sink.n_hatches}, nurbs={stream_sink.n_nurbs}, dimensions={stream_sink.n_dimensions}), "
        f"{len(sent_defs)} asset definitions with {total_inserts} instances "
        f"from [{imported_str or 'nothing'}]"
        + (f"; recentered by ({offset_x:.3f}, {offset_y:.3f})"
           if offset_x or offset_y else "")
        + (f"; excluded paper-space {ps_total} [{ps_str}]" if ps_total else "")
        + (f"; skipped/unsupported [{skipped_str}]" if skipped_str else ""))

    channel.send_result(True, "", total_elements=total)


if __name__ == "__main__":
    try:
        run()
    except Exception:
        traceback.print_exc(file=sys.stderr)
        sys.exit(1)
