"""Read, write and normalise Vishwakarma `.bha` project files.

A `.bha` is a SQLite database whose `object_store` table holds one row per engineering object,
with the object's fields in a per-type protobuf blob. This module knows both halves, so a file can
be compared to another file FIELD BY FIELD rather than byte by byte -- which is what a save/load
round-trip test needs, since two encoders may lay the same values out differently.

Why a hand-rolled protobuf codec instead of the generated Python bindings: the .proto files are
compiled for LITE_RUNTIME C++ only, and generating Python bindings would put a protoc dependency
and a build step between this harness and the thing it is testing. The wire format used here is
just varints, fixed32, fixed64 and length-delimited bytes; the whole codec is under 80 lines.

Read `validations/bha_roundtrip/README.md` before changing anything here.
"""

import sqlite3
import struct

# ---------------------------------------------------------------------------------------------
# Object types -- code-core/CommonNamedNumbers.h, enum class ObjectType.
# ---------------------------------------------------------------------------------------------

OBJECT_TYPES = {
    0: "Unknown", 1: "Pyramid", 2: "Cuboid", 3: "Cone", 4: "Cylinder", 5: "Parallelepiped",
    6: "Sphere", 7: "FrustumOfPyramid", 8: "FrustumOfCone", 9: "Pipe", 10: "Folder",
    11: "Page2D", 12: "Scene3D", 13: "Line2D", 14: "Polyline2D", 15: "Polygon2D",
    16: "Text2D", 17: "Circle2D", 18: "Ellipse2D", 19: "Arc2D", 20: "Torus", 21: "Ellipsoid",
    22: "Asset2DDefinition", 23: "Asset2DInsert", 24: "Elbow", 25: "Tee", 26: "Flange",
    27: "LineMember", 28: "Rectangle2D", 29: "Point2D", 30: "Layer2D", 31: "Dimension2D",
    32: "Leader2D",
    33: "Hatch2D", 34: "Nurbs2D", 35: "Grid2D", 36: "RevCloud2D",
    37: "Table2D", 38: "Paragraph2D", 39: "Array2D",
}

TYPE_NUMBERS = {name: number for number, name in OBJECT_TYPES.items()}

GEOMETRY_2D_TYPES = ("Line2D", "Polyline2D", "Polygon2D", "Text2D", "Circle2D", "Ellipse2D",
                     "Arc2D", "Rectangle2D", "Point2D", "Dimension2D", "Leader2D",
                     "Hatch2D", "Nurbs2D", "Grid2D", "RevCloud2D", "Table2D", "Paragraph2D")
ASSET_2D_TYPES = ("Asset2DDefinition", "Asset2DInsert")

# Default schema_version per type -- CommonNamedNumbers.h, kGeometry2D*SchemaVersion.
DEFAULT_SCHEMA_VERSION = {
    "Folder": 1, "Page2D": 1, "Scene3D": 1,
    "Line2D": 2, "Polyline2D": 3, "Polygon2D": 2, "Text2D": 2, "Circle2D": 2,
    "Rectangle2D": 3, "Point2D": 2,
    "Ellipse2D": 3, "Arc2D": 3,          # v2 rotation_radians; v3 style/layer/color_rgba12
    "Layer2D": 1, "Dimension2D": 1, "Leader2D": 1,
    "Asset2DDefinition": 1, "Asset2DInsert": 2,   # v2 added scale/rotation
    "Hatch2D": 1, "Nurbs2D": 1, "Grid2D": 1, "RevCloud2D": 1,
    "Table2D": 1, "Paragraph2D": 1, "Array2D": 1,
}

# ---------------------------------------------------------------------------------------------
# Message schemas -- code-core/DataStorage_*.proto.
# field number -> (name, kind). Kinds: f64, f32, u32, u64, str, msg:<Name>, rep:<Name>
# Only the messages this harness needs to READ or WRITE are listed. Anything absent still
# round-trips correctly: decode() falls back to a generic field dump that is exact but unnamed.
# ---------------------------------------------------------------------------------------------

