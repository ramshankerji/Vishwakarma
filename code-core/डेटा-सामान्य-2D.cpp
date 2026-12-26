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
#include <cstring>
#include <iterator>
#include <string_view>

#include "DataStorage_ARC2D.pb.h"
#include "DataStorage_ASSET2D_DEFINITION.pb.h"
#include "DataStorage_ASSET2D_INSERT.pb.h"
#include "DataStorage_CIRCLE2D.pb.h"
#include "DataStorage_DIMENSION2D.pb.h"
#include "DataStorage_ELLIPSE2D.pb.h"
#include "DataStorage_LAYER2D.pb.h"
#include "DataStorage_LEADER2D.pb.h"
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

Cad2DPrintThicknessMode ReadPrintThicknessMode(uint32_t value) {
    switch (value) {
    case static_cast<uint32_t>(Cad2DPrintThicknessMode::ModelComputerUnit):
        return Cad2DPrintThicknessMode::ModelComputerUnit;
    case static_cast<uint32_t>(Cad2DPrintThicknessMode::ScreenPixel):
        return Cad2DPrintThicknessMode::ScreenPixel;
    case static_cast<uint32_t>(Cad2DPrintThicknessMode::PaperMM):
        return Cad2DPrintThicknessMode::PaperMM;
    default:
        return Cad2DPrintThicknessMode::PaperMM;
    }
}

Cad2DLineType ReadLineType(uint32_t value) {
    if (value <= static_cast<uint32_t>(Cad2DLineType::Phantom)) {
        return static_cast<Cad2DLineType>(value);
    }
    return Cad2DLineType::Solid;
}

Cad2DPropertySource ReadPropertySource(uint32_t value) {
    if (value <= static_cast<uint32_t>(Cad2DPropertySource::ByFile)) {
        return static_cast<Cad2DPropertySource>(value);
    }
    return Cad2DPropertySource::ByUser;
}

