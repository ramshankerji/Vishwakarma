# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
# Note: This file may also be licensed under the MIT License on a case-by-case basis to commercial software vendors.
"""vishwakarma_api — high-throughput packed binary POD IPC for 2D extensions.

Zero protobuf runtime, zero per-entity Python objects on the wire:
  - Host -> Worker: raw stream header (VKDX magic, filename, size) followed by
    unframed raw file bytes on stdin until EOF (read in 4 MiB chunks).
  - Worker -> Host: 12-byte framed contiguous C POD arrays packed directly into
    reusable bytearrays with struct.Struct.pack_into / array('d'), matching
    code-core/ExtensionBinaryIPC.h byte-for-byte.
"""

from __future__ import annotations

from array import array
import struct
import sys
from typing import Iterator, Tuple

HOST_STREAM_MAGIC = 0x58444B56  # 'VKDX' little-endian
PROTOCOL_VERSION = 1
ASSET_MASTER_FLAG = 0x80000000
READ_CHUNK_BYTES = 1024 * 1024  # 1 MiB raw stdin chunks (keeps decoded line cache small & hot)

# Worker -> Host message type ids (must match ExtensionBinaryIPC::MsgType).
MSG_LAYERS = 1
MSG_LINES = 2
MSG_CIRCLES = 3
MSG_ARCS = 4
MSG_ELLIPSES = 5
MSG_POLYGONS = 6
MSG_POINTS = 7
MSG_POLYLINES = 8
MSG_TEXTS = 9
MSG_LEADERS = 10
MSG_HATCHES = 11
MSG_NURBS = 12
MSG_ASSET_DEF_BEGIN = 13
MSG_ASSET_INSERTS = 14
MSG_RECENTER_OFFSET = 15
MSG_LOG = 16
MSG_RESULT = 17
MSG_DIMENSIONS = 18

STYLE_FLAG_HAS_COLOR = 1 << 14
STYLE_FLAG_HAS_STYLE = 1 << 15

# Precompiled struct codecs matching ExtensionBinaryIPC.h static_assert layouts.
_S_HOST_HDR = struct.Struct("<III")          # 12 B
_S_U64 = struct.Struct("<Q")                 # 8 B
_S_U32 = struct.Struct("<I")                 # 4 B
_S_FRAME_HDR = struct.Struct("<III")         # 12 B
_S_LAYER_HDR = struct.Struct("<IIIIfI")      # 24 B
_S_LINE = struct.Struct("<4dIIIf")           # 48 B
_S_CIRCLE = struct.Struct("<3dIIIf")         # 40 B
_S_ARC = struct.Struct("<9dIIIf")            # 88 B
_S_ELLIPSE = struct.Struct("<5dIIIf")        # 56 B
_S_POLYGON = struct.Struct("<4dIIIIIf")      # 56 B
_S_POINT = struct.Struct("<2dfIIIIf")        # 40 B
_S_POLYLINE_HDR = struct.Struct("<IIIIIf")   # 24 B
_S_TEXT_HDR = struct.Struct("<2dffIIIIIf")   # 48 B
_S_LEADER_HDR = struct.Struct("<IIffIIIf")   # 32 B
_S_HATCH_HDR = struct.Struct("<2dIIffIIIf")  # 48 B
_S_NURBS_HDR = struct.Struct("<IIIIIIIf")    # 32 B
_S_DIM_HDR = struct.Struct("<6dffIIIIIf")    # 80 B
_S_ASSET_DEF = struct.Struct("<II2d")        # 24 B
_S_ASSET_INS = struct.Struct("<II5d")        # 48 B
_S_RECENTER = struct.Struct("<2d")           # 16 B
_S_RESULT_HDR = struct.Struct("<III")        # 12 B

# Streaming flush thresholds (keeps worker RAM flat and feeds host concurrently).
_CAP_LINES = 8192        # 384 KiB
_CAP_CIRCLES = 8192      # 320 KiB
_CAP_ARCS = 4096         # 352 KiB
_CAP_ELLIPSES = 4096     # 224 KiB
_CAP_POLYGONS = 4096     # 224 KiB
_CAP_POINTS = 8192       # 320 KiB
_CAP_INSERTS = 8192      # 384 KiB
_VAR_FLUSH_BYTES = 256 * 1024
_VAR_FLUSH_COUNT = 4096

