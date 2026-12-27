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
#include "DataStorage_ARRAY2D.pb.h"
#include "DataStorage_ASSET2D_DEFINITION.pb.h"
#include "DataStorage_ASSET2D_INSERT.pb.h"
#include "DataStorage_CIRCLE2D.pb.h"
#include "DataStorage_DIMENSION2D.pb.h"
#include "DataStorage_ELLIPSE2D.pb.h"
#include "DataStorage_GRID2D.pb.h"
#include "DataStorage_HATCH2D.pb.h"
#include "DataStorage_LAYER2D.pb.h"
#include "DataStorage_LEADER2D.pb.h"
#include "DataStorage_LINE2D.pb.h"
#include "DataStorage_NURBS2D.pb.h"
#include "DataStorage_PARAGRAPH2D.pb.h"
#include "DataStorage_POINT2D.pb.h"
#include "DataStorage_POLYGON2D.pb.h"
#include "DataStorage_POLYLINE2D.pb.h"
#include "DataStorage_RECTANGLE2D.pb.h"
#include "DataStorage_REVCLOUD2D.pb.h"
#include "DataStorage_TABLE2D.pb.h"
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

Cad2DHatchPattern ReadHatchPattern(uint32_t value) {
    if (value <= static_cast<uint32_t>(Cad2DHatchPattern::Dots)) {
        return static_cast<Cad2DHatchPattern>(value);
    }
    return Cad2DHatchPattern::Ansi31;
}

Cad2DArrayKind ReadArrayKind(uint32_t value) {
    return (value == 1u) ? Cad2DArrayKind::Polar : Cad2DArrayKind::Rectangular;
}

std::string FormatDoubleList(const ArenaDoubleArray& arr) {
    const double* d = arr.data();
    const uint32_t n = arr.count();
    std::string out;
    char buf[48]{};
    for (uint32_t i = 0; i < n; ++i) {
        if (i > 0) out += ", ";
        std::snprintf(buf, sizeof(buf), "%.4g", d[i]);
        out += buf;
    }
    return out;
}

void ParseSpacingList(std::string_view sv, std::vector<double>& out) {
    out.clear();
    size_t pos = 0;
    while (pos < sv.size()) {
        while (pos < sv.size() && (sv[pos] == ' ' || sv[pos] == '\t' || sv[pos] == ',' || sv[pos] == ';')) ++pos;
        if (pos >= sv.size()) break;
        size_t end = pos;
        while (end < sv.size() && sv[end] != ',' && sv[end] != ';') ++end;
        std::string tok(sv.substr(pos, end - pos));
        pos = end;
        const size_t star = tok.find('*');
        if (star != std::string::npos) {
            int repeat = std::atoi(tok.substr(0, star).c_str());
            double val = std::strtod(tok.substr(star + 1).c_str(), nullptr);
            repeat = std::clamp(repeat, 1, 200);
            if (std::isfinite(val) && val > 1.0e-3) {
                for (int k = 0; k < repeat && out.size() < 200; ++k) out.push_back(val);
            }
        } else {
            double val = std::strtod(tok.c_str(), nullptr);
            if (std::isfinite(val) && val > 1.0e-3 && out.size() < 200) out.push_back(val);
        }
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
    message.set_control_point_type(controlPointType);
    if (controlPointType == 1) {
        message.set_corner1_x(corners.corner1X);
        message.set_corner1_y(corners.corner1Y);
        message.set_corner2_x(corners.corner2X);
        message.set_corner2_y(corners.corner2Y);
    } else {
        message.set_center_x(centerSize.centerX);
        message.set_center_y(centerSize.centerY);
        message.set_width(centerSize.width);
        message.set_height(centerSize.height);
    }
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

    controlPointType = (message.control_point_type() == 1u) ? 1u : 0u;
    if (controlPointType == 1u) {
        corners.corner1X = message.corner1_x();
        corners.corner1Y = message.corner1_y();
        corners.corner2X = message.corner2_x();
        corners.corner2Y = message.corner2_y();
    } else {
        centerSize.centerX = message.center_x();
        centerSize.centerY = message.center_y();
        centerSize.width = message.width();
        centerSize.height = message.height();
    }
    rotationRadians = message.rotation_radians();
    printThickness = message.line_weight() > 0.0f ? message.line_weight() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.line_weight_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = DecodeColorRGBA12(message.color_rgba12(), message.color_abgr());
    return IsValidGeometry();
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

// ---- Option A 2D Primitive Codecs ----

bool Cad2DHatchRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Hatch2D message;
    std::vector<std::vector<Cad2DPoint2D>> unpacked;
    loops.unpack(unpacked);
    for (const auto& loop : unpacked) {
        pbv::Hatch2DLoop* lm = message.add_loops();
        for (const auto& pt : loop) {
            pbv::Hatch2DPoint* pm = lm->add_points();
            pm->set_x(pt.x);
            pm->set_y(pt.y);
        }
    }
    message.set_pattern(static_cast<uint32_t>(pattern));
    message.set_pattern_scale(patternScale);
    message.set_pattern_angle_deg(patternAngleDeg);
    message.set_origin_x(originX);
    message.set_origin_y(originY);
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DHatchRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Hatch2D message;
    if (!ParseMessage(payload, message)) return false;
    std::vector<std::vector<Cad2DPoint2D>> unpacked;
    unpacked.reserve(static_cast<size_t>(message.loops_size()));
    for (int i = 0; i < message.loops_size(); ++i) {
        const pbv::Hatch2DLoop& lm = message.loops(i);
        std::vector<Cad2DPoint2D> lp;
        lp.reserve(static_cast<size_t>(lm.points_size()));
        for (int j = 0; j < lm.points_size(); ++j) {
            lp.push_back({ lm.points(j).x(), lm.points(j).y() });
        }
        if (lp.size() >= 3) unpacked.push_back(std::move(lp));
    }
    setLoops(unpacked);
    pattern = ReadHatchPattern(message.pattern());
    patternScale = message.pattern_scale() > 0.0f ? message.pattern_scale() : 1.0f;
    patternAngleDeg = message.pattern_angle_deg();
    originX = message.origin_x();
    originY = message.origin_y();
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = message.color_rgba12();
    return !unpacked.empty();
}

bool Cad2DNurbsRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Nurbs2D message;
    const Cad2DNurbsControlPoint* cp = controlPoints.data();
    for (uint32_t i = 0; i < controlPoints.count(); ++i) {
        auto* m = message.add_control_points();
        m->set_x(cp[i].x);
        m->set_y(cp[i].y);
        m->set_weight(cp[i].weight);
    }
    const double* kv = knots.data();
    for (uint32_t i = 0; i < knots.count(); ++i) message.add_knots(kv[i]);
    message.set_degree(degree);
    message.set_is_closed(isClosed != 0);
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DNurbsRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Nurbs2D message;
    if (!ParseMessage(payload, message)) return false;
    std::vector<Cad2DNurbsControlPoint> cps;
    cps.reserve(static_cast<size_t>(message.control_points_size()));
    for (int i = 0; i < message.control_points_size(); ++i) {
        const auto& m = message.control_points(i);
        cps.push_back({ m.x(), m.y(), m.weight() > 0.0 ? m.weight() : 1.0 });
    }
    setControlPoints(cps);
    std::vector<double> kv;
    kv.reserve(static_cast<size_t>(message.knots_size()));
    for (int i = 0; i < message.knots_size(); ++i) kv.push_back(message.knots(i));
    setKnots(kv);
    degree = static_cast<uint8_t>(std::clamp(message.degree(), 1u, 7u));
    isClosed = message.is_closed() ? 1u : 0u;
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = message.color_rgba12();
    return cps.size() >= 2;
}