Cad2DDimensionKind ReadDimensionKind(uint32_t value) {
    if (value <= static_cast<uint32_t>(Cad2DDimensionKind::Radius)) {
        return static_cast<Cad2DDimensionKind>(value);
    }
    return Cad2DDimensionKind::Aligned;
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

uint64_t DecodeColorRGBA12(uint64_t rgba12, uint32_t legacyAbgr) {
    if (rgba12 != 0) return rgba12;
    if (legacyAbgr != 0) return Cad2DColorFromABGR8(legacyAbgr);
    return 0;
}

void ReadFixedCStringLocal(const char* src, size_t capacity, std::string& out) {
    if (!src || capacity == 0) { out.clear(); return; }
    const void* term = std::memchr(src, '\0', capacity);
    const size_t len = term ? static_cast<size_t>(static_cast<const char*>(term) - src) : capacity;
    out.assign(src, len);
}

void WriteFixedCStringLocal(char* dst, size_t capacity, std::string_view src) {
    if (!dst || capacity == 0) return;
    std::memset(dst, 0, capacity);
    const size_t copyLen = (std::min)(src.size(), capacity - 1);
    if (copyLen > 0) std::memcpy(dst, src.data(), copyLen);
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
    message.set_line_weight(printThickness);
    message.set_line_weight_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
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
    message.set_line_weight(printThickness);
    message.set_line_weight_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    message.set_is_closed(isClosed != 0 && count >= 3);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DPolygonRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Polygon2D message;
    message.set_line_segment_count(ClampedPolygonLineSegmentCount(lineSegmentCount));
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_radius(radius);
    message.set_rotation_degrees(rotationDegrees);
    message.set_line_weight(printThickness);
    message.set_line_weight_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DCircleRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Circle2D message;
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_radius(radius);
    message.set_line_weight(printThickness);
    message.set_line_weight_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DEllipseRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Ellipse2D message;
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_radius_x(radiusX);
    message.set_radius_y(radiusY);
    message.set_rotation_radians(rotationRadians);
    message.set_line_weight(printThickness);
    message.set_line_weight_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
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
    message.set_line_weight(printThickness);
    message.set_line_weight_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DRectangleRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Rectangle2D message;
    message.set_center_x(centerX);
    message.set_center_y(centerY);
    message.set_width(width);
    message.set_height(height);
    message.set_rotation_radians(rotationRadians);
    message.set_line_weight(printThickness);
    message.set_line_weight_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DPointRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Point2D message;
    message.set_x(x);
    message.set_y(y);
    message.set_size_px(sizePx);
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DTextRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Text2D message;
    message.set_x(x);
    message.set_y(y);
    message.set_text_height_cu(textHeightCU);
    message.set_rotation_radians(rotationRadians);
    message.set_color_abgr(Cad2DColorToABGR8(colorRGBA12));
    message.set_font(font);
    message.set_justification(static_cast<uint32_t>(justification));
    message.set_x_offset_cu(xOffsetCU);
    message.set_y_offset_cu(yOffsetCU);
    const std::string_view textView = text.view();
    message.set_text(textView.data(), textView.size());
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DLayerRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Layer2D message;
    std::string nameStr;
    ReadFixedCStringLocal(name, sizeof(name), nameStr);
    message.set_name(nameStr);
    message.set_layer_index(layerIndex);
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_color_rgba12(colorRGBA12);
    message.set_is_visible(isVisible != 0);
    message.set_is_locked(isLocked != 0);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DDimensionRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Dimension2D message;
    message.set_kind(static_cast<uint32_t>(kind));
    message.set_p1_x(p1X);
    message.set_p1_y(p1Y);
    message.set_p2_x(p2X);
    message.set_p2_y(p2Y);
    message.set_dim_line_x(dimLineX);
    message.set_dim_line_y(dimLineY);
    message.set_text_height_cu(textHeightCU);
    message.set_arrow_size_cu(arrowSizeCU);
    const std::string_view ov = textOverride.view();
    message.set_text_override(ov.data(), ov.size());
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DLeaderRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Leader2D message;
    const Cad2DPoint2D* pts = points.data();
    const uint32_t count = points.count();
    for (uint32_t i = 0; i < count; ++i) {
        pbv::Leader2DPoint* pointMessage = message.add_points();
        pointMessage->set_x(pts[i].x);
        pointMessage->set_y(pts[i].y);
    }
    const std::string_view tv = text.view();
    message.set_text(tv.data(), tv.size());
    message.set_text_height_cu(textHeightCU);
    message.set_arrow_size_cu(arrowSizeCU);
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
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
    printThickness = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.line_weight_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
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
    printThickness = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.line_weight_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
    isClosed = (message.is_closed() && points.count() >= 3) ? 1u : 0u;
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
    printThickness = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.line_weight_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
    return radius > 0.0;
}

bool Cad2DCircleRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Circle2D message;
    if (!ParseMessage(payload, message)) return false;

    centerX = message.center_x();
    centerY = message.center_y();
    radius = message.radius();
    printThickness = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.line_weight_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
    return radius > 0.0;
}

bool Cad2DEllipseRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Ellipse2D message;
    if (!ParseMessage(payload, message)) return false;

    centerX = message.center_x();
    centerY = message.center_y();
    radiusX = message.radius_x();
    radiusY = message.radius_y();
    rotationRadians = message.rotation_radians();
    printThickness = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.line_weight_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
    return radiusX > 0.0 && radiusY > 0.0;
}

bool Cad2DArcRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Arc2D message;
    if (!ParseMessage(payload, message)) return false;

    centerX = message.center_x();
    centerY = message.center_y();
    radiusX = message.radius_x();
    radiusY = message.radius_y();
    rotationRadians = message.rotation_radians();
    startX = message.start_x();
    startY = message.start_y();
    endX = message.end_x();
    endY = message.end_y();
    printThickness = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.line_weight_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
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
    printThickness = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.line_weight_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
    return width > 0.0 && height > 0.0;
}

bool Cad2DPointRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Point2D message;
    if (!ParseMessage(payload, message)) return false;

    x = message.x();
    y = message.y();
    sizePx = message.size_px() > 0.0f ? message.size_px() : 5.0f;
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
    return true;
}

bool Cad2DTextRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Text2D message;
    if (!ParseMessage(payload, message)) return false;

    x = message.x();
    y = message.y();
    textHeightCU = message.text_height_cu() > 0.0f ? message.text_height_cu() : 3.5f;
    rotationRadians = message.rotation_radians();
    font = message.font();
    justification = ReadTextJustification(message.justification());
    xOffsetCU = message.x_offset_cu();
    yOffsetCU = message.y_offset_cu();
    setText(message.text());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
    return true;
}

