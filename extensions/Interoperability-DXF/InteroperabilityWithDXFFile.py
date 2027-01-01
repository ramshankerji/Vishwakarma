# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
# DXF Format is a registered trademark of Autodesk, Inc. in the USA and/or other countries.
# This file has been developed by Claude Fable 5 using DXF Specification released by Autodesk.
# autocad_2012_pdf_dxf-reference_enu.pdf and some sample DXF files from Internet.
# High-throughput chunk-buffered streaming reader for multi-GB ASCII DXF files.

"""Pure-Python high-throughput streaming reader for ASCII DXF files (R12..2024).

Processes 4 MiB chunks directly with a flat cursor (no per-tag generator yield,
fast group-code lookup table, zero-copy fast-path when no 101/102/1001 metadata
is present, single-pass parsers for hot entity types, and optional streaming
`on_entity` callback so ENTITIES never accumulates millions of objects in RAM).

Security posture (input files are untrusted):
  - Hard caps on total streamed bytes (4 GiB) and tag count (500M) bound work.
  - Fully iterative (no recursion) with monotonically advancing cursor.
  - Numeric values are range-checked (finite floats, int32 integers).
  - C0/DEL control characters are stripped per chunk up front.
  - Lines split on raw '\n' bytes only (never str.splitlines()), preventing
    tag desynchronization and multi-byte UTF-8 splits across chunk boundaries.
  - Group codes validated strictly in 0..1071 ASCII decimal.
"""

from __future__ import annotations

import math
import re
import sys
from collections import Counter
from dataclasses import dataclass, field
from typing import Callable, Dict, Iterable, Iterator, List, Optional, Tuple

MAX_FILE_BYTES = 4 * 1024 * 1024 * 1024   # 4 GiB streamed cap
MAX_TAGS = 500_000_000                     # 500M tags
_FILE_READ_CHUNK_BYTES = 4 * 1024 * 1024   # 4 MiB chunks for CLI/file reads

_MAX_GROUP_CODE = 1071
_INT32_MIN, _INT32_MAX = -2**31, 2**31 - 1

_CTRL_CHARS_RE = re.compile('[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]')
_CTRL_STRIP_TABLE = {c: None for c in (*range(0x00, 0x09), 0x0b, 0x0c,
                                       *range(0x0e, 0x20), 0x7f)}
_RAW_SEC_END_RE = re.compile(rb'(?:^|\n)[ \t]*0[ \t]*\r?\n[ \t]*(ENDSEC|SECTION)[ \t]*(?:\r?\n|$)')
_RAW_BLK_MARKER_RE = re.compile(rb'(?:^|\n)[ \t]*0[ \t]*\r?\n[ \t]*(BLOCK|ENDBLK|ENDSEC|SECTION)[ \t]*(?:\r?\n|$)')
_RAW_CODE0_RE = re.compile(rb'(?:^|\n)[ \t]*0[ \t]*\r?\n')
_RAW_CODE2_RE = re.compile(rb'(?:^|\n)[ \t]*2[ \t]*\r?\n([^\r\n]+)')

_isfinite = math.isfinite

# Fast lookup table for common ASCII group-code spellings (AutoCAD emits 3-char
# right-aligned codes like '  0', ' 10', ' 20', '  8' plus unpadded '0', '10').
_CODE_MAP: Dict[str, int] = {}
for _c in range(_MAX_GROUP_CODE + 1):
    _s = str(_c)
    _CODE_MAP[_s] = _c
    if _c < 10:
        _CODE_MAP['  ' + _s] = _c
        _CODE_MAP[' ' + _s] = _c
        _CODE_MAP['   ' + _s] = _c
    elif _c < 100:
        _CODE_MAP[' ' + _s] = _c
        _CODE_MAP['  ' + _s] = _c
    elif _c < 1000:
        _CODE_MAP[' ' + _s] = _c


class DxfError(Exception):
    """Raised when the file is not a readable ASCII DXF file."""


def _f(value: str, default: float = 0.0) -> float:
    try:
        result = float(value)
    except ValueError:
        return default
    return result if _isfinite(result) else default


def _i(value: str, default: int = 0) -> int:
    try:
        result = int(value)
    except ValueError:
        return default
    return result if _INT32_MIN <= result <= _INT32_MAX else default


# ---------------------------------------------------------------------------
# Symbol table records
# ---------------------------------------------------------------------------

@dataclass(slots=True)
class Layer:
    name: str = ''
    color: int = 7            # ACI color; negative means the layer is off
    linetype: str = 'Continuous'
    flags: int = 0            # bit 1 = frozen, bit 4 = locked
    lineweight: int = -3      # 1/100 mm; -3 = default
    plottable: bool = True
    true_color: Optional[int] = None  # 24-bit RGB if present (code 420)

    @property
    def is_off(self) -> bool:
        return self.color < 0

    @property
    def is_frozen(self) -> bool:
        return bool(self.flags & 1)

    @property
    def is_locked(self) -> bool:
        return bool(self.flags & 4)


@dataclass(slots=True)
class Linetype:
    name: str = ''
    description: str = ''
    pattern_length: float = 0.0
    dashes: List[float] = field(default_factory=list)


@dataclass(slots=True)
class TextStyle:
    name: str = ''
    font: str = ''
    bigfont: str = ''
    height: float = 0.0
    width_factor: float = 1.0
    oblique_angle: float = 0.0
    flags: int = 0


@dataclass(slots=True)
class DimStyle:
    name: str = ''
    overrides: Dict[int, str] = field(default_factory=dict)


# ---------------------------------------------------------------------------
# Entities
# ---------------------------------------------------------------------------

Point3 = Tuple[float, float, float]


@dataclass(slots=True)
class Entity:
    layer: str = '0'
    linetype: str = 'ByLayer'
    color: int = 256                  # ACI; 256 = ByLayer, 0 = ByBlock
    true_color: Optional[int] = None  # 24-bit 0x00RRGGBB if present (code 420)
    lineweight: int = -1              # 1/100 mm; -1 = ByLayer, -2 = ByBlock, -3 = Default
    linetype_scale: float = 1.0
    handle: str = ''
    extrusion: Point3 = (0.0, 0.0, 1.0)
    is_construction: bool = False     # True when XDATA marks ACAD_BCONSTRUCTION


@dataclass(slots=True)
class Line(Entity):
    start: Point3 = (0.0, 0.0, 0.0)
    end: Point3 = (0.0, 0.0, 0.0)


@dataclass(slots=True)
class DxfPoint(Entity):
    location: Point3 = (0.0, 0.0, 0.0)


@dataclass(slots=True)
class Circle(Entity):
    center: Point3 = (0.0, 0.0, 0.0)
    radius: float = 0.0


@dataclass(slots=True)
class Arc(Circle):
    start_angle: float = 0.0  # degrees, counter-clockwise
    end_angle: float = 0.0


@dataclass(slots=True)
class Ellipse(Entity):
    center: Point3 = (0.0, 0.0, 0.0)
    major_axis: Point3 = (0.0, 0.0, 0.0)
    ratio: float = 1.0
    start_param: float = 0.0
    end_param: float = 6.283185307179586


@dataclass(slots=True)
class LWPolyline(Entity):
    closed: bool = False
    const_width: float = 0.0
    elevation: float = 0.0
    vertices: List[Tuple[float, float, float]] = field(default_factory=list)


@dataclass(slots=True)
class Polyline(Entity):
    flags: int = 0
    vertices: List[Tuple[float, float, float, float]] = field(default_factory=list)

    @property
    def closed(self) -> bool:
        return bool(self.flags & 1)


@dataclass(slots=True)
class Text(Entity):
    text: str = ''
    insert: Point3 = (0.0, 0.0, 0.0)
    align_point: Point3 = (0.0, 0.0, 0.0)
    has_align_point: bool = False
    height: float = 1.0
    rotation: float = 0.0
    width_factor: float = 1.0
    oblique_angle: float = 0.0
    style: str = 'Standard'
    halign: int = 0
    valign: int = 0


@dataclass(slots=True)
class Attrib(Text):
    tag: str = ''
    flags: int = 0


@dataclass(slots=True)
class MText(Entity):
    text: str = ''
    insert: Point3 = (0.0, 0.0, 0.0)
    height: float = 1.0
    ref_width: float = 0.0
    rotation: float = 0.0
    attachment: int = 1
    style: str = 'Standard'
    line_spacing_factor: float = 1.0


@dataclass(slots=True)
class Dimension(Entity):
    block_name: str = ''
    dim_style: str = 'Standard'
    dim_type: int = 0
    text: str = ''
    measurement: float = 0.0
    defpoint: Point3 = (0.0, 0.0, 0.0)
    text_midpoint: Point3 = (0.0, 0.0, 0.0)
    defpoint2: Point3 = (0.0, 0.0, 0.0)
    defpoint3: Point3 = (0.0, 0.0, 0.0)
    defpoint4: Point3 = (0.0, 0.0, 0.0)
    angle: float = 0.0


@dataclass(slots=True)
class Solid(Entity):
    corners: List[Point3] = field(default_factory=list)


@dataclass(slots=True)
class Spline(Entity):
    flags: int = 0
    degree: int = 3
    knots: List[float] = field(default_factory=list)
    weights: List[float] = field(default_factory=list)
    control_points: List[Point3] = field(default_factory=list)
    fit_points: List[Point3] = field(default_factory=list)


@dataclass(slots=True)
class Leader(Entity):
    dim_style: str = 'Standard'
    has_arrowhead: bool = True
    path_type: int = 0
    vertices: List[Point3] = field(default_factory=list)