bool Cad2DGridRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Grid2D message;
    message.set_origin_x(originX);
    message.set_origin_y(originY);
    message.set_rotation_radians(rotationRadians);
    const double* xs = xSpacings.data();
    for (uint32_t i = 0; i < xSpacings.count(); ++i) message.add_x_spacings(xs[i]);
    const double* ys = ySpacings.data();
    for (uint32_t i = 0; i < ySpacings.count(); ++i) message.add_y_spacings(ys[i]);
    const std::string_view xl = xLabels.view();
    message.set_x_labels(xl.data(), xl.size());
    const std::string_view yl = yLabels.view();
    message.set_y_labels(yl.data(), yl.size());
    message.set_bubble_radius_cu(bubbleRadiusCU);
    message.set_extension_cu(extensionCU);
    message.set_text_height_cu(textHeightCU);
    message.set_bubble_sides(bubbleSides);
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DGridRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Grid2D message;
    if (!ParseMessage(payload, message)) return false;
    originX = message.origin_x();
    originY = message.origin_y();
    rotationRadians = message.rotation_radians();
    std::vector<double> xs, ys;
    for (int i = 0; i < message.x_spacings_size(); ++i) xs.push_back(message.x_spacings(i));
    for (int i = 0; i < message.y_spacings_size(); ++i) ys.push_back(message.y_spacings(i));
    setXSpacings(xs);
    setYSpacings(ys);
    setXLabels(message.x_labels());
    setYLabels(message.y_labels());
    bubbleRadiusCU = message.bubble_radius_cu() > 0.0f ? message.bubble_radius_cu() : 400.0f;
    extensionCU = message.extension_cu() >= 0.0f ? message.extension_cu() : 1200.0f;
    textHeightCU = message.text_height_cu() > 0.0f ? message.text_height_cu() : 350.0f;
    bubbleSides = static_cast<uint8_t>(message.bubble_sides() & 0x0Fu);
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = message.color_rgba12();
    return true;
}

bool Cad2DRevCloudRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::RevCloud2D message;
    const Cad2DPoint2D* pts = points.data();
    for (uint32_t i = 0; i < points.count(); ++i) {
        auto* m = message.add_points();
        m->set_x(pts[i].x);
        m->set_y(pts[i].y);
    }
    message.set_arc_length_cu(arcLengthCU);
    message.set_bulge_ratio(bulgeRatio);
    message.set_is_closed(isClosed != 0);
    message.set_invert_bulge(invertBulge != 0);
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DRevCloudRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::RevCloud2D message;
    if (!ParseMessage(payload, message)) return false;
    std::vector<Cad2DPoint2D> pts;
    pts.reserve(static_cast<size_t>(message.points_size()));
    for (int i = 0; i < message.points_size(); ++i) {
        pts.push_back({ message.points(i).x(), message.points(i).y() });
    }
    setPoints(pts);
    arcLengthCU = message.arc_length_cu() > 0.0f ? message.arc_length_cu() : 15.0f;
    bulgeRatio = message.bulge_ratio() > 0.0f ? std::clamp(message.bulge_ratio(), 0.1f, 1.0f) : 0.5f;
    isClosed = message.is_closed() ? 1u : 0u;
    invertBulge = message.invert_bulge() ? 1u : 0u;
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = message.color_rgba12();
    return pts.size() >= 2;
}