SCHEMAS = {
    "Folder": {1: ("name", "str"), 2: ("short_code", "str"),
               3: ("previous_sequence_no", "u64"), 4: ("next_sequence_no", "u64")},
    "Page2D": {1: ("name", "str"), 2: ("width_mm", "f32"), 3: ("height_mm", "f32"),
               4: ("previous_sequence_no", "u64"), 5: ("next_sequence_no", "u64"),
               6: ("default_print_thickness", "f32"), 7: ("default_print_thickness_mode", "u32"),
               8: ("default_line_type", "u32"), 9: ("default_color_rgba12", "u64"),
               10: ("active_layer_index", "u32")},
    "Scene3D": {1: ("name", "str"), 2: ("previous_sequence_no", "u64"),
                3: ("next_sequence_no", "u64")},
    "Line2D": {1: ("x1", "f64"), 2: ("y1", "f64"), 3: ("x2", "f64"), 4: ("y2", "f64"),
               5: ("line_weight", "f32"), 6: ("line_weight_mode", "u32"),
               7: ("color_abgr", "u32"), 8: ("line_type", "u32"),
               9: ("layer_index", "u32"), 10: ("property_mode", "u32"),
               11: ("color_rgba12", "u64")},
    "Polyline2DPoint": {1: ("x", "f64"), 2: ("y", "f64")},
    "Polyline2D": {1: ("points", "rep:Polyline2DPoint"), 2: ("line_weight", "f32"),
                   3: ("line_weight_mode", "u32"), 4: ("color_abgr", "u32"),
                   5: ("line_type", "u32"), 6: ("layer_index", "u32"),
                   7: ("property_mode", "u32"), 8: ("color_rgba12", "u64"),
                   9: ("is_closed", "u32")},
    "Polygon2D": {1: ("line_segment_count", "u32"), 2: ("center_x", "f64"),
                  3: ("center_y", "f64"), 4: ("radius", "f64"),
                  5: ("rotation_degrees", "f64"), 6: ("line_weight", "f32"),
                  7: ("line_weight_mode", "u32"), 8: ("color_abgr", "u32"),
                  9: ("line_type", "u32"), 10: ("layer_index", "u32"),
                  11: ("property_mode", "u32"), 12: ("color_rgba12", "u64")},
    "Rectangle2D": {1: ("center_x", "f64"), 2: ("center_y", "f64"),
                    3: ("width", "f64"), 4: ("height", "f64"),
                    5: ("rotation_radians", "f64"), 6: ("line_weight", "f32"),
                    7: ("line_weight_mode", "u32"), 8: ("color_abgr", "u32"),
                    9: ("line_type", "u32"), 10: ("layer_index", "u32"),
                    11: ("property_mode", "u32"), 12: ("color_rgba12", "u64"),
                    13: ("control_point_type", "u32"),
                    14: ("corner1_x", "f64"), 15: ("corner1_y", "f64"),
                    16: ("corner2_x", "f64"), 17: ("corner2_y", "f64")},
    "Point2D": {1: ("x", "f64"), 2: ("y", "f64"), 3: ("size_px", "f32"),
                4: ("color_abgr", "u32"), 5: ("layer_index", "u32"),
                6: ("property_mode", "u32"), 7: ("color_rgba12", "u64")},
    "Circle2D": {1: ("center_x", "f64"), 2: ("center_y", "f64"), 3: ("radius", "f64"),
                 4: ("line_weight", "f32"), 5: ("line_weight_mode", "u32"),
                 6: ("color_abgr", "u32"), 7: ("line_type", "u32"),
                 8: ("layer_index", "u32"), 9: ("property_mode", "u32"),
                 10: ("color_rgba12", "u64")},
    "Ellipse2D": {1: ("center_x", "f64"), 2: ("center_y", "f64"), 3: ("radius_x", "f64"),
                  4: ("radius_y", "f64"), 5: ("line_weight", "f32"),
                  6: ("line_weight_mode", "u32"), 7: ("color_abgr", "u32"),
                  8: ("rotation_radians", "f64"), 9: ("line_type", "u32"),
                  10: ("layer_index", "u32"), 11: ("property_mode", "u32"),
                  12: ("color_rgba12", "u64")},
    "Arc2D": {1: ("center_x", "f64"), 2: ("center_y", "f64"), 3: ("radius_x", "f64"),
              4: ("radius_y", "f64"), 5: ("start_x", "f64"), 6: ("start_y", "f64"),
              7: ("end_x", "f64"), 8: ("end_y", "f64"), 9: ("line_weight", "f32"),
              10: ("line_weight_mode", "u32"), 11: ("color_abgr", "u32"),
              12: ("rotation_radians", "f64"), 13: ("line_type", "u32"),
              14: ("layer_index", "u32"), 15: ("property_mode", "u32"),
              16: ("color_rgba12", "u64")},
    "Text2D": {1: ("x", "f64"), 2: ("y", "f64"), 3: ("text_height_cu", "f32"),
               4: ("rotation_radians", "f32"), 5: ("color_abgr", "u32"), 6: ("font", "u64"),
               7: ("justification", "u32"), 8: ("x_offset_cu", "f32"),
               9: ("y_offset_cu", "f32"), 10: ("text", "str"),
               11: ("layer_index", "u32"), 12: ("property_mode", "u32"),
               13: ("color_rgba12", "u64")},
    "Layer2D": {1: ("name", "str"), 2: ("layer_index", "u32"),
                3: ("print_thickness", "f32"), 4: ("print_thickness_mode", "u32"),
                5: ("line_type", "u32"), 6: ("color_rgba12", "u64"),
                7: ("is_visible", "u32"), 8: ("is_locked", "u32")},
    "Dimension2D": {1: ("kind", "u32"), 2: ("p1_x", "f64"), 3: ("p1_y", "f64"),
                    4: ("p2_x", "f64"), 5: ("p2_y", "f64"),
                    6: ("dim_line_x", "f64"), 7: ("dim_line_y", "f64"),
                    8: ("text_height_cu", "f32"), 9: ("arrow_size_cu", "f32"),
                    10: ("text_override", "str"), 11: ("print_thickness", "f32"),
                    12: ("print_thickness_mode", "u32"), 13: ("line_type", "u32"),
                    14: ("layer_index", "u32"), 15: ("property_mode", "u32"),
                    16: ("color_rgba12", "u64")},
    "Leader2DPoint": {1: ("x", "f64"), 2: ("y", "f64")},
    "Leader2D": {1: ("points", "rep:Leader2DPoint"), 2: ("text", "str"),
                 3: ("text_height_cu", "f32"), 4: ("arrow_size_cu", "f32"),
                 5: ("print_thickness", "f32"), 6: ("print_thickness_mode", "u32"),
                 7: ("line_type", "u32"), 8: ("layer_index", "u32"),
                 9: ("property_mode", "u32"), 10: ("color_rgba12", "u64")},
    "Asset2DDefinition": {1: ("asset_number", "u32"), 2: ("base_x", "f64"),
                          3: ("base_y", "f64")},
    "Asset2DInsert": {1: ("definition_id", "u64"), 2: ("x", "f64"), 3: ("y", "f64"),
                      4: ("scale_x", "f64"), 5: ("scale_y", "f64"),
                      6: ("rotation_degrees", "f64")},
    "Hatch2DPoint": {1: ("x", "f64"), 2: ("y", "f64")},
    "Hatch2DLoop": {1: ("points", "rep:Hatch2DPoint")},
    "Hatch2D": {1: ("loops", "rep:Hatch2DLoop"), 2: ("pattern", "u32"),
                3: ("pattern_scale", "f32"), 4: ("pattern_angle_deg", "f32"),
                5: ("origin_x", "f64"), 6: ("origin_y", "f64"),
                7: ("print_thickness", "f32"), 8: ("print_thickness_mode", "u32"),
                9: ("layer_index", "u32"), 10: ("property_mode", "u32"),
                11: ("color_rgba12", "u64")},
    "Nurbs2DControlPoint": {1: ("x", "f64"), 2: ("y", "f64"), 3: ("weight", "f64")},
    "Nurbs2D": {1: ("control_points", "rep:Nurbs2DControlPoint"), 2: ("knots", "repf64"),
                3: ("degree", "u32"), 4: ("is_closed", "u32"),
                5: ("print_thickness", "f32"), 6: ("print_thickness_mode", "u32"),
                7: ("line_type", "u32"), 8: ("layer_index", "u32"),
                9: ("property_mode", "u32"), 10: ("color_rgba12", "u64")},
    "Grid2D": {1: ("origin_x", "f64"), 2: ("origin_y", "f64"), 3: ("rotation_radians", "f64"),
               4: ("x_spacings", "repf64"), 5: ("y_spacings", "repf64"),
               6: ("x_labels", "str"), 7: ("y_labels", "str"),
               8: ("bubble_radius_cu", "f32"), 9: ("extension_cu", "f32"),
               10: ("text_height_cu", "f32"), 11: ("bubble_sides", "u32"),
               12: ("print_thickness", "f32"), 13: ("print_thickness_mode", "u32"),
               14: ("line_type", "u32"), 15: ("layer_index", "u32"),
               16: ("property_mode", "u32"), 17: ("color_rgba12", "u64")},
    "RevCloud2DPoint": {1: ("x", "f64"), 2: ("y", "f64")},
    "RevCloud2D": {1: ("points", "rep:RevCloud2DPoint"), 2: ("arc_length_cu", "f32"),
                   3: ("bulge_ratio", "f32"), 4: ("is_closed", "u32"),
                   5: ("invert_bulge", "u32"), 6: ("print_thickness", "f32"),
                   7: ("print_thickness_mode", "u32"), 8: ("line_type", "u32"),
                   9: ("layer_index", "u32"), 10: ("property_mode", "u32"),
                   11: ("color_rgba12", "u64")},
    "Table2DMerge": {1: ("row", "u32"), 2: ("col", "u32"),
                     3: ("row_span", "u32"), 4: ("col_span", "u32")},
    "Table2D": {1: ("x", "f64"), 2: ("y", "f64"), 3: ("rotation_radians", "f32"),
                4: ("row_count", "u32"), 5: ("col_count", "u32"),
                6: ("default_col_width_cu", "f32"), 7: ("default_row_height_cu", "f32"),
                8: ("text_height_cu", "f32"), 9: ("cell_padding_cu", "f32"),
                10: ("header_row_count", "u32"), 11: ("table_flags", "u32"),
                12: ("col_widths", "repf32"), 13: ("row_heights", "repf32"),
                14: ("merges", "rep:Table2DMerge"), 15: ("cells", "repstr"),
                16: ("print_thickness", "f32"), 17: ("print_thickness_mode", "u32"),
                18: ("line_type", "u32"), 19: ("layer_index", "u32"),
                20: ("property_mode", "u32"), 21: ("color_rgba12", "u64")},
    "Paragraph2D": {1: ("x", "f64"), 2: ("y", "f64"), 3: ("text_height_cu", "f32"),
                    4: ("rotation_radians", "f32"), 5: ("box_width_cu", "f32"),
                    6: ("line_spacing_factor", "f32"), 7: ("border_padding_cu", "f32"),
                    8: ("font", "u32"), 9: ("justification", "u32"),
                    10: ("show_border", "u32"), 11: ("text_utf8", "str"),
                    12: ("print_thickness", "f32"), 13: ("print_thickness_mode", "u32"),
                    14: ("line_type", "u32"), 15: ("layer_index", "u32"),
                    16: ("property_mode", "u32"), 17: ("color_rgba12", "u64")},
    "Array2D": {1: ("array_kind", "u32"), 2: ("rows", "u32"), 3: ("cols", "u32"),
                4: ("spacing_x_cu", "f64"), 5: ("spacing_y_cu", "f64"),
                6: ("angle_deg", "f64"), 7: ("polar_count", "u32"),
                8: ("polar_center_x_cu", "f64"), 9: ("polar_center_y_cu", "f64"),
                10: ("polar_total_angle_deg", "f64"), 11: ("polar_step_angle_deg", "f64"),
                12: ("polar_use_step_angle", "u32"), 13: ("polar_rotate_items", "u32"),
                14: ("prototype_count", "u32"), 15: ("prototype_centroid_x_cu", "f64"),
                16: ("prototype_centroid_y_cu", "f64")},
}

