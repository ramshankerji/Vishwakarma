// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Protobuf encode()/decode() members and Properties Pane descriptor tables for the Page2D object
// model declared in डेटा-सामान्य-2D.h (Placement C: per-domain .cpp). Split out of
// DataStorageCodec.cpp and PropertyPane.cpp so each 2D type's serialization and property metadata
// sit beside its domain header while keeping डेटा-सामान्य-2D.h free of .pb.h and UI dependencies.

#include "डेटा.h"
#include "डेटा-सामान्य-2D.h"

#include "DataStorageCodec.h"
#include "DataStorageProtoHelpers.h"
#include "PropertyPane.h"

#include <algorithm>
#include <iterator>
#include <string_view>

#include "DataStorage_ARC2D.pb.h"
#include "DataStorage_ASSET2D_DEFINITION.pb.h"
#include "DataStorage_ASSET2D_INSERT.pb.h"
#include "DataStorage_CIRCLE2D.pb.h"
#include "DataStorage_ELLIPSE2D.pb.h"
#include "DataStorage_LINE2D.pb.h"
#include "DataStorage_POINT2D.pb.h"
#include "DataStorage_POLYGON2D.pb.h"
#include "DataStorage_POLYLINE2D.pb.h"
#include "DataStorage_RECTANGLE2D.pb.h"
#include "DataStorage_TEXT2D.pb.h"

namespace pbv = vishwakarma::storage;
using namespace VishwakarmaStorageCodec;

namespace {

constexpr uint32_t kMinPolygonLineSegmentCount = 3;
constexpr uint32_t kMaxPolygonLineSegmentCount = 16;
constexpr double kPi = 3.14159265358979323846;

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

} // namespace

namespace VishwakarmaStorageCodec {

uint32_t ClampedPolygonLineSegmentCount(uint32_t lineSegmentCount) {
    return std::clamp(lineSegmentCount, kMinPolygonLineSegmentCount, kMaxPolygonLineSegmentCount);
}

} // namespace VishwakarmaStorageCodec

// ---------------------------------- encode() ----------------------------------