bool Cad2DTableRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Table2D message;
    message.set_x(x);
    message.set_y(y);
    message.set_rotation_radians(rotationRadians);
    message.set_row_count(rowCount);
    message.set_col_count(colCount);
    message.set_default_col_width_cu(defaultColWidthCU);
    message.set_default_row_height_cu(defaultRowHeightCU);
    message.set_text_height_cu(textHeightCU);
    message.set_cell_padding_cu(cellPaddingCU);
    message.set_header_row_count(headerRowCount);
    message.set_table_flags(tableFlags);
    std::vector<float> cw, rh;
    std::vector<Cad2DTableMerge> merges;
    layoutBlob.unpack(cw, rh, merges);
    for (float w : cw) message.add_col_widths(w);
    for (float h : rh) message.add_row_heights(h);
    for (const auto& m : merges) {
        auto* mm = message.add_merges();
        mm->set_row(m.row); mm->set_col(m.col);
        mm->set_row_span(m.rowSpan); mm->set_col_span(m.colSpan);
    }
    const uint32_t cc = cellsBlob.cellCount();
    for (uint32_t i = 0; i < cc; ++i) {
        const std::string_view sv = cellsBlob.cellView(i);
        message.add_cells(sv.data(), sv.size());
    }
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DTableRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Table2D message;
    if (!ParseMessage(payload, message)) return false;
    x = message.x();
    y = message.y();
    rotationRadians = message.rotation_radians();
    rowCount = static_cast<uint16_t>(std::clamp(message.row_count(), 1u, 200u));
    colCount = static_cast<uint16_t>(std::clamp(message.col_count(), 1u, 64u));
    defaultColWidthCU = message.default_col_width_cu() > 0.0f ? message.default_col_width_cu() : 30.0f;
    defaultRowHeightCU = message.default_row_height_cu() > 0.0f ? message.default_row_height_cu() : 8.0f;
    textHeightCU = message.text_height_cu() > 0.0f ? message.text_height_cu() : 3.5f;
    cellPaddingCU = message.cell_padding_cu() >= 0.0f ? message.cell_padding_cu() : 1.5f;
    headerRowCount = static_cast<uint8_t>((std::min)(message.header_row_count(), static_cast<uint32_t>(rowCount)));
    tableFlags = static_cast<uint8_t>(message.table_flags());
    std::vector<float> cw, rh;
    for (int i = 0; i < message.col_widths_size(); ++i) cw.push_back(message.col_widths(i));
    for (int i = 0; i < message.row_heights_size(); ++i) rh.push_back(message.row_heights(i));
    if (cw.size() != colCount) cw.assign(colCount, defaultColWidthCU);
    if (rh.size() != rowCount) rh.assign(rowCount, defaultRowHeightCU);
    std::vector<Cad2DTableMerge> merges;
    for (int i = 0; i < message.merges_size(); ++i) {
        const auto& mm = message.merges(i);
        merges.push_back({ static_cast<uint16_t>(mm.row()), static_cast<uint16_t>(mm.col()),
            static_cast<uint16_t>(mm.row_span()), static_cast<uint16_t>(mm.col_span()) });
    }
    setLayout(cw, rh, merges);
    std::vector<std::string> cells;
    cells.resize(static_cast<size_t>(rowCount) * colCount);
    for (int i = 0; i < message.cells_size() && static_cast<size_t>(i) < cells.size(); ++i) {
        cells[static_cast<size_t>(i)] = message.cells(i);
    }
    setCells(cells);
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = message.color_rgba12();
    return true;
}

bool Cad2DParagraphRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Paragraph2D message;
    message.set_x(x);
    message.set_y(y);
    message.set_text_height_cu(textHeightCU);
    message.set_rotation_radians(rotationRadians);
    message.set_box_width_cu(boxWidthCU);
    message.set_line_spacing_factor(lineSpacingFactor);
    message.set_border_padding_cu(borderPaddingCU);
    message.set_font(font);
    message.set_justification(static_cast<uint32_t>(justification));
    message.set_show_border(showBorder != 0);
    const std::string_view tv = text.view();
    message.set_text_utf8(tv.data(), tv.size());
    message.set_print_thickness(printThickness);
    message.set_print_thickness_mode(static_cast<uint32_t>(printThicknessMode));
    message.set_line_type(static_cast<uint32_t>(lineType));
    message.set_layer_index(layerIndex);
    message.set_property_mode(propertyMode);
    message.set_color_rgba12(colorRGBA12);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DParagraphRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Paragraph2D message;
    if (!ParseMessage(payload, message)) return false;
    x = message.x();
    y = message.y();
    textHeightCU = message.text_height_cu() > 0.0f ? message.text_height_cu() : 3.5f;
    rotationRadians = message.rotation_radians();
    boxWidthCU = message.box_width_cu() >= 0.0f ? message.box_width_cu() : 60.0f;
    lineSpacingFactor = message.line_spacing_factor() > 0.5f ? message.line_spacing_factor() : 1.25f;
    borderPaddingCU = message.border_padding_cu() >= 0.0f ? message.border_padding_cu() : 1.5f;
    font = message.font();
    justification = ReadTextJustification(message.justification());
    showBorder = message.show_border() ? 1u : 0u;
    setText(message.text_utf8());
    printThickness = message.print_thickness() > 0.0f ? message.print_thickness() : 0.25f;
    printThicknessMode = ReadPrintThicknessMode(message.print_thickness_mode());
    lineType = ReadLineType(message.line_type());
    layerIndex = static_cast<uint16_t>(message.layer_index());
    propertyMode = message.property_mode();
    colorRGBA12 = message.color_rgba12();
    return true;
}

bool Cad2DArrayRecordCPU::encode(std::vector<uint8_t>& payload, std::string* errorMessage) const {
    pbv::Array2D message;
    message.set_array_kind(static_cast<uint32_t>(arrayKind));
    message.set_rows(rows);
    message.set_cols(cols);
    message.set_spacing_x_cu(spacingXCU);
    message.set_spacing_y_cu(spacingYCU);
    message.set_angle_deg(angleDeg);
    message.set_polar_count(polarCount);
    message.set_polar_center_x_cu(polarCenterXCU);
    message.set_polar_center_y_cu(polarCenterYCU);
    message.set_polar_total_angle_deg(polarTotalAngleDeg);
    message.set_polar_step_angle_deg(polarStepAngleDeg);
    message.set_polar_use_step_angle(polarUseStepAngle != 0);
    message.set_polar_rotate_items(polarRotateItems != 0);
    message.set_prototype_count(prototypeCount);
    message.set_prototype_centroid_x_cu(prototypeCentroidXCU);
    message.set_prototype_centroid_y_cu(prototypeCentroidYCU);
    return SerializeMessage(message, payload, errorMessage);
}