bool Cad2DLayerRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Layer2D message;
    if (!ParseMessage(payload, message)) return false;

    WriteFixedCStringLocal(name, sizeof(name), message.name());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    lineType = ReadLineType(message.line_type());
    colorRGBA12 = message.color_rgba12();
    isVisible = message.is_visible() ? 1u : 0u;
    isLocked = message.is_locked() ? 1u : 0u;
    return true;
}

bool Cad2DDimensionRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Dimension2D message;
    if (!ParseMessage(payload, message)) return false;

    kind = ReadDimensionKind(message.kind());
    p1X = message.p1_x();
    p1Y = message.p1_y();
    p2X = message.p2_x();
    p2Y = message.p2_y();
    dimLineX = message.dim_line_x();
    dimLineY = message.dim_line_y();
    textHeightCU = message.text_height_cu() > 0.0f ? message.text_height_cu() : 3.5f;
    arrowSizeCU = message.arrow_size_cu() > 0.0f ? message.arrow_size_cu() : 2.5f;
    setTextOverride(message.text_override());
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = message.color_rgba12();
    return true;
}

bool Cad2DLeaderRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Leader2D message;
    if (!ParseMessage(payload, message)) return false;

    std::vector<Cad2DPoint2D> pts;
    pts.reserve(static_cast<size_t>(message.points_size()));
    for (int i = 0; i < message.points_size(); ++i) {
        const pbv::Leader2DPoint& pointMessage = message.points(i);
        pts.push_back({ pointMessage.x(), pointMessage.y() });
    }
    setPoints(pts);
    setText(message.text());
    textHeightCU = message.text_height_cu() > 0.0f ? message.text_height_cu() : 3.5f;
    arrowSizeCU = message.arrow_size_cu() > 0.0f ? message.arrow_size_cu() : 2.5f;
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = message.color_rgba12();
    return points.count() >= 2;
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

const PropertyEnumOption kPrintThicknessModeOptions[] = {
    { static_cast<uint32_t>(Cad2DPrintThicknessMode::ModelComputerUnit), UITextID::PropWeightModeModel },
    { static_cast<uint32_t>(Cad2DPrintThicknessMode::ScreenPixel),       UITextID::PropWeightModePixel },
    { static_cast<uint32_t>(Cad2DPrintThicknessMode::PaperMM),           UITextID::PropWeightModePaperMM },
};

const PropertyEnumOption kLineTypeOptions[] = {
    { static_cast<uint32_t>(Cad2DLineType::Solid),   UITextID::PropLineTypeSolid },
    { static_cast<uint32_t>(Cad2DLineType::Dashed),  UITextID::PropLineTypeDashed },
    { static_cast<uint32_t>(Cad2DLineType::Center),  UITextID::PropLineTypeCenter },
    { static_cast<uint32_t>(Cad2DLineType::Hidden),  UITextID::PropLineTypeHidden },
    { static_cast<uint32_t>(Cad2DLineType::DashDot), UITextID::PropLineTypeDashDot },
    { static_cast<uint32_t>(Cad2DLineType::Dotted),  UITextID::PropLineTypeDotted },
    { static_cast<uint32_t>(Cad2DLineType::Phantom), UITextID::PropLineTypePhantom },
};

const PropertyEnumOption kPropertySourceOptions[] = {
    { static_cast<uint32_t>(Cad2DPropertySource::ByUser),      UITextID::PropSourceByUser },
    { static_cast<uint32_t>(Cad2DPropertySource::ByLayer),     UITextID::PropSourceByLayer },
    { static_cast<uint32_t>(Cad2DPropertySource::ByGenerator), UITextID::PropSourceByGenerator },
    { static_cast<uint32_t>(Cad2DPropertySource::ByPage2D),    UITextID::PropSourceByPage2D },
    { static_cast<uint32_t>(Cad2DPropertySource::ByFile),      UITextID::PropSourceByFile },
};