bool Cad2DLineRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Line2D message;
    message.set_x1(x1);
    message.set_y1(y1);
    message.set_x2(x2);
    message.set_y2(y2);
    message.set_line_weight(lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(lineWeightMode));
    message.set_color_abgr(colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DPolylineRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Polyline2D message;
    const Cad2DPoint2D* pts = points.data();
    const uint32_t count = points.count();
    for (uint32_t i = 0; i < count; ++i) {
        pbv::Polyline2DPoint* pointMessage = message.add_points();
        pointMessage->set_x(pts[i].x);
        pointMessage->set_y(pts[i].y);
    }
    message.set_line_weight(lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(lineWeightMode));
    message.set_color_abgr(colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DPolygonRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Polygon2D message;
    message.set_line_segment_count(ClampedPolygonLineSegmentCount(lineSegmentCount));
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_radius(radius);
    message.set_rotation_degrees(rotationDegrees);
    message.set_line_weight(lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(lineWeightMode));
    message.set_color_abgr(colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DCircleRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Circle2D message;
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_radius(radius);
    message.set_line_weight(lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(lineWeightMode));
    message.set_color_abgr(colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DEllipseRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Ellipse2D message;
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_radius_x(radiusX);
    message.set_radius_y(radiusY);
    message.set_rotation_radians(rotationRadians);
    message.set_line_weight(lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(lineWeightMode));
    message.set_color_abgr(colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DArcRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Arc2D message;
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_radius_x(radiusX);
    message.set_radius_y(radiusY);
    message.set_rotation_radians(rotationRadians);
    message.set_start_x(startX);
    message.set_start_y(startY);
    message.set_end_x(endX);
    message.set_end_y(endY);
    message.set_line_weight(lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(lineWeightMode));
    message.set_color_abgr(colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DRectangleRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Rectangle2D message;
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_width(width);
    message.set_height(height);
    message.set_rotation_radians(rotationRadians);
    message.set_line_weight(lineWeight);
    message.set_line_weight_mode(static_cast<uint32_t>(lineWeightMode));
    message.set_color_abgr(colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DPointRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Point2D message;
    message.set_x(x);
    message.set_y(y);
    message.set_size_px(sizePx);
    message.set_color_abgr(colorABGR);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DTextRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Text2D message;
    message.set_x(x);
    message.set_y(y);
    message.set_text_height_cu(textHeightCU);
    message.set_rotation_radians(rotationRadians);
    message.set_color_abgr(colorABGR);
    message.set_font(font);
    message.set_justification(static_cast<uint32_t>(justification));
    message.set_x_offset_cu(xOffsetCU);
    message.set_y_offset_cu(yOffsetCU);
    const std::string_view textView = text.view();
    message.set_text(textView.data(), textView.size());
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DAssetDefinitionRecordCPU::encode(std::vector<uint8_t>& payload,
    std::string* errorMessage) const {
    pbv::Asset2DDefinition message;
    message.set_asset_number(assetNumber);
    message.set_base_x(baseX);
    message.set_base_y(baseY);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DAssetInsertRecordCPU::encode(uint64_t definitionId, std::vector<uint8_t>& payload,
    std::string* errorMessage) const {
    pbv::Asset2DInsert message;
    message.set_definition_id(definitionId);
    message.set_x(x);
    message.set_y(y);
    message.set_scale_x(scaleX);
    message.set_scale_y(scaleY);
    message.set_rotation_degrees(rotationDegrees);
    return SerializeMessage(message, payload, errorMessage);
}

// ---------------------------------- decode() ----------------------------------

bool Cad2DLineRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Line2D message;
    if (!ParseMessage(payload, message)) return false;

    x1 = message.x1();
    y1 = message.y1();
    x2 = message.x2();
    y2 = message.y2();
    lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    colorABGR = message.color_abgr();
    return true;
}

bool Cad2DPolylineRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Polyline2D message;
    if (!ParseMessage(payload, message)) return false;

    std::vector<Cad2DPoint2D> pts;
    pts.reserve(static_cast<size_t>(message.points_size()));
    for (int i = 0; i < message.points_size(); ++i) {
        const pbv::Polyline2DPoint& pointMessage = message.points(i);
        pts.push_back({ pointMessage.x(), pointMessage.y() });
    }
    setPoints(pts);
    lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    colorABGR = message.color_abgr();
    return points.count() >= 2;
}

bool Cad2DPolygonRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Polygon2D message;
    if (!ParseMessage(payload, message)) return false;

    lineSegmentCount = ClampedPolygonLineSegmentCount(message.line_segment_count());
    centerX = message.center_x();
    centerY = message.center_y();
    radius = message.radius();
    rotationDegrees = message.rotation_degrees();
    lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    colorABGR = message.color_abgr();
    return radius > 0.0;
}

bool Cad2DCircleRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Circle2D message;
    if (!ParseMessage(payload, message)) return false;

    centerX = message.center_x();
    centerY = message.center_y();
    radius = message.radius();
    lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    colorABGR = message.color_abgr();
    return radius > 0.0;
}

bool Cad2DEllipseRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Ellipse2D message;
    if (!ParseMessage(payload, message)) return false;

    centerX = message.center_x();
    centerY = message.center_y();
    radiusX = message.radius_x();
    radiusY = message.radius_y();
    rotationRadians = message.rotation_radians(); // 0.0 for schema v1 files.
    lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    colorABGR = message.color_abgr();
    return radiusX > 0.0 && radiusY > 0.0;
}

bool Cad2DArcRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Arc2D message;
    if (!ParseMessage(payload, message)) return false;

    centerX = message.center_x();
    centerY = message.center_y();
    radiusX = message.radius_x();
    radiusY = message.radius_y();
    rotationRadians = message.rotation_radians(); // 0.0 for schema v1 files.
    startX = message.start_x();
    startY = message.start_y();
    endX = message.end_x();
    endY = message.end_y();
    lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    colorABGR = message.color_abgr();
    return radiusX > 0.0 && radiusY > 0.0;
}

bool Cad2DRectangleRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Rectangle2D message;
    if (!ParseMessage(payload, message)) return false;

    centerX = message.center_x();
    centerY = message.center_y();
    width = message.width();
    height = message.height();
    rotationRadians = message.rotation_radians();
    lineWeight = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    lineWeightMode = ReadLineWeightMode(message.line_weight_mode());
    colorABGR = message.color_abgr();
    return width > 0.0 && height > 0.0;
}

bool Cad2DPointRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Point2D message;
    if (!ParseMessage(payload, message)) return false;

    x = message.x();
    y = message.y();
    sizePx = message.size_px() > 0.0f ? message.size_px() : 5.0f;
    colorABGR = message.color_abgr();
    return true;
}