@dataclass(slots=True)
class Hatch(Entity):
    pattern_name: str = 'SOLID'
    solid_fill: bool = False
    pattern_angle: float = 0.0
    pattern_scale: float = 1.0
    origin: Tuple[float, float] = (0.0, 0.0)
    loops: List[List[Tuple[float, float]]] = field(default_factory=list)


@dataclass(slots=True)
class Insert(Entity):
    name: str = ''
    insert: Point3 = (0.0, 0.0, 0.0)
    x_scale: float = 1.0
    y_scale: float = 1.0
    z_scale: float = 1.0
    rotation: float = 0.0
    col_count: int = 1
    row_count: int = 1
    col_spacing: float = 0.0
    row_spacing: float = 0.0
    has_attribs: bool = False
    attribs: List[Attrib] = field(default_factory=list)


@dataclass(slots=True)
class Block:
    name: str = ''
    base: Point3 = (0.0, 0.0, 0.0)
    flags: int = 0
    entities: List[Entity] = field(default_factory=list)


@dataclass(slots=True)
class DxfDocument:
    name: str = ''
    header: Dict[str, object] = field(default_factory=dict)
    layers: Dict[str, Layer] = field(default_factory=dict)
    linetypes: Dict[str, Linetype] = field(default_factory=dict)
    text_styles: Dict[str, TextStyle] = field(default_factory=dict)
    dim_styles: Dict[str, DimStyle] = field(default_factory=dict)
    entities: List[Entity] = field(default_factory=list)
    blocks: Dict[str, Block] = field(default_factory=dict)
    _raw_blocks: Dict[str, Tuple[Point3, int, bytes]] = field(default_factory=dict)
    read_counts: Counter = field(default_factory=Counter)
    discarded_counts: Counter = field(default_factory=Counter)
    paper_space_counts: Counter = field(default_factory=Counter)

    @property
    def acadver(self) -> str:
        return str(self.header.get('$ACADVER', ''))

    def has_block(self, name: str) -> bool:
        return name in self.blocks or name in self._raw_blocks

    def get_block(self, name: str) -> Optional[Block]:
        """Return parsed Block, lazily parsing raw BLOCK bytes on first reference."""
        blk = self.blocks.get(name)
        if blk is not None:
            return blk
        raw = self._raw_blocks.pop(name, None)
        if raw is None:
            return None
        base, flags, body_bytes = raw
        blk = Block(name=name, base=base, flags=flags)
        if body_bytes:
            bcur = _ChunkCursor((body_bytes,))
            bcur._checked_header = True
            _parse_entity_run(bcur, self, blk.entities, ('ENDBLK', 'ENDSEC', 'SECTION'), count_read=False)
        self.blocks[name] = blk
        return blk


# ---------------------------------------------------------------------------
# Fast chunk-buffered flat cursor (zero per-tag generator overhead)
# ---------------------------------------------------------------------------

Tag = Tuple[int, str]


def _decode_chunk_lines(raw_slice: bytes) -> List[str]:
    try:
        text = raw_slice.decode('utf-8')
        if '\r' in text:
            text = text.replace('\r', '')
        if _CTRL_CHARS_RE.search(text):
            text = text.translate(_CTRL_STRIP_TABLE)
        return text.split('\n')
    except UnicodeDecodeError:
        out: List[str] = []
        for raw_line in raw_slice.split(b'\n'):
            if raw_line.endswith(b'\r'):
                raw_line = raw_line[:-1]
            try:
                line = raw_line.decode('utf-8')
            except UnicodeDecodeError:
                line = raw_line.decode('cp1252', errors='replace')
            if _CTRL_CHARS_RE.search(line):
                line = line.translate(_CTRL_STRIP_TABLE)
            out.append(line)
        return out


def _parse_code_slow(code_line: str, line_no: int) -> int:
    s = code_line.strip()
    if not s.isascii():
        raise DxfError(f'Non-ASCII group code {s[:32]!r} at line {line_no}')
    try:
        code = int(s)
    except ValueError:
        raise DxfError(f'Malformed group code {s[:32]!r} at line {line_no}')
    if not 0 <= code <= _MAX_GROUP_CODE:
        raise DxfError(f'Group code {code} out of range at line {line_no}')
    return code