bool Cad2DArrayRecordCPU::decode(const std::vector<uint8_t>& payload) {
    pbv::Array2D message;
    if (!ParseMessage(payload, message)) return false;
    arrayKind = ReadArrayKind(message.array_kind());
    rows = std::clamp(message.rows(), 1u, 200u);
    cols = std::clamp(message.cols(), 1u, 200u);
    spacingXCU = message.spacing_x_cu();
    spacingYCU = message.spacing_y_cu();
    angleDeg = message.angle_deg();
    polarCount = std::clamp(message.polar_count(), 1u, 360u);
    polarCenterXCU = message.polar_center_x_cu();
    polarCenterYCU = message.polar_center_y_cu();
    polarTotalAngleDeg = message.polar_total_angle_deg();
    polarStepAngleDeg = message.polar_step_angle_deg();
    polarUseStepAngle = message.polar_use_step_angle() ? 1u : 0u;
    polarRotateItems = message.polar_rotate_items() ? 1u : 0u;
    prototypeCount = message.prototype_count();
    prototypeCentroidXCU = message.prototype_centroid_x_cu();
    prototypeCentroidYCU = message.prototype_centroid_y_cu();
    return true;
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

const PropertyEnumOption kRectangleControlPointTypeOptions[] = {
    { 0u, UITextID::PropRectCenterSize },
    { 1u, UITextID::PropRectOppositeCorners },
};

bool CrossRectangle2D(const double* values, uint8_t count, uint8_t editIndex, double newValue) {
    double f[kMaxPropertyFieldsPerType];
    for (uint8_t i = 0; i < count && i < kMaxPropertyFieldsPerType; ++i) f[i] = values[i];
    if (editIndex < count && editIndex < kMaxPropertyFieldsPerType) f[editIndex] = newValue;
    // Indices 5..8 are Point1X, Point1Y, Point2X, Point2Y (active when ControlPointType == 1).
    if (editIndex >= 5 && editIndex <= 8) {
        return std::abs(f[7] - f[5]) > kMinPositive && std::abs(f[8] - f[6]) > kMinPositive;
    }
    return true;
}

const PropertyFieldDescriptor kRectangle2DFields[] = {
    { PropertyID::ControlPointType, UITextID::PropControlPointType,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType); },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->ConvertControlPointType(static_cast<uint8_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 1.0, kRectangleControlPointTypeOptions,
        static_cast<uint8_t>(std::size(kRectangleControlPointTypeOptions)) },
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double {
            double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
            static_cast<const Cad2DRectangleRecordCPU*>(o)->GetCenterAndSize(cx, cy, w, h);
            return cx;
        },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->centerSize.centerX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit, nullptr, 0, nullptr, nullptr, nullptr, nullptr,
        [](const META_DATA* o) -> bool { return static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType == 0; } },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double {
            double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
            static_cast<const Cad2DRectangleRecordCPU*>(o)->GetCenterAndSize(cx, cy, w, h);
            return cy;
        },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->centerSize.centerY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit, nullptr, 0, nullptr, nullptr, nullptr, nullptr,
        [](const META_DATA* o) -> bool { return static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType == 0; } },
    { PropertyID::SizeX, UITextID::PropSizeX,
        [](const META_DATA* o) -> double {
            double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
            static_cast<const Cad2DRectangleRecordCPU*>(o)->GetCenterAndSize(cx, cy, w, h);
            return w;
        },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->centerSize.width = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit, nullptr, 0, nullptr, nullptr, nullptr, nullptr,
        [](const META_DATA* o) -> bool { return static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType == 0; } },
    { PropertyID::SizeY, UITextID::PropSizeY,
        [](const META_DATA* o) -> double {
            double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
            static_cast<const Cad2DRectangleRecordCPU*>(o)->GetCenterAndSize(cx, cy, w, h);
            return h;
        },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->centerSize.height = v; },
        PropertyFieldKind::Real, kMinPositive, kNoMaxLimit, nullptr, 0, nullptr, nullptr, nullptr, nullptr,
        [](const META_DATA* o) -> bool { return static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType == 0; } },
    { PropertyID::Point1X, UITextID::PropPoint1X,
        [](const META_DATA* o) -> double {
            const auto* r = static_cast<const Cad2DRectangleRecordCPU*>(o);
            if (r->controlPointType == 1) return r->corners.corner1X;
            return r->centerSize.centerX - r->centerSize.width * 0.5;
        },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->corners.corner1X = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit, nullptr, 0, nullptr, nullptr, nullptr, nullptr,
        [](const META_DATA* o) -> bool { return static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType == 1; } },
    { PropertyID::Point1Y, UITextID::PropPoint1Y,
        [](const META_DATA* o) -> double {
            const auto* r = static_cast<const Cad2DRectangleRecordCPU*>(o);
            if (r->controlPointType == 1) return r->corners.corner1Y;
            return r->centerSize.centerY - r->centerSize.height * 0.5;
        },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->corners.corner1Y = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit, nullptr, 0, nullptr, nullptr, nullptr, nullptr,
        [](const META_DATA* o) -> bool { return static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType == 1; } },
    { PropertyID::Point2X, UITextID::PropPoint2X,
        [](const META_DATA* o) -> double {
            const auto* r = static_cast<const Cad2DRectangleRecordCPU*>(o);
            if (r->controlPointType == 1) return r->corners.corner2X;
            return r->centerSize.centerX + r->centerSize.width * 0.5;
        },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->corners.corner2X = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit, nullptr, 0, nullptr, nullptr, nullptr, nullptr,
        [](const META_DATA* o) -> bool { return static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType == 1; } },
    { PropertyID::Point2Y, UITextID::PropPoint2Y,
        [](const META_DATA* o) -> double {
            const auto* r = static_cast<const Cad2DRectangleRecordCPU*>(o);
            if (r->controlPointType == 1) return r->corners.corner2Y;
            return r->centerSize.centerY + r->centerSize.height * 0.5;
        },
        [](META_DATA* o, double v) { static_cast<Cad2DRectangleRecordCPU*>(o)->corners.corner2Y = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit, nullptr, 0, nullptr, nullptr, nullptr, nullptr,
        [](const META_DATA* o) -> bool { return static_cast<const Cad2DRectangleRecordCPU*>(o)->controlPointType == 1; } },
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

const PropertyEnumOption kHatchPatternOptions[] = {
    { static_cast<uint32_t>(Cad2DHatchPattern::Solid),      UITextID::PropHatchSolid },
    { static_cast<uint32_t>(Cad2DHatchPattern::Ansi31),     UITextID::PropHatchAnsi31 },
    { static_cast<uint32_t>(Cad2DHatchPattern::Ansi32),     UITextID::PropHatchAnsi32 },
    { static_cast<uint32_t>(Cad2DHatchPattern::Cross),      UITextID::PropHatchCross },
    { static_cast<uint32_t>(Cad2DHatchPattern::DiagCross),  UITextID::PropHatchDiagCross },
    { static_cast<uint32_t>(Cad2DHatchPattern::Horizontal), UITextID::PropHatchHorizontal },
    { static_cast<uint32_t>(Cad2DHatchPattern::Vertical),   UITextID::PropHatchVertical },
    { static_cast<uint32_t>(Cad2DHatchPattern::Dots),       UITextID::PropHatchDots },
};

const PropertyEnumOption kArrayKindOptions[] = {
    { static_cast<uint32_t>(Cad2DArrayKind::Rectangular), UITextID::PropArrayRect },
    { static_cast<uint32_t>(Cad2DArrayKind::Polar),       UITextID::PropArrayPolar },
};

const PropertyFieldDescriptor kHatch2DFields[] = {
    { PropertyID::HatchPattern, UITextID::PropPattern,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DHatchRecordCPU*>(o)->pattern)); },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->pattern = ReadHatchPattern(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 7.0, kHatchPatternOptions, static_cast<uint8_t>(std::size(kHatchPatternOptions)) },
    { PropertyID::HatchScale, UITextID::PropPatternScale,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DHatchRecordCPU*>(o)->patternScale; },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->patternScale = static_cast<float>(v); },
        PropertyFieldKind::Float, 0.01, 10000.0 },
    { PropertyID::HatchAngle, UITextID::PropPatternAngle,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DHatchRecordCPU*>(o)->patternAngleDeg; },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->patternAngleDeg = static_cast<float>(v); },
        PropertyFieldKind::Float, kNoMinLimit, kNoMaxLimit },
    { PropertyID::HatchOriginX, UITextID::PropOriginX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DHatchRecordCPU*>(o)->originX; },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->originX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::HatchOriginY, UITextID::PropOriginY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DHatchRecordCPU*>(o)->originY; },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->originY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::LayerIndex, UITextID::PropLayer,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DHatchRecordCPU*>(o)->layerIndex); },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->layerIndex = static_cast<uint16_t>(std::clamp(v, 0.0, 65535.0)); },
        PropertyFieldKind::Uint, 0.0, 65535.0 },
    { PropertyID::Color, UITextID::PropColor,
        [](const META_DATA* o) -> double { return static_cast<double>(Cad2DColorToABGR8(static_cast<const Cad2DHatchRecordCPU*>(o)->colorRGBA12)); },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->colorRGBA12 = Cad2DColorFromABGR8(static_cast<uint32_t>(v)); },
        PropertyFieldKind::ColorABGR, 0.0, 4294967295.0 },
    { PropertyID::LineWeight, UITextID::PropLineWeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DHatchRecordCPU*>(o)->printThickness; },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->printThickness = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::LineWeightMode, UITextID::PropLineWeightMode,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DHatchRecordCPU*>(o)->printThicknessMode)); },
        [](META_DATA* o, double v) { static_cast<Cad2DHatchRecordCPU*>(o)->printThicknessMode = ReadPrintThicknessMode(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 2.0, kPrintThicknessModeOptions, static_cast<uint8_t>(std::size(kPrintThicknessModeOptions)) },
};

