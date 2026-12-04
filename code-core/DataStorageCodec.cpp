// Copyright (c) 2026-Present : Ram Shanker: All rights reserved.

#include "DataStorageCodec.h"
#include "DataStorageProtoHelpers.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "DataStorage_ARC2D.pb.h"
#include "DataStorage_ASSET2D_DEFINITION.pb.h"
#include "DataStorage_ASSET2D_INSERT.pb.h"
#include "DataStorage_CIRCLE2D.pb.h"
#include "DataStorage_ELLIPSE2D.pb.h"
#include "DataStorage_FOLDER.pb.h"
#include "DataStorage_LINE2D.pb.h"
#include "DataStorage_PAGE2D.pb.h"
#include "DataStorage_POLYGON2D.pb.h"
#include "DataStorage_POLYLINE2D.pb.h"
#include "DataStorage_SCENE3D.pb.h"
#include "DataStorage_TEXT2D.pb.h"
#include "डेटा-सामान्य-2D.h"
#include "डेटा-सामान्य-3D.h"
#include "डेटा-पाइप.h"
#include "डेटा-संरचना.h"

namespace VishwakarmaStorageCodec {

namespace {

namespace pb = vishwakarma::storage;
using VishwakarmaStorage::ObjectType;

constexpr uint32_t kMinPolygonLineSegmentCount = 3;
constexpr uint32_t kMaxPolygonLineSegmentCount = 16;

std::string FixedCStringToString(const char* value, size_t capacity) {
    if (!value || capacity == 0) return {};
    const void* terminator = std::memchr(value, '\0', capacity);
    const size_t length = terminator
        ? static_cast<const char*>(terminator) - value
        : capacity;
    return std::string(value, value + length);
}

void CopyStringToFixedCString(const std::string& value, char* target, size_t capacity) {
    if (!target || capacity == 0) return;
    std::memset(target, 0, capacity);
    const size_t copyLength = (std::min)(value.size(), capacity - 1);
    if (copyLength > 0) {
        std::memcpy(target, value.data(), copyLength);
    }
}

Cad2DLineWeightMode ReadLineWeightMode(uint32_t value) {
    switch (value) {
    case static_cast<uint32_t>(Cad2DLineWeightMode::ModelComputerUnit):
        return Cad2DLineWeightMode::ModelComputerUnit;
    case static_cast<uint32_t>(Cad2DLineWeightMode::ScreenPixel):
        return Cad2DLineWeightMode::ScreenPixel;
    case static_cast<uint32_t>(Cad2DLineWeightMode::PaperMM):
        return Cad2DLineWeightMode::PaperMM;
    default:
        return Cad2DLineWeightMode::PaperMM;
    }
}

Cad2DTextJustification ReadTextJustification(uint32_t value) {
    switch (value) {
    case static_cast<uint32_t>(Cad2DTextJustification::TopLeft):
        return Cad2DTextJustification::TopLeft;
    case static_cast<uint32_t>(Cad2DTextJustification::TopMiddle):
        return Cad2DTextJustification::TopMiddle;
    case static_cast<uint32_t>(Cad2DTextJustification::TopRight):
        return Cad2DTextJustification::TopRight;
    case static_cast<uint32_t>(Cad2DTextJustification::MiddleLeft):
        return Cad2DTextJustification::MiddleLeft;
    case static_cast<uint32_t>(Cad2DTextJustification::Center):
        return Cad2DTextJustification::Center;
    case static_cast<uint32_t>(Cad2DTextJustification::MiddleRight):
        return Cad2DTextJustification::MiddleRight;
    case static_cast<uint32_t>(Cad2DTextJustification::BottomLeft):
        return Cad2DTextJustification::BottomLeft;
    case static_cast<uint32_t>(Cad2DTextJustification::BottomCenter):
        return Cad2DTextJustification::BottomCenter;
    case static_cast<uint32_t>(Cad2DTextJustification::BottomRight):
        return Cad2DTextJustification::BottomRight;
    default:
        return Cad2DTextJustification::Center;
    }
}

bool EncodeFolder(const FOLDER& object, std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Folder message;
    message.set_name(FixedCStringToString(object.name, sizeof(object.name)));
    message.set_short_code(FixedCStringToString(object.shortCode, sizeof(object.shortCode)));
    message.set_previous_sequence_no(object.previousSequenceNo);
    message.set_next_sequence_no(object.nextSequenceNo);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodePage2D(const PAGE2D& object, std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Page2D message;
    message.set_name(FixedCStringToString(object.name, sizeof(object.name)));
    message.set_width_mm(object.widthMM);
    message.set_height_mm(object.heightMM);
    message.set_previous_sequence_no(object.previousSequenceNo);
    message.set_next_sequence_no(object.nextSequenceNo);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodeScene3D(const SCENE3D& object, std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Scene3D message;
    message.set_name(FixedCStringToString(object.name, sizeof(object.name)));
    message.set_previous_sequence_no(object.previousSequenceNo);
    message.set_next_sequence_no(object.nextSequenceNo);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodeLine2D(const Cad2DLineRecordCPU& line, std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Line2D message;
    message.set_x1(line.x1);
    message.set_y1(line.y1);
    message.set_x2(line.x2);
    message.set_y2(line.y2);
    message.set_line_weight(line.lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(line.lineWeightMode));
    message.set_color_abgr(line.colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodePolyline2D(const Cad2DPolylineRecordCPU& polyline,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Polyline2D message;
    const Cad2DPoint2D* pts = polyline.points.data();
    const uint32_t count = polyline.points.count();
    for (uint32_t i = 0; i < count; ++i) {
        pb::Polyline2DPoint* pointMessage = message.add_points();
        pointMessage->set_x(pts[i].x);
        pointMessage->set_y(pts[i].y);
    }
    message.set_line_weight(polyline.lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(polyline.lineWeightMode));
    message.set_color_abgr(polyline.colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodePolygon2D(const Cad2DPolygonRecordCPU& polygon,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Polygon2D message;
    message.set_line_segment_count(ClampedPolygonLineSegmentCount(polygon.lineSegmentCount));
    message.set_center_x(polygon.centerX);
    message.set_center_y(polygon.centerY);
    message.set_radius(polygon.radius);
    message.set_rotation_degrees(polygon.rotationDegrees);
    message.set_line_weight(polygon.lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(polygon.lineWeightMode));
    message.set_color_abgr(polygon.colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodeCircle2D(const Cad2DCircleRecordCPU& circle,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Circle2D message;
    message.set_center_x(circle.centerX);
    message.set_center_y(circle.centerY);
    message.set_radius(circle.radius);
    message.set_line_weight(circle.lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(circle.lineWeightMode));
    message.set_color_abgr(circle.colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodeEllipse2D(const Cad2DEllipseRecordCPU& ellipse,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Ellipse2D message;
    message.set_center_x(ellipse.centerX);
    message.set_center_y(ellipse.centerY);
    message.set_radius_x(ellipse.radiusX);
    message.set_radius_y(ellipse.radiusY);
    message.set_rotation_radians(ellipse.rotationRadians);
    message.set_line_weight(ellipse.lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(ellipse.lineWeightMode));
    message.set_color_abgr(ellipse.colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodeArc2D(const Cad2DArcRecordCPU& arc,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Arc2D message;
    message.set_center_x(arc.centerX);
    message.set_center_y(arc.centerY);
    message.set_radius_x(arc.radiusX);
    message.set_radius_y(arc.radiusY);
    message.set_rotation_radians(arc.rotationRadians);
    message.set_start_x(arc.startX);
    message.set_start_y(arc.startY);
    message.set_end_x(arc.endX);
    message.set_end_y(arc.endY);
    message.set_line_weight(arc.lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(arc.lineWeightMode));
    message.set_color_abgr(arc.colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodeText2D(const Cad2DTextRecordCPU& text, std::vector<uint8_t>& payload,
    std::string* errorMessage) {
    pb::Text2D message;
    message.set_x(text.x);
    message.set_y(text.y);
    message.set_text_height_cu(text.textHeightCU);
    message.set_rotation_radians(text.rotationRadians);
    message.set_color_abgr(text.colorABGR);
    message.set_font(text.font);
    message.set_justification(static_cast<uint32_t>(text.justification));
    message.set_x_offset_cu(text.xOffsetCU);
    message.set_y_offset_cu(text.yOffsetCU);
    const std::string_view textView = text.text.view();
    message.set_text(textView.data(), textView.size());
    return SerializeMessage(message, payload, errorMessage);
}

bool EncodeAsset2DDefinition(const Cad2DAssetDefinitionRecordCPU& definition,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Asset2DDefinition message;
    message.set_asset_number(definition.assetNumber);
    message.set_base_x(definition.baseX);
    message.set_base_y(definition.baseY);
    return SerializeMessage(message, payload, errorMessage);
}

bool DecodeFolder(const std::vector<uint8_t>& payload, FOLDER& object) {
    pb::Folder message;
    if (!ParseMessage(payload, message)) return false;

    CopyStringToFixedCString(message.name(), object.name, sizeof(object.name));
    CopyStringToFixedCString(message.short_code(), object.shortCode, sizeof(object.shortCode));
    object.previousSequenceNo = message.previous_sequence_no();
    object.nextSequenceNo = message.next_sequence_no();
    return true;
}

bool DecodePage2D(const std::vector<uint8_t>& payload, PAGE2D& object) {
    pb::Page2D message;
    if (!ParseMessage(payload, message)) return false;

    CopyStringToFixedCString(message.name(), object.name, sizeof(object.name));
    object.widthMM = message.width_mm() > 0.0f ? message.width_mm() : 841.0f;
    object.heightMM = message.height_mm() > 0.0f ? message.height_mm() : 594.0f;
    object.previousSequenceNo = message.previous_sequence_no();
    object.nextSequenceNo = message.next_sequence_no();
    return true;
}

bool DecodeScene3D(const std::vector<uint8_t>& payload, SCENE3D& object) {
    pb::Scene3D message;
    if (!ParseMessage(payload, message)) return false;

    CopyStringToFixedCString(message.name(), object.name, sizeof(object.name));
    object.previousSequenceNo = message.previous_sequence_no();
    object.nextSequenceNo = message.next_sequence_no();
    return true;
}

bool DecodeLine2D(const std::vector<uint8_t>& payload, Cad2DLineRecordCPU& line) {
    pb::Line2D message;
    if (!ParseMessage(payload, message)) return false;

    line.x1 = message.x1();
    line.y1 = message.y1();
    line.x2 = message.x2();
    line.y2 = message.y2();
    line.lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    line.lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    line.colorABGR = message.color_abgr();
    return true;
}

bool DecodePolyline2D(const std::vector<uint8_t>& payload, Cad2DPolylineRecordCPU& polyline) {
    pb::Polyline2D message;
    if (!ParseMessage(payload, message)) return false;

    std::vector<Cad2DPoint2D> pts;
    pts.reserve(static_cast<size_t>(message.points_size()));
    for (int i = 0; i < message.points_size(); ++i) {
        const pb::Polyline2DPoint& pointMessage = message.points(i);
        pts.push_back({ pointMessage.x(), pointMessage.y() });
    }
    polyline.setPoints(pts);
    polyline.lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    polyline.lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    polyline.colorABGR = message.color_abgr();
    return polyline.points.count() >= 2;
}

bool DecodePolygon2D(const std::vector<uint8_t>& payload, Cad2DPolygonRecordCPU& polygon) {
    pb::Polygon2D message;
    if (!ParseMessage(payload, message)) return false;

    polygon.lineSegmentCount = ClampedPolygonLineSegmentCount(message.line_segment_count());
    polygon.centerX = message.center_x();
    polygon.centerY = message.center_y();
    polygon.radius = message.radius();
    polygon.rotationDegrees = message.rotation_degrees();
    polygon.lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    polygon.lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    polygon.colorABGR = message.color_abgr();
    return polygon.radius > 0.0;
}

bool DecodeCircle2D(const std::vector<uint8_t>& payload, Cad2DCircleRecordCPU& circle) {
    pb::Circle2D message;
    if (!ParseMessage(payload, message)) return false;

    circle.centerX = message.center_x();
    circle.centerY = message.center_y();
    circle.radius = message.radius();
    circle.lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    circle.lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    circle.colorABGR = message.color_abgr();
    return circle.radius > 0.0;
}

bool DecodeEllipse2D(const std::vector<uint8_t>& payload, Cad2DEllipseRecordCPU& ellipse) {
    pb::Ellipse2D message;
    if (!ParseMessage(payload, message)) return false;

    ellipse.centerX = message.center_x();
    ellipse.centerY = message.center_y();
    ellipse.radiusX = message.radius_x();
    ellipse.radiusY = message.radius_y();
    ellipse.rotationRadians = message.rotation_radians(); // 0.0 for schema v1 files.
    ellipse.lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    ellipse.lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    ellipse.colorABGR = message.color_abgr();
    return ellipse.radiusX > 0.0 && ellipse.radiusY > 0.0;
}

bool DecodeArc2D(const std::vector<uint8_t>& payload, Cad2DArcRecordCPU& arc) {
    pb::Arc2D message;
    if (!ParseMessage(payload, message)) return false;

    arc.centerX = message.center_x();
    arc.centerY = message.center_y();
    arc.radiusX = message.radius_x();
    arc.radiusY = message.radius_y();
    arc.rotationRadians = message.rotation_radians(); // 0.0 for schema v1 files.
    arc.startX = message.start_x();
    arc.startY = message.start_y();
    arc.endX = message.end_x();
    arc.endY = message.end_y();
    arc.lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    arc.lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    arc.colorABGR = message.color_abgr();
    return arc.radiusX > 0.0 && arc.radiusY > 0.0;
}

bool DecodeText2D(const std::vector<uint8_t>& payload, Cad2DTextRecordCPU& text) {
    pb::Text2D message;
    if (!ParseMessage(payload, message)) return false;

    text.x = message.x();
    text.y = message.y();
    text.textHeightCU = message.text_height_cu() > 0.0f ? message.text_height_cu() : 3.5f;
    text.rotationRadians = message.rotation_radians();
    text.colorABGR = message.color_abgr();
    text.font = message.font();
    text.justification = ReadTextJustification(message.justification());
    text.xOffsetCU = message.x_offset_cu();
    text.yOffsetCU = message.y_offset_cu();
    text.setText(message.text());
    return !text.text.empty();
}

bool DecodeAsset2DDefinition(const std::vector<uint8_t>& payload,
    Cad2DAssetDefinitionRecordCPU& definition) {
    pb::Asset2DDefinition message;
    if (!ParseMessage(payload, message)) return false;

    definition.assetNumber = message.asset_number();
    definition.baseX = message.base_x();
    definition.baseY = message.base_y();
    return definition.assetNumber != 0;
}

} // namespace

uint32_t ClampedPolygonLineSegmentCount(uint32_t lineSegmentCount) {
    return std::clamp(lineSegmentCount, kMinPolygonLineSegmentCount, kMaxPolygonLineSegmentCount);
}

bool EncodeAsset2DInsert(const Cad2DAssetInsertRecordCPU& insert, uint64_t definitionId,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    pb::Asset2DInsert message;
    message.set_definition_id(definitionId);
    message.set_x(insert.x);
    message.set_y(insert.y);
    message.set_scale_x(insert.scaleX);
    message.set_scale_y(insert.scaleY);
    message.set_rotation_degrees(insert.rotationDegrees);
    return SerializeMessage(message, payload, errorMessage);
}

bool DecodeAsset2DInsert(const std::vector<uint8_t>& payload, Cad2DAssetInsertRecordCPU& insert,
    uint64_t& outDefinitionId) {
    pb::Asset2DInsert message;
    if (!ParseMessage(payload, message)) return false;

    outDefinitionId = message.definition_id();
    insert.x = message.x();
    insert.y = message.y();
    // Schema v1 rows predate the transform fields: absent proto3 doubles read as 0, and a
    // zero scale is meaningless, so (0, 0) means identity. v2 always writes non-zero scales.
    if (message.scale_x() == 0.0 && message.scale_y() == 0.0) {
        insert.scaleX = 1.0;
        insert.scaleY = 1.0;
    } else {
        insert.scaleX = message.scale_x();
        insert.scaleY = message.scale_y();
    }
    insert.rotationDegrees = message.rotation_degrees();
    return outDefinitionId != 0;
}

bool EncodeObjectPayload(ObjectType objectType, const META_DATA* object,
    std::vector<uint8_t>& payload, std::string* errorMessage) {
    if (!object) {
        SetError(errorMessage, "Storage object has a null runtime pointer.");
        return false;
    }

    switch (objectType) {
    // 3D Geometry
    case ObjectType::Pyramid:
        return static_cast<const PYRAMID*>(object)->encode(payload, errorMessage);
    case ObjectType::Cuboid:
        return static_cast<const CUBOID*>(object)->encode(payload, errorMessage);
    case ObjectType::Cone:
        return static_cast<const CONE*>(object)->encode(payload, errorMessage);
    case ObjectType::Cylinder:
        return static_cast<const CYLINDER*>(object)->encode(payload, errorMessage);
    case ObjectType::Parallelepiped:
        return static_cast<const PARALLELEPIPED*>(object)->encode(payload, errorMessage);
    case ObjectType::Sphere:
        return static_cast<const SPHERE*>(object)->encode(payload, errorMessage);
    case ObjectType::FrustumOfPyramid:
        return static_cast<const FRUSTUM_OF_PYRAMID*>(object)->encode(payload, errorMessage);
    case ObjectType::FrustumOfCone:
        return static_cast<const FRUSTUM_OF_CONE*>(object)->encode(payload, errorMessage);
    case ObjectType::Pipe:
        return static_cast<const PIPE*>(object)->encode(payload, errorMessage);
    case ObjectType::Torus:
        return static_cast<const TORUS*>(object)->encode(payload, errorMessage);
    case ObjectType::Ellipsoid:
        return static_cast<const ELLIPSOID*>(object)->encode(payload, errorMessage);
    case ObjectType::Elbow:
        return static_cast<const ELBOW*>(object)->encode(payload, errorMessage);
    case ObjectType::Tee:
        return static_cast<const TEE*>(object)->encode(payload, errorMessage);
    case ObjectType::Flange:
        return static_cast<const FLANGE*>(object)->encode(payload, errorMessage);
    case ObjectType::LineMember:
        return static_cast<const LINE_MEMBER*>(object)->encode(payload, errorMessage);

    // Logical Containers
    case ObjectType::Folder:
        return EncodeFolder(*static_cast<const FOLDER*>(object), payload, errorMessage);
    case ObjectType::Page2D:
        return EncodePage2D(*static_cast<const PAGE2D*>(object), payload, errorMessage);
    case ObjectType::Scene3D:
        return EncodeScene3D(*static_cast<const SCENE3D*>(object), payload, errorMessage);

    // 2D Geometry & Assets
    case ObjectType::Line2D:
        return EncodeLine2D(*static_cast<const Cad2DLineRecordCPU*>(object), payload, errorMessage);
    case ObjectType::Polyline2D:
        return EncodePolyline2D(*static_cast<const Cad2DPolylineRecordCPU*>(object), payload, errorMessage);
    case ObjectType::Polygon2D:
        return EncodePolygon2D(*static_cast<const Cad2DPolygonRecordCPU*>(object), payload, errorMessage);
    case ObjectType::Circle2D:
        return EncodeCircle2D(*static_cast<const Cad2DCircleRecordCPU*>(object), payload, errorMessage);
    case ObjectType::Ellipse2D:
        return EncodeEllipse2D(*static_cast<const Cad2DEllipseRecordCPU*>(object), payload, errorMessage);
    case ObjectType::Arc2D:
        return EncodeArc2D(*static_cast<const Cad2DArcRecordCPU*>(object), payload, errorMessage);
    case ObjectType::Text2D:
        return EncodeText2D(*static_cast<const Cad2DTextRecordCPU*>(object), payload, errorMessage);
    case ObjectType::Asset2DDefinition:
        return EncodeAsset2DDefinition(*static_cast<const Cad2DAssetDefinitionRecordCPU*>(object),
            payload, errorMessage);
    case ObjectType::Asset2DInsert: {
        const auto& insert = *static_cast<const Cad2DAssetInsertRecordCPU*>(object);
        return EncodeAsset2DInsert(insert, insert.definitionObjectId, payload, errorMessage);
    }

    default:
        SetError(errorMessage, "Unsupported object type during encode.");
        return false;
    }
}

bool DecodeObjectPayload(ObjectType objectType, const std::vector<uint8_t>& payload,
    META_DATA* object, std::string* errorMessage) {
    if (!object) {
        SetError(errorMessage, "Target object has a null runtime pointer.");
        return false;
    }

    bool ok = false;
    switch (objectType) {
    // 3D Geometry
    case ObjectType::Pyramid:
        ok = static_cast<PYRAMID*>(object)->decode(payload);
        break;
    case ObjectType::Cuboid:
        ok = static_cast<CUBOID*>(object)->decode(payload);
        break;
    case ObjectType::Cone:
        ok = static_cast<CONE*>(object)->decode(payload);
        break;
    case ObjectType::Cylinder:
        ok = static_cast<CYLINDER*>(object)->decode(payload);
        break;
    case ObjectType::Parallelepiped:
        ok = static_cast<PARALLELEPIPED*>(object)->decode(payload);
        break;
    case ObjectType::Sphere:
        ok = static_cast<SPHERE*>(object)->decode(payload);
        break;
    case ObjectType::FrustumOfPyramid:
        ok = static_cast<FRUSTUM_OF_PYRAMID*>(object)->decode(payload);
        break;
    case ObjectType::FrustumOfCone:
        ok = static_cast<FRUSTUM_OF_CONE*>(object)->decode(payload);
        break;
    case ObjectType::Pipe:
        ok = static_cast<PIPE*>(object)->decode(payload);
        break;
    case ObjectType::Torus:
        ok = static_cast<TORUS*>(object)->decode(payload);
        break;
    case ObjectType::Ellipsoid:
        ok = static_cast<ELLIPSOID*>(object)->decode(payload);
        break;
    case ObjectType::Elbow:
        ok = static_cast<ELBOW*>(object)->decode(payload);
        break;
    case ObjectType::Tee:
        ok = static_cast<TEE*>(object)->decode(payload);
        break;
    case ObjectType::Flange:
        ok = static_cast<FLANGE*>(object)->decode(payload);
        break;
    case ObjectType::LineMember:
        ok = static_cast<LINE_MEMBER*>(object)->decode(payload);
        break;

    // Logical Containers
    case ObjectType::Folder:
        ok = DecodeFolder(payload, *static_cast<FOLDER*>(object));
        break;
    case ObjectType::Page2D:
        ok = DecodePage2D(payload, *static_cast<PAGE2D*>(object));
        break;
    case ObjectType::Scene3D:
        ok = DecodeScene3D(payload, *static_cast<SCENE3D*>(object));
        break;

    // 2D Geometry & Assets
    case ObjectType::Line2D:
        ok = DecodeLine2D(payload, *static_cast<Cad2DLineRecordCPU*>(object));
        break;
    case ObjectType::Polyline2D:
        ok = DecodePolyline2D(payload, *static_cast<Cad2DPolylineRecordCPU*>(object));
        break;
    case ObjectType::Polygon2D:
        ok = DecodePolygon2D(payload, *static_cast<Cad2DPolygonRecordCPU*>(object));
        break;
    case ObjectType::Circle2D:
        ok = DecodeCircle2D(payload, *static_cast<Cad2DCircleRecordCPU*>(object));
        break;
    case ObjectType::Ellipse2D:
        ok = DecodeEllipse2D(payload, *static_cast<Cad2DEllipseRecordCPU*>(object));
        break;
    case ObjectType::Arc2D:
        ok = DecodeArc2D(payload, *static_cast<Cad2DArcRecordCPU*>(object));
        break;
    case ObjectType::Text2D:
        ok = DecodeText2D(payload, *static_cast<Cad2DTextRecordCPU*>(object));
        break;
    case ObjectType::Asset2DDefinition:
        ok = DecodeAsset2DDefinition(payload, *static_cast<Cad2DAssetDefinitionRecordCPU*>(object));
        break;
    case ObjectType::Asset2DInsert: {
        auto& insert = *static_cast<Cad2DAssetInsertRecordCPU*>(object);
        uint64_t defId = 0;
        ok = DecodeAsset2DInsert(payload, insert, defId);
        if (ok) insert.definitionObjectId = defId;
        break;
    }

    default:
        SetError(errorMessage, "Unsupported object type during decode.");
        return false;
    }

    if (!ok) {
        SetError(errorMessage, "Could not decode protobuf payload.");
    }
    return ok;
}

} // namespace VishwakarmaStorageCodec