class _ChunkCursor:
    """High-throughput tag cursor operating directly on decoded 4 MiB line buffers."""
    __slots__ = (
        '_chunks_it', '_lines', '_idx', '_n', '_remainder', '_checked_header',
        '_eof_chunks', '_total_bytes', '_total_tags', '_line_no', '_saw_blank_eof',
        '_peek_code', '_peek_val', '_has_peek',
    )

    def __init__(self, chunks: Iterable[bytes]):
        self._chunks_it = iter(chunks)
        self._lines: List[str] = []
        self._idx = 0
        self._n = 0
        self._remainder = b''
        self._checked_header = False
        self._eof_chunks = False
        self._total_bytes = 0
        self._total_tags = 0
        self._line_no = 0
        self._saw_blank_eof = False
        self._peek_code = -1
        self._peek_val = ''
        self._has_peek = False

    def _refill(self) -> bool:
        """Load the next chunk of decoded lines, preserving any single odd carry line."""
        carry: Optional[str] = self._lines[self._idx] if self._idx < self._n else None
        self._lines = []
        self._idx = 0
        self._n = 0

        while not self._eof_chunks:
            try:
                chunk = next(self._chunks_it)
            except StopIteration:
                self._eof_chunks = True
                break
            if not chunk:
                continue
            self._total_bytes += len(chunk)
            if self._total_bytes > MAX_FILE_BYTES:
                raise DxfError(f'File exceeds the {MAX_FILE_BYTES} byte limit.')

            buf = self._remainder + chunk if self._remainder else chunk
            if not self._checked_header:
                if len(buf) >= 32:
                    self._checked_header = True
                    if buf.startswith(b'\xef\xbb\xbf'):
                        buf = buf[3:]
                    if buf[:32].lstrip()[:18] == b'AutoCAD Binary DXF':
                        raise DxfError('Binary DXF files are not supported; save as ASCII DXF.')
                else:
                    self._remainder = buf
                    continue

            last_nl = buf.rfind(b'\n')
            if last_nl < 0:
                self._remainder = buf
                continue

            complete = buf[:last_nl]
            self._remainder = buf[last_nl + 1:]
            new_lines = _decode_chunk_lines(complete)
            if carry is not None:
                new_lines.insert(0, carry)
                carry = None
            if len(new_lines) >= 2:
                self._lines = new_lines
                self._n = len(new_lines)
                return True
            if new_lines:
                carry = new_lines[0]

        if self._remainder:
            rem = self._remainder
            self._remainder = b''
            if not self._checked_header:
                self._checked_header = True
                if rem.startswith(b'\xef\xbb\xbf'):
                    rem = rem[3:]
                if rem[:32].lstrip()[:18] == b'AutoCAD Binary DXF':
                    raise DxfError('Binary DXF files are not supported; save as ASCII DXF.')
            new_lines = _decode_chunk_lines(rem)
            if carry is not None:
                new_lines.insert(0, carry)
                carry = None
            if len(new_lines) >= 2:
                self._lines = new_lines
                self._n = len(new_lines)
                return True
            if new_lines:
                carry = new_lines[0]

        if carry is not None and self._saw_blank_eof and carry.strip():
            raise DxfError(f'Blank group code before line {self._line_no + 1}')
        return False

    def next_tag(self) -> Optional[Tag]:
        if self._has_peek:
            self._has_peek = False
            return (self._peek_code, self._peek_val)
        code_map_get = _CODE_MAP.get
        while True:
            if self._idx + 1 >= self._n:
                if not self._refill():
                    return None
            c_str = self._lines[self._idx]
            val = self._lines[self._idx + 1]
            self._idx += 2
            self._line_no += 2
            code = code_map_get(c_str)
            if code is None:
                if self._saw_blank_eof:
                    if c_str.strip() or val.strip():
                        raise DxfError(f'Blank group code before line {self._line_no - 1}')
                    continue
                if not c_str.strip():
                    if val.strip():
                        raise DxfError(f'Blank group code at line {self._line_no - 1}')
                    self._saw_blank_eof = True
                    continue
                code = _parse_code_slow(c_str, self._line_no - 1)
            elif self._saw_blank_eof:
                raise DxfError(f'Blank group code before line {self._line_no - 1}')
            self._total_tags += 1
            if self._total_tags > MAX_TAGS:
                raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
            return (code, val)

    def push_back(self, code: int, val: str) -> None:
        self._peek_code = code
        self._peek_val = val
        self._has_peek = True

    def read_record(self) -> Tuple[List[Tag], bool, bool, bool]:
        """Fast tight-loop read of all non-zero tags up to (without consuming)
        the next 0-code tag. Returns (rec, has_meta, is_paper, is_construction)."""
        rec: List[Tag] = []
        append = rec.append
        has_meta = False
        is_paper = False
        is_construction = False
        code_map_get = _CODE_MAP.get

        if self._has_peek:
            if self._peek_code == 0:
                return rec, False, False, False
            c, v = self._peek_code, self._peek_val
            self._has_peek = False
            if c in (101, 102, 1001):
                has_meta = True
                if c == 1001 and v.strip() == 'ACAD_BCONSTRUCTION':
                    is_construction = True
            elif c == 67 and v.strip() == '1':
                is_paper = True
            append((c, v))

        while True:
            if self._idx + 1 >= self._n:
                if not self._refill():
                    return rec, has_meta, is_paper, is_construction
            lines = self._lines
            idx = self._idx
            n = self._n
            tags = self._total_tags
            line_no = self._line_no
            saw_blank = self._saw_blank_eof

            while idx + 1 < n:
                c_str = lines[idx]
                val = lines[idx + 1]
                idx += 2
                line_no += 2
                code = code_map_get(c_str)
                if code is None:
                    if saw_blank:
                        if c_str.strip() or val.strip():
                            raise DxfError(f'Blank group code before line {line_no - 1}')
                        continue
                    if not c_str.strip():
                        if val.strip():
                            raise DxfError(f'Blank group code at line {line_no - 1}')
                        saw_blank = True
                        continue
                    code = _parse_code_slow(c_str, line_no - 1)
                elif saw_blank:
                    raise DxfError(f'Blank group code before line {line_no - 1}')

                tags += 1
                if code == 0:
                    self._idx = idx
                    self._total_tags = tags
                    self._line_no = line_no
                    self._saw_blank_eof = saw_blank
                    if tags > MAX_TAGS:
                        raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                    self._peek_code = 0
                    self._peek_val = val
                    self._has_peek = True
                    return rec, has_meta, is_paper, is_construction

                if code == 67 and val.strip() == '1':
                    is_paper = True
                elif code == 101 or code == 102 or code == 1001:
                    has_meta = True
                    if code == 1001 and val.strip() == 'ACAD_BCONSTRUCTION':
                        is_construction = True
                append((code, val))

            self._idx = idx
            self._total_tags = tags
            self._line_no = line_no
            self._saw_blank_eof = saw_blank
            if tags > MAX_TAGS:
                raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')

    def skip_record(self) -> None:
        """Fast-skip tags until the next 0-code tag without allocating a list."""
        code_map_get = _CODE_MAP.get
        if self._has_peek:
            if self._peek_code == 0:
                return
            self._has_peek = False
        while True:
            if self._idx + 1 >= self._n:
                if not self._refill():
                    return
            lines = self._lines
            idx = self._idx
            n = self._n
            tags = self._total_tags
            line_no = self._line_no
            saw_blank = self._saw_blank_eof
            while idx + 1 < n:
                c_str = lines[idx]
                val = lines[idx + 1]
                idx += 2
                line_no += 2
                code = code_map_get(c_str)
                if code is None:
                    if not c_str.strip():
                        if val.strip():
                            raise DxfError(f'Blank group code at line {line_no - 1}')
                        saw_blank = True
                        continue
                    code = _parse_code_slow(c_str, line_no - 1)
                elif saw_blank:
                    raise DxfError(f'Blank group code before line {line_no - 1}')
                tags += 1
                if code == 0:
                    self._idx = idx
                    self._total_tags = tags
                    self._line_no = line_no
                    self._saw_blank_eof = saw_blank
                    if tags > MAX_TAGS:
                        raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                    self._peek_code = 0
                    self._peek_val = val
                    self._has_peek = True
                    return
            self._idx = idx
            self._total_tags = tags
            self._line_no = line_no
            self._saw_blank_eof = saw_blank
            if tags > MAX_TAGS:
                raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')

    def read_line_fast(self) -> Optional[Line]:
        """Single-pass zero-list fast parser for in-chunk LINE entities.
        Returns None without advancing state on chunk edge, metadata, paper-space,
        blank EOF, or uncommon codes so the caller falls back cleanly to read_record."""
        if self._has_peek or self._saw_blank_eof:
            return None
        lines = self._lines
        idx = self._idx
        n = self._n
        if idx + 1 >= n:
            return None

        code_map_get = _CODE_MAP.get
        _float = float
        _int = int
        x1 = y1 = z1 = x2 = y2 = z2 = 0.0
        layer = '0'
        color = 256
        linetype = 'ByLayer'
        true_color: Optional[int] = None
        lineweight = -1
        handle = ''
        tags = 0

        try:
            while idx + 1 < n:
                code = code_map_get(lines[idx])
                if code is None:
                    return None
                val = lines[idx + 1]
                idx += 2
                tags += 1
                if code == 0:
                    if not (_isfinite(x1) and _isfinite(y1) and _isfinite(x2) and _isfinite(y2)
                            and _isfinite(z1) and _isfinite(z2)):
                        return None
                    self._idx = idx
                    self._line_no += tags * 2
                    self._total_tags += tags
                    if self._total_tags > MAX_TAGS:
                        raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                    self._peek_code = 0
                    self._peek_val = val
                    self._has_peek = True
                    return Line(
                        layer=layer, linetype=linetype, color=color,
                        true_color=true_color, lineweight=lineweight, handle=handle,
                        start=(x1, y1, z1), end=(x2, y2, z2),
                    )
                if code == 10:
                    x1 = _float(val)
                elif code == 20:
                    y1 = _float(val)
                elif code == 11:
                    x2 = _float(val)
                elif code == 21:
                    y2 = _float(val)
                elif code == 8:
                    layer = val.strip()
                elif code == 62:
                    c_int = _int(val)
                    if not _INT32_MIN <= c_int <= _INT32_MAX:
                        return None
                    color = c_int
                elif code == 30:
                    z1 = _float(val)
                elif code == 31:
                    z2 = _float(val)
                elif code == 100 or code == 330 or code == 48 or code == 60 or code == 39:
                    pass
                elif code == 5:
                    handle = val.strip()
                elif code == 6:
                    linetype = val.strip()
                elif code == 420:
                    tc_int = _int(val)
                    if not _INT32_MIN <= tc_int <= _INT32_MAX:
                        return None
                    true_color = tc_int
                elif code == 370:
                    lw_int = _int(val)
                    if not _INT32_MIN <= lw_int <= _INT32_MAX:
                        return None
                    lineweight = lw_int
                else:
                    return None
        except ValueError:
            return None
        return None

    def skip_section(self) -> None:
        """Ultra-fast raw-byte skip for non-geometry sections (OBJECTS, CLASSES, ACDSDATA, ...)."""
        code_map_get = _CODE_MAP.get
        if self._has_peek:
            c, v = self._peek_code, self._peek_val
            self._has_peek = False
            if c == 0:
                s = v.strip()
                if s == 'ENDSEC':
                    return
                if s == 'SECTION':
                    self.push_back(0, v)
                    return

        # 1. Drain any already-decoded line pairs in self._lines.
        lines = self._lines
        idx = self._idx
        n = self._n
        tags = self._total_tags
        line_no = self._line_no
        saw_blank = self._saw_blank_eof
        while idx + 1 < n:
            c_str = lines[idx]
            val = lines[idx + 1]
            idx += 2
            line_no += 2
            code = code_map_get(c_str)
            if code is None:
                if not c_str.strip():
                    if val.strip():
                        raise DxfError(f'Blank group code at line {line_no - 1}')
                    saw_blank = True
                    continue
                code = _parse_code_slow(c_str, line_no - 1)
            elif saw_blank:
                raise DxfError(f'Blank group code before line {line_no - 1}')
            tags += 1
            if code == 0:
                s = val.strip()
                if s == 'ENDSEC':
                    self._idx = idx
                    self._total_tags = tags
                    self._line_no = line_no
                    self._saw_blank_eof = saw_blank
                    if tags > MAX_TAGS:
                        raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                    return
                if s == 'SECTION':
                    self._idx = idx
                    self._total_tags = tags
                    self._line_no = line_no
                    self._saw_blank_eof = saw_blank
                    if tags > MAX_TAGS:
                        raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                    self.push_back(0, val)
                    return

        self._total_tags = tags
        self._line_no = line_no
        self._saw_blank_eof = saw_blank
        if tags > MAX_TAGS:
            raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')

        # 2. Switch to zero-decode C-speed raw-byte scan across remaining chunks.
        if idx < n:
            buf = lines[idx].encode('utf-8') + b'\n' + self._remainder
        else:
            buf = self._remainder
        self._lines = []
        self._idx = 0
        self._n = 0
        self._remainder = b''

        # buf always starts on an even (group-code) line (parity == 0).
        parity = 0
        find_endsec = _RAW_SEC_END_RE.finditer
        chunks_it = self._chunks_it

        while True:
            eof = self._eof_chunks
            if b'ENDSEC' in buf or b'SECTION' in buf:
                for m in find_endsec(buf):
                    if not eof and m.end() == len(buf) and not buf.endswith(b'\n'):
                        break
                    code_start = m.start() + 1 if buf[m.start():m.start() + 1] == b'\n' else m.start()
                    nl_before = buf.count(b'\n', 0, code_start)
                    if ((parity + nl_before) & 1) != 0:
                        continue
                    nl_to_end = buf.count(b'\n', 0, m.end())
                    self._line_no += nl_to_end
                    self._total_tags += (nl_to_end + 1) >> 1
                    if self._total_tags > MAX_TAGS:
                        raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                    if m.group(1) == b'ENDSEC':
                        self._remainder = buf[m.end():]
                    else:
                        self._remainder = buf[code_start:]
                    return

            if eof:
                return

            # Trim processed prefix while keeping a 64-byte tail for boundary matches.
            if len(buf) > 128:
                cut = buf.rfind(b'\n', 0, len(buf) - 64)
                if cut >= 0:
                    nl_drop = buf.count(b'\n', 0, cut + 1)
                    parity = (parity + nl_drop) & 1
                    self._line_no += nl_drop
                    self._total_tags += nl_drop >> 1
                    if self._total_tags > MAX_TAGS:
                        raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                    buf = buf[cut + 1:]
                elif len(buf) > 256:
                    buf = buf[-64:]

            try:
                chunk = next(chunks_it)
            except StopIteration:
                self._eof_chunks = True
                continue
            if not chunk:
                continue
            self._total_bytes += len(chunk)
            if self._total_bytes > MAX_FILE_BYTES:
                raise DxfError(f'File exceeds the {MAX_FILE_BYTES} byte limit.')
            buf = buf + chunk if buf else chunk