bool Cad2DTextRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Text2D message;
    if (!ParseMessage(payload, message)) return false;

    x = message.x();
    y = message.y();
    textHeightCU = message.text_height_cu() > 0.0f ? message.text_height_cu() : 3.5f;
    rotationRadians = message.rotation_radians();
    colorABGR = message.color_abgr();
    font = message.font();
    justification = ReadTextJustification(message.justification());
    xOffsetCU = message.x_offset_cu();
    yOffsetCU = message.y_offset_cu();
    setText(message.text());
    return true;
}

bool Cad2DAssetDefinitionRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Asset2DDefinition message;
    if (!ParseMessage(payload, message)) return false;

    assetNumber = message.asset_number();
    baseX = message.base_x();
    baseY = message.base_y();
    return assetNumber != 0;
}

bool Cad2DAssetInsertRecordCPU::decode(const std::vector<uint8_t>& payload,
    uint64_t& outDefinitionId) {
    pbv::Asset2DInsert message;
    if (!ParseMessage(payload, message)) return false;

    outDefinitionId = message.definition_id();
    x = message.x();
    y = message.y();
    // Schema v1 rows predate the transform fields: absent proto3 doubles read as 0, and a
    // zero scale is meaningless, so (0, 0) means identity. v2 always writes non-zero scales.
    if (message.scale_x() == 0.0 && message.scale_y() == 0.0) {
        scaleX = 1.0;
        scaleY = 1.0;
    } else {
        scaleX = message.scale_x();
        scaleY = message.scale_y();
    }
    rotationDegrees = message.rotation_degrees();
    return outDefinitionId != 0;
}

// --------------------------- Properties Pane Tables ---------------------------
// Full editable Page2D descriptor tables (Placement C). Page2D coordinates are already page
// coordinates so no 3D point groups are declared.

namespace {

using VishwakarmaStorage::ObjectType;

const PropertyEnumOption kLineWeightModeOptions[] = {
    { static_cast<uint32_t>(Cad2DLineWeightMode::ModelComputerUnit), UITextID::PropWeightModeModel },
    { static_cast<uint32_t>(Cad2DLineWeightMode::ScreenPixel),       UITextID::PropWeightModePixel },
    { static_cast<uint32_t>(Cad2DLineWeightMode::PaperMM),           UITextID::PropWeightModePaperMM },
};

const PropertyEnumOption kTextJustificationOptions[] = {
    { static_cast<uint32_t>(Cad2DTextJustification::TopLeft),      UITextID::PropJustTopLeft },
    { static_cast<uint32_t>(Cad2DTextJustification::TopMiddle),    UITextID::PropJustTopMiddle },
    { static_cast<uint32_t>(Cad2DTextJustification::TopRight),     UITextID::PropJustTopRight },
    { static_cast<uint32_t>(Cad2DTextJustification::MiddleLeft),   UITextID::PropJustMiddleLeft },
    { static_cast<uint32_t>(Cad2DTextJustification::Center),       UITextID::PropJustCenter },
    { static_cast<uint32_t>(Cad2DTextJustification::MiddleRight),  UITextID::PropJustMiddleRight },
    { static_cast<uint32_t>(Cad2DTextJustification::BottomLeft),   UITextID::PropJustBottomLeft },
    { static_cast<uint32_t>(Cad2DTextJustification::BottomCenter), UITextID::PropJustBottomCenter },
    { static_cast<uint32_t>(Cad2DTextJustification::BottomRight),  UITextID::PropJustBottomRight },
};

bool CrossLine2D(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType];
    for (uint8_t i = 0; i < count && i < kMaxPropertyFieldsPerType; ++i) f[i] = values[i];
    if (editIndex < count && editIndex < kMaxPropertyFieldsPerType) f[editIndex] = newValue;
    return !(f[0] == f[2] && f[1] == f[3]); // Endpoints must remain distinct.
}