const PropertyFieldDescriptor kNurbs2DFields[] = {
    { PropertyID::NurbsDegree, UITextID::PropDegree,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DNurbsRecordCPU*>(o)->degree); },
        [](META_DATA* o, double v) { static_cast<Cad2DNurbsRecordCPU*>(o)->degree = static_cast<uint8_t>(std::clamp(v, 1.0, 7.0)); },
        PropertyFieldKind::Uint, 1.0, 7.0 },
    { PropertyID::IsClosed, UITextID::PropClosed,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DNurbsRecordCPU*>(o)->isClosed != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) {
            auto* n = static_cast<Cad2DNurbsRecordCPU*>(o);
            if (v != 0.0 && n->controlPoints.count() >= 3) n->isClosed = 1u;
            else n->isClosed = 0u;
        },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    CAD2D_STROKED_STYLE_FIELDS(Cad2DNurbsRecordCPU),
};

const PropertyFieldDescriptor kGrid2DFields[] = {
    { PropertyID::CenterX, UITextID::PropOriginX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DGridRecordCPU*>(o)->originX; },
        [](META_DATA* o, double v) { static_cast<Cad2DGridRecordCPU*>(o)->originX = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropOriginY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DGridRecordCPU*>(o)->originY; },
        [](META_DATA* o, double v) { static_cast<Cad2DGridRecordCPU*>(o)->originY = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::RotationZ, UITextID::PropRotationZ,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DGridRecordCPU*>(o)->rotationRadians * (180.0 / kPi); },
        [](META_DATA* o, double v) { static_cast<Cad2DGridRecordCPU*>(o)->rotationRadians = v * (kPi / 180.0); },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::GridXSpacings, UITextID::PropXSpacings, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) { out = FormatDoubleList(static_cast<const Cad2DGridRecordCPU*>(o)->xSpacings); },
        [](META_DATA* o, std::string_view v) {
            std::vector<double> parsed;
            ParseSpacingList(v, parsed);
            if (!parsed.empty()) static_cast<Cad2DGridRecordCPU*>(o)->setXSpacings(parsed);
        } },
    { PropertyID::GridYSpacings, UITextID::PropYSpacings, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) { out = FormatDoubleList(static_cast<const Cad2DGridRecordCPU*>(o)->ySpacings); },
        [](META_DATA* o, std::string_view v) {
            std::vector<double> parsed;
            ParseSpacingList(v, parsed);
            if (!parsed.empty()) static_cast<Cad2DGridRecordCPU*>(o)->setYSpacings(parsed);
        } },
    { PropertyID::GridXLabels, UITextID::PropXLabels, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) { out.assign(static_cast<const Cad2DGridRecordCPU*>(o)->xLabels.view()); },
        [](META_DATA* o, std::string_view v) { static_cast<Cad2DGridRecordCPU*>(o)->setXLabels(v); } },
    { PropertyID::GridYLabels, UITextID::PropYLabels, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) { out.assign(static_cast<const Cad2DGridRecordCPU*>(o)->yLabels.view()); },
        [](META_DATA* o, std::string_view v) { static_cast<Cad2DGridRecordCPU*>(o)->setYLabels(v); } },
    { PropertyID::GridBubbleRadius, UITextID::PropBubbleRadius,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DGridRecordCPU*>(o)->bubbleRadiusCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DGridRecordCPU*>(o)->bubbleRadiusCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::GridExtension, UITextID::PropExtension,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DGridRecordCPU*>(o)->extensionCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DGridRecordCPU*>(o)->extensionCU = static_cast<float>(v); },
        PropertyFieldKind::Float, 0.0, kNoMaxLimit },
    { PropertyID::TextHeight, UITextID::PropTextHeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DGridRecordCPU*>(o)->textHeightCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DGridRecordCPU*>(o)->textHeightCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::GridBubbleSides, UITextID::PropBubbleSides,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DGridRecordCPU*>(o)->bubbleSides); },
        [](META_DATA* o, double v) { static_cast<Cad2DGridRecordCPU*>(o)->bubbleSides = static_cast<uint8_t>(std::clamp(v, 0.0, 15.0)); },
        PropertyFieldKind::Uint, 0.0, 15.0 },
    CAD2D_STROKED_STYLE_FIELDS(Cad2DGridRecordCPU),
};