# ---------------------------------------------------------------------------
# HEADER section
# ---------------------------------------------------------------------------

def _header_value(values: List[Tag]) -> object:
    def convert(code: int, raw: str):
        if 10 <= code <= 59 or 110 <= code <= 149 or 210 <= code <= 239:
            return _f(raw)
        if 60 <= code <= 99 or 160 <= code <= 179 or 270 <= code <= 299:
            return _i(raw)
        return raw.strip()

    if len(values) == 1:
        return convert(*values[0])
    if all(c in (10, 20, 30) for c, _ in values):
        return tuple(_f(v) for _, v in values)
    return [convert(c, v) for c, v in values]


def _parse_header(cur: _ChunkCursor, doc: DxfDocument) -> None:
    name = ''
    values: List[Tag] = []

    def flush() -> None:
        if name:
            doc.header[name] = _header_value(values) if values else ''

    while True:
        tag = cur.next_tag()
        if tag is None:
            flush()
            return
        code, value = tag
        if code == 0:
            s = value.strip()
            if s == 'ENDSEC':
                flush()
                return
            if s == 'SECTION':
                flush()
                cur.push_back(0, value)
                return
        if code == 9:
            flush()
            name = value.strip()
            values = []
        else:
            values.append((code, value))


# ---------------------------------------------------------------------------
# TABLES section
# ---------------------------------------------------------------------------

def _strip_record_metadata(rec: List[Tag]) -> List[Tag]:
    """Remove 102 { ... } groups and stop before 101 Embedded Object or 1001 XDATA."""
    out: List[Tag] = []
    in_app_group = 0
    for code, value in rec:
        if code == 101 or code == 1001:
            break
        if code == 102:
            s = value.strip()
            if s.startswith('{'):
                in_app_group += 1
            elif s == '}' and in_app_group > 0:
                in_app_group -= 1
            continue
        if in_app_group == 0:
            out.append((code, value))
    return out


def _parse_layer(rec: List[Tag], doc: DxfDocument) -> None:
    layer = Layer()
    for code, value in rec:
        if code == 2:
            layer.name = value.strip()
        elif code == 62:
            layer.color = _i(value, 7)
        elif code == 6:
            layer.linetype = value.strip()
        elif code == 70:
            layer.flags = _i(value)
        elif code == 370:
            layer.lineweight = _i(value, -3)
        elif code == 290:
            layer.plottable = _i(value, 1) != 0
        elif code == 420:
            layer.true_color = _i(value)
    if layer.name:
        doc.layers[layer.name] = layer


def _parse_ltype(rec: List[Tag], doc: DxfDocument) -> None:
    lt = Linetype()
    for code, value in rec:
        if code == 2:
            lt.name = value.strip()
        elif code == 3:
            lt.description = value.strip()
        elif code == 40:
            lt.pattern_length = _f(value)
        elif code == 49:
            lt.dashes.append(_f(value))
    if lt.name:
        doc.linetypes[lt.name] = lt


def _parse_style(rec: List[Tag], doc: DxfDocument) -> None:
    st = TextStyle()
    for code, value in rec:
        if code == 2:
            st.name = value.strip()
        elif code == 3:
            st.font = value.strip()
        elif code == 4:
            st.bigfont = value.strip()
        elif code == 40:
            st.height = _f(value)
        elif code == 41:
            st.width_factor = _f(value, 1.0)
        elif code == 50:
            st.oblique_angle = _f(value)
        elif code == 70:
            st.flags = _i(value)
    if st.name:
        doc.text_styles[st.name] = st


def _parse_dimstyle(rec: List[Tag], doc: DxfDocument) -> None:
    ds = DimStyle()
    for code, value in rec:
        if code == 2:
            ds.name = value.strip()
        elif code not in (105, 100, 330):
            ds.overrides[code] = value.strip()
    if ds.name:
        doc.dim_styles[ds.name] = ds


_TABLE_PARSERS = {
    'LAYER': _parse_layer,
    'LTYPE': _parse_ltype,
    'STYLE': _parse_style,
    'DIMSTYLE': _parse_dimstyle,
}


def _parse_tables(cur: _ChunkCursor, doc: DxfDocument) -> None:
    while True:
        tag = cur.next_tag()
        if tag is None:
            return
        code, value = tag
        if code == 0:
            name = value.strip()
            if name == 'ENDSEC':
                return
            if name == 'SECTION':
                cur.push_back(0, value)
                return
            parser = _TABLE_PARSERS.get(name)
            if parser is not None:
                rec, has_meta, _, _ = cur.read_record()
                if has_meta:
                    rec = _strip_record_metadata(rec)
                parser(rec, doc)
            else:
                cur.skip_record()


# ---------------------------------------------------------------------------
# Fast single-pass entity parsers (no intermediate dicts on hot types)
# ---------------------------------------------------------------------------

def _apply_common(entity: Entity, code: int, value: str) -> bool:
    if code == 8:
        entity.layer = value.strip()
    elif code == 6:
        entity.linetype = value.strip()
    elif code == 62:
        entity.color = _i(value, 256)
    elif code == 420:
        entity.true_color = _i(value)
    elif code == 370:
        entity.lineweight = _i(value, -1)
    elif code == 48:
        entity.linetype_scale = _f(value, 1.0)
    elif code == 5:
        entity.handle = value.strip()
    elif code == 210:
        entity.extrusion = (_f(value), entity.extrusion[1], entity.extrusion[2])
    elif code == 220:
        entity.extrusion = (entity.extrusion[0], _f(value), entity.extrusion[2])
    elif code == 230:
        entity.extrusion = (entity.extrusion[0], entity.extrusion[1], _f(value, 1.0))
    else:
        return False
    return True


def _parse_line(rec: List[Tag]) -> Line:
    e = Line()
    x1 = y1 = z1 = x2 = y2 = z2 = 0.0
    for code, value in rec:
        if code == 10:
            x1 = _f(value)
        elif code == 20:
            y1 = _f(value)
        elif code == 11:
            x2 = _f(value)
        elif code == 21:
            y2 = _f(value)
        elif code == 30:
            z1 = _f(value)
        elif code == 31:
            z2 = _f(value)
        elif code == 8:
            e.layer = value.strip()
        elif code == 62:
            e.color = _i(value, 256)
        elif code == 6:
            e.linetype = value.strip()
        elif code == 420:
            e.true_color = _i(value)
        elif code == 370:
            e.lineweight = _i(value, -1)
        elif code == 5:
            e.handle = value.strip()
    e.start = (x1, y1, z1)
    e.end = (x2, y2, z2)
    return e


def _parse_point(rec: List[Tag]) -> DxfPoint:
    e = DxfPoint()
    x = y = z = 0.0
    for code, value in rec:
        if code == 10:
            x = _f(value)
        elif code == 20:
            y = _f(value)
        elif code == 30:
            z = _f(value)
        else:
            _apply_common(e, code, value)
    e.location = (x, y, z)
    return e


def _parse_circle(rec: List[Tag]) -> Circle:
    e = Circle()
    cx = cy = cz = 0.0
    for code, value in rec:
        if code == 10:
            cx = _f(value)
        elif code == 20:
            cy = _f(value)
        elif code == 40:
            e.radius = _f(value)
        elif code == 30:
            cz = _f(value)
        elif code == 8:
            e.layer = value.strip()
        elif code == 62:
            e.color = _i(value, 256)
        else:
            _apply_common(e, code, value)
    e.center = (cx, cy, cz)
    return e


def _parse_arc(rec: List[Tag]) -> Arc:
    e = Arc()
    cx = cy = cz = 0.0
    for code, value in rec:
        if code == 10:
            cx = _f(value)
        elif code == 20:
            cy = _f(value)
        elif code == 40:
            e.radius = _f(value)
        elif code == 50:
            e.start_angle = _f(value)
        elif code == 51:
            e.end_angle = _f(value)
        elif code == 30:
            cz = _f(value)
        elif code == 8:
            e.layer = value.strip()
        elif code == 62:
            e.color = _i(value, 256)
        else:
            _apply_common(e, code, value)
    e.center = (cx, cy, cz)
    return e


def _parse_ellipse(rec: List[Tag]) -> Ellipse:
    e = Ellipse()
    cx = cy = cz = mx = my = mz = 0.0
    for code, value in rec:
        if code == 10:
            cx = _f(value)
        elif code == 20:
            cy = _f(value)
        elif code == 30:
            cz = _f(value)
        elif code == 11:
            mx = _f(value)
        elif code == 21:
            my = _f(value)
        elif code == 31:
            mz = _f(value)
        elif code == 40:
            e.ratio = _f(value, 1.0)
        elif code == 41:
            e.start_param = _f(value)
        elif code == 42:
            e.end_param = _f(value, 6.283185307179586)
        else:
            _apply_common(e, code, value)
    e.center = (cx, cy, cz)
    e.major_axis = (mx, my, mz)
    return e