const PropertyFieldDescriptor kLine2DFields[] = {
    { PropertyID::Point1X, UITextID::PropPoint1X,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLineRecordCPU*>(o)->x1; },
        [](META_DATA* o, double v) { static_cast<Cad2DLineRecordCPU*>(o)->x1 = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Y, UITextID::PropPoint1Y,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLineRecordCPU*>(o)->y1; },
        [](META_DATA* o, double v) { static_cast<Cad2DLineRecordCPU*>(o)->y1 = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2X, UITextID::PropPoint2X,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLineRecordCPU*>(o)->x2; },
        [](META_DATA* o, double v) { static_cast<Cad2DLineRecordCPU*>(o)->x2 = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Y, UITextID::PropPoint2Y,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLineRecordCPU*>(o)->y2; },
        [](META_DATA* o, double v) { static_cast<Cad2DLineRecordCPU*>(o)->y2 = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLineRecordCPU*>(o)->lineWeight; },
        [](META_DATA* o, double v) { static_cast<Cad2DLineRecordCPU*>(o)->lineWeight = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DLineRecordCPU*>(o)->lineWeightMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DLineRecordCPU*>(o)->lineWeightMode = ReadLineWeightMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kLineWeightModeOptions, static_cast<uint8_t>(std::size(kLineWeightModeOptions)) },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DLineRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DLineRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

const PropertyFieldDescriptor kPolyline2DFields[] = {
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPolylineRecordCPU*>(o)->lineWeight; },
        [](META_DATA* o, double v) { static_cast<Cad2DPolylineRecordCPU*>(o)->lineWeight = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DPolylineRecordCPU*>(o)->lineWeightMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DPolylineRecordCPU*>(o)->lineWeightMode = ReadLineWeightMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kLineWeightModeOptions, static_cast<uint8_t>(std::size(kLineWeightModeOptions)) },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DPolylineRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DPolylineRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

const PropertyFieldDescriptor kPolygon2DFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPolygonRecordCPU*>(o)->centerX; },
        [](META_DATA* o, double v) { static_cast<Cad2DPolygonRecordCPU*>(o)->centerX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPolygonRecordCPU*>(o)->centerY; },
        [](META_DATA* o, double v) { static_cast<Cad2DPolygonRecordCPU*>(o)->centerY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Radius, UITextID::PropRadius,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPolygonRecordCPU*>(o)->radius; },
        [](META_DATA* o, double v) { static_cast<Cad2DPolygonRecordCPU*>(o)->radius = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit },
    { PropertyID::SegmentCount, UITextID::PropSegmentCount,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DPolygonRecordCPU*>(o)->lineSegmentCount); },
        [](META_DATA* o, double v) { static_cast<Cad2DPolygonRecordCPU*>(o)->lineSegmentCount = ClampedPolygonLineSegmentCount(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Uint, 3.0, 16.0 },
    { PropertyID::RotationZ, UITextID::PropRotationZ,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPolygonRecordCPU*>(o)->rotationDegrees; },
        [](META_DATA* o, double v) { static_cast<Cad2DPolygonRecordCPU*>(o)->rotationDegrees = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPolygonRecordCPU*>(o)->lineWeight; },
        [](META_DATA* o, double v) { static_cast<Cad2DPolygonRecordCPU*>(o)->lineWeight = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DPolygonRecordCPU*>(o)->lineWeightMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DPolygonRecordCPU*>(o)->lineWeightMode = ReadLineWeightMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kLineWeightModeOptions, static_cast<uint8_t>(std::size(kLineWeightModeOptions)) },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DPolygonRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DPolygonRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

const PropertyFieldDescriptor kCircle2DFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DCircleRecordCPU*>(o)->centerX; },
        [](META_DATA* o, double v) { static_cast<Cad2DCircleRecordCPU*>(o)->centerX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DCircleRecordCPU*>(o)->centerY; },
        [](META_DATA* o, double v) { static_cast<Cad2DCircleRecordCPU*>(o)->centerY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Radius, UITextID::PropRadius,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DCircleRecordCPU*>(o)->radius; },
        [](META_DATA* o, double v) { static_cast<Cad2DCircleRecordCPU*>(o)->radius = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DCircleRecordCPU*>(o)->lineWeight; },
        [](META_DATA* o, double v) { static_cast<Cad2DCircleRecordCPU*>(o)->lineWeight = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DCircleRecordCPU*>(o)->lineWeightMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DCircleRecordCPU*>(o)->lineWeightMode = ReadLineWeightMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kLineWeightModeOptions, static_cast<uint8_t>(std::size(kLineWeightModeOptions)) },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DCircleRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DCircleRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