const PropertyEnumOption kDimensionKindOptions[] = {
    { static_cast<uint32_t>(Cad2DDimensionKind::LinearHorizontal), UITextID::PropDimHorizontal },
    { static_cast<uint32_t>(Cad2DDimensionKind::LinearVertical),   UITextID::PropDimVertical },
    { static_cast<uint32_t>(Cad2DDimensionKind::Aligned),          UITextID::PropDimAligned },
    { static_cast<uint32_t>(Cad2DDimensionKind::Radius),           UITextID::PropDimRadius },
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

#define CAD2D_STROKED_STYLE_FIELDS(RecordType) \
    { PropertyID::Layer, UITextID::PropLayer, \
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const RecordType*>(o)->layerIndex); }, \
        [](META_DATA* o, double v) { static_cast<RecordType*>(o)->layerIndex = static_cast<uint16_t>(v); }, \
        PropertyFieldKind::Uint, 0.0, 65535.0 }, \
    { PropertyID::LineWeight, UITextID::PropLineWeight, \
        [](const META_DATA* o) -> double { return static_cast<const RecordType*>(o)->printThickness; }, \
        [](META_DATA* o, double v) { static_cast<RecordType*>(o)->printThickness = static_cast<float>(v); }, \
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit }, \
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode, \
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const RecordType*>(o)->printThicknessMode)); }, \
        [](META_DATA* o, double v) { static_cast<RecordType*>(o)->printThicknessMode = ReadPrintThicknessMode(static_cast<uint32_t>(v)); }, \
        PropertyFieldKind::Enum, 0.0, 2.0, kPrintThicknessModeOptions, static_cast<uint8_t>(std::size(kPrintThicknessModeOptions)) }, \
    { PropertyID::PrintThicknessSource, UITextID::PropThicknessSource, \
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(Cad2DGetPrintThicknessSource(static_cast<const RecordType*>(o)->propertyMode))); }, \
        [](META_DATA* o, double v) { auto* r = static_cast<RecordType*>(o); r->propertyMode = Cad2DSetPrintThicknessSource(r->propertyMode, ReadPropertySource(static_cast<uint32_t>(v))); }, \
        PropertyFieldKind::Enum, 0.0, 4.0, kPropertySourceOptions, static_cast<uint8_t>(std::size(kPropertySourceOptions)) }, \
    { PropertyID::LineType, UITextID::PropLineType, \
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const RecordType*>(o)->lineType)); }, \
        [](META_DATA* o, double v) { static_cast<RecordType*>(o)->lineType = ReadLineType(static_cast<uint32_t>(v)); }, \
        PropertyFieldKind::Enum, 0.0, 6.0, kLineTypeOptions, static_cast<uint8_t>(std::size(kLineTypeOptions)) }, \
    { PropertyID::LineTypeSource, UITextID::PropLineTypeSource, \
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(Cad2DGetLineTypeSource(static_cast<const RecordType*>(o)->propertyMode))); }, \
        [](META_DATA* o, double v) { auto* r = static_cast<RecordType*>(o); r->propertyMode = Cad2DSetLineTypeSource(r->propertyMode, ReadPropertySource(static_cast<uint32_t>(v))); }, \
        PropertyFieldKind::Enum, 0.0, 4.0, kPropertySourceOptions, static_cast<uint8_t>(std::size(kPropertySourceOptions)) }, \
    { PropertyID::Color, UITextID::PropColor, \
        [](const META_DATA* o) -> double { return static_cast<double>(Cad2DColorToABGR8(static_cast<const RecordType*>(o)->colorRGBA12)); }, \
        [](META_DATA* o, double v) { static_cast<RecordType*>(o)->colorRGBA12 = Cad2DColorFromABGR8(static_cast<uint32_t>(v)); }, \
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 }, \
    { PropertyID::ColorSource, UITextID::PropColorSource, \
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(Cad2DGetColorSource(static_cast<const RecordType*>(o)->propertyMode))); }, \
        [](META_DATA* o, double v) { auto* r = static_cast<RecordType*>(o); r->propertyMode = Cad2DSetColorSource(r->propertyMode, ReadPropertySource(static_cast<uint32_t>(v))); }, \
        PropertyFieldKind::Enum, 0.0, 4.0, kPropertySourceOptions, static_cast<uint8_t>(std::size(kPropertySourceOptions)) }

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
    CAD2D_STROKED_STYLE_FIELDS(Cad2DLineRecordCPU),
};