def _parse_lwpolyline(rec: List[Tag]) -> LWPolyline:
    e = LWPolyline()
    verts = e.vertices
    append_v = verts.append
    x = None
    y = 0.0
    bulge = 0.0
    for code, value in rec:
        if code == 10:
            if x is not None:
                append_v((x, y, bulge))
            x = _f(value)
            y = 0.0
            bulge = 0.0
        elif code == 20:
            y = _f(value)
        elif code == 42:
            bulge = _f(value)
        elif code == 70:
            e.closed = bool(_i(value) & 1)
        elif code == 8:
            e.layer = value.strip()
        elif code == 62:
            e.color = _i(value, 256)
        elif code == 43:
            e.const_width = _f(value)
        elif code == 38:
            e.elevation = _f(value)
        else:
            _apply_common(e, code, value)
    if x is not None:
        append_v((x, y, bulge))
    return e


def _parse_polyline(rec: List[Tag], vertex_recs: List[List[Tag]]) -> Polyline:
    e = Polyline()
    for code, value in rec:
        if code == 70:
            e.flags = _i(value)
        else:
            _apply_common(e, code, value)
    verts = e.vertices
    for vrec in vertex_recs:
        vx = vy = vz = vb = 0.0
        has_loc = False
        for code, value in vrec:
            if code == 10:
                vx, has_loc = _f(value), True
            elif code == 20:
                vy = _f(value)
            elif code == 30:
                vz = _f(value)
            elif code == 42:
                vb = _f(value)
        if has_loc:
            verts.append((vx, vy, vz, vb))
    return e


def _parse_text_common(e: Text, rec: List[Tag], is_attrib: bool) -> None:
    ix = iy = iz = ax = ay = az = 0.0
    for code, value in rec:
        if code == 1:
            e.text = value
        elif code == 10:
            ix = _f(value)
        elif code == 20:
            iy = _f(value)
        elif code == 30:
            iz = _f(value)
        elif code == 11:
            ax = _f(value)
            e.has_align_point = True
        elif code == 21:
            ay = _f(value)
            e.has_align_point = True
        elif code == 31:
            az = _f(value)
        elif code == 40:
            e.height = _f(value, 1.0)
        elif code == 50:
            e.rotation = _f(value)
        elif code == 41:
            e.width_factor = _f(value, 1.0)
        elif code == 51:
            e.oblique_angle = _f(value)
        elif code == 7:
            e.style = value.strip() or 'Standard'
        elif code == 72:
            e.halign = _i(value)
        elif code == 73 and not is_attrib:
            e.valign = _i(value)
        elif code == 74 and is_attrib:
            e.valign = _i(value)
        elif code == 2 and is_attrib:
            e.tag = value.strip()
        elif code == 70 and is_attrib:
            e.flags = _i(value)
        elif code == 8:
            e.layer = value.strip()
        elif code == 62:
            e.color = _i(value, 256)
        else:
            _apply_common(e, code, value)
    e.insert = (ix, iy, iz)
    e.align_point = (ax, ay, az)


def _parse_text(rec: List[Tag]) -> Text:
    e = Text()
    _parse_text_common(e, rec, False)
    return e


def _parse_attrib(rec: List[Tag]) -> Attrib:
    e = Attrib()
    _parse_text_common(e, rec, True)
    return e


def _parse_mtext(rec: List[Tag]) -> MText:
    e = MText()
    chunks: List[str] = []
    tail = ''
    ix = iy = iz = 0.0
    dir_x = dir_y = 0.0
    has_dir = False
    for code, value in rec:
        if code == 3:
            chunks.append(value)
        elif code == 1:
            tail = value
        elif code == 10:
            ix = _f(value)
        elif code == 20:
            iy = _f(value)
        elif code == 30:
            iz = _f(value)
        elif code == 11:
            dir_x = _f(value)
            has_dir = True
        elif code == 21:
            dir_y = _f(value)
            has_dir = True
        elif code == 40:
            e.height = _f(value, 1.0)
        elif code == 41:
            e.ref_width = _f(value)
        elif code == 44:
            e.line_spacing_factor = _f(value, 1.0)
        elif code == 50:
            e.rotation = _f(value)
        elif code == 71:
            e.attachment = _i(value, 1)
        elif code == 7:
            e.style = value.strip() or 'Standard'
        else:
            _apply_common(e, code, value)
    e.insert = (ix, iy, iz)
    if has_dir and math.hypot(dir_x, dir_y) > 1e-12:
        e.rotation = math.degrees(math.atan2(dir_y, dir_x))
    e.text = ''.join(chunks) + tail if chunks else tail
    return e


def _parse_dimension(rec: List[Tag]) -> Dimension:
    e = Dimension()
    d10x = d10y = d10z = d11x = d11y = d11z = 0.0
    d13x = d13y = d13z = d14x = d14y = d14z = d15x = d15y = d15z = 0.0
    for code, value in rec:
        if code == 2:
            e.block_name = value.strip()
        elif code == 3:
            e.dim_style = value.strip() or 'Standard'
        elif code == 70:
            e.dim_type = _i(value)
        elif code == 1:
            e.text = value
        elif code == 42:
            e.measurement = _f(value)
        elif code == 10:
            d10x = _f(value)
        elif code == 20:
            d10y = _f(value)
        elif code == 30:
            d10z = _f(value)
        elif code == 11:
            d11x = _f(value)
        elif code == 21:
            d11y = _f(value)
        elif code == 31:
            d11z = _f(value)
        elif code == 13:
            d13x = _f(value)
        elif code == 23:
            d13y = _f(value)
        elif code == 33:
            d13z = _f(value)
        elif code == 14:
            d14x = _f(value)
        elif code == 24:
            d14y = _f(value)
        elif code == 34:
            d14z = _f(value)
        elif code == 15:
            d15x = _f(value)
        elif code == 25:
            d15y = _f(value)
        elif code == 35:
            d15z = _f(value)
        elif code == 50:
            e.angle = _f(value)
        else:
            _apply_common(e, code, value)
    e.defpoint = (d10x, d10y, d10z)
    e.text_midpoint = (d11x, d11y, d11z)
    e.defpoint2 = (d13x, d13y, d13z)
    e.defpoint3 = (d14x, d14y, d14z)
    e.defpoint4 = (d15x, d15y, d15z)
    return e


def _parse_solid(rec: List[Tag]) -> Solid:
    e = Solid()
    c = [[0.0, 0.0, 0.0], [0.0, 0.0, 0.0], [0.0, 0.0, 0.0], [0.0, 0.0, 0.0]]
    for code, value in rec:
        if 10 <= code <= 13:
            c[code - 10][0] = _f(value)
        elif 20 <= code <= 23:
            c[code - 20][1] = _f(value)
        elif 30 <= code <= 33:
            c[code - 30][2] = _f(value)
        else:
            _apply_common(e, code, value)
    e.corners = [(p[0], p[1], p[2]) for p in c]
    return e


def _parse_spline(rec: List[Tag]) -> Spline:
    e = Spline()
    control: List[List[float]] = []
    fit: List[List[float]] = []
    for code, value in rec:
        if code == 70:
            e.flags = _i(value)
        elif code == 71:
            e.degree = _i(value, 3)
        elif code == 40:
            e.knots.append(_f(value))
        elif code == 41:
            e.weights.append(_f(value, 1.0))
        elif code == 10:
            control.append([_f(value), 0.0, 0.0])
        elif code == 20 and control:
            control[-1][1] = _f(value)
        elif code == 30 and control:
            control[-1][2] = _f(value)
        elif code == 11:
            fit.append([_f(value), 0.0, 0.0])
        elif code == 21 and fit:
            fit[-1][1] = _f(value)
        elif code == 31 and fit:
            fit[-1][2] = _f(value)
        else:
            _apply_common(e, code, value)
    e.control_points = [tuple(p) for p in control]
    e.fit_points = [tuple(p) for p in fit]
    return e


def _parse_leader(rec: List[Tag]) -> Leader:
    e = Leader()
    pts: List[List[float]] = []
    for code, value in rec:
        if code == 3:
            e.dim_style = value.strip() or 'Standard'
        elif code == 71:
            e.has_arrowhead = _i(value, 1) != 0
        elif code == 72:
            e.path_type = _i(value)
        elif code == 10:
            pts.append([_f(value), 0.0, 0.0])
        elif code == 20 and pts:
            pts[-1][1] = _f(value)
        elif code == 30 and pts:
            pts[-1][2] = _f(value)
        else:
            _apply_common(e, code, value)
    e.vertices = [tuple(p) for p in pts]
    return e


_HATCH_ARC_STEP_RAD = math.pi / 18.0


def _append_loop_pt(loop: List[Tuple[float, float]], x: float, y: float) -> None:
    if not loop or math.hypot(x - loop[-1][0], y - loop[-1][1]) >= 1e-9:
        loop.append((x, y))


def _sample_bulge_into(loop: List[Tuple[float, float]],
                       x1: float, y1: float, x2: float, y2: float, bulge: float) -> None:
    _append_loop_pt(loop, x1, y1)
    chord = math.hypot(x2 - x1, y2 - y1)
    sweep = 4.0 * math.atan(bulge)
    if chord < 1e-9 or abs(sweep) < 1e-5:
        _append_loop_pt(loop, x2, y2)
        return
    radius = chord / (2.0 * math.sin(abs(sweep) / 2.0))
    center_offset = (chord / 2.0) / math.tan(sweep / 2.0)
    mx, my = (x1 + x2) * 0.5, (y1 + y2) * 0.5
    nx, ny = -(y2 - y1) / chord, (x2 - x1) / chord
    cx, cy = mx + nx * center_offset, my + ny * center_offset
    start_a = math.atan2(y1 - cy, x1 - cx)
    steps = max(2, min(128, math.ceil(abs(sweep) / _HATCH_ARC_STEP_RAD)))
    for s in range(1, steps):
        a = start_a + sweep * s / steps
        _append_loop_pt(loop, cx + radius * math.cos(a), cy + radius * math.sin(a))
    _append_loop_pt(loop, x2, y2)