const PropertyFieldDescriptor kEllipse2DFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DEllipseRecordCPU*>(o)->centerX; },
        [](META_DATA* o, double v) { static_cast<Cad2DEllipseRecordCPU*>(o)->centerX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DEllipseRecordCPU*>(o)->centerY; },
        [](META_DATA* o, double v) { static_cast<Cad2DEllipseRecordCPU*>(o)->centerY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::RadiusX, UITextID::PropRadiusX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DEllipseRecordCPU*>(o)->radiusX; },
        [](META_DATA* o, double v) { static_cast<Cad2DEllipseRecordCPU*>(o)->radiusX = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit },
    { PropertyID::RadiusY, UITextID::PropRadiusY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DEllipseRecordCPU*>(o)->radiusY; },
        [](META_DATA* o, double v) { static_cast<Cad2DEllipseRecordCPU*>(o)->radiusY = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit },
    { PropertyID::RotationZ, UITextID::PropRotationZ,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DEllipseRecordCPU*>(o)->rotationRadians * 180.0 / kPi; },
        [](META_DATA* o, double v) { static_cast<Cad2DEllipseRecordCPU*>(o)->rotationRadians = v * kPi / 180.0; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DEllipseRecordCPU*>(o)->lineWeight; },
        [](META_DATA* o, double v) { static_cast<Cad2DEllipseRecordCPU*>(o)->lineWeight = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DEllipseRecordCPU*>(o)->lineWeightMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DEllipseRecordCPU*>(o)->lineWeightMode = ReadLineWeightMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kLineWeightModeOptions, static_cast<uint8_t>(std::size(kLineWeightModeOptions)) },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DEllipseRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DEllipseRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

const PropertyFieldDescriptor kArc2DFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->centerX; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->centerX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->centerY; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->centerY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::RadiusX, UITextID::PropRadiusX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->radiusX; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->radiusX = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit },
    { PropertyID::RadiusY, UITextID::PropRadiusY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->radiusY; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->radiusY = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit },
    { PropertyID::RotationZ, UITextID::PropRotationZ,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->rotationRadians * 180.0 / kPi; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->rotationRadians = v * kPi / 180.0; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::StartX, UITextID::PropStartX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->startX; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->startX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::StartY, UITextID::PropStartY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->startY; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->startY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::EndX, UITextID::PropEndX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->endX; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->endX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::EndY, UITextID::PropEndY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->endY; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->endY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArcRecordCPU*>(o)->lineWeight; },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->lineWeight = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DArcRecordCPU*>(o)->lineWeightMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->lineWeightMode = ReadLineWeightMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kLineWeightModeOptions, static_cast<uint8_t>(std::size(kLineWeightModeOptions)) },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DArcRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DArcRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