const PropertyFieldDescriptor kPolyline2DFields[] = {
    { PropertyID::IsClosed, UITextID::PropClosed,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DPolylineRecordCPU*>(o)->isClosed != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) {
            auto* r = static_cast<Cad2DPolylineRecordCPU*>(o);
            r->isClosed = (v != 0.0 && r->points.count() >= 3) ? 1u : 0u;
        },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    CAD2D_STROKED_STYLE_FIELDS(Cad2DPolylineRecordCPU),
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
    CAD2D_STROKED_STYLE_FIELDS(Cad2DPolygonRecordCPU),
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
    CAD2D_STROKED_STYLE_FIELDS(Cad2DCircleRecordCPU),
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
    CAD2D_STROKED_STYLE_FIELDS(Cad2DEllipseRecordCPU),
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
    CAD2D_STROKED_STYLE_FIELDS(Cad2DArcRecordCPU),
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
    CAD2D_STROKED_STYLE_FIELDS(Cad2DRectangleRecordCPU),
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
    { PropertyID::Layer, UITextID::PropLayer,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DPointRecordCPU*>(o)->layerIndex); },
        [](META_DATA* o, double v) { static_cast<Cad2DPointRecordCPU*>(o)->layerIndex = static_cast<uint16_t>(v); },
        PropertyFieldKind::Uint, 0.0, 65535.0 },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(Cad2DColorToABGR8(static_cast<const Cad2DPointRecordCPU*>(o)->colorRGBA12)); },
        [](META_DATA* o, double v) { static_cast<Cad2DPointRecordCPU*>(o)->colorRGBA12 = Cad2DColorFromABGR8(static_cast<uint32_t>(v)); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
    { PropertyID::ColorSource, UITextID::PropColorSource,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(Cad2DGetColorSource(static_cast<const Cad2DPointRecordCPU*>(o)->propertyMode))); },
        [](META_DATA* o, double v) { auto* r = static_cast<Cad2DPointRecordCPU*>(o); r->propertyMode = Cad2DSetColorSource(r->propertyMode, ReadPropertySource(static_cast<uint32_t>(v))); },
        PropertyFieldKind::Enum, 0.0, 4.0, kPropertySourceOptions, static_cast<uint8_t>(std::size(kPropertySourceOptions)) },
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
    { PropertyID::Layer, UITextID::PropLayer,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DTextRecordCPU*>(o)->layerIndex); },
        [](META_DATA* o, double v) { static_cast<Cad2DTextRecordCPU*>(o)->layerIndex = static_cast<uint16_t>(v); },
        PropertyFieldKind::Uint, 0.0, 65535.0 },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(Cad2DColorToABGR8(static_cast<const Cad2DTextRecordCPU*>(o)->colorRGBA12)); },
        [](META_DATA* o, double v) { static_cast<Cad2DTextRecordCPU*>(o)->colorRGBA12 = Cad2DColorFromABGR8(static_cast<uint32_t>(v)); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
    { PropertyID::ColorSource, UITextID::PropColorSource,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(Cad2DGetColorSource(static_cast<const Cad2DTextRecordCPU*>(o)->propertyMode))); },
        [](META_DATA* o, double v) { auto* r = static_cast<Cad2DTextRecordCPU*>(o); r->propertyMode = Cad2DSetColorSource(r->propertyMode, ReadPropertySource(static_cast<uint32_t>(v))); },
        PropertyFieldKind::Enum, 0.0, 4.0, kPropertySourceOptions, static_cast<uint8_t>(std::size(kPropertySourceOptions)) },
};

const PropertyFieldDescriptor kLayer2DFields[] = {
    { PropertyID::Name, UITextID::PropName, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) {
            const auto* l = static_cast<const Cad2DLayerRecordCPU*>(o);
            ReadFixedCStringLocal(l->name, sizeof(l->name), out);
        },
        [](META_DATA* o, std::string_view v) {
            auto* l = static_cast<Cad2DLayerRecordCPU*>(o);
            WriteFixedCStringLocal(l->name, sizeof(l->name), v);
        } },
    { PropertyID::LayerIndex, UITextID::PropLayerIndex,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DLayerRecordCPU*>(o)->layerIndex); },
        nullptr,
        PropertyFieldKind::Uint, 0.0, 65535.0 },
    { PropertyID::IsVisible, UITextID::PropVisible,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLayerRecordCPU*>(o)->isVisible != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) { static_cast<Cad2DLayerRecordCPU*>(o)->isVisible = v != 0.0 ? 1u : 0u; },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    { PropertyID::IsLocked, UITextID::PropLocked,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLayerRecordCPU*>(o)->isLocked != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) { static_cast<Cad2DLayerRecordCPU*>(o)->isLocked = v != 0.0 ? 1u : 0u; },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(Cad2DColorToABGR8(static_cast<const Cad2DLayerRecordCPU*>(o)->colorRGBA12)); },
        [](META_DATA* o, double v) { static_cast<Cad2DLayerRecordCPU*>(o)->colorRGBA12 = Cad2DColorFromABGR8(static_cast<uint32_t>(v)); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
    { PropertyID::LineType, UITextID::PropLineType,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DLayerRecordCPU*>(o)->lineType)); },
        [](META_DATA* o, double v) { static_cast<Cad2DLayerRecordCPU*>(o)->lineType = ReadLineType(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 6.0, kLineTypeOptions, static_cast<uint8_t>(std::size(kLineTypeOptions)) },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLayerRecordCPU*>(o)->printThickness; },
        [](META_DATA* o, double v) { static_cast<Cad2DLayerRecordCPU*>(o)->printThickness = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DLayerRecordCPU*>(o)->printThicknessMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DLayerRecordCPU*>(o)->printThicknessMode = ReadPrintThicknessMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kPrintThicknessModeOptions, static_cast<uint8_t>(std::size(kPrintThicknessModeOptions)) },
};