def _sample_hatch_arc_into(loop: List[Tuple[float, float]],
                           cx: float, cy: float, r: float,
                           start_deg: float, end_deg: float, is_ccw: bool) -> None:
    if r <= 0.0:
        return
    s_rad = math.radians(start_deg)
    e_rad = math.radians(end_deg)
    if e_rad <= s_rad + 1e-9:
        e_rad += 2.0 * math.pi
    sweep = e_rad - s_rad
    steps = max(2, min(128, math.ceil(abs(sweep) / _HATCH_ARC_STEP_RAD)))
    sign = 1.0 if is_ccw else -1.0
    for k in range(steps + 1):
        a = sign * (s_rad + sweep * k / steps)
        _append_loop_pt(loop, cx + r * math.cos(a), cy + r * math.sin(a))


def _sample_hatch_ellipse_into(loop: List[Tuple[float, float]],
                               cx: float, cy: float, mx: float, my: float,
                               ratio: float, start_deg: float, end_deg: float,
                               is_ccw: bool) -> None:
    rx = math.hypot(mx, my)
    if rx <= 1e-12:
        return
    ry = rx * abs(ratio)
    rot = math.atan2(my, mx)
    cos_r, sin_r = math.cos(rot), math.sin(rot)
    s_rad = math.radians(start_deg)
    e_rad = math.radians(end_deg)
    if e_rad <= s_rad + 1e-9:
        e_rad += 2.0 * math.pi
    sweep = e_rad - s_rad
    steps = max(4, min(128, math.ceil(abs(sweep) / _HATCH_ARC_STEP_RAD)))
    sign = 1.0 if is_ccw else -1.0
    for k in range(steps + 1):
        t = sign * (s_rad + sweep * k / steps)
        lx, ly = rx * math.cos(t), ry * math.sin(t)
        _append_loop_pt(loop, cx + lx * cos_r - ly * sin_r, cy + lx * sin_r + ly * cos_r)


def _parse_hatch(rec: List[Tag]) -> Hatch:
    e = Hatch()
    n = len(rec)
    k = 0
    num_loops = 0

    while k < n:
        code, value = rec[k]
        if code == 91:
            num_loops = max(0, min(_i(value), 10_000))
            k += 1
            break
        if _apply_common(e, code, value):
            k += 1
            continue
        if code == 2:
            e.pattern_name = value.strip() or 'SOLID'
        elif code == 70:
            e.solid_fill = _i(value) != 0
        k += 1

    for _ in range(num_loops):
        while k < n and rec[k][0] != 92:
            k += 1
        if k >= n:
            break
        path_type = _i(rec[k][1])
        k += 1
        loop_pts: List[Tuple[float, float]] = []

        if path_type & 2:
            has_bulge = False
            is_closed = True
            verts: List[Tuple[float, float, float]] = []
            while k < n and rec[k][0] not in (92, 97, 75, 76):
                code, value = rec[k]
                if code == 72:
                    has_bulge = _i(value) != 0
                    k += 1
                elif code == 73:
                    is_closed = _i(value) != 0
                    k += 1
                elif code == 93:
                    num_verts = max(0, min(_i(value), 200_000))
                    k += 1
                    vx = vy = vb = None
                    while k < n and len(verts) < num_verts and rec[k][0] in (10, 20, 42):
                        vc, vv = rec[k]
                        if vc == 10:
                            if vx is not None:
                                verts.append((vx, vy or 0.0, vb or 0.0))
                            vx, vy, vb = _f(vv), 0.0, 0.0
                        elif vc == 20:
                            vy = _f(vv)
                        elif vc == 42 and has_bulge:
                            vb = _f(vv)
                        k += 1
                    if vx is not None and len(verts) < num_verts:
                        verts.append((vx, vy or 0.0, vb or 0.0))
                    break
                else:
                    k += 1
            if len(verts) >= 2:
                edges = list(zip(verts, verts[1:]))
                if is_closed:
                    edges.append((verts[-1], verts[0]))
                for (x1, y1, b), (x2, y2, _) in edges:
                    _sample_bulge_into(loop_pts, x1, y1, x2, y2, b)
        else:
            num_edges = 0
            if k < n and rec[k][0] == 93:
                num_edges = max(0, min(_i(rec[k][1]), 200_000))
                k += 1
            for _edge in range(num_edges):
                if k >= n or rec[k][0] != 72:
                    break
                edge_type = _i(rec[k][1])
                k += 1
                if edge_type == 1:
                    x1 = y1 = x2 = y2 = 0.0
                    while k < n and rec[k][0] in (10, 20, 11, 21):
                        ec, ev = rec[k]
                        if ec == 10:
                            x1 = _f(ev)
                        elif ec == 20:
                            y1 = _f(ev)
                        elif ec == 11:
                            x2 = _f(ev)
                        elif ec == 21:
                            y2 = _f(ev)
                        k += 1
                    _append_loop_pt(loop_pts, x1, y1)
                    _append_loop_pt(loop_pts, x2, y2)
                elif edge_type == 2:
                    cx = cy = r = sa = ea = 0.0
                    ccw = True
                    while k < n and rec[k][0] in (10, 20, 40, 50, 51, 73):
                        ec, ev = rec[k]
                        if ec == 10:
                            cx = _f(ev)
                        elif ec == 20:
                            cy = _f(ev)
                        elif ec == 40:
                            r = _f(ev)
                        elif ec == 50:
                            sa = _f(ev)
                        elif ec == 51:
                            ea = _f(ev)
                        elif ec == 73:
                            ccw = _i(ev, 1) != 0
                        k += 1
                    _sample_hatch_arc_into(loop_pts, cx, cy, r, sa, ea, ccw)
                elif edge_type == 3:
                    cx = cy = mx = my = sa = ea = 0.0
                    ratio = 1.0
                    ccw = True
                    while k < n and rec[k][0] in (10, 20, 11, 21, 40, 50, 51, 73):
                        ec, ev = rec[k]
                        if ec == 10:
                            cx = _f(ev)
                        elif ec == 20:
                            cy = _f(ev)
                        elif ec == 11:
                            mx = _f(ev)
                        elif ec == 21:
                            my = _f(ev)
                        elif ec == 40:
                            ratio = _f(ev, 1.0)
                        elif ec == 50:
                            sa = _f(ev)
                        elif ec == 51:
                            ea = _f(ev)
                        elif ec == 73:
                            ccw = _i(ev, 1) != 0
                        k += 1
                    _sample_hatch_ellipse_into(loop_pts, cx, cy, mx, my, ratio, sa, ea, ccw)
                elif edge_type == 4:
                    ctrl: List[Tuple[float, float]] = []
                    fit: List[Tuple[float, float]] = []
                    cx = cy = fx = fy = None
                    while k < n and rec[k][0] in (94, 73, 74, 95, 96, 40, 10, 20, 42, 97, 11, 21, 12, 22, 13, 23):
                        ec, ev = rec[k]
                        if ec == 97:
                            if k + 1 < n and rec[k + 1][0] == 330:
                                break
                            k += 1
                            continue
                        if ec == 10:
                            if cx is not None:
                                ctrl.append((cx, cy or 0.0))
                            cx, cy = _f(ev), 0.0
                        elif ec == 20:
                            cy = _f(ev)
                        elif ec == 11:
                            if fx is not None:
                                fit.append((fx, fy or 0.0))
                            fx, fy = _f(ev), 0.0
                        elif ec == 21:
                            fy = _f(ev)
                        k += 1
                    if cx is not None:
                        ctrl.append((cx, cy or 0.0))
                    if fx is not None:
                        fit.append((fx, fy or 0.0))
                    for px, py in (fit if len(fit) >= 2 else ctrl):
                        _append_loop_pt(loop_pts, px, py)
                else:
                    break

        if k < n and rec[k][0] == 97:
            n_src = max(0, _i(rec[k][1]))
            k += 1
            skipped = 0
            while k < n and skipped < n_src and rec[k][0] == 330:
                k += 1
                skipped += 1

        if len(loop_pts) >= 2 and math.hypot(loop_pts[-1][0] - loop_pts[0][0],
                                             loop_pts[-1][1] - loop_pts[0][1]) < 1e-9:
            loop_pts.pop()
        if len(loop_pts) >= 3:
            e.loops.append(loop_pts)

    in_pattern_lines = False
    seed_x: Optional[float] = None
    has_seed = False
    while k < n:
        code, value = rec[k]
        k += 1
        if code == 78:
            in_pattern_lines = True
            continue
        if code in (47, 98, 450):
            in_pattern_lines = False
        if in_pattern_lines:
            continue
        if code == 52:
            e.pattern_angle = _f(value)
        elif code == 41:
            e.pattern_scale = _f(value, 1.0)
        elif code == 450 and _i(value) != 0:
            e.solid_fill = True
        elif code == 98:
            has_seed = _i(value) > 0
        elif has_seed and code == 10 and seed_x is None:
            seed_x = _f(value)
        elif has_seed and code == 20 and seed_x is not None:
            e.origin = (seed_x, _f(value))
            has_seed = False

    return e