# Kind -> the zero proto3 elides. Decoding fills these in so a written-out zero and an omitted
# field compare equal, which is what the C++ encoder's proto3 semantics mean.
ZEROS = {"f64": 0.0, "f32": 0.0, "u32": 0, "u64": 0, "str": ""}


# ---------------------------------------------------------------------------------------------
# Protobuf wire format
# ---------------------------------------------------------------------------------------------

def _read_varint(buf, pos):
    result = 0
    shift = 0
    while True:
        if pos >= len(buf):
            raise ValueError("truncated varint")
        byte = buf[pos]
        pos += 1
        result |= (byte & 0x7F) << shift
        if not byte & 0x80:
            return result, pos
        shift += 7
        if shift > 63:
            raise ValueError("varint too long")


def _write_varint(value):
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _raw_fields(blob):
    """Parse to {field_number: [(wire_type, raw_value)]} without needing a schema.

    The key is read as a VARINT, not a single byte: field numbers above 15 need two key bytes,
    and a decoder that assumes one byte silently misreads every field after them.
    """
    fields = {}
    pos = 0
    while pos < len(blob):
        key, pos = _read_varint(blob, pos)
        field_number = key >> 3
        wire_type = key & 0x07
        if wire_type == 0:
            value, pos = _read_varint(blob, pos)
        elif wire_type == 1:
            value = blob[pos:pos + 8]
            pos += 8
        elif wire_type == 2:
            length, pos = _read_varint(blob, pos)
            value = blob[pos:pos + length]
            pos += length
        elif wire_type == 5:
            value = blob[pos:pos + 4]
            pos += 4
        else:
            raise ValueError("unsupported wire type %d at byte %d" % (wire_type, pos))
        fields.setdefault(field_number, []).append((wire_type, value))
    return fields