const PropertyFieldDescriptor kRevCloud2DFields[] = {
    { PropertyID::RevCloudArcLength, UITextID::PropArcLength,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRevCloudRecordCPU*>(o)->arcLengthCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DRevCloudRecordCPU*>(o)->arcLengthCU = static_cast<float>(v); },
        PropertyFieldKind::Float, 0.5, kNoMaxLimit },
    { PropertyID::RevCloudBulgeRatio, UITextID::PropBulgeRatio,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRevCloudRecordCPU*>(o)->bulgeRatio; },
        [](META_DATA* o, double v) { static_cast<Cad2DRevCloudRecordCPU*>(o)->bulgeRatio = static_cast<float>(std::clamp(v, 0.1, 1.0)); },
        PropertyFieldKind::Float, 0.1, 1.0 },
    { PropertyID::IsClosed, UITextID::PropClosed,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRevCloudRecordCPU*>(o)->isClosed != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) { static_cast<Cad2DRevCloudRecordCPU*>(o)->isClosed = v != 0.0 ? 1u : 0u; },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    { PropertyID::RevCloudInvertBulge, UITextID::PropInvertBulge,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DRevCloudRecordCPU*>(o)->invertBulge != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) { static_cast<Cad2DRevCloudRecordCPU*>(o)->invertBulge = v != 0.0 ? 1u : 0u; },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    CAD2D_STROKED_STYLE_FIELDS(Cad2DRevCloudRecordCPU),
};

const PropertyFieldDescriptor kParagraph2DFields[] = {
    { PropertyID::CenterX, UITextID::PropOriginX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DParagraphRecordCPU*>(o)->x; },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->x = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropOriginY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DParagraphRecordCPU*>(o)->y; },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->y = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TextContent, UITextID::PropTextContent, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) { out.assign(static_cast<const Cad2DParagraphRecordCPU*>(o)->text.view()); },
        [](META_DATA* o, std::string_view v) { static_cast<Cad2DParagraphRecordCPU*>(o)->setText(v); } },
    { PropertyID::TextHeight, UITextID::PropTextHeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DParagraphRecordCPU*>(o)->textHeightCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->textHeightCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::ParagraphBoxWidth, UITextID::PropBoxWidth,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DParagraphRecordCPU*>(o)->boxWidthCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->boxWidthCU = static_cast<float>(v); },
        PropertyFieldKind::Float, 0.0, kNoMaxLimit },
    { PropertyID::ParagraphLineSpacing, UITextID::PropLineSpacing,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DParagraphRecordCPU*>(o)->lineSpacingFactor; },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->lineSpacingFactor = static_cast<float>(v); },
        PropertyFieldKind::Float, 0.8, 5.0 },
    { PropertyID::RotationZ, UITextID::PropRotationZ,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DParagraphRecordCPU*>(o)->rotationRadians * (180.0 / kPi); },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->rotationRadians = static_cast<float>(v * (kPi / 180.0)); },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TextJustification, UITextID::PropTextJustification,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DParagraphRecordCPU*>(o)->justification)); },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->justification = ReadTextJustification(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 8.0, kTextJustificationOptions, static_cast<uint8_t>(std::size(kTextJustificationOptions)) },
    { PropertyID::ParagraphShowBorder, UITextID::PropShowBorder,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DParagraphRecordCPU*>(o)->showBorder != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->showBorder = v != 0.0 ? 1u : 0u; },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    { PropertyID::ParagraphBorderPadding, UITextID::PropBorderPadding,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DParagraphRecordCPU*>(o)->borderPaddingCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DParagraphRecordCPU*>(o)->borderPaddingCU = static_cast<float>(v); },
        PropertyFieldKind::Float, 0.0, kNoMaxLimit },
    CAD2D_STROKED_STYLE_FIELDS(Cad2DParagraphRecordCPU),
};