def _parse_insert(rec: List[Tag]) -> Insert:
    e = Insert()
    ix = iy = iz = 0.0
    for code, value in rec:
        if code == 2:
            e.name = value.strip()
        elif code == 10:
            ix = _f(value)
        elif code == 20:
            iy = _f(value)
        elif code == 30:
            iz = _f(value)
        elif code == 41:
            e.x_scale = _f(value, 1.0)
        elif code == 42:
            e.y_scale = _f(value, 1.0)
        elif code == 43:
            e.z_scale = _f(value, 1.0)
        elif code == 50:
            e.rotation = _f(value)
        elif code == 70:
            e.col_count = max(1, _i(value, 1))
        elif code == 71:
            e.row_count = max(1, _i(value, 1))
        elif code == 44:
            e.col_spacing = _f(value)
        elif code == 45:
            e.row_spacing = _f(value)
        elif code == 66:
            e.has_attribs = _i(value) != 0
        elif code == 8:
            e.layer = value.strip()
        elif code == 62:
            e.color = _i(value, 256)
        else:
            _apply_common(e, code, value)
    e.insert = (ix, iy, iz)
    return e


_ENTITY_PARSERS = {
    'LINE': _parse_line,
    'POINT': _parse_point,
    'CIRCLE': _parse_circle,
    'ARC': _parse_arc,
    'ELLIPSE': _parse_ellipse,
    'LWPOLYLINE': _parse_lwpolyline,
    'TEXT': _parse_text,
    'MTEXT': _parse_mtext,
    'DIMENSION': _parse_dimension,
    'SOLID': _parse_solid,
    'SPLINE': _parse_spline,
    'LEADER': _parse_leader,
    'HATCH': _parse_hatch,
    'INSERT': _parse_insert,
}


_TYPE_NAME_OK = frozenset('ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$*-')


def _safe_type_name(name: str) -> str:
    return ''.join(c if c in _TYPE_NAME_OK else '?' for c in name[:24]) or '?'


def _parse_entity_run(cur: _ChunkCursor, doc: DxfDocument,
                      sink: Optional[List[Entity]],
                      stop_names: Tuple[str, ...],
                      count_read: bool = True,
                      on_entity: Optional[Callable[[Entity], None]] = None) -> None:
    parsers_get = _ENTITY_PARSERS.get
    read_counts = doc.read_counts
    paper_counts = doc.paper_space_counts
    discarded_counts = doc.discarded_counts
    sink_append = sink.append if sink is not None else None
    read_line_fast = cur.read_line_fast
    next_tag = cur.next_tag
    fast_line_count = 0

    try:
        while True:
            tag = next_tag()
            if tag is None:
                return
            code, value = tag
            if code != 0:
                continue
            etype = value.strip()
            if etype == 'LINE':
                fast_ent = read_line_fast()
                if fast_ent is not None:
                    if count_read:
                        fast_line_count += 1
                    if on_entity is not None:
                        on_entity(fast_ent)
                    elif sink_append is not None:
                        sink_append(fast_ent)
                    continue
            elif etype in stop_names:
                cur.push_back(0, value)
                return

            rec, has_meta, is_paper, is_construction = cur.read_record()

            if etype == 'POLYLINE':
                vertex_recs: List[List[Tag]] = []
                while True:
                    nt = next_tag()
                    if nt is None:
                        break
                    if nt[0] == 0:
                        ns = nt[1].strip()
                        if ns == 'VERTEX':
                            vrec, vmeta, _, _ = cur.read_record()
                            if vmeta:
                                vrec = _strip_record_metadata(vrec)
                            vertex_recs.append(vrec)
                            continue
                        if ns == 'SEQEND':
                            cur.skip_record()
                            break
                        cur.push_back(0, nt[1])
                        break
                if is_paper:
                    paper_counts['POLYLINE'] += 1
                else:
                    if has_meta:
                        rec = _strip_record_metadata(rec)
                    ent = _parse_polyline(rec, vertex_recs)
                    ent.is_construction = is_construction
                    if count_read:
                        read_counts['POLYLINE'] += 1
                    if on_entity is not None:
                        on_entity(ent)
                    elif sink_append is not None:
                        sink_append(ent)
                continue

            if etype == 'INSERT':
                if has_meta:
                    rec = _strip_record_metadata(rec)
                ins = _parse_insert(rec)
                ins.is_construction = is_construction
                if ins.has_attribs:
                    while True:
                        nt = next_tag()
                        if nt is None:
                            break
                        if nt[0] == 0:
                            ns = nt[1].strip()
                            if ns == 'ATTRIB':
                                arec, ameta, _, aconst = cur.read_record()
                                if is_paper:
                                    paper_counts['ATTRIB'] += 1
                                else:
                                    if ameta:
                                        arec = _strip_record_metadata(arec)
                                    attr = _parse_attrib(arec)
                                    attr.is_construction = aconst
                                    ins.attribs.append(attr)
                                continue
                            if ns == 'SEQEND':
                                cur.skip_record()
                                break
                            cur.push_back(0, nt[1])
                            break
                if is_paper:
                    paper_counts['INSERT'] += 1
                else:
                    if count_read:
                        read_counts['INSERT'] += 1
                    if on_entity is not None:
                        on_entity(ins)
                    elif sink_append is not None:
                        sink_append(ins)
                continue

            if is_paper:
                paper_counts[_safe_type_name(etype)] += 1
                continue

            if etype == 'ATTDEF':
                discarded_counts['ATTDEF (block template)'] += 1
                continue

            parser = parsers_get(etype)
            if parser is None:
                discarded_counts[_safe_type_name(etype)] += 1
                continue

            if has_meta:
                rec = _strip_record_metadata(rec)
            ent = parser(rec)
            ent.is_construction = is_construction
            if count_read:
                read_counts[etype] += 1
            if on_entity is not None:
                on_entity(ent)
            elif sink_append is not None:
                sink_append(ent)
    finally:
        if fast_line_count:
            read_counts['LINE'] += fast_line_count


def _parse_entities(cur: _ChunkCursor, doc: DxfDocument,
                    on_entity: Optional[Callable[[Entity], None]] = None) -> None:
    sink = None if on_entity is not None else doc.entities
    _parse_entity_run(cur, doc, sink, ('ENDSEC', 'SECTION'), count_read=True, on_entity=on_entity)
    nt = cur.next_tag()
    if nt is not None and nt[0] == 0 and nt[1].strip() != 'ENDSEC':
        cur.push_back(0, nt[1])


def _parse_one_block(cur: _ChunkCursor, doc: DxfDocument) -> None:
    rec, has_meta, _, _ = cur.read_record()
    if has_meta:
        rec = _strip_record_metadata(rec)
    block = Block()
    bx = by = bz = 0.0
    for code, value in rec:
        if code == 2:
            block.name = value.strip()
        elif code == 10:
            bx = _f(value)
        elif code == 20:
            by = _f(value)
        elif code == 30:
            bz = _f(value)
        elif code == 70:
            block.flags = _i(value)
    block.base = (bx, by, bz)

    lname = block.name.lower()
    if lname.startswith('*model_space') or lname.startswith('*paper_space'):
        while True:
            nt = cur.next_tag()
            if nt is None:
                return
            if nt[0] == 0:
                s = nt[1].strip()
                if s == 'ENDBLK':
                    cur.skip_record()
                    return
                if s in ('ENDSEC', 'SECTION'):
                    cur.push_back(0, nt[1])
                    return
        return

    _parse_entity_run(cur, doc, block.entities, ('ENDBLK', 'ENDSEC', 'SECTION'), count_read=False)
    nt = cur.next_tag()
    if nt is not None and nt[0] == 0:
        s = nt[1].strip()
        if s == 'ENDBLK':
            cur.skip_record()
        else:
            cur.push_back(0, nt[1])

    if block.name:
        doc.blocks[block.name] = block


def _store_lazy_block(raw: bytes, doc: DxfDocument) -> None:
    """Parse only the tiny BLOCK header record (bytes before the first 0-code tag)
    and store the unparsed entity body bytes for on-demand parsing."""
    if not raw:
        return
    hdr_end = len(raw)
    for m in _RAW_CODE0_RE.finditer(raw):
        cstart = m.start() + 1 if raw[m.start():m.start() + 1] == b'\n' else m.start()
        if (raw.count(b'\n', 0, cstart) & 1) == 0:
            hdr_end = cstart
            break

    hcur = _ChunkCursor((raw[:hdr_end],))
    hcur._checked_header = True
    rec, has_meta, _, _ = hcur.read_record()
    if has_meta:
        rec = _strip_record_metadata(rec)

    name = ''
    bx = by = bz = 0.0
    flags = 0
    for code, value in rec:
        if code == 2:
            name = value.strip()
        elif code == 10:
            bx = _f(value)
        elif code == 20:
            by = _f(value)
        elif code == 30:
            bz = _f(value)
        elif code == 70:
            flags = _i(value)
    if not name:
        return
    lname = name.lower()
    if lname.startswith('*model_space') or lname.startswith('*paper_space'):
        return
    body = raw[hdr_end:]
    if body:
        doc._raw_blocks[name] = ((bx, by, bz), flags, body)
    else:
        doc.blocks[name] = Block(name=name, base=(bx, by, bz), flags=flags)