def decode(blob, message_name):
    """Decode a payload into an ordered dict of named fields.

    Unknown message types come back as {"_raw_field_<n>": <value>} -- exact, so they still
    compare correctly, just without names. That is deliberate: the 3D types are not part of this
    harness's job, but a fixture containing them must still round-trip provably.
    """
    fields = _raw_fields(blob)
    schema = SCHEMAS.get(message_name)
    if schema is None:
        return {"_raw_field_%d" % number: [v for _, v in values]
                for number, values in sorted(fields.items())}

    out = {}
    for number in sorted(schema):
        name, kind = schema[number]
        present = fields.get(number, [])
        if kind.startswith("rep:"):
            sub = kind[4:]
            out[name] = [decode(value, sub) for _, value in present]
            continue
        if kind == "repf64":
            vals = []
            for wt, value in present:
                if wt == 2:
                    vals.extend(struct.unpack("<%dd" % (len(value) // 8), value))
                else:
                    vals.append(struct.unpack("<d", value)[0])
            out[name] = vals
            continue
        if kind == "repf32":
            vals = []
            for wt, value in present:
                if wt == 2:
                    vals.extend(struct.unpack("<%df" % (len(value) // 4), value))
                else:
                    vals.append(struct.unpack("<f", value)[0])
            out[name] = vals
            continue
        if kind == "repstr":
            out[name] = [value.decode("utf-8") for _, value in present]
            continue
        if not present:
            out[name] = ZEROS[kind]
            continue
        _, value = present[-1]   # proto3: last one wins
        if kind == "f64":
            out[name] = struct.unpack("<d", value)[0]
        elif kind == "f32":
            out[name] = struct.unpack("<f", value)[0]
        elif kind == "str":
            out[name] = value.decode("utf-8")
        else:
            out[name] = value

    for number in sorted(fields):
        if number not in schema:
            out["_unknown_field_%d" % number] = [v for _, v in fields[number]]
    return out


def encode(values, message_name):
    """Encode a dict of named fields. Zero/empty values are elided, as proto3 does."""
    schema = SCHEMAS[message_name]
    by_name = {name: (number, kind) for number, (name, kind) in schema.items()}
    out = bytearray()
    for name in sorted(values, key=lambda n: by_name[n][0]):
        number, kind = by_name[name]
        value = values[name]
        if kind.startswith("rep:"):
            for item in value:
                payload = encode(item, kind[4:])
                out += _write_varint(number << 3 | 2) + _write_varint(len(payload)) + payload
            continue
        if kind == "repf64":
            if value:
                packed = b"".join(struct.pack("<d", v) for v in value)
                out += _write_varint(number << 3 | 2) + _write_varint(len(packed)) + packed
            continue
        if kind == "repf32":
            if value:
                packed = b"".join(struct.pack("<f", v) for v in value)
                out += _write_varint(number << 3 | 2) + _write_varint(len(packed)) + packed
            continue
        if kind == "repstr":
            for s in value:
                raw = s.encode("utf-8")
                out += _write_varint(number << 3 | 2) + _write_varint(len(raw)) + raw
            continue
        if value == ZEROS[kind]:
            continue                                  # proto3 elides defaults
        if kind == "f64":
            out += _write_varint(number << 3 | 1) + struct.pack("<d", value)
        elif kind == "f32":
            out += _write_varint(number << 3 | 5) + struct.pack("<f", value)
        elif kind == "str":
            raw = value.encode("utf-8")
            out += _write_varint(number << 3 | 2) + _write_varint(len(raw)) + raw
        else:
            out += _write_varint(number << 3 | 0) + _write_varint(value)
    return bytes(out)


# ---------------------------------------------------------------------------------------------
# The file itself
# ---------------------------------------------------------------------------------------------

APPLICATION_ID_BHA = 0x4D564248   # ASCII "MVBH" — SQLite header offset 68

SCHEMA_SQL = """
CREATE TABLE IF NOT EXISTS file_info (
  key TEXT PRIMARY KEY,
  value BLOB NOT NULL
);
CREATE TABLE IF NOT EXISTS object_store (
  object_id INTEGER PRIMARY KEY
    CHECK (object_id >= 4294967296 AND object_id < 281474976710656),
  parent_id INTEGER,
  object_type INTEGER NOT NULL,
  schema_version INTEGER NOT NULL DEFAULT 1,
  lifecycle_state INTEGER NOT NULL DEFAULT 0 CHECK (lifecycle_state BETWEEN 0 AND 3),
  data BLOB NOT NULL,
  FOREIGN KEY(parent_id) REFERENCES object_store(object_id)
);
CREATE INDEX IF NOT EXISTS idx_object_parent ON object_store(parent_id);
CREATE INDEX IF NOT EXISTS idx_object_parent_live
  ON object_store(parent_id, object_id) WHERE lifecycle_state = 0;
CREATE INDEX IF NOT EXISTS idx_object_type_live
  ON object_store(object_type, object_id) WHERE lifecycle_state = 0;
"""


def _read_only_uri(path):
    """Open read-only, so reading a fixture never creates -wal/-shm beside it. Built through
    pathlib because a Windows path needs a drive letter and forward slashes to be a legal URI."""
    import pathlib
    return pathlib.Path(path).absolute().as_uri() + "?mode=ro"


class Row(object):
    """One object_store row, with its payload already decoded."""

    def __init__(self, object_id, parent_id, type_name, schema_version, lifecycle_state, fields):
        self.object_id = object_id
        self.parent_id = parent_id
        self.type_name = type_name
        self.schema_version = schema_version
        self.lifecycle_state = lifecycle_state
        self.fields = fields

    def __repr__(self):
        return "Row(%d, %s, %s)" % (self.object_id, self.type_name, self.fields)


def read(path):
    """Read a .bha into {object_id: Row}, payloads decoded. Reads every lifecycle state.

    The application's loader only selects `lifecycle_state = 0`, but a round-trip check wants to
    see soft-deleted rows too: silently dropping or resurrecting a tombstone is exactly the kind
    of defect this harness exists to catch.
    """
    connection = sqlite3.connect(_read_only_uri(path), uri=True)
    try:
        cursor = connection.execute(
            "SELECT object_id, parent_id, object_type, schema_version, lifecycle_state, data "
            "FROM object_store ORDER BY object_id;")
        rows = {}
        for object_id, parent_id, type_number, schema_version, lifecycle, blob in cursor:
            type_name = OBJECT_TYPES.get(type_number, "Unknown(%d)" % type_number)
            rows[object_id] = Row(object_id, parent_id, type_name, schema_version, lifecycle,
                                  decode(bytes(blob), type_name))
        return rows
    finally:
        connection.close()


def read_file_info(path):
    connection = sqlite3.connect(_read_only_uri(path), uri=True)
    try:
        info = {}
        for key, value in connection.execute("SELECT key, value FROM file_info;"):
            info[key] = value.decode("utf-8", "replace") if isinstance(value, bytes) else value
        return info
    finally:
        connection.close()


# Fixture rows are written with small, readable ids (1, 2, 3...) and rebased onto the LOCAL band
# here, so the files carry ids the application would actually mint. Nothing below 2^32 may ever be
# persisted -- see mv.ramshanker.in/software/id section 4. Keeping the rebase in one place lets the
# fixture tuples stay legible; the reference fields below have to be rebased with the ids they name.
ID_BASE = 1 << 40
REFERENCE_FIELDS = ("definition_id",)


def rebase_id(value):
    """Small fixture id -> LOCAL-band persisted id. Already-banded values pass through."""
    if value is None or value == 0 or value >= ID_BASE:
        return value
    return ID_BASE + value


def write(path, rows, object_counter_next=None):
    """Write a .bha from an ordered list of (object_id, parent_id, type_name, fields) tuples.

    Rows are inserted in the order given, and the order MATTERS: `PRAGMA foreign_keys = ON` is set
    by the application, so a child inserted before its parent is rejected per statement. Emit
    containers first. Any row may also be a 6-tuple carrying (schema_version, lifecycle_state).

    Ids in the tuples are small and readable; rebase_id above puts them in the LOCAL band on the
    way to disc, including parent_id and any REFERENCE_FIELDS inside the payload.
    """
    import os
    if os.path.exists(path):
        os.remove(path)
    for suffix in ("-wal", "-shm"):
        if os.path.exists(path + suffix):
            os.remove(path + suffix)

    connection = sqlite3.connect(path)
    try:
        connection.executescript(SCHEMA_SQL)
        connection.execute("PRAGMA foreign_keys = ON;")
        highest = 0
        for row in rows:
            object_id, parent_id, type_name, fields = row[0], row[1], row[2], row[3]
            schema_version = row[4] if len(row) > 4 else DEFAULT_SCHEMA_VERSION[type_name]
            lifecycle = row[5] if len(row) > 5 else 0
            object_id = rebase_id(object_id)
            parent_id = rebase_id(parent_id)
            if any(name in fields for name in REFERENCE_FIELDS):
                fields = dict(fields)
                for name in REFERENCE_FIELDS:
                    if name in fields:
                        fields[name] = rebase_id(fields[name])
            connection.execute(
                "INSERT INTO object_store"
                "(object_id, parent_id, object_type, schema_version, lifecycle_state, data) "
                "VALUES(?, ?, ?, ?, ?, ?);",
                (object_id, parent_id, TYPE_NUMBERS[type_name], schema_version, lifecycle,
                 encode(fields, type_name)))
            highest = max(highest, object_id)

        for key, value in (
                ("file_format_version", "bha-mvp-3"),
                ("file_kind", "bha"),
                ("last_saved_by_application", "Vishwakarma"),
                ("schema_catalog_version", "11"),
                ("object_counter_next", str(object_counter_next or highest + 1))):
            connection.execute("INSERT OR REPLACE INTO file_info(key, value) VALUES(?, ?);",
                               (key, value.encode("utf-8")))
        connection.execute("PRAGMA application_id = %d;" % APPLICATION_ID_BHA)
        connection.commit()
    finally:
        connection.close()