const PropertyFieldDescriptor kText2DFields[] = {
    { PropertyID::TextContent, UITextID::PropTextContent, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) { out.assign(static_cast<const Cad2DTextRecordCPU*>(o)->text.view()); },
        [](META_DATA* o, std::string_view v) { static_cast<Cad2DTextRecordCPU*>(o)->setText(v); } },
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DTextRecordCPU*>(o)->x; },
        [](META_DATA* o, double v) { static_cast<Cad2DTextRecordCPU*>(o)->x = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DTextRecordCPU*>(o)->y; },
        [](META_DATA* o, double v) { static_cast<Cad2DTextRecordCPU*>(o)->y = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TextHeight, UITextID::PropTextHeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DTextRecordCPU*>(o)->textHeightCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DTextRecordCPU*>(o)->textHeightCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::RotationZ, UITextID::PropRotationZ,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DTextRecordCPU*>(o)->rotationRadians) * 180.0 / kPi; },
        [](META_DATA* o, double v) { static_cast<Cad2DTextRecordCPU*>(o)->rotationRadians = static_cast<float>(v * kPi / 180.0); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TextJustification, UITextID::PropTextJustification,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DTextRecordCPU*>(o)->justification)); },
        [](META_DATA* o, double v) { static_cast<Cad2DTextRecordCPU*>(o)->justification = ReadTextJustification(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 8.0, kTextJustificationOptions, static_cast<uint8_t>(std::size(kTextJustificationOptions)) },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DTextRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DTextRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

const PropertyFieldDescriptor kRectangle2DFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRectangleRecordCPU*>(o)->centerX; },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->centerX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRectangleRecordCPU*>(o)->centerY; },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->centerY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::SizeX, UITextID::PropSizeX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRectangleRecordCPU*>(o)->width; },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->width = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit },
    { PropertyID::SizeY, UITextID::PropSizeY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRectangleRecordCPU*>(o)->height; },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->height = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit },
    { PropertyID::RotationZ, UITextID::PropRotationZ,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRectangleRecordCPU*>(o)->rotationRadians * 180.0 / kPi; },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->rotationRadians = v * kPi / 180.0; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRectangleRecordCPU*>(o)->lineWeight; },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->lineWeight = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DRectangleRecordCPU*>(o)->lineWeightMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->lineWeightMode = ReadLineWeightMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kLineWeightModeOptions, static_cast<uint8_t>(std::size(kLineWeightModeOptions)) },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DRectangleRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

const PropertyFieldDescriptor kPoint2DFields[] = {
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPointRecordCPU*>(o)->x; },
        [](META_DATA* o, double v) { static_cast<Cad2DPointRecordCPU*>(o)->x = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPointRecordCPU*>(o)->y; },
        [](META_DATA* o, double v) { static_cast<Cad2DPointRecordCPU*>(o)->y = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DPointRecordCPU*>(o)->colorABGR); },
        [](META_DATA* o, double v) { static_cast<Cad2DPointRecordCPU*>(o)->colorABGR = static_cast<uint32_t>(v); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
};

} // namespace

extern const PropertyTypeDescriptor kLine2DPropertyTable = {
    ObjectType::Line2D, kLine2DFields, static_cast<uint8_t>(std::size(kLine2DFields)), CrossLine2D, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kPolyline2DPropertyTable = {
    ObjectType::Polyline2D, kPolyline2DFields, static_cast<uint8_t>(std::size(kPolyline2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kPolygon2DPropertyTable = {
    ObjectType::Polygon2D, kPolygon2DFields, static_cast<uint8_t>(std::size(kPolygon2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kCircle2DPropertyTable = {
    ObjectType::Circle2D, kCircle2DFields, static_cast<uint8_t>(std::size(kCircle2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kEllipse2DPropertyTable = {
    ObjectType::Ellipse2D, kEllipse2DFields, static_cast<uint8_t>(std::size(kEllipse2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kArc2DPropertyTable = {
    ObjectType::Arc2D, kArc2DFields, static_cast<uint8_t>(std::size(kArc2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kRectangle2DPropertyTable = {
    ObjectType::Rectangle2D, kRectangle2DFields, static_cast<uint8_t>(std::size(kRectangle2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kPoint2DPropertyTable = {
    ObjectType::Point2D, kPoint2DFields, static_cast<uint8_t>(std::size(kPoint2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kText2DPropertyTable = {
    ObjectType::Text2D, kText2DFields, static_cast<uint8_t>(std::size(kText2DFields)), nullptr, { 0, 0 }, 0
};