# Prepacked WireStyle 4-tuple: (color_abgr, layer_key, flags, print_thickness).
Style4 = Tuple[int, int, int, float]
DEFAULT_STYLE4: Style4 = (0xFF000000, 0, 0, 1.0)


def pack_style_flags(property_mode: int, line_type: int, thickness_mode: int,
                     has_color: bool = True, has_style: bool = True) -> int:
    flags = ((property_mode & 0x1FF) |
             ((line_type & 0x7) << 9) |
             ((thickness_mode & 0x3) << 12))
    if has_color:
        flags |= STYLE_FLAG_HAS_COLOR
    if has_style:
        flags |= STYLE_FLAG_HAS_STYLE
    return flags


def _pack_points_xy(pts) -> bytes:
    arr = array("d")
    append = arr.append
    for px, py in pts:
        append(px)
        append(py)
    return arr.tobytes()


def _pack_points_xyw(cps) -> bytes:
    arr = array("d")
    append = arr.append
    for x, y, w in cps:
        append(x)
        append(y)
        append(w)
    return arr.tobytes()


class HostChannel:
    """Zero-protobuf streaming binary POD channel over stdin/stdout."""

    def __init__(self, in_stream=None, out_stream=None):
        self._in = sys.stdin.buffer if in_stream is None else in_stream
        self._out = sys.stdout.buffer if out_stream is None else out_stream

        # Reusable fixed-size staging buffers for plain model-space geometry.
        self._line_buf = bytearray(_CAP_LINES * 48)
        self._line_n = 0
        self._circle_buf = bytearray(_CAP_CIRCLES * 40)
        self._circle_n = 0
        self._arc_buf = bytearray(_CAP_ARCS * 88)
        self._arc_n = 0
        self._ellipse_buf = bytearray(_CAP_ELLIPSES * 56)
        self._ellipse_n = 0
        self._polygon_buf = bytearray(_CAP_POLYGONS * 56)
        self._polygon_n = 0
        self._point_buf = bytearray(_CAP_POINTS * 40)
        self._point_n = 0
        self._insert_buf = bytearray(_CAP_INSERTS * 48)
        self._insert_n = 0

        # Variable-length staging buffers.
        self._poly_buf = bytearray()
        self._poly_n = 0
        self._text_buf = bytearray()
        self._text_n = 0
        self._leader_buf = bytearray()
        self._leader_n = 0
        self._hatch_buf = bytearray()
        self._hatch_n = 0
        self._nurbs_buf = bytearray()
        self._nurbs_n = 0
        self._dim_buf = bytearray()
        self._dim_n = 0

        # Bind hot pack_into functions as attributes for fast CPython dispatch.
        self._pack_line = _S_LINE.pack_into
        self._pack_circle = _S_CIRCLE.pack_into
        self._pack_arc = _S_ARC.pack_into
        self._pack_ellipse = _S_ELLIPSE.pack_into
        self._pack_polygon = _S_POLYGON.pack_into
        self._pack_point = _S_POINT.pack_into
        self._pack_insert = _S_ASSET_INS.pack_into

    def _read_exact(self, count: int) -> bytes:
        chunks = []
        remaining = count
        read = self._in.read
        while remaining > 0:
            chunk = read(remaining)
            if not chunk:
                raise EOFError("host closed the stdin pipe")
            chunks.append(chunk)
            remaining -= len(chunk)
        return b"".join(chunks)

    def recv_import_stream(self) -> Tuple[str, int, Iterator[bytes]]:
        """Read HostStreamHeader and yield unframed 4 MiB file chunks until EOF."""
        magic, version, name_bytes = _S_HOST_HDR.unpack(self._read_exact(12))
        if magic != HOST_STREAM_MAGIC or version != PROTOCOL_VERSION:
            raise ValueError(f"bad host stream header: magic=0x{magic:08x} version={version}")
        if name_bytes > 4096:
            raise ValueError(f"file name length {name_bytes} out of range")
        file_name = self._read_exact(name_bytes).decode("utf-8", errors="replace") if name_bytes else ""
        (total_bytes,) = _S_U64.unpack(self._read_exact(8))

        def _raw_chunks() -> Iterator[bytes]:
            read = self._in.read
            while True:
                chunk = read(READ_CHUNK_BYTES)
                if not chunk:
                    return
                yield chunk

        return file_name, total_bytes, _raw_chunks()

    def _write_frame(self, msg_type: int, count: int, payload) -> None:
        out = self._out
        out.write(_S_FRAME_HDR.pack(msg_type, count, len(payload)))
        if payload:
            out.write(payload)

    def _write_frame_slice(self, msg_type: int, count: int, buf: bytearray, nbytes: int) -> None:
        out = self._out
        out.write(_S_FRAME_HDR.pack(msg_type, count, nbytes))
        if nbytes:
            mv = memoryview(buf)[:nbytes]
            out.write(mv)
            mv.release()

    # -- Streaming fixed-POD emitters --------------------------------------

    def emit_line(self, x1: float, y1: float, x2: float, y2: float, style: Style4) -> None:
        n = self._line_n
        self._pack_line(self._line_buf, n * 48, x1, y1, x2, y2, style[0], style[1], style[2], style[3])
        n += 1
        if n >= _CAP_LINES:
            self._write_frame_slice(MSG_LINES, n, self._line_buf, n * 48)
            self._line_n = 0
        else:
            self._line_n = n

    def emit_circle(self, cx: float, cy: float, r: float, style: Style4) -> None:
        n = self._circle_n
        self._pack_circle(self._circle_buf, n * 40, cx, cy, r, style[0], style[1], style[2], style[3])
        n += 1
        if n >= _CAP_CIRCLES:
            self._write_frame_slice(MSG_CIRCLES, n, self._circle_buf, n * 40)
            self._circle_n = 0
        else:
            self._circle_n = n

    def emit_arc(self, cx: float, cy: float, rx: float, ry: float, rot: float,
                 sx: float, sy: float, ex: float, ey: float, style: Style4) -> None:
        n = self._arc_n
        self._pack_arc(self._arc_buf, n * 88, cx, cy, rx, ry, rot, sx, sy, ex, ey,
                       style[0], style[1], style[2], style[3])
        n += 1
        if n >= _CAP_ARCS:
            self._write_frame_slice(MSG_ARCS, n, self._arc_buf, n * 88)
            self._arc_n = 0
        else:
            self._arc_n = n

    def emit_ellipse(self, cx: float, cy: float, rx: float, ry: float, rot: float, style: Style4) -> None:
        n = self._ellipse_n
        self._pack_ellipse(self._ellipse_buf, n * 56, cx, cy, rx, ry, rot,
                           style[0], style[1], style[2], style[3])
        n += 1
        if n >= _CAP_ELLIPSES:
            self._write_frame_slice(MSG_ELLIPSES, n, self._ellipse_buf, n * 56)
            self._ellipse_n = 0
        else:
            self._ellipse_n = n

    def emit_polygon(self, cx: float, cy: float, r: float, segs: int, rot_deg: float, style: Style4) -> None:
        n = self._polygon_n
        self._pack_polygon(self._polygon_buf, n * 56, cx, cy, r, rot_deg, segs, 0,
                           style[0], style[1], style[2], style[3])
        n += 1
        if n >= _CAP_POLYGONS:
            self._write_frame_slice(MSG_POLYGONS, n, self._polygon_buf, n * 56)
            self._polygon_n = 0
        else:
            self._polygon_n = n

    def emit_point(self, x: float, y: float, size_px: float, style: Style4) -> None:
        n = self._point_n
        self._pack_point(self._point_buf, n * 40, x, y, size_px, 0,
                         style[0], style[1], style[2], style[3])
        n += 1
        if n >= _CAP_POINTS:
            self._write_frame_slice(MSG_POINTS, n, self._point_buf, n * 40)
            self._point_n = 0
        else:
            self._point_n = n

    def emit_asset_insert(self, asset_key: int, x: float, y: float,
                          sx: float, sy: float, rot_deg: float) -> None:
        n = self._insert_n
        self._pack_insert(self._insert_buf, n * 48, asset_key, 0, x, y, sx, sy, rot_deg)
        n += 1
        if n >= _CAP_INSERTS:
            self._write_frame_slice(MSG_ASSET_INSERTS, n, self._insert_buf, n * 48)
            self._insert_n = 0
        else:
            self._insert_n = n

    # -- Streaming variable-length emitters --------------------------------

    def emit_polyline(self, pts_xy, is_closed: bool, style: Style4) -> None:
        self._poly_buf += _S_POLYLINE_HDR.pack(
            len(pts_xy), 1 if is_closed else 0, style[0], style[1], style[2], style[3])
        self._poly_buf += _pack_points_xy(pts_xy)
        self._poly_n += 1
        if self._poly_n >= _VAR_FLUSH_COUNT or len(self._poly_buf) >= _VAR_FLUSH_BYTES:
            self._write_frame(MSG_POLYLINES, self._poly_n, self._poly_buf)
            self._poly_buf.clear()
            self._poly_n = 0

    def emit_text(self, x: float, y: float, height: float, rot_rad: float,
                  just: int, text: str, style: Style4) -> None:
        raw = text.encode("utf-8")
        if not raw or len(raw) > 4096:
            raw = raw[:4096]
            if not raw:
                return
        self._text_buf += _S_TEXT_HDR.pack(
            x, y, height, rot_rad, just, len(raw), style[0], style[1], style[2], style[3])
        self._text_buf += raw
        self._text_n += 1
        if self._text_n >= _VAR_FLUSH_COUNT or len(self._text_buf) >= _VAR_FLUSH_BYTES:
            self._write_frame(MSG_TEXTS, self._text_n, self._text_buf)
            self._text_buf.clear()
            self._text_n = 0

    def emit_leader(self, pts_xy, text: str, text_height: float, arrow_size: float, style: Style4) -> None:
        raw = text.encode("utf-8")[:4096] if text else b""
        self._leader_buf += _S_LEADER_HDR.pack(
            len(pts_xy), len(raw), text_height, arrow_size, style[0], style[1], style[2], style[3])
        self._leader_buf += _pack_points_xy(pts_xy)
        if raw:
            self._leader_buf += raw
        self._leader_n += 1
        if self._leader_n >= _VAR_FLUSH_COUNT or len(self._leader_buf) >= _VAR_FLUSH_BYTES:
            self._write_frame(MSG_LEADERS, self._leader_n, self._leader_buf)
            self._leader_buf.clear()
            self._leader_n = 0

    def emit_hatch(self, loops_xy, ox: float, oy: float, pattern: int,
                   pattern_scale: float, pattern_angle_deg: float, style: Style4) -> None:
        self._hatch_buf += _S_HATCH_HDR.pack(
            ox, oy, len(loops_xy), pattern, pattern_scale, pattern_angle_deg,
            style[0], style[1], style[2], style[3])
        for lp in loops_xy:
            self._hatch_buf += _S_U32.pack(len(lp))
            self._hatch_buf += _pack_points_xy(lp)
        self._hatch_n += 1
        if self._hatch_n >= _VAR_FLUSH_COUNT or len(self._hatch_buf) >= _VAR_FLUSH_BYTES:
            self._write_frame(MSG_HATCHES, self._hatch_n, self._hatch_buf)
            self._hatch_buf.clear()
            self._hatch_n = 0

    def emit_nurbs(self, cps_xyw, knots, degree: int, is_closed: bool, style: Style4) -> None:
        self._nurbs_buf += _S_NURBS_HDR.pack(
            len(cps_xyw), len(knots), degree, 1 if is_closed else 0,
            style[0], style[1], style[2], style[3])
        self._nurbs_buf += _pack_points_xyw(cps_xyw)
        if knots:
            self._nurbs_buf += array("d", knots).tobytes()
        self._nurbs_n += 1
        if self._nurbs_n >= _VAR_FLUSH_COUNT or len(self._nurbs_buf) >= _VAR_FLUSH_BYTES:
            self._write_frame(MSG_NURBS, self._nurbs_n, self._nurbs_buf)
            self._nurbs_buf.clear()
            self._nurbs_n = 0

    def emit_dimension(self, p1x: float, p1y: float, p2x: float, p2y: float,
                       dlx: float, dly: float, text_height: float, arrow_size: float,
                       kind: int, text_override: str, style: Style4) -> None:
        raw = text_override.encode("utf-8")[:4096] if text_override else b""
        self._dim_buf += _S_DIM_HDR.pack(
            p1x, p1y, p2x, p2y, dlx, dly, text_height, arrow_size,
            kind, len(raw), style[0], style[1], style[2], style[3])
        if raw:
            self._dim_buf += raw
        self._dim_n += 1
        if self._dim_n >= _VAR_FLUSH_COUNT or len(self._dim_buf) >= _VAR_FLUSH_BYTES:
            self._write_frame(MSG_DIMENSIONS, self._dim_n, self._dim_buf)
            self._dim_buf.clear()
            self._dim_n = 0

    def flush_all(self) -> None:
        if self._line_n:
            self._write_frame_slice(MSG_LINES, self._line_n, self._line_buf, self._line_n * 48)
            self._line_n = 0
        if self._circle_n:
            self._write_frame_slice(MSG_CIRCLES, self._circle_n, self._circle_buf, self._circle_n * 40)
            self._circle_n = 0
        if self._arc_n:
            self._write_frame_slice(MSG_ARCS, self._arc_n, self._arc_buf, self._arc_n * 88)
            self._arc_n = 0
        if self._ellipse_n:
            self._write_frame_slice(MSG_ELLIPSES, self._ellipse_n, self._ellipse_buf, self._ellipse_n * 56)
            self._ellipse_n = 0
        if self._polygon_n:
            self._write_frame_slice(MSG_POLYGONS, self._polygon_n, self._polygon_buf, self._polygon_n * 56)
            self._polygon_n = 0
        if self._point_n:
            self._write_frame_slice(MSG_POINTS, self._point_n, self._point_buf, self._point_n * 40)
            self._point_n = 0
        if self._insert_n:
            self._write_frame_slice(MSG_ASSET_INSERTS, self._insert_n, self._insert_buf, self._insert_n * 48)
            self._insert_n = 0
        if self._poly_n:
            self._write_frame(MSG_POLYLINES, self._poly_n, self._poly_buf)
            self._poly_buf.clear()
            self._poly_n = 0
        if self._text_n:
            self._write_frame(MSG_TEXTS, self._text_n, self._text_buf)
            self._text_buf.clear()
            self._text_n = 0
        if self._leader_n:
            self._write_frame(MSG_LEADERS, self._leader_n, self._leader_buf)
            self._leader_buf.clear()
            self._leader_n = 0
        if self._hatch_n:
            self._write_frame(MSG_HATCHES, self._hatch_n, self._hatch_buf)
            self._hatch_buf.clear()
            self._hatch_n = 0
        if self._nurbs_n:
            self._write_frame(MSG_NURBS, self._nurbs_n, self._nurbs_buf)
            self._nurbs_buf.clear()
            self._nurbs_n = 0
        if self._dim_n:
            self._write_frame(MSG_DIMENSIONS, self._dim_n, self._dim_buf)
            self._dim_buf.clear()
            self._dim_n = 0
        self._out.flush()

    # -- Asset2D definition batch sender (reuses the same POD layouts with ASSET_MASTER_FLAG) --
    # Every primitive list is chunked to stay well under ExtensionBinaryIPC::kMaxFramePayload (32 MiB)
    # even for jumbo 100k+-entity XREF blocks.

    def send_asset_definition(self, asset_key: int, base_x: float, base_y: float, bag) -> None:
        self._write_frame(MSG_ASSET_DEF_BEGIN, 1, _S_ASSET_DEF.pack(asset_key, 0, base_x, base_y))
        if bag.lines:
            pack = _S_LINE.pack_into
            items = bag.lines
            total = len(items)
            buf = bytearray(min(total, _CAP_LINES) * 48)
            for start in range(0, total, _CAP_LINES):
                end = min(start + _CAP_LINES, total)
                n = end - start
                for i in range(n):
                    x1, y1, x2, y2, st = items[start + i]
                    pack(buf, i * 48, x1, y1, x2, y2, st[0], st[1], st[2], st[3])
                self._write_frame_slice(MSG_LINES | ASSET_MASTER_FLAG, n, buf, n * 48)
        if bag.circles:
            pack = _S_CIRCLE.pack_into
            items = bag.circles
            total = len(items)
            buf = bytearray(min(total, _CAP_CIRCLES) * 40)
            for start in range(0, total, _CAP_CIRCLES):
                end = min(start + _CAP_CIRCLES, total)
                n = end - start
                for i in range(n):
                    cx, cy, r, st = items[start + i]
                    pack(buf, i * 40, cx, cy, r, st[0], st[1], st[2], st[3])
                self._write_frame_slice(MSG_CIRCLES | ASSET_MASTER_FLAG, n, buf, n * 40)
        if bag.arcs:
            pack = _S_ARC.pack_into
            items = bag.arcs
            total = len(items)
            buf = bytearray(min(total, _CAP_ARCS) * 88)
            for start in range(0, total, _CAP_ARCS):
                end = min(start + _CAP_ARCS, total)
                n = end - start
                for i in range(n):
                    cx, cy, rx, ry, rot, sx, sy, ex, ey, st = items[start + i]
                    pack(buf, i * 88, cx, cy, rx, ry, rot, sx, sy, ex, ey, st[0], st[1], st[2], st[3])
                self._write_frame_slice(MSG_ARCS | ASSET_MASTER_FLAG, n, buf, n * 88)
        if bag.ellipses:
            pack = _S_ELLIPSE.pack_into
            items = bag.ellipses
            total = len(items)
            buf = bytearray(min(total, _CAP_ELLIPSES) * 56)
            for start in range(0, total, _CAP_ELLIPSES):
                end = min(start + _CAP_ELLIPSES, total)
                n = end - start
                for i in range(n):
                    cx, cy, rx, ry, rot, st = items[start + i]
                    pack(buf, i * 56, cx, cy, rx, ry, rot, st[0], st[1], st[2], st[3])
                self._write_frame_slice(MSG_ELLIPSES | ASSET_MASTER_FLAG, n, buf, n * 56)
        if bag.polygons:
            pack = _S_POLYGON.pack_into
            items = bag.polygons
            total = len(items)
            buf = bytearray(min(total, _CAP_POLYGONS) * 56)
            for start in range(0, total, _CAP_POLYGONS):
                end = min(start + _CAP_POLYGONS, total)
                n = end - start
                for i in range(n):
                    cx, cy, r, cnt, rot, st = items[start + i]
                    pack(buf, i * 56, cx, cy, r, rot, cnt, 0, st[0], st[1], st[2], st[3])
                self._write_frame_slice(MSG_POLYGONS | ASSET_MASTER_FLAG, n, buf, n * 56)
        if bag.points:
            pack = _S_POINT.pack_into
            items = bag.points
            total = len(items)
            buf = bytearray(min(total, _CAP_POINTS) * 40)
            for start in range(0, total, _CAP_POINTS):
                end = min(start + _CAP_POINTS, total)
                n = end - start
                for i in range(n):
                    x, y, sz, st = items[start + i]
                    pack(buf, i * 40, x, y, sz, 0, st[0], st[1], st[2], st[3])
                self._write_frame_slice(MSG_POINTS | ASSET_MASTER_FLAG, n, buf, n * 40)
        if bag.polylines:
            buf = bytearray()
            cnt = 0
            for pts_xy, is_closed, st in bag.polylines:
                buf += _S_POLYLINE_HDR.pack(len(pts_xy), 1 if is_closed else 0, st[0], st[1], st[2], st[3])
                buf += _pack_points_xy(pts_xy)
                cnt += 1
                if len(buf) >= _VAR_FLUSH_BYTES or cnt >= _VAR_FLUSH_COUNT:
                    self._write_frame(MSG_POLYLINES | ASSET_MASTER_FLAG, cnt, buf)
                    buf.clear()
                    cnt = 0
            if cnt:
                self._write_frame(MSG_POLYLINES | ASSET_MASTER_FLAG, cnt, buf)
        if bag.texts:
            buf = bytearray()
            cnt = 0
            for x, y, h, rot, just, txt, st in bag.texts:
                raw = txt.encode("utf-8")[:4096]
                if not raw:
                    continue
                buf += _S_TEXT_HDR.pack(x, y, h, rot, just, len(raw), st[0], st[1], st[2], st[3])
                buf += raw
                cnt += 1
                if len(buf) >= _VAR_FLUSH_BYTES or cnt >= _VAR_FLUSH_COUNT:
                    self._write_frame(MSG_TEXTS | ASSET_MASTER_FLAG, cnt, buf)
                    buf.clear()
                    cnt = 0
            if cnt:
                self._write_frame(MSG_TEXTS | ASSET_MASTER_FLAG, cnt, buf)
        if bag.leaders:
            buf = bytearray()
            cnt = 0
            for pts_xy, txt, th, asz, st in bag.leaders:
                raw = txt.encode("utf-8")[:4096] if txt else b""
                buf += _S_LEADER_HDR.pack(len(pts_xy), len(raw), th, asz, st[0], st[1], st[2], st[3])
                buf += _pack_points_xy(pts_xy)
                if raw:
                    buf += raw
                cnt += 1
                if len(buf) >= _VAR_FLUSH_BYTES or cnt >= _VAR_FLUSH_COUNT:
                    self._write_frame(MSG_LEADERS | ASSET_MASTER_FLAG, cnt, buf)
                    buf.clear()
                    cnt = 0
            if cnt:
                self._write_frame(MSG_LEADERS | ASSET_MASTER_FLAG, cnt, buf)
        if bag.hatches:
            buf = bytearray()
            cnt = 0
            for loops_xy, ox, oy, pat, ps, pa, st in bag.hatches:
                buf += _S_HATCH_HDR.pack(ox, oy, len(loops_xy), pat, ps, pa, st[0], st[1], st[2], st[3])
                for lp in loops_xy:
                    buf += _S_U32.pack(len(lp))
                    buf += _pack_points_xy(lp)
                cnt += 1
                if len(buf) >= _VAR_FLUSH_BYTES or cnt >= _VAR_FLUSH_COUNT:
                    self._write_frame(MSG_HATCHES | ASSET_MASTER_FLAG, cnt, buf)
                    buf.clear()
                    cnt = 0
            if cnt:
                self._write_frame(MSG_HATCHES | ASSET_MASTER_FLAG, cnt, buf)
        if bag.nurbs:
            buf = bytearray()
            cnt = 0
            for cps, knots, deg, cl, st in bag.nurbs:
                buf += _S_NURBS_HDR.pack(len(cps), len(knots), deg, 1 if cl else 0, st[0], st[1], st[2], st[3])
                buf += _pack_points_xyw(cps)
                if knots:
                    buf += array("d", knots).tobytes()
                cnt += 1
                if len(buf) >= _VAR_FLUSH_BYTES or cnt >= _VAR_FLUSH_COUNT:
                    self._write_frame(MSG_NURBS | ASSET_MASTER_FLAG, cnt, buf)
                    buf.clear()
                    cnt = 0
            if cnt:
                self._write_frame(MSG_NURBS | ASSET_MASTER_FLAG, cnt, buf)
        if bag.dimensions:
            buf = bytearray()
            cnt = 0
            for p1x, p1y, p2x, p2y, dlx, dly, th, asz, kind, txt, st in bag.dimensions:
                raw = txt.encode("utf-8")[:4096] if txt else b""
                buf += _S_DIM_HDR.pack(
                    p1x, p1y, p2x, p2y, dlx, dly, th, asz,
                    kind, len(raw), st[0], st[1], st[2], st[3])
                if raw:
                    buf += raw
                cnt += 1
                if len(buf) >= _VAR_FLUSH_BYTES or cnt >= _VAR_FLUSH_COUNT:
                    self._write_frame(MSG_DIMENSIONS | ASSET_MASTER_FLAG, cnt, buf)
                    buf.clear()
                    cnt = 0
            if cnt:
                self._write_frame(MSG_DIMENSIONS | ASSET_MASTER_FLAG, cnt, buf)

    # -- Control & metadata frames -----------------------------------------

    def send_layers(self, layers) -> None:
        if not layers:
            return
        buf = bytearray()
        for (layer_key, name, color_abgr, line_type, print_thickness,
             print_thickness_mode, is_visible, is_locked) in layers:
            raw_name = name.encode("utf-8")[:63]
            if not raw_name:
                raw_name = b"0"
            flags = ((1 if is_visible else 0) |
                     (2 if is_locked else 0) |
                     ((line_type & 0x7) << 8) |
                     ((print_thickness_mode & 0x3) << 12))
            buf += _S_LAYER_HDR.pack(layer_key, color_abgr, flags, len(raw_name), print_thickness, 0)
            buf += raw_name
        self._write_frame(MSG_LAYERS, len(layers), buf)

    def send_recenter(self, dx: float, dy: float) -> None:
        self._write_frame(MSG_RECENTER_OFFSET, 1, _S_RECENTER.pack(dx, dy))

    def send_log(self, text: str) -> None:
        raw = text.encode("utf-8", errors="replace")[:2000]
        self._write_frame(MSG_LOG, 0, raw)
        self._out.flush()

    def send_result(self, success: bool, error: str = "", total_elements: int = 0) -> None:
        raw_err = error.encode("utf-8", errors="replace")[:2000] if error else b""
        payload = _S_RESULT_HDR.pack(1 if success else 0, total_elements & 0xFFFFFFFF, len(raw_err)) + raw_err
        self._write_frame(MSG_RESULT, 0, payload)
        self._out.flush()