const PropertyFieldDescriptor kTable2DFields[] = {
    { PropertyID::CenterX, UITextID::PropOriginX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DTableRecordCPU*>(o)->x; },
        [](META_DATA* o, double v) { static_cast<Cad2DTableRecordCPU*>(o)->x = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropOriginY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DTableRecordCPU*>(o)->y; },
        [](META_DATA* o, double v) { static_cast<Cad2DTableRecordCPU*>(o)->y = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::TableRows, UITextID::PropRows,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DTableRecordCPU*>(o)->rowCount); },
        [](META_DATA* o, double v) {
            auto* t = static_cast<Cad2DTableRecordCPU*>(o);
            const uint16_t nr = static_cast<uint16_t>(std::clamp(v, 1.0, 200.0));
            if (nr == t->rowCount) return;
            std::vector<float> cw, rh; std::vector<Cad2DTableMerge> m;
            t->layoutBlob.unpack(cw, rh, m);
            rh.resize(nr, t->defaultRowHeightCU);
            std::vector<std::string> oldCells, newCells(static_cast<size_t>(nr) * t->colCount);
            t->cellsBlob.unpack(oldCells);
            const uint16_t copyR = (std::min)(nr, t->rowCount);
            for (uint16_t r = 0; r < copyR; ++r) {
                for (uint16_t c = 0; c < t->colCount; ++c) {
                    const size_t oi = static_cast<size_t>(r) * t->colCount + c;
                    if (oi < oldCells.size()) newCells[oi] = std::move(oldCells[oi]);
                }
            }
            t->rowCount = nr;
            t->activeEditRow = (std::min)(t->activeEditRow, static_cast<uint16_t>(nr - 1));
            t->setLayout(cw, rh, m);
            t->setCells(newCells);
        },
        PropertyFieldKind::Uint, 1.0, 200.0 },
    { PropertyID::TableCols, UITextID::PropCols,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DTableRecordCPU*>(o)->colCount); },
        [](META_DATA* o, double v) {
            auto* t = static_cast<Cad2DTableRecordCPU*>(o);
            const uint16_t nc = static_cast<uint16_t>(std::clamp(v, 1.0, 64.0));
            if (nc == t->colCount) return;
            std::vector<float> cw, rh; std::vector<Cad2DTableMerge> m;
            t->layoutBlob.unpack(cw, rh, m);
            cw.resize(nc, t->defaultColWidthCU);
            std::vector<std::string> oldCells, newCells(static_cast<size_t>(t->rowCount) * nc);
            t->cellsBlob.unpack(oldCells);
            const uint16_t copyC = (std::min)(nc, t->colCount);
            for (uint16_t r = 0; r < t->rowCount; ++r) {
                for (uint16_t c = 0; c < copyC; ++c) {
                    const size_t oi = static_cast<size_t>(r) * t->colCount + c;
                    const size_t ni = static_cast<size_t>(r) * nc + c;
                    if (oi < oldCells.size()) newCells[ni] = std::move(oldCells[oi]);
                }
            }
            t->colCount = nc;
            t->activeEditCol = (std::min)(t->activeEditCol, static_cast<uint16_t>(nc - 1));
            t->setLayout(cw, rh, m);
            t->setCells(newCells);
        },
        PropertyFieldKind::Uint, 1.0, 64.0 },
    { PropertyID::TableDefaultColWidth, UITextID::PropColWidth,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DTableRecordCPU*>(o)->defaultColWidthCU; },
        [](META_DATA* o, double v) {
            auto* t = static_cast<Cad2DTableRecordCPU*>(o);
            t->defaultColWidthCU = static_cast<float>(v);
            std::vector<float> cw, rh; std::vector<Cad2DTableMerge> m;
            t->layoutBlob.unpack(cw, rh, m);
            cw.assign(t->colCount, t->defaultColWidthCU);
            t->setLayout(cw, rh, m);
        },
        PropertyFieldKind::Float, 1.0, kNoMaxLimit },
    { PropertyID::TableDefaultRowHeight, UITextID::PropRowHeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DTableRecordCPU*>(o)->defaultRowHeightCU; },
        [](META_DATA* o, double v) {
            auto* t = static_cast<Cad2DTableRecordCPU*>(o);
            t->defaultRowHeightCU = static_cast<float>(v);
            std::vector<float> cw, rh; std::vector<Cad2DTableMerge> m;
            t->layoutBlob.unpack(cw, rh, m);
            rh.assign(t->rowCount, t->defaultRowHeightCU);
            t->setLayout(cw, rh, m);
        },
        PropertyFieldKind::Float, 1.0, kNoMaxLimit },
    { PropertyID::TextHeight, UITextID::PropTextHeight,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DTableRecordCPU*>(o)->textHeightCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DTableRecordCPU*>(o)->textHeightCU = static_cast<float>(v); },
        PropertyFieldKind::Float, kMinPositive, kNoMaxLimit },
    { PropertyID::TableHeaderRows, UITextID::PropHeaderRows,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DTableRecordCPU*>(o)->headerRowCount); },
        [](META_DATA* o, double v) {
            auto* t = static_cast<Cad2DTableRecordCPU*>(o);
            t->headerRowCount = static_cast<uint8_t>(std::clamp(v, 0.0, static_cast<double>(t->rowCount)));
        },
        PropertyFieldKind::Uint, 0.0, 10.0 },
    { PropertyID::TableActiveRow, UITextID::PropActiveRow,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DTableRecordCPU*>(o)->activeEditRow); },
        [](META_DATA* o, double v) {
            auto* t = static_cast<Cad2DTableRecordCPU*>(o);
            t->activeEditRow = static_cast<uint16_t>(std::clamp(v, 0.0, static_cast<double>(t->rowCount > 0 ? t->rowCount - 1 : 0)));
        },
        PropertyFieldKind::Uint, 0.0, 199.0 },
    { PropertyID::TableActiveCol, UITextID::PropActiveCol,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DTableRecordCPU*>(o)->activeEditCol); },
        [](META_DATA* o, double v) {
            auto* t = static_cast<Cad2DTableRecordCPU*>(o);
            t->activeEditCol = static_cast<uint16_t>(std::clamp(v, 0.0, static_cast<double>(t->colCount > 0 ? t->colCount - 1 : 0)));
        },
        PropertyFieldKind::Uint, 0.0, 63.0 },
    { PropertyID::TableCellText, UITextID::PropCellText, nullptr, nullptr,
        PropertyFieldKind::Utf8String, kNoMinLimit, kNoMaxLimit, nullptr, 0,
        [](const META_DATA* o, std::string& out) {
            const auto* t = static_cast<const Cad2DTableRecordCPU*>(o);
            const uint32_t idx = static_cast<uint32_t>(t->activeEditRow) * t->colCount + t->activeEditCol;
            out.assign(t->cellsBlob.cellView(idx));
        },
        [](META_DATA* o, std::string_view v) {
            auto* t = static_cast<Cad2DTableRecordCPU*>(o);
            std::vector<std::string> cells;
            t->cellsBlob.unpack(cells);
            const size_t total = static_cast<size_t>(t->rowCount) * t->colCount;
            if (cells.size() < total) cells.resize(total);
            const size_t idx = static_cast<size_t>(t->activeEditRow) * t->colCount + t->activeEditCol;
            if (idx < cells.size()) {
                cells[idx].assign(v.data(), v.size());
                t->setCells(cells);
            }
        } },
    CAD2D_STROKED_STYLE_FIELDS(Cad2DTableRecordCPU),
};