const PropertyFieldDescriptor kDimension2DFields[] = {
    { PropertyID::DimensionKind, UITextID::PropDimensionKind,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DDimensionRecordCPU*>(o)->kind)); },
        [](META_DATA* o, double v) { static_cast<Cad2DDimensionRecordCPU*>(o)->kind = ReadDimensionKind(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 3.0, kDimensionKindOptions, static_cast<uint8_t>(std::size(kDimensionKindOptions)) },
    { PropertyID::Point1X, UITextID::PropPoint1X,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DDimensionRecordCPU*>(o)->p1X; },
        [](META_DATA* o, double v) { static_cast<Cad2DDimensionRecordCPU*>(o)->p1X = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point1Y, UITextID::PropPoint1Y,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DDimensionRecordCPU*>(o)->p1Y; },
        [](META_DATA* o, double v) { static_cast<Cad2DDimensionRecordCPU*>(o)->p1Y = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2X, UITextID::PropPoint2X,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DDimensionRecordCPU*>(o)->p2X; },
        [](META_DATA* o, double v) { static_cast<Cad2DDimensionRecordCPU*>(o)->p2X = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::Point2Y, UITextID::PropPoint2Y,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DDimensionRecordCPU*>(o)->p2Y; },
        [](META_DATA* o, double v) { static_cast<Cad2DDimensionRecordCPU*>(o)->p2Y = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TextHeight, UITextID::PropTextHeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DDimensionRecordCPU*>(o)->textHeightCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DDimensionRecordCPU*>(o)->textHeightCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::ArrowSize, UITextID::PropArrowSize,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DDimensionRecordCPU*>(o)->arrowSizeCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DDimensionRecordCPU*>(o)->arrowSizeCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::DimensionTextOverride, UITextID::PropTextOverride, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) { out.assign(static_cast<const Cad2DDimensionRecordCPU*>(o)->textOverride.view()); },
        [](META_DATA* o, std::string_view v) { static_cast<Cad2DDimensionRecordCPU*>(o)->setTextOverride(v); } },
    CAD2D_STROKED_STYLE_FIELDS(Cad2DDimensionRecordCPU),
};

const PropertyFieldDescriptor kLeader2DFields[] = {
    { PropertyID::TextContent, UITextID::PropTextContent, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) { out.assign(static_cast<const Cad2DLeaderRecordCPU*>(o)->text.view()); },
        [](META_DATA* o, std::string_view v) { static_cast<Cad2DLeaderRecordCPU*>(o)->setText(v); } },
    { PropertyID::TextHeight, UITextID::PropTextHeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLeaderRecordCPU*>(o)->textHeightCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DLeaderRecordCPU*>(o)->textHeightCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::ArrowSize, UITextID::PropArrowSize,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DLeaderRecordCPU*>(o)->arrowSizeCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DLeaderRecordCPU*>(o)->arrowSizeCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    CAD2D_STROKED_STYLE_FIELDS(Cad2DLeaderRecordCPU),
};

#undef CAD2D_STROKED_STYLE_FIELDS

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
extern const PropertyTypeDescriptor kLayer2DPropertyTable = {
    ObjectType::Layer2D, kLayer2DFields, static_cast<uint8_t>(std::size(kLayer2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kDimension2DPropertyTable = {
    ObjectType::Dimension2D, kDimension2DFields, static_cast<uint8_t>(std::size(kDimension2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kLeader2DPropertyTable = {
    ObjectType::Leader2D, kLeader2DFields, static_cast<uint8_t>(std::size(kLeader2DFields)), nullptr, { 0, 0 }, 0
};