def _parse_blocks_lazy(cur: _ChunkCursor, doc: DxfDocument) -> None:
    """Raw-byte C-speed scanner for the BLOCKS section: drops *Model_Space/*Paper_Space*
    immediately and stores non-layout block bodies as raw bytes so unreferenced blocks
    (often 80%+ of jumbo AutoCAD plant drawings) are never parsed into Python objects."""
    # Reconstruct unread bytes from cur._lines starting on an even (group-code) line.
    prefix_parts: List[bytes] = []
    if cur._has_peek:
        prefix_parts.append(f'{cur._peek_code}\n{cur._peek_val}\n'.encode('utf-8'))
        cur._has_peek = False
    if cur._idx < cur._n:
        prefix_parts.append(('\n'.join(cur._lines[cur._idx:cur._n]) + '\n').encode('utf-8'))
    if cur._remainder:
        prefix_parts.append(cur._remainder)
    buf = b''.join(prefix_parts)
    cur._lines = []
    cur._idx = 0
    cur._n = 0
    cur._remainder = b''

    parity = 0  # Line parity at byte 0 of `buf` (0 = even / group-code line).
    in_block = False
    skip_block = False
    blk_parts: List[bytes] = []
    find_markers = _RAW_BLK_MARKER_RE.finditer
    chunks_it = cur._chunks_it

    while True:
        eof = cur._eof_chunks
        pos = 0
        if b'BLOCK' in buf or b'ENDBLK' in buf or b'ENDSEC' in buf or b'SECTION' in buf:
            for m in find_markers(buf):
                if not eof and m.end() == len(buf) and not buf.endswith(b'\n'):
                    break
                code_start = m.start() + 1 if buf[m.start():m.start() + 1] == b'\n' else m.start()
                nl_before = buf.count(b'\n', 0, code_start)
                if ((parity + nl_before) & 1) != 0:
                    continue
                kw = m.group(1)
                if kw == b'ENDSEC' or kw == b'SECTION':
                    if in_block and not skip_block:
                        blk_parts.append(buf[pos:code_start])
                        _store_lazy_block(b''.join(blk_parts), doc)
                        blk_parts.clear()
                    nl_to_end = buf.count(b'\n', 0, m.end())
                    cur._line_no += nl_to_end
                    cur._total_tags += (nl_to_end + 1) >> 1
                    if cur._total_tags > MAX_TAGS:
                        raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                    cur._remainder = buf[m.end():] if kw == b'ENDSEC' else buf[code_start:]
                    return
                if kw == b'BLOCK':
                    if in_block and not skip_block:
                        blk_parts.append(buf[pos:code_start])
                        _store_lazy_block(b''.join(blk_parts), doc)
                        blk_parts.clear()
                    in_block = True
                    skip_block = False
                    # Fast-check layout block names (*Model_Space / *Paper_Space*) to drop immediately.
                    nm = _RAW_CODE2_RE.search(buf, m.end(), min(len(buf), m.end() + 2048))
                    if nm is not None:
                        low_nm = nm.group(1).strip().lower()
                        if low_nm.startswith(b'*model_space') or low_nm.startswith(b'*paper_space'):
                            skip_block = True
                    pos = m.end()
                elif kw == b'ENDBLK':
                    if in_block and not skip_block:
                        blk_parts.append(buf[pos:code_start])
                        _store_lazy_block(b''.join(blk_parts), doc)
                        blk_parts.clear()
                    in_block = False
                    skip_block = False
                    pos = m.end()

        if eof:
            if in_block and not skip_block:
                blk_parts.append(buf[pos:])
                _store_lazy_block(b''.join(blk_parts), doc)
                blk_parts.clear()
            return

        # Flush processed prefix while keeping a 64-byte overlap for chunk-boundary markers.
        if len(buf) - pos > 128:
            cut = buf.rfind(b'\n', pos, len(buf) - 64)
            if cut >= pos:
                if in_block and not skip_block:
                    blk_parts.append(buf[pos:cut + 1])
                nl_drop = buf.count(b'\n', 0, cut + 1)
                parity = (parity + nl_drop) & 1
                cur._line_no += nl_drop
                cur._total_tags += nl_drop >> 1
                if cur._total_tags > MAX_TAGS:
                    raise DxfError(f'File exceeds the {MAX_TAGS} tag limit.')
                buf = buf[cut + 1:]
            elif pos > 0:
                nl_drop = buf.count(b'\n', 0, pos)
                parity = (parity + nl_drop) & 1
                cur._line_no += nl_drop
                cur._total_tags += nl_drop >> 1
                buf = buf[pos:]
            elif len(buf) > 256:
                if in_block and not skip_block:
                    blk_parts.append(buf[:-64])
                buf = buf[-64:]
        elif pos > 0:
            nl_drop = buf.count(b'\n', 0, pos)
            parity = (parity + nl_drop) & 1
            cur._line_no += nl_drop
            cur._total_tags += nl_drop >> 1
            buf = buf[pos:]

        try:
            chunk = next(chunks_it)
        except StopIteration:
            cur._eof_chunks = True
            continue
        if not chunk:
            continue
        cur._total_bytes += len(chunk)
        if cur._total_bytes > MAX_FILE_BYTES:
            raise DxfError(f'File exceeds the {MAX_FILE_BYTES} byte limit.')
        buf = buf + chunk if buf else chunk


def _parse_blocks(cur: _ChunkCursor, doc: DxfDocument) -> None:
    while True:
        tag = cur.next_tag()
        if tag is None:
            return
        code, value = tag
        if code == 0:
            name = value.strip()
            if name == 'ENDSEC':
                return
            if name == 'SECTION':
                cur.push_back(0, value)
                return
            if name == 'BLOCK':
                _parse_one_block(cur, doc)
            else:
                cur.skip_record()


# ---------------------------------------------------------------------------
# Public API
# ---------------------------------------------------------------------------

def read_dxf_chunks(chunks: Iterable[bytes], name: str = '<stream>',
                    on_entity: Optional[Callable[[DxfDocument, Entity], None]] = None,
                    on_tables_done: Optional[Callable[[DxfDocument], None]] = None,
                    on_entity_direct: Optional[Callable[[Entity], None]] = None,
                    lazy_blocks: bool = False) -> DxfDocument:
    """Stream-parse an ASCII DXF from byte chunks. When `on_entity` (or zero-wrapper
    `on_entity_direct`) is supplied, model-space entities are delivered directly to
    the callback instead of being retained in `doc.entities` (O(1) RAM). When
    `lazy_blocks=True`, non-layout blocks are stored as raw bytes and parsed on demand
    via `doc.get_block(name)`, skipping unreferenced blocks completely."""
    cur = _ChunkCursor(chunks)
    doc = DxfDocument(name=name)
    if on_entity_direct is not None:
        entity_cb = on_entity_direct
    elif on_entity is not None:
        entity_cb = lambda ent: on_entity(doc, ent)
    else:
        entity_cb = None

    while True:
        tag = cur.next_tag()
        if tag is None:
            break
        if tag[0] == 0 and tag[1].strip() == 'SECTION':
            sec_tag = cur.next_tag()
            if sec_tag is None:
                break
            if sec_tag[0] == 2:
                section = sec_tag[1].strip()
                if section == 'HEADER':
                    _parse_header(cur, doc)
                elif section == 'TABLES':
                    _parse_tables(cur, doc)
                    if on_tables_done is not None:
                        on_tables_done(doc)
                elif section == 'BLOCKS':
                    if lazy_blocks:
                        _parse_blocks_lazy(cur, doc)
                    else:
                        _parse_blocks(cur, doc)
                elif section == 'ENTITIES':
                    if on_tables_done is not None:
                        on_tables_done(doc)
                    _parse_entities(cur, doc, on_entity=entity_cb)
                else:
                    cur.skip_section()
            else:
                cur.push_back(sec_tag[0], sec_tag[1])

    if cur._total_tags == 0:
        raise DxfError('Empty or non-DXF file.')
    return doc


def read_dxf_bytes(data: bytes, name: str = '<bytes>') -> DxfDocument:
    return read_dxf_chunks((data,), name=name)


def read_dxf_file(path: str) -> DxfDocument:
    def _file_chunks() -> Iterator[bytes]:
        with open(path, 'rb') as fh:
            while True:
                buf = fh.read(_FILE_READ_CHUNK_BYTES)
                if not buf:
                    break
                yield buf

    return read_dxf_chunks(_file_chunks(), name=path)


def _print_counter(title: str, counts: Counter) -> None:
    print(title)
    if not counts:
        print('  (none)')
        return
    for etype, count in counts.most_common():
        print(f'  {etype:<24}{count:>8}')
    print(f'  {"Total":<24}{sum(counts.values()):>8}')


def main(argv: List[str]) -> int:
    if len(argv) != 2:
        print(f'Usage: python {argv[0]} <drawing.dxf>')
        return 2
    try:
        doc = read_dxf_file(argv[1])
    except (OSError, DxfError) as exc:
        print(f'Error: {exc}')
        return 1
    except MemoryError:
        print('Error: out of memory while parsing the file.')
        return 1

    units = doc.header.get('$INSUNITS', '?')
    print(f'DXF file : {doc.name}')
    print(f'Version  : {doc.acadver or "unknown"}   $INSUNITS: {units}')
    print(f'Tables   : {len(doc.layers)} layers, {len(doc.linetypes)} linetypes, '
          f'{len(doc.text_styles)} text styles, {len(doc.dim_styles)} dimension styles')
    print()
    _print_counter('Entities read (model space):', doc.read_counts)
    print()
    _print_counter('Entities excluded (paper space):', doc.paper_space_counts)
    print()
    _print_counter('Entities discarded (unsupported):', doc.discarded_counts)
    inserts = sum(1 for e in doc.entities if isinstance(e, Insert))
    print(f'\nBlock definitions: {len(doc.blocks)}   Model-space INSERTs: {inserts}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