const PropertyFieldDescriptor kArray2DFields[] = {
    { PropertyID::ArrayKind, UITextID::PropArrayKind,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<uint32_t>(static_cast<const Cad2DArrayRecordCPU*>(o)->arrayKind)); },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->arrayKind = ReadArrayKind(static_cast<uint32_t>(v)); },
        PropertyFieldKind::Enum, 0.0, 1.0, kArrayKindOptions, static_cast<uint8_t>(std::size(kArrayKindOptions)) },
    { PropertyID::ArrayRows, UITextID::PropRows,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DArrayRecordCPU*>(o)->rows); },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->rows = static_cast<uint32_t>(std::clamp(v, 1.0, 200.0)); },
        PropertyFieldKind::Uint, 1.0, 200.0 },
    { PropertyID::ArrayCols, UITextID::PropCols,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DArrayRecordCPU*>(o)->cols); },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->cols = static_cast<uint32_t>(std::clamp(v, 1.0, 200.0)); },
        PropertyFieldKind::Uint, 1.0, 200.0 },
    { PropertyID::ArraySpacingX, UITextID::PropSpacingX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->spacingXCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->spacingXCU = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::ArraySpacingY, UITextID::PropSpacingY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->spacingYCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->spacingYCU = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::ArrayAngle, UITextID::PropPatternAngle,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->angleDeg; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->angleDeg = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::ArrayPolarCount, UITextID::PropPolarCount,
        [](const META_DATA* o) -> double { return static_cast<double>(static_cast<const Cad2DArrayRecordCPU*>(o)->polarCount); },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->polarCount = static_cast<uint32_t>(std::clamp(v, 1.0, 360.0)); },
        PropertyFieldKind::Uint, 1.0, 360.0 },
    { PropertyID::ArrayPolarTotalAngle, UITextID::PropTotalAngle,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->polarTotalAngleDeg; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->polarTotalAngleDeg = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::ArrayPolarStepAngle, UITextID::PropStepAngle,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->polarStepAngleDeg; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->polarStepAngleDeg = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::ArrayPolarUseStep, UITextID::PropUseStepAngle,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->polarUseStepAngle != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->polarUseStepAngle = v != 0.0 ? 1u : 0u; },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    { PropertyID::ArrayPolarRotateItems, UITextID::PropRotateItems,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->polarRotateItems != 0 ? 1.0 : 0.0; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->polarRotateItems = v != 0.0 ? 1u : 0u; },
        PropertyFieldKind::Bool, 0.0, 1.0 },
    { PropertyID::CenterX, UITextID::PropCenterX,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->polarCenterXCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->polarCenterXCU = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
    { PropertyID::CenterY, UITextID::PropCenterY,
        [](const META_DATA* o) -> double { return static_cast<const Cad2DArrayRecordCPU*>(o)->polarCenterYCU; },
        [](META_DATA* o, double v) { static_cast<Cad2DArrayRecordCPU*>(o)->polarCenterYCU = v; },
        PropertyFieldKind::Real, kNoMinLimit, kNoMaxLimit },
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
    ObjectType::Rectangle2D, kRectangle2DFields, static_cast<uint8_t>(std::size(kRectangle2DFields)), CrossRectangle2D, { 0, 0 }, 0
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
extern const PropertyTypeDescriptor kHatch2DPropertyTable = {
    ObjectType::Hatch2D, kHatch2DFields, static_cast<uint8_t>(std::size(kHatch2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kNurbs2DPropertyTable = {
    ObjectType::Nurbs2D, kNurbs2DFields, static_cast<uint8_t>(std::size(kNurbs2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kGrid2DPropertyTable = {
    ObjectType::Grid2D, kGrid2DFields, static_cast<uint8_t>(std::size(kGrid2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kRevCloud2DPropertyTable = {
    ObjectType::RevCloud2D, kRevCloud2DFields, static_cast<uint8_t>(std::size(kRevCloud2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kTable2DPropertyTable = {
    ObjectType::Table2D, kTable2DFields, static_cast<uint8_t>(std::size(kTable2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kParagraph2DPropertyTable = {
    ObjectType::Paragraph2D, kParagraph2DFields, static_cast<uint8_t>(std::size(kParagraph2DFields)), nullptr, { 0, 0 }, 0
};
extern const PropertyTypeDescriptor kArray2DPropertyTable = {
    ObjectType::Array2D, kArray2DFields, static_cast<uint8_t>(std::size(kArray2DFields)), nullptr, { 0, 0 }, 0
};
