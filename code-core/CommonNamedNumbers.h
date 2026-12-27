// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <cstdint>

namespace VishwakarmaStorage {

// C++ is the runtime source of truth for these MVP storage numbers.
// The .proto payloads store the object fields; SQLite object_store.object_type stores these IDs.
enum class ObjectType : uint32_t {
    Unknown = 0,
    Pyramid = 1,
    Cuboid = 2,
    Cone = 3,
    Cylinder = 4,
    Parallelepiped = 5,
    Sphere = 6,
    FrustumOfPyramid = 7,
    FrustumOfCone = 8,
    Pipe = 9,
    Folder = 10,
    Page2D = 11,
    Scene3D = 12,
    Line2D = 13,
    Polyline2D = 14,
    Polygon2D = 15,
    Text2D = 16,
    Circle2D = 17,
    Ellipse2D = 18,
    Arc2D = 19,
    Torus = 20,
    Ellipsoid = 21,
    Asset2DDefinition = 22,
    Asset2DInsert = 23,
    Elbow = 24,
    Tee = 25,
    Flange = 26,
    LineMember = 27,
    Rectangle2D = 28,
    Point2D = 29,
    Layer2D = 30,
    Dimension2D = 31,
    Leader2D = 32,
    Hatch2D = 33,
    Nurbs2D = 34,
    Grid2D = 35,
    RevCloud2D = 36,
    Table2D = 37,
    Paragraph2D = 38,
    Array2D = 39,
};

enum class LifecycleState : uint32_t {
    Live = 0,
    SoftDeleted = 1,
    TombstoneRetained = 2,
    PurgedStubOrArchiveBoundary = 3,
};

constexpr uint16_t kGeometry3DMvpSchemaVersion = 2;        // v2: added placement (field 20).
constexpr uint16_t kGeometry3DLineMemberSchemaVersion = 3; // v2: user_parameter1/2. v3: placement.
constexpr uint16_t kLogicalElementSchemaVersion = 1;
constexpr uint16_t kGeometry2DLineSchemaVersion = 2;      // v2: line_type, layer_index, property_mode, color_rgba12.
constexpr uint16_t kGeometry2DPolylineSchemaVersion = 3;  // v2: line_type, layer_index, property_mode, color_rgba12. v3: is_closed.
constexpr uint16_t kGeometry2DPolygonSchemaVersion = 2;   // v2: line_type, layer_index, property_mode, color_rgba12.
constexpr uint16_t kGeometry2DTextSchemaVersion = 2;      // v2: layer_index, property_mode, color_rgba12.
constexpr uint16_t kGeometry2DCircleSchemaVersion = 2;    // v2: line_type, layer_index, property_mode, color_rgba12.
constexpr uint16_t kGeometry2DEllipseSchemaVersion = 3;   // v2: rotation_radians. v3: line_type, layer_index, property_mode, color_rgba12.
constexpr uint16_t kGeometry2DArcSchemaVersion = 3;       // v2: rotation_radians. v3: line_type, layer_index, property_mode, color_rgba12.
constexpr uint16_t kGeometry2DRectangleSchemaVersion = 3; // v2: line_type, layer_index, property_mode, color_rgba12. v3: control_point_type, corner1/2.
constexpr uint16_t kGeometry2DPointSchemaVersion = 2;     // v2: layer_index, property_mode, color_rgba12.
constexpr uint16_t kLayer2DSchemaVersion = 1;
constexpr uint16_t kGeometry2DDimensionSchemaVersion = 1;
constexpr uint16_t kGeometry2DLeaderSchemaVersion = 1;
constexpr uint16_t kGeometry2DHatchSchemaVersion = 1;
constexpr uint16_t kGeometry2DNurbsSchemaVersion = 1;
constexpr uint16_t kGeometry2DGridSchemaVersion = 1;
constexpr uint16_t kGeometry2DRevCloudSchemaVersion = 1;
constexpr uint16_t kGeometry2DTableSchemaVersion = 1;
constexpr uint16_t kGeometry2DParagraphSchemaVersion = 1;
constexpr uint16_t kArray2DSchemaVersion = 1;
constexpr uint16_t kAsset2DDefinitionSchemaVersion = 1;
constexpr uint16_t kAsset2DInsertSchemaVersion = 2; // v2: added scale_x/scale_y/rotation_degrees.
/* Persisted object id bounds. mv.ramshanker.in/software/id section 4.1 owns the band scheme;
these two are the only parts of it the .bha writer needs.

kMaxLocalObjectId was (1ULL << 40) - 1 and the writer counted up from 1, which put every id ever
written below MINIMUM_VALID_ID and left the truncation guard disarmed for user data. The ceiling is
now the top of the usable space (top 16 bits reserved zero), and assignment starts in the LOCAL
band, because a desktop client writing a .bha has no authority to assign permanent ids - the server
re-assigns these on first sync. Mirrors LOCAL_ID_START / ID_UPPER_BOUND in ID.h, which this header
deliberately does not include: it stays dependency-free apart from <cstdint>. */
constexpr uint64_t kMinimumValidObjectId = 1ULL << 32;      // MINIMUM_VALID_ID - the truncation floor
constexpr uint64_t kFirstAssignableObjectId = 1ULL << 40;   // LOCAL_ID_START
constexpr uint64_t kMaxLocalObjectId = (1ULL << 48) - 1ULL; // ID_UPPER_BOUND

/* Is this a persisted id the file format accepts? The floor is the truncation guard, NOT the
assignment base: [2^32, 2^40) is the application catalogue band, legitimately present in a file
this writer never minted an id for. Anything outside the pair is reissued on save. */
constexpr bool IsValidPersistedObjectId(uint64_t objectId) {
    return objectId >= kMinimumValidObjectId && objectId <= kMaxLocalObjectId;
}

constexpr uint32_t ToNumber(ObjectType value) {
    return static_cast<uint32_t>(value);
}

constexpr uint32_t ToNumber(LifecycleState value) {
    return static_cast<uint32_t>(value);
}

constexpr bool IsGeometry3DObjectType(ObjectType value) {
    return (value >= ObjectType::Pyramid && value <= ObjectType::Pipe) ||
        value == ObjectType::Torus ||
        value == ObjectType::Ellipsoid ||
        (value >= ObjectType::Elbow && value <= ObjectType::LineMember);
}

constexpr bool IsLogicalObjectType(ObjectType value) {
    return value == ObjectType::Folder ||
        value == ObjectType::Page2D ||
        value == ObjectType::Scene3D;
}

constexpr bool IsGeometry2DObjectType(ObjectType value) {
    return value == ObjectType::Line2D ||
        value == ObjectType::Polyline2D ||
        value == ObjectType::Polygon2D ||
        value == ObjectType::Text2D ||
        value == ObjectType::Circle2D ||
        value == ObjectType::Ellipse2D ||
        value == ObjectType::Arc2D ||
        value == ObjectType::Rectangle2D ||
        value == ObjectType::Point2D ||
        value == ObjectType::Dimension2D ||
        value == ObjectType::Leader2D ||
        value == ObjectType::Hatch2D ||
        value == ObjectType::Nurbs2D ||
        value == ObjectType::Grid2D ||
        value == ObjectType::RevCloud2D ||
        value == ObjectType::Table2D ||
        value == ObjectType::Paragraph2D;
}

constexpr bool IsLayer2DObjectType(ObjectType value) {
    return value == ObjectType::Layer2D;
}

constexpr bool IsArray2DObjectType(ObjectType value) {
    return value == ObjectType::Array2D;
}

// Virtual 2D asset containers: never rendered themselves; they own 2D geometry through parent_id.
constexpr bool IsAsset2DObjectType(ObjectType value) {
    return value == ObjectType::Asset2DDefinition ||
        value == ObjectType::Asset2DInsert;
}

/* The schema version the CURRENT encoder writes for a type - the single answer to "which version is
this object", for every path that stamps one: object creation, file load and serialization.

It lives here, beside the k*SchemaVersion constants it returns, because it was previously file-local
to DataStorage.cpp while object creation stamped its own version independently. The two disagreed:
creation hardcoded kGeometry3DMvpSchemaVersion for EVERY 3D type, so a freshly drawn LINE_MEMBER was
labelled one version behind the format its payload actually used. One definition, no second opinion. */
constexpr uint16_t DefaultSchemaVersionForObjectType(ObjectType objectType) {
    if (IsLogicalObjectType(objectType)) return kLogicalElementSchemaVersion;
    if (objectType == ObjectType::LineMember) return kGeometry3DLineMemberSchemaVersion;
    if (objectType == ObjectType::Asset2DDefinition) return kAsset2DDefinitionSchemaVersion;
    if (objectType == ObjectType::Asset2DInsert) return kAsset2DInsertSchemaVersion;
    if (objectType == ObjectType::Array2D) return kArray2DSchemaVersion;
    if (objectType == ObjectType::Layer2D) return kLayer2DSchemaVersion;
    if (IsGeometry2DObjectType(objectType)) {
        switch (objectType) {
        case ObjectType::Polyline2D:  return kGeometry2DPolylineSchemaVersion;
        case ObjectType::Polygon2D:   return kGeometry2DPolygonSchemaVersion;
        case ObjectType::Text2D:      return kGeometry2DTextSchemaVersion;
        case ObjectType::Circle2D:    return kGeometry2DCircleSchemaVersion;
        case ObjectType::Ellipse2D:   return kGeometry2DEllipseSchemaVersion;
        case ObjectType::Arc2D:       return kGeometry2DArcSchemaVersion;
        case ObjectType::Rectangle2D: return kGeometry2DRectangleSchemaVersion;
        case ObjectType::Point2D:     return kGeometry2DPointSchemaVersion;
        case ObjectType::Dimension2D: return kGeometry2DDimensionSchemaVersion;
        case ObjectType::Leader2D:    return kGeometry2DLeaderSchemaVersion;
        case ObjectType::Hatch2D:     return kGeometry2DHatchSchemaVersion;
        case ObjectType::Nurbs2D:     return kGeometry2DNurbsSchemaVersion;
        case ObjectType::Grid2D:      return kGeometry2DGridSchemaVersion;
        case ObjectType::RevCloud2D:  return kGeometry2DRevCloudSchemaVersion;
        case ObjectType::Table2D:     return kGeometry2DTableSchemaVersion;
        case ObjectType::Paragraph2D: return kGeometry2DParagraphSchemaVersion;
        default:                      return kGeometry2DLineSchemaVersion;
        }
    }
    return kGeometry3DMvpSchemaVersion;
}

inline const char* ObjectTypeDisplayName(ObjectType value) {
    switch (value) {
    case ObjectType::Pyramid: return "Pyramid";
    case ObjectType::Cuboid: return "Cuboid";
    case ObjectType::Cone: return "Cone";
    case ObjectType::Cylinder: return "Cylinder";
    case ObjectType::Parallelepiped: return "Parallelepiped";
    case ObjectType::Sphere: return "Sphere";
    case ObjectType::FrustumOfPyramid: return "Frustum of Pyramid";
    case ObjectType::FrustumOfCone: return "Frustum of Cone";
    case ObjectType::Pipe: return "Pipe";
    case ObjectType::Torus: return "Torus";
    case ObjectType::Ellipsoid: return "Ellipsoid";
    case ObjectType::Folder: return "Folder";
    case ObjectType::Page2D: return "Page2D";
    case ObjectType::Scene3D: return "Scene3D";
    case ObjectType::Line2D: return "Line2D";
    case ObjectType::Polyline2D: return "Polyline2D";
    case ObjectType::Polygon2D: return "Polygon2D";
    case ObjectType::Text2D: return "Text2D";
    case ObjectType::Circle2D: return "Circle2D";
    case ObjectType::Ellipse2D: return "Ellipse2D";
    case ObjectType::Arc2D: return "Arc2D";
    case ObjectType::Rectangle2D: return "Rectangle2D";
    case ObjectType::Point2D: return "Point2D";
    case ObjectType::Layer2D: return "Layer2D";
    case ObjectType::Dimension2D: return "Dimension2D";
    case ObjectType::Leader2D: return "Leader2D";
    case ObjectType::Hatch2D: return "Hatch2D";
    case ObjectType::Nurbs2D: return "Nurbs2D";
    case ObjectType::Grid2D: return "Grid2D";
    case ObjectType::RevCloud2D: return "RevCloud2D";
    case ObjectType::Table2D: return "Table2D";
    case ObjectType::Paragraph2D: return "Paragraph2D";
    case ObjectType::Array2D: return "Array2D";
    case ObjectType::Asset2DDefinition: return "Asset2DDefinition";
    case ObjectType::Asset2DInsert: return "Asset2DInsert";
    case ObjectType::Elbow: return "Elbow";
    case ObjectType::Tee: return "Tee";
    case ObjectType::Flange: return "Flange";
    case ObjectType::LineMember: return "Line Member";
    default: return "Unknown";
    }
}

} // namespace VishwakarmaStorage
