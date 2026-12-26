// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <string_view>
#include <utility>

#include "CommonNamedNumbers.h"
#include "GPUPlatformSelector.h"
#include "colors.h"
#include "ExtensionCommunications.h"
#include "PropertyPane.h"
#include "RenderPage2D.h"
#include "Snap.h"
#include "UserInterface.h"
#include "डेटा-सामान्य-2D.h"

#include "विश्वकर्मा.h"
#include "ID.h"
#include "..\build\NotoSansMSDF_Compiled.h"

extern शंकर gpu;

namespace {
std::mutex gCad2DCopyQueueMutex;
std::queue<CommandToCopyThread2D> gCad2DCopyQueue;
constexpr uint32_t kDefaultPolygonLineSegmentCount = 4;
constexpr uint32_t kMinPolygonLineSegmentCount = 3;
constexpr uint32_t kMaxPolygonLineSegmentCount = 16;
constexpr double kDefaultPolygonRotationDegrees = 45.0;
constexpr double kMinPolygonRadiusCU = 1.0e-9;
constexpr double kMinCurveRadiusCU = 1.0e-9;
constexpr float kDefaultTextHeightCU = 9.0f;
constexpr uint32_t kCad2DSelectedColorABGR = 0xFFA6260Du; // Matches Shader2D_Line/CurveVertex.
constexpr double kDegreesToRadians = 3.14159265358979323846 / 180.0;
constexpr uint32_t kCurveTypeCircle = 0;
constexpr uint32_t kCurveTypeEllipse = 1;
constexpr uint32_t kCurveTypeArc = 2;
constexpr uint32_t kLineWeightModePointX1 = 10u; // Shader2D_LineVertex screen-space 'X' diagonal \.
constexpr uint32_t kLineWeightModePointX2 = 11u; // Shader2D_LineVertex screen-space 'X' diagonal /.

/* ---- Parametric GPU record converters (engineering thread) ------------------------------------
Lines, polylines, polygons -> 32-byte Cad2DLineGPURecord (start/end endpoints; expanded on GPU).
Circles, ellipses, arcs    -> 64-byte Cad2DCurveGPURecord (analytic parameters; evaluated on GPU).
Text                       -> 24-byte Cad2DTextVertex MSDF glyph quads (read-only glyphLookup). */

uint32_t ClampedPolygonLineSegmentCount(uint32_t lineSegmentCount) {
    return std::clamp(lineSegmentCount, kMinPolygonLineSegmentCount, kMaxPolygonLineSegmentCount);
}

Cad2DLineGPURecord ToGpuLineRecord(double x1, double y1, double x2, double y2,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR) {
    Cad2DLineGPURecord gpuLine{};
    gpuLine.x1 = static_cast<float>(x1);
    gpuLine.y1 = static_cast<float>(y1);
    gpuLine.x2 = static_cast<float>(x2);
    gpuLine.y2 = static_cast<float>(y2);
    gpuLine.lineWeight = lineWeight;
    gpuLine.lineWeightMode = static_cast<uint32_t>(mode);
    gpuLine.colorABGR = colorABGR;
    return gpuLine;
}

Cad2DLineGPURecord ToGpuLineRecord(const Cad2DLineRecordCPU& line) {
    return ToGpuLineRecord(line.x1, line.y1, line.x2, line.y2,
        line.lineWeight, line.lineWeightMode, line.colorABGR);
}

void AppendPolylineLineRecords(const Cad2DPoint2D* pts, uint32_t count,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    if (!pts || count < 2) return;
    gpuLines.reserve(gpuLines.size() + count - 1);
    for (uint32_t i = 1; i < count; ++i) {
        gpuLines.push_back(ToGpuLineRecord(pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y,
            lineWeight, mode, colorABGR));
    }
}

void AppendPolylineLineRecords(const Cad2DPolylineRecordCPU& polyline,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    AppendPolylineLineRecords(polyline.points.data(), polyline.points.count(),
        polyline.lineWeight, polyline.lineWeightMode, polyline.colorABGR, gpuLines);
}

void AppendPolygonLineRecords(double centerX, double centerY, double radius,
    uint32_t rawSegmentCount, double rotationDegrees,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    if (radius <= 0.0) return;
    const uint32_t lineSegmentCount = ClampedPolygonLineSegmentCount(rawSegmentCount);
    const double angleStep = 360.0 / static_cast<double>(lineSegmentCount);
    for (uint32_t i = 0; i < lineSegmentCount; ++i) {
        const double angle0 = (rotationDegrees + angleStep * static_cast<double>(i)) * kDegreesToRadians;
        const double angle1 = (rotationDegrees + angleStep * static_cast<double>((i + 1) % lineSegmentCount)) *
            kDegreesToRadians;
        gpuLines.push_back(ToGpuLineRecord(
            centerX + std::sin(angle0) * radius, centerY + std::cos(angle0) * radius,
            centerX + std::sin(angle1) * radius, centerY + std::cos(angle1) * radius,
            lineWeight, mode, colorABGR));
    }
}

void AppendPolygonLineRecords(const Cad2DPolygonRecordCPU& polygon,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    AppendPolygonLineRecords(polygon.centerX, polygon.centerY, polygon.radius,
        polygon.lineSegmentCount, polygon.rotationDegrees,
        polygon.lineWeight, polygon.lineWeightMode, polygon.colorABGR, gpuLines);
}

void ComputeRectangle2DCorners(double centerX, double centerY, double width, double height,
    double rotationRadians, Cad2DDouble2 out[4]) {
    const double hw = width * 0.5;
    const double hh = height * 0.5;
    const double c = std::cos(rotationRadians);
    const double s = std::sin(rotationRadians);
    auto xf = [&](double lx, double ly) -> Cad2DDouble2 {
        return { centerX + lx * c - ly * s, centerY + lx * s + ly * c };
    };
    out[0] = xf(-hw, -hh);
    out[1] = xf( hw, -hh);
    out[2] = xf( hw,  hh);
    out[3] = xf(-hw,  hh);
}

void AppendRectangleLineRecords(double centerX, double centerY, double width, double height,
    double rotationRadians, float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    if (width <= 0.0 || height <= 0.0) return;
    Cad2DDouble2 corners[4]{};
    ComputeRectangle2DCorners(centerX, centerY, width, height, rotationRadians, corners);
    gpuLines.reserve(gpuLines.size() + 4);
    for (int i = 0; i < 4; ++i) {
        const Cad2DDouble2& a = corners[i];
        const Cad2DDouble2& b = corners[(i + 1) & 3];
        gpuLines.push_back(ToGpuLineRecord(a.x, a.y, b.x, b.y, lineWeight, mode, colorABGR));
    }
}

void AppendRectangleLineRecords(const Cad2DRectangleRecordCPU& rect,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    AppendRectangleLineRecords(rect.centerX, rect.centerY, rect.width, rect.height,
        rect.rotationRadians, rect.lineWeight, rect.lineWeightMode, rect.colorABGR, gpuLines);
}

void AppendPointLineRecords(double x, double y, float sizePx, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    Cad2DLineGPURecord d1{};
    d1.x1 = static_cast<float>(x); d1.y1 = static_cast<float>(y);
    d1.x2 = d1.x1;                 d1.y2 = d1.y1;
    d1.lineWeight = sizePx;
    d1.lineWeightMode = kLineWeightModePointX1;
    d1.colorABGR = colorABGR;
    Cad2DLineGPURecord d2 = d1;
    d2.lineWeightMode = kLineWeightModePointX2;
    gpuLines.push_back(d1);
    gpuLines.push_back(d2);
}

void AppendPointLineRecords(const Cad2DPointRecordCPU& pt,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    AppendPointLineRecords(pt.x, pt.y, pt.sizePx, pt.colorABGR, gpuLines);
}

Cad2DCurveGPURecord ToGpuCircleRecord(double centerX, double centerY, double radius,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR) {
    Cad2DCurveGPURecord gpuCurve{};
    gpuCurve.centerX = static_cast<float>(centerX);
    gpuCurve.centerY = static_cast<float>(centerY);
    gpuCurve.radiusX = static_cast<float>(radius);
    gpuCurve.radiusY = static_cast<float>(radius);
    gpuCurve.startX = gpuCurve.centerX + gpuCurve.radiusX;
    gpuCurve.startY = gpuCurve.centerY;
    gpuCurve.endX = gpuCurve.startX;
    gpuCurve.endY = gpuCurve.startY;
    gpuCurve.lineWeight = lineWeight;
    gpuCurve.lineWeightMode = static_cast<uint32_t>(mode);
    gpuCurve.colorABGR = colorABGR;
    gpuCurve.curveType = kCurveTypeCircle;
    return gpuCurve;
}

Cad2DCurveGPURecord ToGpuCircleRecord(const Cad2DCircleRecordCPU& circle) {
    return ToGpuCircleRecord(circle.centerX, circle.centerY, circle.radius,
        circle.lineWeight, circle.lineWeightMode, circle.colorABGR);
}

Cad2DCurveGPURecord ToGpuEllipseRecord(double centerX, double centerY,
    double radiusX, double radiusY, double rotationRadians,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR) {
    Cad2DCurveGPURecord gpuCurve{};
    gpuCurve.centerX = static_cast<float>(centerX);
    gpuCurve.centerY = static_cast<float>(centerY);
    gpuCurve.radiusX = static_cast<float>(radiusX);
    gpuCurve.radiusY = static_cast<float>(radiusY);
    gpuCurve.startX = gpuCurve.centerX + gpuCurve.radiusX;
    gpuCurve.startY = gpuCurve.centerY;
    gpuCurve.endX = gpuCurve.startX;
    gpuCurve.endY = gpuCurve.startY;
    gpuCurve.lineWeight = lineWeight;
    gpuCurve.lineWeightMode = static_cast<uint32_t>(mode);
    gpuCurve.colorABGR = colorABGR;
    gpuCurve.curveType = kCurveTypeEllipse;
    gpuCurve.rotationRadians = static_cast<float>(rotationRadians);
    return gpuCurve;
}

Cad2DCurveGPURecord ToGpuEllipseRecord(const Cad2DEllipseRecordCPU& ellipse) {
    return ToGpuEllipseRecord(ellipse.centerX, ellipse.centerY,
        ellipse.radiusX, ellipse.radiusY, ellipse.rotationRadians,
        ellipse.lineWeight, ellipse.lineWeightMode, ellipse.colorABGR);
}

Cad2DCurveGPURecord ToGpuArcRecord(double centerX, double centerY,
    double radiusX, double radiusY, double rotationRadians,
    double startX, double startY, double endX, double endY,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR) {
    Cad2DCurveGPURecord gpuCurve{};
    gpuCurve.centerX = static_cast<float>(centerX);
    gpuCurve.centerY = static_cast<float>(centerY);
    gpuCurve.radiusX = static_cast<float>(radiusX);
    gpuCurve.radiusY = static_cast<float>(radiusY);
    gpuCurve.startX = static_cast<float>(startX);
    gpuCurve.startY = static_cast<float>(startY);
    gpuCurve.endX = static_cast<float>(endX);
    gpuCurve.endY = static_cast<float>(endY);
    gpuCurve.lineWeight = lineWeight;
    gpuCurve.lineWeightMode = static_cast<uint32_t>(mode);
    gpuCurve.colorABGR = colorABGR;
    gpuCurve.curveType = kCurveTypeArc;
    gpuCurve.rotationRadians = static_cast<float>(rotationRadians);
    return gpuCurve;
}

Cad2DCurveGPURecord ToGpuArcRecord(const Cad2DArcRecordCPU& arc) {
    return ToGpuArcRecord(arc.centerX, arc.centerY, arc.radiusX, arc.radiusY,
        arc.rotationRadians, arc.startX, arc.startY, arc.endX, arc.endY,
        arc.lineWeight, arc.lineWeightMode, arc.colorABGR);
}

struct PendingGlyphQuad {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
    uint32_t colorABGR = 0xFF000000u;
};

void AppendTextGeometry(double originXCU, double originYCU, float textHeightCU,
    float rotationRadians, uint32_t colorABGR, uint64_t font,
    Cad2DTextJustification justification, float xOffsetCU, float yOffsetCU,
    std::string_view textView,
    std::vector<Cad2DTextVertex>& vertices, std::vector<uint32_t>& indices) {
    if (textView.empty() || textHeightCU <= 0.0f || font != 0) return;

    const float scale = textHeightCU / NotoSansMSDF_Size;
    std::vector<PendingGlyphQuad> quads;
    quads.reserve(textView.size());

    float cursorX = 0.0f;
    float minX = FLT_MAX, minY = FLT_MAX, maxX = -FLT_MAX, maxY = -FLT_MAX;
    for (unsigned char c : textView) {
        if (c > 0x7F) continue;
        const auto glyphIt = glyphLookup.find(static_cast<char32_t>(c));
        if (glyphIt == glyphLookup.end()) continue;

        const Glyph& glyph = glyphIt->second;
        if (glyph.width <= 0 || glyph.height <= 0) {
            cursorX += static_cast<float>(glyph.advanceX) * scale;
            continue;
        }

        const float x0 = cursorX + static_cast<float>(glyph.bearingX) * scale;
        const float topDown = -static_cast<float>(glyph.bearingY) * scale;
        const float bottomDown = topDown + static_cast<float>(glyph.height) * scale;
        const float x1 = x0 + static_cast<float>(glyph.width) * scale;
        const float y0 = -bottomDown;
        const float y1 = -topDown;

        quads.push_back({ x0, y0, x1, y1, glyph.uvMinX, glyph.uvMinY,
            glyph.uvMaxX, glyph.uvMaxY, colorABGR });

        minX = (std::min)(minX, x0);
        minY = (std::min)(minY, y0);
        maxX = (std::max)(maxX, x1);
        maxY = (std::max)(maxY, y1);
        cursorX += static_cast<float>(glyph.advanceX) * scale;
    }

    if (quads.empty()) return;

    float alignX = 0.0f, alignY = 0.0f;
    switch (justification) {
    case Cad2DTextJustification::TopLeft:
    case Cad2DTextJustification::MiddleLeft:
    case Cad2DTextJustification::BottomLeft:
        alignX = -minX; break;
    case Cad2DTextJustification::TopMiddle:
    case Cad2DTextJustification::Center:
    case Cad2DTextJustification::BottomCenter:
        alignX = -(minX + maxX) * 0.5f; break;
    case Cad2DTextJustification::TopRight:
    case Cad2DTextJustification::MiddleRight:
    case Cad2DTextJustification::BottomRight:
        alignX = -maxX; break;
    }
    switch (justification) {
    case Cad2DTextJustification::TopLeft:
    case Cad2DTextJustification::TopMiddle:
    case Cad2DTextJustification::TopRight:
        alignY = -maxY; break;
    case Cad2DTextJustification::MiddleLeft:
    case Cad2DTextJustification::Center:
    case Cad2DTextJustification::MiddleRight:
        alignY = -(minY + maxY) * 0.5f; break;
    case Cad2DTextJustification::BottomLeft:
    case Cad2DTextJustification::BottomCenter:
    case Cad2DTextJustification::BottomRight:
        alignY = -minY; break;
    }

    const float cosA = std::cos(rotationRadians);
    const float sinA = std::sin(rotationRadians);
    const float ox = static_cast<float>(originXCU) + xOffsetCU;
    const float oy = static_cast<float>(originYCU) + yOffsetCU;

    auto transformPoint = [&](float localX, float localY) -> Cad2DFloat2 {
        localX += alignX;
        localY += alignY;
        return {
            ox + localX * cosA - localY * sinA,
            oy + localX * sinA + localY * cosA
        };
    };

    for (const PendingGlyphQuad& quad : quads) {
        const uint32_t baseVertex = static_cast<uint32_t>(vertices.size());
        const Cad2DFloat2 p0 = transformPoint(quad.x0, quad.y0);
        const Cad2DFloat2 p1 = transformPoint(quad.x1, quad.y0);
        const Cad2DFloat2 p2 = transformPoint(quad.x1, quad.y1);
        const Cad2DFloat2 p3 = transformPoint(quad.x0, quad.y1);

        vertices.push_back({ p0.x, p0.y, quad.u0, quad.v1, quad.colorABGR, UI_ENGLISH_ATLAS_SLOT });
        vertices.push_back({ p1.x, p1.y, quad.u1, quad.v1, quad.colorABGR, UI_ENGLISH_ATLAS_SLOT });
        vertices.push_back({ p2.x, p2.y, quad.u1, quad.v0, quad.colorABGR, UI_ENGLISH_ATLAS_SLOT });
        vertices.push_back({ p3.x, p3.y, quad.u0, quad.v0, quad.colorABGR, UI_ENGLISH_ATLAS_SLOT });

        indices.push_back(baseVertex + 0);
        indices.push_back(baseVertex + 1);
        indices.push_back(baseVertex + 2);
        indices.push_back(baseVertex + 0);
        indices.push_back(baseVertex + 2);
        indices.push_back(baseVertex + 3);
    }
}

// Computes the aligned local-space bounding box of a text string matching AppendTextGeometry.
// Returns true when glyph bounds were computed; falls back to an approximate box when empty.
bool ComputeText2DAlignedLocalBounds(std::string_view textView, float textHeightCU, uint64_t font,
    Cad2DTextJustification justification,
    float& outMinX, float& outMinY, float& outMaxX, float& outMaxY) {
    outMinX = outMinY = outMaxX = outMaxY = 0.0f;
    if (textHeightCU <= 0.0f || font != 0) return false;

    const float scale = textHeightCU / NotoSansMSDF_Size;
    float cursorX = 0.0f;
    float minX = FLT_MAX, minY = FLT_MAX, maxX = -FLT_MAX, maxY = -FLT_MAX;
    bool hasGlyph = false;
    for (unsigned char c : textView) {
        if (c > 0x7F) continue;
        const auto glyphIt = glyphLookup.find(static_cast<char32_t>(c));
        if (glyphIt == glyphLookup.end()) continue;
        const Glyph& glyph = glyphIt->second;
        if (glyph.width <= 0 || glyph.height <= 0) {
            cursorX += static_cast<float>(glyph.advanceX) * scale;
            continue;
        }
        const float x0 = cursorX + static_cast<float>(glyph.bearingX) * scale;
        const float topDown = -static_cast<float>(glyph.bearingY) * scale;
        const float bottomDown = topDown + static_cast<float>(glyph.height) * scale;
        const float x1 = x0 + static_cast<float>(glyph.width) * scale;
        const float y0 = -bottomDown;
        const float y1 = -topDown;
        minX = (std::min)(minX, x0);
        minY = (std::min)(minY, y0);
        maxX = (std::max)(maxX, x1);
        maxY = (std::max)(maxY, y1);
        cursorX += static_cast<float>(glyph.advanceX) * scale;
        hasGlyph = true;
    }

    if (!hasGlyph) {
        const float fallbackW = textHeightCU * 0.6f * static_cast<float>((std::max)(textView.size(), size_t{ 1 }));
        minX = 0.0f; minY = 0.0f; maxX = fallbackW; maxY = textHeightCU;
    }

    float alignX = 0.0f, alignY = 0.0f;
    switch (justification) {
    case Cad2DTextJustification::TopLeft:
    case Cad2DTextJustification::MiddleLeft:
    case Cad2DTextJustification::BottomLeft:
        alignX = -minX; break;
    case Cad2DTextJustification::TopMiddle:
    case Cad2DTextJustification::Center:
    case Cad2DTextJustification::BottomCenter:
        alignX = -(minX + maxX) * 0.5f; break;
    case Cad2DTextJustification::TopRight:
    case Cad2DTextJustification::MiddleRight:
    case Cad2DTextJustification::BottomRight:
        alignX = -maxX; break;
    }
    switch (justification) {
    case Cad2DTextJustification::TopLeft:
    case Cad2DTextJustification::TopMiddle:
    case Cad2DTextJustification::TopRight:
        alignY = -maxY; break;
    case Cad2DTextJustification::MiddleLeft:
    case Cad2DTextJustification::Center:
    case Cad2DTextJustification::MiddleRight:
        alignY = -(minY + maxY) * 0.5f; break;
    case Cad2DTextJustification::BottomLeft:
    case Cad2DTextJustification::BottomCenter:
    case Cad2DTextJustification::BottomRight:
        alignY = -minY; break;
    }

    outMinX = minX + alignX;
    outMaxX = maxX + alignX;
    outMinY = minY + alignY;
    outMaxY = maxY + alignY;
    return true;
}

void ComputeText2DObb(const Cad2DTextRecordCPU& text,
    double& outOx, double& outOy, double& outCosA, double& outSinA,
    double& outMinX, double& outMinY, double& outMaxX, double& outMaxY) {
    outOx = text.x + static_cast<double>(text.xOffsetCU);
    outOy = text.y + static_cast<double>(text.yOffsetCU);
    outCosA = std::cos(static_cast<double>(text.rotationRadians));
    outSinA = std::sin(static_cast<double>(text.rotationRadians));
    float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
    if (ComputeText2DAlignedLocalBounds(text.text.view(), text.textHeightCU, text.font,
            text.justification, minX, minY, maxX, maxY)) {
        outMinX = static_cast<double>(minX);
        outMinY = static_cast<double>(minY);
        outMaxX = static_cast<double>(maxX);
        outMaxY = static_cast<double>(maxY);
    } else {
        const double h = (std::max)(static_cast<double>(text.textHeightCU), 1.0);
        outMinX = 0.0; outMinY = 0.0; outMaxX = h; outMaxY = h;
    }
}

void ComputeText2DCorners(const Cad2DTextRecordCPU& text, Cad2DDouble2 outCorners[4]) {
    double ox = 0.0, oy = 0.0, cosA = 1.0, sinA = 0.0;
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    ComputeText2DObb(text, ox, oy, cosA, sinA, minX, minY, maxX, maxY);
    auto xf = [&](double lx, double ly) -> Cad2DDouble2 {
        return { ox + lx * cosA - ly * sinA, oy + lx * sinA + ly * cosA };
    };
    outCorners[0] = xf(minX, minY);
    outCorners[1] = xf(maxX, minY);
    outCorners[2] = xf(maxX, maxY);
    outCorners[3] = xf(minX, maxY);
}

void AppendTextRecordGeometry(const Cad2DTextRecordCPU& text,
    std::vector<Cad2DTextVertex>& vertices, std::vector<uint32_t>& indices,
    uint32_t colorOverride = 0, bool useColorOverride = false) {
    AppendTextGeometry(text.x, text.y, text.textHeightCU, text.rotationRadians,
        useColorOverride ? colorOverride : text.colorABGR,
        text.font, text.justification, text.xOffsetCU, text.yOffsetCU, text.text.view(),
        vertices, indices);
}

// Builds a pure GPU command from an arena-resident 2D object. Returns false when nothing should be
// emitted (virtual asset containers, container == 0, or newly created degenerate/deleted geometry).
bool BuildGpuCommandFor2DObject(uint64_t tabID, VishwakarmaStorage::ObjectType type,
    const META_DATA* object, bool isModify, CommandToCopyThread2D& out) {
    if (!object || object->memoryIDContainer == 0) return false;
    out = CommandToCopyThread2D{};
    out.id = object->memoryID;
    out.tabID = tabID;
    out.containerMemoryId = object->memoryIDContainer;

    if (object->isDeleted) {
        if (!isModify) return false;
        out.type = CommandToCopyThread2DType::HideObject;
        return true;
    }

    switch (type) {
    case VishwakarmaStorage::ObjectType::Line2D: {
        const auto& r = *static_cast<const Cad2DLineRecordCPU*>(object);
#ifdef _DEBUG
        if (std::abs(r.x1) > 1.0e8 || std::abs(r.y1) > 1.0e8 ||
            std::abs(r.x2) > 1.0e8 || std::abs(r.y2) > 1.0e8) {
            std::cout << "[cad2d][dbg] OUTLIER AT ENQUEUE line objectId=" << r.memoryID
                      << " container=" << r.memoryIDContainer << " (" << r.x1 << ", " << r.y1
                      << ") -> (" << r.x2 << ", " << r.y2 << ")" << std::endl;
        }
#endif
        out.type = CommandToCopyThread2DType::UpsertLine;
        out.line = ToGpuLineRecord(r);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Polyline2D: {
        const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(object);
        AppendPolylineLineRecords(r, out.multiLines);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Polygon2D: {
        const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(object);
        AppendPolygonLineRecords(r, out.multiLines);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Rectangle2D: {
        const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(object);
        AppendRectangleLineRecords(r, out.multiLines);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Point2D: {
        const auto& r = *static_cast<const Cad2DPointRecordCPU*>(object);
        AppendPointLineRecords(r, out.multiLines);
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Circle2D: {
        const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(object);
        if (r.radius <= 0.0) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertCurve;
        out.curve = ToGpuCircleRecord(r);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Ellipse2D: {
        const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(object);
        if (r.radiusX <= 0.0 || r.radiusY <= 0.0) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertCurve;
        out.curve = ToGpuEllipseRecord(r);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Arc2D: {
        const auto& r = *static_cast<const Cad2DArcRecordCPU*>(object);
        if (r.radiusX <= 0.0 || r.radiusY <= 0.0) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertCurve;
        out.curve = ToGpuArcRecord(r);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Text2D: {
        const auto& r = *static_cast<const Cad2DTextRecordCPU*>(object);
        AppendTextRecordGeometry(r, out.textVertices, out.textIndices);
        if (out.textIndices.empty()) return false;
        out.type = CommandToCopyThread2DType::AppendText;
        return true;
    }
    default:
        return false; // Asset definitions / inserts never reach the GPU.
    }
}

/* ---- Lock-free RCU live preview helpers (engineering thread only) -----------------------------
Reclaims retired Cad2DPreviewGpu buffers whose retireFence <= live safe render fence into
freePreviews so steady-state mouse moves perform zero heap allocations and zero mutex locks. */
Cad2DPreviewGpu* Cad2DAcquirePreviewBuffer(TabCad2DStorage& storage) {
    uint64_t safeFence = 0;
    if (QuerySafeRenderRetireFence(safeFence)) {
        size_t write = 0;
        for (size_t i = 0; i < storage.retiredPreviews.size(); ++i) {
            if (storage.retiredPreviews[i].retireFence <= safeFence) {
                storage.freePreviews.push_back(storage.retiredPreviews[i].preview);
            } else {
                storage.retiredPreviews[write++] = storage.retiredPreviews[i];
            }
        }
        storage.retiredPreviews.resize(write);
    }

    Cad2DPreviewGpu* buf = nullptr;
    if (!storage.freePreviews.empty()) {
        buf = storage.freePreviews.back();
        storage.freePreviews.pop_back();
    } else {
        buf = new Cad2DPreviewGpu();
    }
    buf->Clear();
    return buf;
}

void Cad2DPublishPreviewBuffer(TabCad2DStorage& storage, Cad2DPreviewGpu* next) {
    Cad2DPreviewGpu* old = storage.activePreview.exchange(next, std::memory_order_acq_rel);
    if (old) {
        // Render threads read activePreview BEFORE calling gpu.renderFenceValue.fetch_add(1),
        // so adding max(1, currentMonitorCount) guarantees every monitor completes a full frame
        // started strictly after this exchange before `old` can be recycled.
        const uint64_t margin = static_cast<uint64_t>((std::max)(1, gpu.currentMonitorCount));
        storage.retiredPreviews.push_back({
            old, gpu.renderFenceValue.load(std::memory_order_acquire) + margin
        });
    }
}

/* Takes the in-progress preview off the screen. Every path that disarms a tool goes through here,
because a rubber band still hanging in the drawing after ESC is a promise about a click that will
never happen. */
void Cad2DClearPreview(TabCad2DStorage& storage) {
    Cad2DPublishPreviewBuffer(storage, nullptr);
}

// Option A (undo-redo.md §4): multi-click Polyline2D and keystroke Text2D upsert live while
// drafting, and commit as 1 insert transaction when the user finishes the tool (ESC, Enter,
// clicking a new text anchor, or switching tools).
void CommitPendingTextDraft(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    TabCad2DStorage& storage = *tab.cad2d;
    uint64_t textId = 0;
    {
        std::lock_guard<std::mutex> lock(storage.toolDraftMutex);
        textId = storage.textCreationObjectId;
        storage.textCreationObjectId = 0;
        storage.textCreationDraft.clear();
    }
    if (textId == 0) return;

    ResolvedObject res = FindGeometryObject2D(tab, textId);
    if (!res || !res.object || res.object->isDeleted ||
        res.objectType != VishwakarmaStorage::ObjectType::Text2D) {
        return;
    }
    auto* text = static_cast<Cad2DTextRecordCPU*>(res.object);
    if (text->text.empty()) {
        // User backspaced all characters — silently hide empty draft without logging an undo entry.
        if (tab.storageObjectsMutex) {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            text->isDeleted = true;
        } else {
            text->isDeleted = true;
        }
        if (text->memoryIDContainer != 0) {
            Cad2DRebuildContainerTextForGpu(tab, text->memoryIDContainer);
        }
        return;
    }

    TransactionBegin(tab, Commands::CREATE_TEXT, TransactionKind::UserEdit);
    RecordObjectChange(tab, textId, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Text2D);
    TransactionCommit(tab);
}

void CommitPendingPolylineDraft(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    TabCad2DStorage& storage = *tab.cad2d;
    uint64_t polyId = 0;
    {
        std::lock_guard<std::mutex> lock(storage.toolDraftMutex);
        polyId = storage.polylineCreationObjectId;
        storage.polylineCreationObjectId = 0;
        storage.polylineCreationPoints.clear();
    }
    if (polyId == 0) return;

    ResolvedObject res = FindGeometryObject2D(tab, polyId);
    if (!res || !res.object || res.object->isDeleted ||
        res.objectType != VishwakarmaStorage::ObjectType::Polyline2D) {
        return;
    }

    TransactionBegin(tab, Commands::CREATE_POLYLINE, TransactionKind::UserEdit);
    RecordObjectChange(tab, polyId, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Polyline2D);
    TransactionCommit(tab);
}

void ClearLineCreationState(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    CommitPendingPolylineDraft(tab);
    CommitPendingTextDraft(tab);
    TabCad2DStorage& storage = *tab.cad2d;
    Cad2DClearPreview(storage);
    storage.lineCreationMode.store(false, std::memory_order_release);
    storage.lineCreationHasPreviousPoint.store(false, std::memory_order_release);
    storage.polylineCreationMode.store(false, std::memory_order_release);
    storage.polygonCreationMode.store(false, std::memory_order_release);
    storage.polygonCreationHasCenter.store(false, std::memory_order_release);
    storage.polygonCreationCenterXCU.store(0.0, std::memory_order_release);
    storage.polygonCreationCenterYCU.store(0.0, std::memory_order_release);
    storage.rectangleCreationMode.store(false, std::memory_order_release);
    storage.rectangleCreationHasFirstCorner.store(false, std::memory_order_release);
    storage.rectangleCreationFirstXCU.store(0.0, std::memory_order_release);
    storage.rectangleCreationFirstYCU.store(0.0, std::memory_order_release);
    storage.pointCreationMode.store(false, std::memory_order_release);
    storage.trimMode.store(false, std::memory_order_release);
    storage.extendMode.store(false, std::memory_order_release);
    storage.trimExtendBoundaryIds.clear();
    storage.circleCreationMode.store(false, std::memory_order_release);
    storage.circleCreationHasCenter.store(false, std::memory_order_release);
    storage.circleCreationCenterXCU.store(0.0, std::memory_order_release);
    storage.circleCreationCenterYCU.store(0.0, std::memory_order_release);
    storage.ellipseCreationMode.store(false, std::memory_order_release);
    storage.ellipseCreationStep.store(0, std::memory_order_release);
    storage.ellipseCreationCenterXCU.store(0.0, std::memory_order_release);
    storage.ellipseCreationCenterYCU.store(0.0, std::memory_order_release);
    storage.ellipseCreationRadiusXCU.store(0.0, std::memory_order_release);
    storage.arcCreationMode.store(false, std::memory_order_release);
    storage.arcCreationStep.store(0, std::memory_order_release);
    storage.arcCreationCenterXCU.store(0.0, std::memory_order_release);
    storage.arcCreationCenterYCU.store(0.0, std::memory_order_release);
    storage.arcCreationStartXCU.store(0.0, std::memory_order_release);
    storage.arcCreationStartYCU.store(0.0, std::memory_order_release);
    storage.textCreationMode.store(false, std::memory_order_release);
    storage.textCreationHasAnchor.store(false, std::memory_order_release);
    storage.textCreationXCU.store(0.0, std::memory_order_release);
    storage.textCreationYCU.store(0.0, std::memory_order_release);
    storage.assetInsertMode.store(false, std::memory_order_release);
    storage.transform2DKind.store(0, std::memory_order_release);
    storage.transform2DStep.store(0, std::memory_order_release);
    storage.transform2DP1XCU.store(0.0, std::memory_order_release);
    storage.transform2DP1YCU.store(0.0, std::memory_order_release);
    storage.transform2DP2XCU.store(0.0, std::memory_order_release);
    storage.transform2DP2YCU.store(0.0, std::memory_order_release);
    storage.marqueeActive.store(false, std::memory_order_release);
    storage.marqueePending = false;
}

// The Page2D pan/zoom state for the sub-tab the input currently targets. All input-driven 2D work
// (coordinate mapping, pan, wheel-zoom, zoom-extents/window, selection tolerance) goes through the
// view the user is interacting with; the render / print paths pass their displayed slot instead.
static Cad2DViewState& Cad2DInputView(DATASETTAB& tab) {
    int slot = InputViewSlot(tab);
    if (slot < 0 || slot >= MV_MAX_SUBTABS) slot = 0;
    return tab.viewports[slot].page2DView; // Pan/zoom lives in the Viewport (10M plan Step 6).
}

bool Page2DCoordinateFromInput(DATASETTAB& tab, const ACTION_DETAILS& input,
    double& outXCU, double& outYCU) {
    if (!tab.cad2d) return false;

    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop)) {
        return false;
    }
    if (input.x < 0 || input.x >= viewportWidth ||
        input.y < viewportTop || input.y >= viewportTop + viewportHeight) {
        return false;
    }

    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(
        (double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
        (double)kCad2DZoomMinPixelsPerCU);
    const double centerX = view.centerXCU.load(std::memory_order_acquire);
    const double centerY = view.centerYCU.load(std::memory_order_acquire);
    const double offsetX = (double)input.x - (double)viewportWidth * 0.5;
    const double offsetY = (double)viewportHeight * 0.5 - (double)(input.y - viewportTop);

    outXCU = centerX + offsetX / zoom;
    outYCU = centerY + offsetY / zoom;
    return true;
}

/* The snapped form of the mapping above, and the one every creation / transform tool takes its point
   from, so that a click lands on an exact value instead of on sixteen digits of float noise.

   Selection deliberately keeps calling the raw mapping (snapping.md locked decision 14):
   Cad2DHandleSelectionClick hit-tests with a small tolerance measured from the cursor, and a point
   already pulled onto some object's endpoint would select the wrong object.

   Defined further down, next to the record hit-testing it shares its geometry helpers with. */
static bool Page2DSnappedPointFromInput(DATASETTAB& tab, const ACTION_DETAILS& input,
    double& outXCU, double& outYCU, SnapResult* outResult = nullptr);

/* ---- What the next click would create ---------------------------------------------------------
Each Populate*Creation fills an already-allocated arena record (or temporary geometry preview) so
the committing click and the live preview compute identical geometry without burning MemoryIDs. */

struct PreviewLineParams { double x1, y1, x2, y2; };
struct PreviewPolygonParams { double cx, cy, radius, rotDeg; uint32_t segs; };
struct PreviewCircleParams { double cx, cy, radius; };
struct PreviewEllipseParams { double cx, cy, rx, ry; };
struct PreviewArcParams { double cx, cy, radius, startX, startY, endX, endY; };

bool ComputeLineCreationParams(const TabCad2DStorage& storage, double xCU, double yCU,
    PreviewLineParams& out) {
    if (!storage.lineCreationHasPreviousPoint.load(std::memory_order_acquire)) return false;
    out.x1 = storage.lineCreationPreviousXCU.load(std::memory_order_acquire);
    out.y1 = storage.lineCreationPreviousYCU.load(std::memory_order_acquire);
    out.x2 = xCU;
    out.y2 = yCU;
    return true;
}

bool ComputePolygonCreationParams(const TabCad2DStorage& storage, double xCU, double yCU,
    PreviewPolygonParams& out) {
    if (!storage.polygonCreationHasCenter.load(std::memory_order_acquire)) return false;
    out.cx = storage.polygonCreationCenterXCU.load(std::memory_order_acquire);
    out.cy = storage.polygonCreationCenterYCU.load(std::memory_order_acquire);
    out.radius = std::hypot(xCU - out.cx, yCU - out.cy);
    if (out.radius <= kMinPolygonRadiusCU) return false;
    out.segs = kDefaultPolygonLineSegmentCount;
    out.rotDeg = kDefaultPolygonRotationDegrees;
    return true;
}

bool ComputeCircleCreationParams(const TabCad2DStorage& storage, double xCU, double yCU,
    PreviewCircleParams& out) {
    if (!storage.circleCreationHasCenter.load(std::memory_order_acquire)) return false;
    out.cx = storage.circleCreationCenterXCU.load(std::memory_order_acquire);
    out.cy = storage.circleCreationCenterYCU.load(std::memory_order_acquire);
    out.radius = std::hypot(xCU - out.cx, yCU - out.cy);
    return out.radius > kMinCurveRadiusCU;
}

bool ComputeEllipseCreationParams(const TabCad2DStorage& storage, double xCU, double yCU,
    PreviewEllipseParams& out) {
    if (storage.ellipseCreationStep.load(std::memory_order_acquire) != 2) return false;
    out.cx = storage.ellipseCreationCenterXCU.load(std::memory_order_acquire);
    out.cy = storage.ellipseCreationCenterYCU.load(std::memory_order_acquire);
    out.ry = std::abs(yCU - out.cy);
    if (out.ry <= kMinCurveRadiusCU) out.ry = std::hypot(xCU - out.cx, yCU - out.cy);
    out.rx = storage.ellipseCreationRadiusXCU.load(std::memory_order_acquire);
    return out.rx > kMinCurveRadiusCU && out.ry > kMinCurveRadiusCU;
}

bool ComputeArcCreationParams(const TabCad2DStorage& storage, double xCU, double yCU,
    PreviewArcParams& out) {
    if (storage.arcCreationStep.load(std::memory_order_acquire) != 2) return false;
    out.cx = storage.arcCreationCenterXCU.load(std::memory_order_acquire);
    out.cy = storage.arcCreationCenterYCU.load(std::memory_order_acquire);
    out.startX = storage.arcCreationStartXCU.load(std::memory_order_acquire);
    out.startY = storage.arcCreationStartYCU.load(std::memory_order_acquire);
    out.radius = std::hypot(out.startX - out.cx, out.startY - out.cy);
    const double endDistance = std::hypot(xCU - out.cx, yCU - out.cy);
    if (out.radius <= kMinCurveRadiusCU || endDistance <= kMinCurveRadiusCU) return false;
    const double startAngle = std::atan2(out.startY - out.cy, out.startX - out.cx);
    const double endAngle = std::atan2(yCU - out.cy, xCU - out.cx);
    if (std::abs(std::sin((endAngle - startAngle) * 0.5)) <= 1.0e-7) return false;
    out.endX = out.cx + std::cos(endAngle) * out.radius;
    out.endY = out.cy + std::sin(endAngle) * out.radius;
    return true;
}

void HandleLineCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& storage = *tab.cad2d;
    if (!storage.lineCreationHasPreviousPoint.load(std::memory_order_acquire)) {
        storage.lineCreationPreviousXCU.store(xCU, std::memory_order_release);
        storage.lineCreationPreviousYCU.store(yCU, std::memory_order_release);
        storage.lineCreationHasPreviousPoint.store(true, std::memory_order_release);
        return;
    }

    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    PreviewLineParams p{};
    if (!ComputeLineCreationParams(storage, xCU, yCU, p)) return;

    auto* line = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
    line->memoryIDContainer = page2DMemoryId;
    line->x1 = p.x1;
    line->y1 = p.y1;
    line->x2 = p.x2;
    line->y2 = p.y2;
    line->lineWeight = 1.0f;
    line->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
    line->colorABGR = 0xFF000000u;
    line->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;

    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Line2D, line);
    TransactionBegin(tab, Commands::CREATE_LINE, TransactionKind::UserEdit);
    RecordObjectChange(tab, line->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Line2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Line2D, line, false);

    storage.lineCreationPreviousXCU.store(xCU, std::memory_order_release);
    storage.lineCreationPreviousYCU.store(yCU, std::memory_order_release);
}

void HandlePolylineCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    std::vector<Cad2DPoint2D> pts;
    uint64_t existingId = 0;
    {
        TabCad2DStorage& storage = *tab.cad2d;
        std::lock_guard<std::mutex> lock(storage.toolDraftMutex);
        storage.polylineCreationPoints.push_back({ xCU, yCU });
        if (storage.polylineCreationPoints.size() < 2) return;
        existingId = storage.polylineCreationObjectId;
        pts.reserve(storage.polylineCreationPoints.size());
        for (const Cad2DDouble2& p : storage.polylineCreationPoints) pts.push_back({ p.x, p.y });
    }

    if (existingId == 0) {
        auto* poly = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
        poly->memoryIDContainer = page2DMemoryId;
        poly->setPoints(pts);
        poly->lineWeight = 1.0f;
        poly->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
        poly->colorABGR = 0xFF000000u;
        poly->schemaVersion = VishwakarmaStorage::kGeometry2DPolylineSchemaVersion;
        {
            std::lock_guard<std::mutex> lock(tab.cad2d->toolDraftMutex);
            tab.cad2d->polylineCreationObjectId = poly->memoryID;
        }
        Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Polyline2D, poly);
        Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Polyline2D, poly, false);
    } else {
        Cad2DPolylineRecordCPU* poly = nullptr;
        {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            ResolvedObject res = FindGeometryObject2D(tab, existingId);
            if (res && res.objectType == VishwakarmaStorage::ObjectType::Polyline2D) {
                poly = static_cast<Cad2DPolylineRecordCPU*>(res.object);
                poly->setPoints(pts);
                ++poly->dataVersion;
            }
        }
        if (poly) {
            Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Polyline2D, poly, true);
        }
    }
}

void HandlePolygonCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& storage = *tab.cad2d;
    if (!storage.polygonCreationHasCenter.load(std::memory_order_acquire)) {
        storage.polygonCreationCenterXCU.store(xCU, std::memory_order_release);
        storage.polygonCreationCenterYCU.store(yCU, std::memory_order_release);
        storage.polygonCreationHasCenter.store(true, std::memory_order_release);
        return;
    }

    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    PreviewPolygonParams p{};
    if (!ComputePolygonCreationParams(storage, xCU, yCU, p)) return;

    auto* polygon = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolygonRecordCPU();
    polygon->memoryIDContainer = page2DMemoryId;
    polygon->lineSegmentCount = p.segs;
    polygon->centerX = p.cx;
    polygon->centerY = p.cy;
    polygon->radius = p.radius;
    polygon->rotationDegrees = p.rotDeg;
    polygon->lineWeight = 1.0f;
    polygon->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
    polygon->colorABGR = 0xFF000000u;
    polygon->schemaVersion = VishwakarmaStorage::kGeometry2DPolygonSchemaVersion;

    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Polygon2D, polygon);
    TransactionBegin(tab, Commands::CREATE_POLYGON, TransactionKind::UserEdit);
    RecordObjectChange(tab, polygon->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Polygon2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Polygon2D, polygon, false);

    storage.polygonCreationHasCenter.store(false, std::memory_order_release);
}

void HandleRectangleCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& storage = *tab.cad2d;
    if (!storage.rectangleCreationHasFirstCorner.load(std::memory_order_acquire)) {
        storage.rectangleCreationFirstXCU.store(xCU, std::memory_order_release);
        storage.rectangleCreationFirstYCU.store(yCU, std::memory_order_release);
        storage.rectangleCreationHasFirstCorner.store(true, std::memory_order_release);
        return;
    }

    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    const double x0 = storage.rectangleCreationFirstXCU.load(std::memory_order_acquire);
    const double y0 = storage.rectangleCreationFirstYCU.load(std::memory_order_acquire);
    const double width = std::abs(xCU - x0);
    const double height = std::abs(yCU - y0);
    if (width <= 1.0e-6 || height <= 1.0e-6) return;

    auto* rect = new (tab.tabNo, ArenaPageType::World2D) Cad2DRectangleRecordCPU();
    rect->memoryIDContainer = page2DMemoryId;
    rect->centerX = (x0 + xCU) * 0.5;
    rect->centerY = (y0 + yCU) * 0.5;
    rect->width = width;
    rect->height = height;
    rect->rotationRadians = 0.0;
    rect->lineWeight = 1.0f;
    rect->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
    rect->colorABGR = 0xFF000000u;
    rect->schemaVersion = VishwakarmaStorage::kGeometry2DRectangleSchemaVersion;

    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Rectangle2D, rect);
    TransactionBegin(tab, Commands::CREATE_RECTANGLE, TransactionKind::UserEdit);
    RecordObjectChange(tab, rect->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Rectangle2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Rectangle2D, rect, false);

    storage.rectangleCreationHasFirstCorner.store(false, std::memory_order_release);
}

void HandlePointCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    auto* pt = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
    pt->memoryIDContainer = page2DMemoryId;
    pt->x = xCU;
    pt->y = yCU;
    pt->sizePx = 5.0f;
    pt->colorABGR = 0xFF000000u;
    pt->schemaVersion = VishwakarmaStorage::kGeometry2DPointSchemaVersion;

    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Point2D, pt);
    TransactionBegin(tab, Commands::CREATE_POINT, TransactionKind::UserEdit);
    RecordObjectChange(tab, pt->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Point2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Point2D, pt, false);
}

void HandleCircleCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& storage = *tab.cad2d;
    if (!storage.circleCreationHasCenter.load(std::memory_order_acquire)) {
        storage.circleCreationCenterXCU.store(xCU, std::memory_order_release);
        storage.circleCreationCenterYCU.store(yCU, std::memory_order_release);
        storage.circleCreationHasCenter.store(true, std::memory_order_release);
        return;
    }

    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    PreviewCircleParams p{};
    if (!ComputeCircleCreationParams(storage, xCU, yCU, p)) return;

    auto* circle = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
    circle->memoryIDContainer = page2DMemoryId;
    circle->centerX = p.cx;
    circle->centerY = p.cy;
    circle->radius = p.radius;
    circle->lineWeight = 1.0f;
    circle->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
    circle->colorABGR = 0xFF000000u;
    circle->schemaVersion = VishwakarmaStorage::kGeometry2DCircleSchemaVersion;

    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Circle2D, circle);
    TransactionBegin(tab, Commands::CREATE_CIRCLE, TransactionKind::UserEdit);
    RecordObjectChange(tab, circle->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Circle2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Circle2D, circle, false);

    storage.circleCreationHasCenter.store(false, std::memory_order_release);
}

void HandleEllipseCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& storage = *tab.cad2d;
    const uint32_t step = storage.ellipseCreationStep.load(std::memory_order_acquire);
    if (step == 0) {
        storage.ellipseCreationCenterXCU.store(xCU, std::memory_order_release);
        storage.ellipseCreationCenterYCU.store(yCU, std::memory_order_release);
        storage.ellipseCreationRadiusXCU.store(0.0, std::memory_order_release);
        storage.ellipseCreationStep.store(1, std::memory_order_release);
        return;
    }

    if (step == 1) {
        const double centerX = storage.ellipseCreationCenterXCU.load(std::memory_order_acquire);
        const double centerY = storage.ellipseCreationCenterYCU.load(std::memory_order_acquire);
        double radiusX = std::abs(xCU - centerX);
        if (radiusX <= kMinCurveRadiusCU) radiusX = std::hypot(xCU - centerX, yCU - centerY);
        if (radiusX <= kMinCurveRadiusCU) return;
        storage.ellipseCreationRadiusXCU.store(radiusX, std::memory_order_release);
        storage.ellipseCreationStep.store(2, std::memory_order_release);
        return;
    }

    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    PreviewEllipseParams p{};
    if (!ComputeEllipseCreationParams(storage, xCU, yCU, p)) return;

    auto* ellipse = new (tab.tabNo, ArenaPageType::World2D) Cad2DEllipseRecordCPU();
    ellipse->memoryIDContainer = page2DMemoryId;
    ellipse->centerX = p.cx;
    ellipse->centerY = p.cy;
    ellipse->radiusX = p.rx;
    ellipse->radiusY = p.ry;
    ellipse->lineWeight = 1.0f;
    ellipse->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
    ellipse->colorABGR = 0xFF000000u;
    ellipse->schemaVersion = VishwakarmaStorage::kGeometry2DEllipseSchemaVersion;

    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Ellipse2D, ellipse);
    TransactionBegin(tab, Commands::CREATE_ELLIPSE, TransactionKind::UserEdit);
    RecordObjectChange(tab, ellipse->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Ellipse2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Ellipse2D, ellipse, false);

    storage.ellipseCreationStep.store(0, std::memory_order_release);
    storage.ellipseCreationRadiusXCU.store(0.0, std::memory_order_release);
}

void HandleArcCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& storage = *tab.cad2d;
    const uint32_t step = storage.arcCreationStep.load(std::memory_order_acquire);
    if (step == 0) {
        storage.arcCreationCenterXCU.store(xCU, std::memory_order_release);
        storage.arcCreationCenterYCU.store(yCU, std::memory_order_release);
        storage.arcCreationStep.store(1, std::memory_order_release);
        return;
    }

    if (step == 1) {
        const double centerX = storage.arcCreationCenterXCU.load(std::memory_order_acquire);
        const double centerY = storage.arcCreationCenterYCU.load(std::memory_order_acquire);
        if (std::hypot(xCU - centerX, yCU - centerY) <= kMinCurveRadiusCU) return;
        storage.arcCreationStartXCU.store(xCU, std::memory_order_release);
        storage.arcCreationStartYCU.store(yCU, std::memory_order_release);
        storage.arcCreationStep.store(2, std::memory_order_release);
        return;
    }

    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    PreviewArcParams p{};
    if (!ComputeArcCreationParams(storage, xCU, yCU, p)) return;

    auto* arc = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
    arc->memoryIDContainer = page2DMemoryId;
    arc->centerX = p.cx;
    arc->centerY = p.cy;
    arc->radiusX = p.radius;
    arc->radiusY = p.radius;
    arc->startX = p.startX;
    arc->startY = p.startY;
    arc->endX = p.endX;
    arc->endY = p.endY;
    arc->lineWeight = 1.0f;
    arc->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
    arc->colorABGR = 0xFF000000u;
    arc->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;

    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Arc2D, arc);
    TransactionBegin(tab, Commands::CREATE_ARC, TransactionKind::UserEdit);
    RecordObjectChange(tab, arc->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Arc2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Arc2D, arc, false);

    storage.arcCreationStep.store(0, std::memory_order_release);
}

void HandleTextCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    CommitPendingTextDraft(tab);
    TabCad2DStorage& storage = *tab.cad2d;
    storage.textCreationXCU.store(xCU, std::memory_order_release);
    storage.textCreationYCU.store(yCU, std::memory_order_release);
    storage.textCreationHasAnchor.store(true, std::memory_order_release);
}

bool HandleTextCreationChar(DATASETTAB& tab, int charCode) {
    TabCad2DStorage& storage = *tab.cad2d;
    if (charCode == '\r' || charCode == '\n') {
        storage.textCreationHasAnchor.store(false, std::memory_order_release);
        CommitPendingTextDraft(tab);
        return true;
    }

    if (!storage.textCreationHasAnchor.load(std::memory_order_acquire)) {
        return true;
    }

    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return true;

    uint64_t existingId = 0;
    std::string draft;
    bool shouldCommit = false;
    {
        std::lock_guard<std::mutex> lock(storage.toolDraftMutex);
        if (charCode == '\b') {
            if (storage.textCreationDraft.empty()) return true;
            storage.textCreationDraft.pop_back();
            shouldCommit = storage.textCreationObjectId != 0;
        }
        else if (charCode == '\t') {
            storage.textCreationDraft.append("    ");
            shouldCommit = true;
        }
        else if (charCode >= 32 && charCode <= 126) {
            storage.textCreationDraft.push_back(static_cast<char>(charCode));
            shouldCommit = true;
        }
        else {
            return true;
        }

        existingId = storage.textCreationObjectId;
        draft = storage.textCreationDraft;
    }

    if (shouldCommit) {
        if (existingId == 0) {
            auto* text = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
            text->memoryIDContainer = page2DMemoryId;
            text->x = storage.textCreationXCU.load(std::memory_order_acquire);
            text->y = storage.textCreationYCU.load(std::memory_order_acquire);
            text->textHeightCU = kDefaultTextHeightCU;
            text->rotationRadians = 0.0f;
            text->colorABGR = 0xFF000000u;
            text->font = 0;
            text->justification = Cad2DTextJustification::Center;
            text->schemaVersion = VishwakarmaStorage::kGeometry2DTextSchemaVersion;
            text->setText(draft);
            {
                std::lock_guard<std::mutex> lock(storage.toolDraftMutex);
                storage.textCreationObjectId = text->memoryID;
            }
            Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Text2D, text);
            Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Text2D, text, false);
        } else {
            bool updated = false;
            {
                std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
                ResolvedObject res = FindGeometryObject2D(tab, existingId);
                if (res && res.objectType == VishwakarmaStorage::ObjectType::Text2D) {
                    auto* text = static_cast<Cad2DTextRecordCPU*>(res.object);
                    text->setText(draft);
                    ++text->dataVersion;
                    updated = true;
                }
            }
            if (updated) {
                Cad2DRebuildContainerTextForGpu(tab, page2DMemoryId);
            }
        }
    }
    return true;
}
}

void EnqueueCad2DGpuCommand(CommandToCopyThread2D command) {
    {
        std::lock_guard<std::mutex> lock(gCad2DCopyQueueMutex);
        gCad2DCopyQueue.push(std::move(command));
    }
    toCopyThreadCV.notify_one();
}

void EnqueueCad2DGpuCommandBatch(std::vector<CommandToCopyThread2D>& commands) {
    if (commands.empty()) return;
    {
        std::lock_guard<std::mutex> lock(gCad2DCopyQueueMutex);
        for (CommandToCopyThread2D& cmd : commands) {
            gCad2DCopyQueue.push(std::move(cmd));
        }
    }
    commands.clear();
    toCopyThreadCV.notify_one();
}

void EnqueueCad2DSelectionSnapshot(uint64_t tabID, uint64_t containerMemoryId,
    std::vector<uint64_t> selectedIds) {
    CommandToCopyThread2D command{};
    command.type = CommandToCopyThread2DType::SetSelection;
    command.tabID = tabID;
    command.containerMemoryId = containerMemoryId;
    command.selectionIds = std::move(selectedIds);
    EnqueueCad2DGpuCommand(std::move(command));
}

void EnqueueCad2DClearTab(uint64_t tabID) {
    CommandToCopyThread2D command{};
    command.type = CommandToCopyThread2DType::ClearTab;
    command.tabID = tabID;
    EnqueueCad2DGpuCommand(std::move(command));
}

void EnqueueCad2DIngestStatsReport(uint64_t tabID, uint64_t containerMemoryId) {
    CommandToCopyThread2D command{};
    command.type = CommandToCopyThread2DType::ReportIngestStats;
    command.tabID = tabID;
    command.containerMemoryId = containerMemoryId;
    EnqueueCad2DGpuCommand(std::move(command));
}

void Cad2DAppendObjectToTab(DATASETTAB& tab, VishwakarmaStorage::ObjectType type, META_DATA* object) {
    if (!object) return;
    if (!tab.storageObjectsMutex) tab.storageObjectsMutex = std::make_unique<std::mutex>();
    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
#ifdef _DEBUG
    if (!tab.storageObjects2D.empty() &&
        tab.storageObjects2D.back().memoryId >= object->memoryID) {
        std::cout << "[2d][warn] storageObjects2D out of memoryId order: appending "
                  << object->memoryID << " after " << tab.storageObjects2D.back().memoryId
                  << " - binary-search lookups are now invalid." << std::endl;
    }
#endif
    tab.storageObjects2D.push_back({ type, object->memoryID, object });
    if (type == VishwakarmaStorage::ObjectType::Asset2DDefinition) {
        tab.assetDefinitions2D.push_back(static_cast<Cad2DAssetDefinitionRecordCPU*>(object));
    } else if (type == VishwakarmaStorage::ObjectType::Text2D) {
        tab.textObjects2D.push_back(static_cast<Cad2DTextRecordCPU*>(object));
    }
    tab.allIDsInThisTab.push_back(object->memoryID);
}

void Cad2DRebuildContainerTextForGpu(DATASETTAB& tab, uint64_t containerMemoryId) {
    if (containerMemoryId == 0 || !tab.storageObjectsMutex) return;
    // Lock order invariant: selection2DMutex BEFORE storageObjectsMutex (never nested).
    std::unordered_set<uint64_t> selectedSnapshot;
    if (tab.cad2d) {
        std::lock_guard<std::mutex> selLock(tab.cad2d->selection2DMutex);
        selectedSnapshot = tab.cad2d->selectedObjectIds;
    }
    CommandToCopyThread2D cmd{};
    cmd.type = CommandToCopyThread2DType::RebuildContainerText;
    cmd.tabID = tab.tabID;
    cmd.containerMemoryId = containerMemoryId;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const Cad2DTextRecordCPU* t : tab.textObjects2D) {
            if (!t || t->isDeleted || t->memoryIDContainer != containerMemoryId) continue;
            const bool isSelected = selectedSnapshot.count(t->memoryID) != 0;
            AppendTextRecordGeometry(*t, cmd.textVertices, cmd.textIndices,
                kCad2DSelectedColorABGR, isSelected);
        }
    }
    EnqueueCad2DGpuCommand(std::move(cmd));
}

// Publishes a 2D selection change to the GPU copy thread and rebuilds container text only when at
// least one Text2D on `container` entered or left the selection set.
void Cad2DCommitSelectionChange(DATASETTAB& tab, uint64_t container,
    const std::unordered_set<uint64_t>& prevSelected,
    const std::unordered_set<uint64_t>& newSelected) {
    std::vector<uint64_t> snapshotVec(newSelected.begin(), newSelected.end());
    EnqueueCad2DSelectionSnapshot(tab.tabID, container, std::move(snapshotVec));

    if (!tab.storageObjectsMutex || container == 0) return;
    bool textSelectionChanged = false;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const Cad2DTextRecordCPU* t : tab.textObjects2D) {
            if (!t || t->isDeleted || t->memoryIDContainer != container) continue;
            const bool wasSel = prevSelected.count(t->memoryID) != 0;
            const bool nowSel = newSelected.count(t->memoryID) != 0;
            if (wasSel != nowSel) { textSelectionChanged = true; break; }
        }
    }
    if (textSelectionChanged) Cad2DRebuildContainerTextForGpu(tab, container);
}

bool Cad2DBuildGpuCommandForObject(uint64_t tabID, VishwakarmaStorage::ObjectType type,
    const META_DATA* object, bool isModify, CommandToCopyThread2D& outCmd) {
    return BuildGpuCommandFor2DObject(tabID, type, object, isModify, outCmd);
}

void Cad2DEnqueueObjectForGpu(DATASETTAB& tab, VishwakarmaStorage::ObjectType type,
    const META_DATA* object, bool isModify) {
    if (!object || object->memoryIDContainer == 0) return;
    if (isModify && type == VishwakarmaStorage::ObjectType::Text2D) {
        Cad2DRebuildContainerTextForGpu(tab, object->memoryIDContainer);
        return;
    }
    CommandToCopyThread2D cmd{};
    if (BuildGpuCommandFor2DObject(tab.tabID, type, object, isModify, cmd)) {
        EnqueueCad2DGpuCommand(std::move(cmd));
    }
}

void Cad2DEnqueueObjectsBatchForGpu(DATASETTAB& tab, const std::vector<StoredObject2D>& objects) {
    if (objects.empty()) return;
    std::vector<CommandToCopyThread2D> cmds;
    cmds.reserve(objects.size());
    for (const StoredObject2D& entry : objects) {
        CommandToCopyThread2D cmd{};
        if (BuildGpuCommandFor2DObject(tab.tabID, entry.objectType, entry.object, false, cmd)) {
            cmds.push_back(std::move(cmd));
        }
    }
    EnqueueCad2DGpuCommandBatch(cmds);
}

bool HasPendingCad2DCopyCommands() {
    std::lock_guard<std::mutex> lock(gCad2DCopyQueueMutex);
    return !gCad2DCopyQueue.empty();
}

void PopAllCad2DCopyCommands(std::vector<CommandToCopyThread2D>& outCommands) {
    std::lock_guard<std::mutex> lock(gCad2DCopyQueueMutex);
    while (!gCad2DCopyQueue.empty()) {
        outCommands.push_back(std::move(gCad2DCopyQueue.front()));
        gCad2DCopyQueue.pop();
    }
}

uint64_t Cad2DFindTargetPage2DMemoryId(DATASETTAB& tab) {
    if (!tab.storageObjectsMutex) return 0;

    // Keyed on the input view (inline-active sub-tab, or the extracted view the user last
    // interacted with), so 2D tools follow the view actually receiving the input.
    const uint64_t inputContainerId = InputViewContainerId(tab);

    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
    if (inputContainerId != 0) {
        ResolvedObject active = FindLogicalObject(tab, inputContainerId);
        if (active && active.objectType == VishwakarmaStorage::ObjectType::Page2D) {
            return active.object->memoryID;
        }
    }

    for (const StoredLogicalObject& entry : tab.storageLogicalObjects) {
        if (entry.objectType == VishwakarmaStorage::ObjectType::Page2D && entry.object) {
            return entry.object->memoryID;
        }
    }
    return 0;
}

bool Cad2DIsActivePage2D(DATASETTAB& tab) {
    if (!tab.storageObjectsMutex) return false;

    const uint64_t inputContainerId = InputViewContainerId(tab); // Input view, not just inline-active.

    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
    if (inputContainerId == 0) return false;

    ResolvedObject active = FindLogicalObject(tab, inputContainerId);
    return active && active.objectType == VishwakarmaStorage::ObjectType::Page2D;
}

void Cad2DCancelCreation(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    ClearLineCreationState(tab);
}

void Cad2DBeginLineCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->lineCreationMode.store(true, std::memory_order_release);
    tab.cad2d->lineCreationHasPreviousPoint.store(false, std::memory_order_release);
}

void Cad2DBeginPolylineCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->polylineCreationMode.store(true, std::memory_order_release);
}

void Cad2DBeginPolygonCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->polygonCreationMode.store(true, std::memory_order_release);
    tab.cad2d->polygonCreationHasCenter.store(false, std::memory_order_release);
}

void Cad2DBeginRectangleCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->rectangleCreationMode.store(true, std::memory_order_release);
    tab.cad2d->rectangleCreationHasFirstCorner.store(false, std::memory_order_release);
}

void Cad2DBeginPointCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->pointCreationMode.store(true, std::memory_order_release);
}

void Cad2DBeginTrim2D(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    std::unordered_set<uint64_t> boundarySnapshot;
    {
        std::lock_guard<std::mutex> lock(tab.cad2d->selection2DMutex);
        boundarySnapshot = tab.cad2d->selectedObjectIds;
    }
    ClearLineCreationState(tab);
    tab.cad2d->trimExtendBoundaryIds = std::move(boundarySnapshot);
    tab.cad2d->trimMode.store(true, std::memory_order_release);
}

void Cad2DBeginExtend2D(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    std::unordered_set<uint64_t> boundarySnapshot;
    {
        std::lock_guard<std::mutex> lock(tab.cad2d->selection2DMutex);
        boundarySnapshot = tab.cad2d->selectedObjectIds;
    }
    ClearLineCreationState(tab);
    tab.cad2d->trimExtendBoundaryIds = std::move(boundarySnapshot);
    tab.cad2d->extendMode.store(true, std::memory_order_release);
}

void Cad2DSelectAll(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex || !Cad2DIsActivePage2D(tab)) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    TabCad2DStorage& s = *tab.cad2d;

    std::unordered_set<uint64_t> allIds;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) {
                continue;
            }
            if (VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType)) {
                allIds.insert(entry.memoryId);
            }
        }
    }

    std::unordered_set<uint64_t> prevSelected;
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        prevSelected = s.selectedObjectIds;
        s.selectedObjectIds = allIds;
    }
    Cad2DCommitSelectionChange(tab, container, prevSelected, allIds);
}

void Cad2DExplodeSelection(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex || !Cad2DIsActivePage2D(tab)) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;

    std::vector<uint64_t> selectedIds;
    std::unordered_set<uint64_t> prevSelected;
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        if (s.selectedObjectIds.empty()) return;
        prevSelected = s.selectedObjectIds;
        selectedIds.assign(s.selectedObjectIds.begin(), s.selectedObjectIds.end());
    }

    std::vector<CommandToCopyThread2D> gpuCmds;
    std::unordered_set<uint64_t> resultingSelection;
    bool changed = false;

    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);

        std::unordered_set<uint64_t> assetInsertIds;
        std::vector<ResolvedObject> standaloneTargets;
        std::unordered_set<uint64_t> standaloneSeen;

        for (uint64_t id : selectedIds) {
            ResolvedObject res = FindGeometryObject2D(tab, id);
            if (!res || !res.object || res.object->isDeleted ||
                res.object->memoryIDContainer != container) {
                continue;
            }
            if (res.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert) {
                assetInsertIds.insert(res.object->memoryID);
                continue;
            }
            if (res.object->memoryIDGenerator != 0) {
                ResolvedObject gen = FindGeometryObject2D(tab, res.object->memoryIDGenerator);
                if (gen && gen.object && !gen.object->isDeleted &&
                    gen.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert) {
                    assetInsertIds.insert(gen.object->memoryID);
                    continue;
                }
            }
            if (standaloneSeen.insert(res.object->memoryID).second) {
                standaloneTargets.push_back(res);
            }
        }

        // Collect all live members belonging to selected asset inserts before mutating.
        std::vector<ResolvedObject> assetMembersToFree;
        if (!assetInsertIds.empty()) {
            for (const StoredObject2D& entry : tab.storageObjects2D) {
                if (!entry.object || entry.object->isDeleted) continue;
                if (entry.object->memoryIDGenerator != 0 &&
                    assetInsertIds.count(entry.object->memoryIDGenerator) != 0) {
                    assetMembersToFree.push_back({ entry.objectType, entry.object });
                }
            }
        }

        if (assetInsertIds.empty() && standaloneTargets.empty()) return;

        TransactionBegin(tab, Commands::EDIT_EXPLODE, TransactionKind::UserEdit);

        auto pushNewLine = [&](double x1, double y1, double x2, double y2,
            float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR) {
            if (std::hypot(x2 - x1, y2 - y1) <= 1.0e-9) return;
            auto* line = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
            line->memoryIDContainer = container;
            line->x1 = x1; line->y1 = y1; line->x2 = x2; line->y2 = y2;
            line->lineWeight = lineWeight; line->lineWeightMode = mode; line->colorABGR = colorABGR;
            line->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
            tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Line2D, line->memoryID, line });
            tab.allIDsInThisTab.push_back(line->memoryID);
            RecordObjectChange(tab, line->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Line2D);
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab.tabID, VishwakarmaStorage::ObjectType::Line2D, line, false, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
            resultingSelection.insert(line->memoryID);
            changed = true;
        };

        auto hideAndSoftDelete = [&](const ResolvedObject& res) {
            RecordObjectChange(tab, res.object->memoryID, TransactionOpType::SoftDelete, res.objectType);
            res.object->isDeleted = true;
            res.object->dataVersion++;
            CommandToCopyThread2D cmd{};
            cmd.type = CommandToCopyThread2DType::HideObject;
            cmd.id = res.object->memoryID;
            cmd.tabID = tab.tabID;
            cmd.containerMemoryId = res.object->memoryIDContainer;
            gpuCmds.push_back(std::move(cmd));
            changed = true;
        };

        // 1) Unpack Asset2DInsert membership (keep members in place, soft-delete insert records).
        for (const ResolvedObject& m : assetMembersToFree) {
            RecordObjectChange(tab, m.object->memoryID, TransactionOpType::Update, m.objectType);
            m.object->memoryIDGenerator = 0;
            m.object->dataVersion++;
            resultingSelection.insert(m.object->memoryID);
            changed = true;
        }
        for (uint64_t insertId : assetInsertIds) {
            ResolvedObject ins = FindGeometryObject2D(tab, insertId);
            if (!ins || !ins.object || ins.object->isDeleted) continue;
            RecordObjectChange(tab, ins.object->memoryID, TransactionOpType::SoftDelete, ins.objectType);
            ins.object->isDeleted = true;
            ins.object->dataVersion++;
            changed = true;
        }

        // 2) Explode standalone Polyline2D / Polygon2D / Rectangle2D into Line2D segments.
        for (const ResolvedObject& res : standaloneTargets) {
            switch (res.objectType) {
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(res.object);
                const uint32_t cnt = r.points.count();
                if (cnt < 2) { resultingSelection.insert(res.object->memoryID); break; }
                // Copy points before any arena append.
                std::vector<Cad2DPoint2D> pts(r.points.data(), r.points.data() + cnt);
                const float lw = r.lineWeight;
                const Cad2DLineWeightMode lwm = r.lineWeightMode;
                const uint32_t col = r.colorABGR;
                hideAndSoftDelete(res);
                for (uint32_t i = 1; i < cnt; ++i) {
                    pushNewLine(pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y, lw, lwm, col);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
                if (r.radius <= 0.0) { resultingSelection.insert(res.object->memoryID); break; }
                const uint32_t n = ClampedPolygonLineSegmentCount(r.lineSegmentCount);
                const double cx = r.centerX, cy = r.centerY, rad = r.radius, rot = r.rotationDegrees;
                const float lw = r.lineWeight;
                const Cad2DLineWeightMode lwm = r.lineWeightMode;
                const uint32_t col = r.colorABGR;
                hideAndSoftDelete(res);
                const double step = 360.0 / static_cast<double>(n);
                for (uint32_t i = 0; i < n; ++i) {
                    const double a0 = (rot + step * i) * kDegreesToRadians;
                    const double a1 = (rot + step * ((i + 1) % n)) * kDegreesToRadians;
                    pushNewLine(cx + std::sin(a0) * rad, cy + std::cos(a0) * rad,
                                cx + std::sin(a1) * rad, cy + std::cos(a1) * rad, lw, lwm, col);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
                if (r.width <= 0.0 || r.height <= 0.0) { resultingSelection.insert(res.object->memoryID); break; }
                Cad2DDouble2 corners[4]{};
                ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, corners);
                const float lw = r.lineWeight;
                const Cad2DLineWeightMode lwm = r.lineWeightMode;
                const uint32_t col = r.colorABGR;
                hideAndSoftDelete(res);
                for (int i = 0; i < 4; ++i) {
                    const Cad2DDouble2& a = corners[i];
                    const Cad2DDouble2& b = corners[(i + 1) & 3];
                    pushNewLine(a.x, a.y, b.x, b.y, lw, lwm, col);
                }
                break;
            }
            default:
                resultingSelection.insert(res.object->memoryID);
                break;
            }
        }

        if (changed) TransactionCommit(tab);
        else TransactionAbort(tab);
    }

    if (!changed) return;
    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        s.selectedObjectIds = resultingSelection;
    }
    Cad2DCommitSelectionChange(tab, container, prevSelected, resultingSelection);
}

void Cad2DBeginCircleCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->circleCreationMode.store(true, std::memory_order_release);
    tab.cad2d->circleCreationHasCenter.store(false, std::memory_order_release);
}

void Cad2DBeginEllipseCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->ellipseCreationMode.store(true, std::memory_order_release);
    tab.cad2d->ellipseCreationStep.store(0, std::memory_order_release);
}

void Cad2DBeginArcCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->arcCreationMode.store(true, std::memory_order_release);
    tab.cad2d->arcCreationStep.store(0, std::memory_order_release);
}

void Cad2DBeginTextCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->textCreationMode.store(true, std::memory_order_release);
    tab.cad2d->textCreationHasAnchor.store(false, std::memory_order_release);
}

void Cad2DBeginTransform2D(DATASETTAB& tab, Cad2DTransformKind kind) {
    if (!tab.cad2d || kind == Cad2DTransformKind::None || !Cad2DIsActivePage2D(tab)) return;
    {
        std::lock_guard<std::mutex> lock(tab.cad2d->selection2DMutex);
        if (tab.cad2d->selectedObjectIds.empty()) return; // Nothing selected to transform.
    }
    ClearLineCreationState(tab); // Also resets the transform state; step restarts at 0.
    tab.cad2d->transform2DKind.store(static_cast<uint32_t>(kind), std::memory_order_release);
}

// Random user-visible asset number (6 digits), unique within this tab's definitions.
// Caller must hold *tab.storageObjectsMutex.
static uint32_t GenerateUniqueAssetNumberLocked(const DATASETTAB& tab) {
    std::mt19937 rng{ std::random_device{}() };
    std::uniform_int_distribution<uint32_t> dist(100000u, 999999u);
    uint32_t assetNumber = 0;
    do {
        assetNumber = dist(rng);
        for (const Cad2DAssetDefinitionRecordCPU* d : tab.assetDefinitions2D) {
            if (d && !d->isDeleted && d->assetNumber == assetNumber) { assetNumber = 0; break; }
        }
    } while (assetNumber == 0);
    return assetNumber;
}

void Cad2DCreateAssetFromSelection(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex || !Cad2DIsActivePage2D(tab)) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;

    std::unordered_set<uint64_t> selected;
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        selected = s.selectedObjectIds;
    }
    if (selected.empty()) return;

    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);

    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    bool hasBounds = false;
    auto include = [&](double x, double y) {
        if (!hasBounds) { minX = maxX = x; minY = maxY = y; hasBounds = true; return; }
        minX = (std::min)(minX, x); maxX = (std::max)(maxX, x);
        minY = (std::min)(minY, y); maxY = (std::max)(maxY, y);
    };

    // Resolve each selected ID in O(log N) via storageObjects2D.
    std::vector<ResolvedObject> selectedObjs;
    selectedObjs.reserve(selected.size());
    for (uint64_t id : selected) {
        ResolvedObject res = FindGeometryObject2D(tab, id);
        if (!res || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
        switch (res.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& r = *static_cast<const Cad2DLineRecordCPU*>(res.object);
            include(r.x1, r.y1); include(r.x2, r.y2);
            selectedObjs.push_back(res);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(res.object);
            const Cad2DPoint2D* pts = r.points.data();
            for (uint32_t i = 0; i < r.points.count(); ++i) include(pts[i].x, pts[i].y);
            selectedObjs.push_back(res);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D: {
            const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
            include(r.centerX - r.radius, r.centerY - r.radius);
            include(r.centerX + r.radius, r.centerY + r.radius);
            selectedObjs.push_back(res);
            break;
        }
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
            Cad2DDouble2 corners[4]{};
            ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, corners);
            for (int i = 0; i < 4; ++i) include(corners[i].x, corners[i].y);
            selectedObjs.push_back(res);
            break;
        }
        case VishwakarmaStorage::ObjectType::Point2D: {
            const auto& r = *static_cast<const Cad2DPointRecordCPU*>(res.object);
            include(r.x, r.y);
            selectedObjs.push_back(res);
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(res.object);
            include(r.centerX - r.radius, r.centerY - r.radius);
            include(r.centerX + r.radius, r.centerY + r.radius);
            selectedObjs.push_back(res);
            break;
        }
        case VishwakarmaStorage::ObjectType::Ellipse2D: {
            const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(res.object);
            const double c = std::cos(r.rotationRadians), sn = std::sin(r.rotationRadians);
            const double hx = std::sqrt(r.radiusX * c * r.radiusX * c + r.radiusY * sn * r.radiusY * sn);
            const double hy = std::sqrt(r.radiusX * sn * r.radiusX * sn + r.radiusY * c * r.radiusY * c);
            include(r.centerX - hx, r.centerY - hy);
            include(r.centerX + hx, r.centerY + hy);
            selectedObjs.push_back(res);
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            const auto& r = *static_cast<const Cad2DArcRecordCPU*>(res.object);
            const double radius = (std::max)(std::abs(r.radiusX), std::abs(r.radiusY));
            include(r.centerX - radius, r.centerY - radius);
            include(r.centerX + radius, r.centerY + radius);
            selectedObjs.push_back(res);
            break;
        }
        case VishwakarmaStorage::ObjectType::Text2D: {
            const auto& r = *static_cast<const Cad2DTextRecordCPU*>(res.object);
            include(r.x, r.y); include(r.x, r.y + (double)r.textHeightCU);
            selectedObjs.push_back(res);
            break;
        }
        default:
            break;
        }
    }
    if (!hasBounds || selectedObjs.empty()) return;

    TransactionBegin(tab, Commands::CREATE_ASSET2D, TransactionKind::UserEdit);

    auto appendLocked = [&](VishwakarmaStorage::ObjectType type, META_DATA* obj) {
        tab.storageObjects2D.push_back({ type, obj->memoryID, obj });
        if (type == VishwakarmaStorage::ObjectType::Asset2DDefinition) {
            tab.assetDefinitions2D.push_back(static_cast<Cad2DAssetDefinitionRecordCPU*>(obj));
        } else if (type == VishwakarmaStorage::ObjectType::Text2D) {
            tab.textObjects2D.push_back(static_cast<Cad2DTextRecordCPU*>(obj));
        }
        tab.allIDsInThisTab.push_back(obj->memoryID);
        RecordObjectChange(tab, obj->memoryID, TransactionOpType::Insert, type);
    };

    // Allocate & append in exact monotonic memoryID order: definition -> firstInsert -> masters.
    auto* definition = new (tab.tabNo, ArenaPageType::World2D) Cad2DAssetDefinitionRecordCPU();
    definition->assetNumber = GenerateUniqueAssetNumberLocked(tab);
    definition->baseX = (minX + maxX) * 0.5;
    definition->baseY = (minY + maxY) * 0.5;
    definition->schemaVersion = VishwakarmaStorage::kAsset2DDefinitionSchemaVersion;
    appendLocked(VishwakarmaStorage::ObjectType::Asset2DDefinition, definition);

    auto* firstInsert = new (tab.tabNo, ArenaPageType::World2D) Cad2DAssetInsertRecordCPU();
    firstInsert->memoryIDContainer = container;
    firstInsert->definitionObjectId = definition->memoryID;
    firstInsert->x = definition->baseX;
    firstInsert->y = definition->baseY;
    firstInsert->schemaVersion = VishwakarmaStorage::kAsset2DInsertSchemaVersion;
    appendLocked(VishwakarmaStorage::ObjectType::Asset2DInsert, firstInsert);

    for (const ResolvedObject& src : selectedObjs) {
        META_DATA* master = nullptr;
        switch (src.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& orig = *static_cast<const Cad2DLineRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
            m->x1 = orig.x1; m->y1 = orig.y1; m->x2 = orig.x2; m->y2 = orig.y2;
            m->lineWeight = orig.lineWeight; m->lineWeightMode = orig.lineWeightMode;
            m->colorABGR = orig.colorABGR; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& orig = *static_cast<const Cad2DPolylineRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
            m->setPoints(orig.points.data(), orig.points.count());
            m->lineWeight = orig.lineWeight; m->lineWeightMode = orig.lineWeightMode;
            m->colorABGR = orig.colorABGR; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D: {
            const auto& orig = *static_cast<const Cad2DPolygonRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolygonRecordCPU();
            m->lineSegmentCount = orig.lineSegmentCount;
            m->centerX = orig.centerX; m->centerY = orig.centerY;
            m->radius = orig.radius; m->rotationDegrees = orig.rotationDegrees;
            m->lineWeight = orig.lineWeight; m->lineWeightMode = orig.lineWeightMode;
            m->colorABGR = orig.colorABGR; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            const auto& orig = *static_cast<const Cad2DRectangleRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DRectangleRecordCPU();
            m->centerX = orig.centerX; m->centerY = orig.centerY;
            m->width = orig.width; m->height = orig.height;
            m->rotationRadians = orig.rotationRadians;
            m->lineWeight = orig.lineWeight; m->lineWeightMode = orig.lineWeightMode;
            m->colorABGR = orig.colorABGR; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Point2D: {
            const auto& orig = *static_cast<const Cad2DPointRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
            m->x = orig.x; m->y = orig.y; m->sizePx = orig.sizePx;
            m->colorABGR = orig.colorABGR; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            const auto& orig = *static_cast<const Cad2DCircleRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
            m->centerX = orig.centerX; m->centerY = orig.centerY; m->radius = orig.radius;
            m->lineWeight = orig.lineWeight; m->lineWeightMode = orig.lineWeightMode;
            m->colorABGR = orig.colorABGR; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Ellipse2D: {
            const auto& orig = *static_cast<const Cad2DEllipseRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DEllipseRecordCPU();
            m->centerX = orig.centerX; m->centerY = orig.centerY;
            m->radiusX = orig.radiusX; m->radiusY = orig.radiusY;
            m->rotationRadians = orig.rotationRadians;
            m->lineWeight = orig.lineWeight; m->lineWeightMode = orig.lineWeightMode;
            m->colorABGR = orig.colorABGR; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            const auto& orig = *static_cast<const Cad2DArcRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
            m->centerX = orig.centerX; m->centerY = orig.centerY;
            m->radiusX = orig.radiusX; m->radiusY = orig.radiusY;
            m->rotationRadians = orig.rotationRadians;
            m->startX = orig.startX; m->startY = orig.startY;
            m->endX = orig.endX; m->endY = orig.endY;
            m->lineWeight = orig.lineWeight; m->lineWeightMode = orig.lineWeightMode;
            m->colorABGR = orig.colorABGR; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Text2D: {
            const auto& orig = *static_cast<const Cad2DTextRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
            m->x = orig.x; m->y = orig.y; m->textHeightCU = orig.textHeightCU;
            m->rotationRadians = orig.rotationRadians; m->colorABGR = orig.colorABGR;
            m->font = orig.font; m->justification = orig.justification;
            m->xOffsetCU = orig.xOffsetCU; m->yOffsetCU = orig.yOffsetCU;
            m->schemaVersion = orig.schemaVersion;
            m->setText(orig.text.view());
            master = m;
            break;
        }
        default:
            continue;
        }
        master->memoryIDGenerator = definition->memoryID;
        master->memoryIDContainer = 0;
        appendLocked(src.objectType, master);
        RecordObjectChange(tab, src.object->memoryID, TransactionOpType::Update, src.objectType);
        src.object->memoryIDGenerator = firstInsert->memoryID;
        src.object->dataVersion++;
    }
    TransactionCommit(tab);
}

void Cad2DDeleteSelectedObjects(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex || !Cad2DIsActivePage2D(tab)) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;

    std::vector<uint64_t> selectedIds;
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        if (s.selectedObjectIds.empty()) return;
        selectedIds.assign(s.selectedObjectIds.begin(), s.selectedObjectIds.end());
    }

    std::vector<CommandToCopyThread2D> gpuCmds;
    std::unordered_set<uint64_t> deletedIds;
    bool needTextRebuild = false;

    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);

        // Expand Asset2DInsert cascade: selecting an insert or any member of an insert deletes the
        // insert and all its live members together in one transaction (undo-redo.md §6.3), leaving
        // the Asset2DDefinition and its hidden masters intact.
        std::unordered_set<uint64_t> insertIds;
        std::vector<ResolvedObject> targets;
        std::unordered_set<uint64_t> targetIdSet;
        auto addTarget = [&](const ResolvedObject& res) {
            if (!res || !res.object || res.object->isDeleted) return;
            if (targetIdSet.insert(res.object->memoryID).second) {
                targets.push_back(res);
            }
        };

        for (uint64_t id : selectedIds) {
            ResolvedObject res = FindGeometryObject2D(tab, id);
            if (!res || !res.object || res.object->isDeleted ||
                res.object->memoryIDContainer != container) {
                continue;
            }
            if (res.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert) {
                insertIds.insert(res.object->memoryID);
                addTarget(res);
            } else {
                addTarget(res);
                if (res.object->memoryIDGenerator != 0) {
                    ResolvedObject gen = FindGeometryObject2D(tab, res.object->memoryIDGenerator);
                    if (gen && gen.object && !gen.object->isDeleted &&
                        gen.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert) {
                        insertIds.insert(gen.object->memoryID);
                        addTarget(gen);
                    }
                }
            }
        }

        if (!insertIds.empty()) {
            for (const StoredObject2D& entry : tab.storageObjects2D) {
                if (!entry.object || entry.object->isDeleted) continue;
                if (entry.object->memoryIDGenerator != 0 &&
                    insertIds.count(entry.object->memoryIDGenerator) != 0) {
                    addTarget({ entry.objectType, entry.object });
                }
            }
        }

        if (targets.empty()) return;

        TransactionBegin(tab, Commands::EDIT_DELETE, TransactionKind::Delete);
        gpuCmds.reserve(targets.size());
        for (const ResolvedObject& res : targets) {
            RecordObjectChange(tab, res.object->memoryID, TransactionOpType::SoftDelete, res.objectType);
            res.object->isDeleted = true;
            res.object->dataVersion++;
            deletedIds.insert(res.object->memoryID);

            if (VishwakarmaStorage::IsGeometry2DObjectType(res.objectType) &&
                res.object->memoryIDContainer != 0) {
                if (res.objectType == VishwakarmaStorage::ObjectType::Text2D) {
                    needTextRebuild = true;
                } else {
                    CommandToCopyThread2D cmd{};
                    cmd.type = CommandToCopyThread2DType::HideObject;
                    cmd.id = res.object->memoryID;
                    cmd.tabID = tab.tabID;
                    cmd.containerMemoryId = res.object->memoryIDContainer;
                    gpuCmds.push_back(std::move(cmd));
                }
            }
        }
        TransactionCommit(tab);
    }

    // Clear deleted IDs from 2D selection and push snapshot (plus text highlight rebuild if needed).
    if (!deletedIds.empty()) {
        std::unordered_set<uint64_t> prevSel;
        std::unordered_set<uint64_t> newSel;
        {
            std::lock_guard<std::mutex> lock(s.selection2DMutex);
            prevSel = s.selectedObjectIds;
            for (uint64_t id : deletedIds) s.selectedObjectIds.erase(id);
            newSel = s.selectedObjectIds;
        }
        Cad2DCommitSelectionChange(tab, container, prevSel, newSel);
    }

    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
    if (needTextRebuild) Cad2DRebuildContainerTextForGpu(tab, container);
}

void Cad2DBeginAssetInsert(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex || !Cad2DIsActivePage2D(tab)) return;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        bool anyDefinition = false;
        for (const Cad2DAssetDefinitionRecordCPU* d : tab.assetDefinitions2D) {
            if (d && !d->isDeleted) { anyDefinition = true; break; }
        }
        if (!anyDefinition) return; // No asset to insert yet.
    }
    ClearLineCreationState(tab);
    tab.cad2d->assetInsertMode.store(true, std::memory_order_release);
}

// --- 2D CPU hit-testing for click-selection (see selection.md) ----------------------------------
namespace {
double DistPointToSegment(double px, double py, double ax, double ay, double bx, double by) {
    const double vx = bx - ax, vy = by - ay;
    const double wx = px - ax, wy = py - ay;
    const double len2 = vx * vx + vy * vy;
    double t = len2 > 1.0e-12 ? (wx * vx + wy * vy) / len2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    const double dx = px - (ax + t * vx), dy = py - (ay + t * vy);
    return std::sqrt(dx * dx + dy * dy);
}

double DistPointToCircle(double px, double py, double cx, double cy, double radius) {
    return std::abs(std::sqrt((px - cx) * (px - cx) + (py - cy) * (py - cy)) - radius);
}

// Rough distance to a (possibly rotated) ellipse boundary; adequate for pick tolerance.
double DistPointToEllipse(double px, double py, double cx, double cy, double rx, double ry,
    double rotationRadians) {
    const double sx = (std::max)(std::abs(rx), 1.0e-9);
    const double sy = (std::max)(std::abs(ry), 1.0e-9);
    const double dx = px - cx, dy = py - cy;
    const double c = std::cos(rotationRadians), s = std::sin(rotationRadians);
    const double lx = dx * c + dy * s;  // Un-rotate into the curve's local frame.
    const double ly = -dx * s + dy * c;
    const double nx = lx / sx, ny = ly / sy;
    const double r = std::sqrt(nx * nx + ny * ny);
    return std::abs(r - 1.0) * (std::min)(sx, sy);
}

double DistPointToText2D(double px, double py, const Cad2DTextRecordCPU& text) {
    double ox = 0.0, oy = 0.0, cosA = 1.0, sinA = 0.0;
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    ComputeText2DObb(text, ox, oy, cosA, sinA, minX, minY, maxX, maxY);
    const double dx = px - ox, dy = py - oy;
    const double lx = dx * cosA + dy * sinA;
    const double ly = -dx * sinA + dy * cosA;
    const double cx = (std::max)(minX - lx, (std::max)(0.0, lx - maxX));
    const double cy = (std::max)(minY - ly, (std::max)(0.0, ly - maxY));
    return std::sqrt(cx * cx + cy * cy);
}

// Forward declarations for the conic sweep helper used by arc hit-testing below.
struct Cad2DBox2D {
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
};

bool PointInBox2D(double x, double y, const Cad2DBox2D& b) {
    return x >= b.minX && x <= b.maxX && y >= b.minY && y <= b.maxY;
}

bool SegmentIntersectsBox2D(double x0, double y0, double x1, double y1, const Cad2DBox2D& b) {
    double t0 = 0.0, t1 = 1.0;
    const double dx = x1 - x0, dy = y1 - y0;
    auto clip = [&](double p, double q) -> bool {
        if (std::abs(p) <= 1.0e-15) return q >= 0.0;
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    return clip(-dx, x0 - b.minX) && clip(dx, b.maxX - x0) &&
           clip(-dy, y0 - b.minY) && clip(dy, b.maxY - y0) && t0 <= t1;
}

double Cross2D(double ax, double ay, double bx, double by, double cx, double cy) {
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

bool PointInConvexQuad2D(double px, double py, const Cad2DDouble2 c[4]) {
    bool hasPos = false, hasNeg = false;
    for (int i = 0; i < 4; ++i) {
        const Cad2DDouble2& a = c[i];
        const Cad2DDouble2& b = c[(i + 1) & 3];
        const double cr = Cross2D(a.x, a.y, b.x, b.y, px, py);
        if (cr > 1.0e-12) hasPos = true;
        else if (cr < -1.0e-12) hasNeg = true;
        if (hasPos && hasNeg) return false;
    }
    return true;
}

bool ConvexPolyMatchesBox2D(const Cad2DDouble2* corners, uint32_t count, const Cad2DBox2D& b,
    bool isCrossing) {
    if (count == 0) return false;
    bool allIn = true;
    for (uint32_t i = 0; i < count; ++i) {
        if (!PointInBox2D(corners[i].x, corners[i].y, b)) {
            allIn = false;
            break;
        }
    }
    if (allIn) return true;
    if (!isCrossing) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const Cad2DDouble2& p0 = corners[i];
        const Cad2DDouble2& p1 = corners[(i + 1) % count];
        if (SegmentIntersectsBox2D(p0.x, p0.y, p1.x, p1.y, b)) return true;
    }
    const double midX = (b.minX + b.maxX) * 0.5;
    const double midY = (b.minY + b.maxY) * 0.5;
    // Ray-cast test for box center inside polygon.
    bool inside = false;
    for (uint32_t i = 0, j = count - 1; i < count; j = i++) {
        const double xi = corners[i].x, yi = corners[i].y;
        const double xj = corners[j].x, yj = corners[j].y;
        const bool intersect = ((yi > midY) != (yj > midY)) &&
            (midX < (xj - xi) * (midY - yi) / ((yj - yi) + (std::abs(yj - yi) < 1.0e-15 ? 1.0e-15 : 0.0)) + xi);
        if (intersect) inside = !inside;
    }
    return inside;
}

bool AngleInCCWSweep2D(double angle, double startAngle, double endAngle) {
    constexpr double kTwoPi = 2.0 * 3.14159265358979323846;
    auto norm = [&](double a) { return std::fmod(std::fmod(a, kTwoPi) + kTwoPi, kTwoPi); };
    double a = norm(angle);
    const double s = norm(startAngle);
    double e = norm(endAngle);
    if (e < s) e += kTwoPi;
    if (a < s) a += kTwoPi;
    return a <= e;
}

double DistPointToArc2D(double px, double py, const Cad2DArcRecordCPU& r) {
    const double sx = (std::max)(std::abs(r.radiusX), 1.0e-9);
    const double sy = (std::max)(std::abs(r.radiusY), 1.0e-9);
    const double c = std::cos(r.rotationRadians), s = std::sin(r.rotationRadians);
    auto paramOf = [&](double x, double y) {
        const double dx = x - r.centerX, dy = y - r.centerY;
        return std::atan2((-dx * s + dy * c) / sy, (dx * c + dy * s) / sx);
    };
    const double aP = paramOf(px, py);
    const double aS = paramOf(r.startX, r.startY);
    const double aE = paramOf(r.endX, r.endY);
    if (AngleInCCWSweep2D(aP, aS, aE)) {
        return DistPointToEllipse(px, py, r.centerX, r.centerY, r.radiusX, r.radiusY, r.rotationRadians);
    }
    const double dStart = std::hypot(px - r.startX, py - r.startY);
    const double dEnd = std::hypot(px - r.endX, py - r.endY);
    return (std::min)(dStart, dEnd);
}

bool SampleConicMatchesBox2D(double cx, double cy, double rx, double ry, double rotation,
    bool isArc, double startX, double startY, double endX, double endY,
    const Cad2DBox2D& b, bool isCrossing) {
    constexpr double kTwoPi = 2.0 * 3.14159265358979323846;
    const double sx = (std::max)(std::abs(rx), 1.0e-9);
    const double sy = (std::max)(std::abs(ry), 1.0e-9);
    const double c = std::cos(rotation), s = std::sin(rotation);
    auto paramOf = [&](double x, double y) {
        const double dx = x - cx, dy = y - cy;
        return std::atan2((-dx * s + dy * c) / sy, (dx * c + dy * s) / sx);
    };
    auto pointAt = [&](double t) -> Cad2DDouble2 {
        const double lx = sx * std::cos(t), ly = sy * std::sin(t);
        return { cx + lx * c - ly * s, cy + lx * s + ly * c };
    };
    double t0 = 0.0;
    double sweep = kTwoPi;
    if (isArc) {
        auto norm = [&](double a) { return std::fmod(std::fmod(a, kTwoPi) + kTwoPi, kTwoPi); };
        const double aS = norm(paramOf(startX, startY));
        double aE = norm(paramOf(endX, endY));
        if (aE <= aS) aE += kTwoPi;
        t0 = aS;
        sweep = aE - aS;
    }
    constexpr int kSteps = 32;
    bool allIn = true;
    Cad2DDouble2 prev = pointAt(t0);
    if (!PointInBox2D(prev.x, prev.y, b)) allIn = false;
    bool anyCross = false;
    for (int i = 1; i <= kSteps; ++i) {
        const double t = t0 + sweep * (static_cast<double>(i) / static_cast<double>(kSteps));
        const Cad2DDouble2 cur = pointAt(t);
        if (!PointInBox2D(cur.x, cur.y, b)) allIn = false;
        if (isCrossing && SegmentIntersectsBox2D(prev.x, prev.y, cur.x, cur.y, b)) anyCross = true;
        prev = cur;
    }
    return isCrossing ? (allIn || anyCross) : allIn;
}

// --- Snapping (website/content/software/snapping.md) --------------------------------------------
/* What this implements for the Page2D: the priority-then-distance resolution rule of section 5,
the per-record snap point tables of section 7, the derived anchor-relative snaps of section 6, the
ortho constraint of section 11, and the always-on ambient grid that guarantees every click lands on
a defined value (locked decision 5).

The broad phase is the linear scan section 8 knowingly ships: every record of the container is
visited, but a bounding-box reject against the widest aperture means only the handful within reach
of the cursor pay for snap point generation, and only those few enter the pairwise passes.
Section 8's frame-to-frame coherence optimisation is NOT built. */

constexpr double kSnapPi = 3.14159265358979323846;
constexpr double kSnapTwoPi = 2.0 * kSnapPi;
// Below this the two radii of a conic are the same number as far as double arithmetic cares, and
// the closed-form circle solutions apply instead of the bounded numeric ones.
constexpr double kSnapCircleEpsilon = 1.0e-9;

/* Priorities the design document leaves open, because these points are DERIVED - against the
anchor, or against a PAIR of records - rather than exported by one record (section 7 fixes only the
exported ones). An intersection is as meaningful to a draughtsman as a midpoint, so it shares that
level; a perpendicular foot or a tangent point is a construction aid the user aims at deliberately
but which must not outrank a real vertex, so both sit below Quadrant. */
constexpr uint8_t kSnapPriorityIntersection = 12;
constexpr uint8_t kSnapPriorityPerpendicular = 10;
constexpr uint8_t kSnapPriorityTangent = 10;

/* Cap on the curves carried into the pairwise passes. Intersection is O(k^2) and the derived snaps
are O(k), so an unbounded near-set would make a dense drawing cost more the more the user needs it
to cost less. 48 curves within a 24 px aperture is already a congested area. */
constexpr size_t kSnapMaxNearCurves = 48;

struct Cad2DSnapSegment {
    double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
    uint64_t objectId = 0;
};

/* A circle, an ellipse, or an arc of either, in the parameterisation the curve shaders use
(Shader2D_CurveVertex.hlsl): point(t) = center + R(rotation) * (rx cos t, ry sin t), and an arc
keeps the CCW sweep from startAngle to endAngle in that same local frame. Matching the shader
matters - a snap point the renderer does not draw on the curve is a bug the user sees. */
struct Cad2DSnapConic {
    double cx = 0.0, cy = 0.0, rx = 0.0, ry = 0.0, rotation = 0.0;
    bool isArc = false;
    double startAngle = 0.0, endAngle = 0.0;
    uint64_t objectId = 0;

    bool IsCircle() const { return std::abs(rx - ry) <= kSnapCircleEpsilon * (std::max)(std::abs(rx), 1.0); }
    void PointAt(double t, double& x, double& y) const {
        const double lx = rx * std::cos(t), ly = ry * std::sin(t);
        const double c = std::cos(rotation), s = std::sin(rotation);
        x = cx + lx * c - ly * s;
        y = cy + lx * s + ly * c;
    }
    // d/dt of the above. Zero-length only for a degenerate conic, which never gets this far.
    void TangentAt(double t, double& dx, double& dy) const {
        const double lx = -rx * std::sin(t), ly = ry * std::cos(t);
        const double c = std::cos(rotation), s = std::sin(rotation);
        dx = lx * c - ly * s;
        dy = lx * s + ly * c;
    }
    double ParameterOf(double x, double y) const {
        const double sx = (std::max)(std::abs(rx), 1.0e-12);
        const double sy = (std::max)(std::abs(ry), 1.0e-12);
        const double dx = x - cx, dy = y - cy;
        const double c = std::cos(rotation), s = std::sin(rotation);
        return std::atan2((-dx * s + dy * c) / sy, (dx * c + dy * s) / sx);
    }
};

double NormalizeAngleTwoPi(double angle) {
    return std::fmod(std::fmod(angle, kSnapTwoPi) + kSnapTwoPi, kSnapTwoPi);
}

// The shader's AngleInCCWSweep, in double. A full circle / ellipse has no sweep and takes every t.
bool SnapAngleInSweep(const Cad2DSnapConic& conic, double angle) {
    if (!conic.isArc) return true;
    double a = NormalizeAngleTwoPi(angle);
    const double start = NormalizeAngleTwoPi(conic.startAngle);
    double end = NormalizeAngleTwoPi(conic.endAngle);
    if (end < start) end += kSnapTwoPi;
    if (a < start) a += kSnapTwoPi;
    return a <= end;
}

/* Accumulates candidates for one cursor position. Distances go in as SCREEN pixels - never world
units, or the aperture would change meaning with the zoom (section 5).

With ortho armed, a candidate is offered only if it lies ON the constrained ray: section 11 says the
constraint fixes the direction and a higher-priority snap point on that ray still wins, which is
exactly "filter, then resolve normally". */
struct Cad2DSnapGatherer {
    SnapCandidateSet* set = nullptr;
    double cursorXCU = 0.0, cursorYCU = 0.0;
    double zoom = 1.0;      // Pixels per ComputerUnit.
    double reachCU = 0.0;   // Widest aperture in CU: the broad-phase reject radius.
    bool orthoActive = false;
    double anchorXCU = 0.0, anchorYCU = 0.0;
    double orthoDirX = 0.0, orthoDirY = 0.0;  // Unit vector of the locked axis.

    void Offer(double x, double y, SnapKind kind, uint8_t priority, uint64_t objectId,
        uint64_t secondObjectId = 0) const {
        if (orthoActive) {
            // Perpendicular offset from the ray through the anchor; a point off the ray is not
            // reachable while the direction is locked, so it is not a candidate at all.
            const double vx = x - anchorXCU, vy = y - anchorYCU;
            const double offRayCU = std::abs(vx * orthoDirY - vy * orthoDirX);
            if (offRayCU * zoom > 1.0) return;   // One pixel of tolerance for float noise.
        }
        const double dx = x - cursorXCU, dy = y - cursorYCU;
        SnapPoint point{};
        point.x = x;
        point.y = y;
        point.objectId = objectId;
        point.kind = kind;
        point.priority = priority;
        set->Consider(point, std::sqrt(dx * dx + dy * dy) * zoom, secondObjectId);
    }

    bool NearBox(double minX, double minY, double maxX, double maxY) const {
        return cursorXCU >= minX - reachCU && cursorXCU <= maxX + reachCU &&
            cursorYCU >= minY - reachCU && cursorYCU <= maxY + reachCU;
    }
};

// The near-set the pairwise and anchor-relative passes work over.
struct Cad2DSnapScene {
    Cad2DSnapSegment segments[kSnapMaxNearCurves];
    size_t segmentCount = 0;
    Cad2DSnapConic conics[kSnapMaxNearCurves];
    size_t conicCount = 0;

    void AddSegment(double ax, double ay, double bx, double by, uint64_t objectId) {
        if (segmentCount >= kSnapMaxNearCurves) return;
        segments[segmentCount++] = { ax, ay, bx, by, objectId };
    }
    void AddConic(const Cad2DSnapConic& conic) {
        if (conicCount >= kSnapMaxNearCurves) return;
        conics[conicCount++] = conic;
    }
};

// Nearest point on the SEGMENT (clamped): the Nearest snap must land on the drawn stroke.
void ClosestPointOnSegment(double px, double py, const Cad2DSnapSegment& s,
    double& outX, double& outY) {
    const double vx = s.bx - s.ax, vy = s.by - s.ay;
    const double len2 = vx * vx + vy * vy;
    double t = len2 > 1.0e-18 ? ((px - s.ax) * vx + (py - s.ay) * vy) / len2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    outX = s.ax + t * vx;
    outY = s.ay + t * vy;
}

/* Roots of a smooth 2pi-periodic objective, found by coarse sampling for sign changes then
bisection. This is the "bounded iteration" section 6 asks for on the ellipse: it cannot diverge and
it cannot loop, unlike a raw Newton step near a curvature extreme. Circles never come here - they
have closed forms above the call sites. */
template <typename Objective>
size_t SnapConicRoots(const Objective& objective, double outRoots[8]) {
    constexpr int kSamples = 96;      // Comfortably above the 4 extrema an ellipse objective has.
    constexpr int kBisections = 48;   // Takes a 2pi/96 bracket to well below double resolution.
    size_t rootCount = 0;
    double previousT = 0.0;
    double previousValue = objective(0.0);
    for (int i = 1; i <= kSamples && rootCount < 8; ++i) {
        const double t = kSnapTwoPi * (double)i / (double)kSamples;
        const double value = objective(t);
        if (previousValue == 0.0) {
            outRoots[rootCount++] = previousT;
        } else if ((previousValue < 0.0) != (value < 0.0)) {
            double lo = previousT, hi = t, loValue = previousValue;
            for (int step = 0; step < kBisections; ++step) {
                const double mid = 0.5 * (lo + hi);
                const double midValue = objective(mid);
                if ((loValue < 0.0) != (midValue < 0.0)) { hi = mid; }
                else { lo = mid; loValue = midValue; }
            }
            outRoots[rootCount++] = 0.5 * (lo + hi);
        }
        previousT = t;
        previousValue = value;
    }
    return rootCount;
}

// Points of `conic` whose tangent is perpendicular to the line from (px, py) - i.e. the feet of the
// perpendicular from that point, which for the cursor are also the nearest points on the curve.
size_t SnapConicPerpendicularFeet(const Cad2DSnapConic& conic, double px, double py,
    double outX[8], double outY[8]) {
    size_t count = 0;
    if (conic.IsCircle()) {
        const double dx = px - conic.cx, dy = py - conic.cy;
        const double length = std::sqrt(dx * dx + dy * dy);
        if (length <= 1.0e-12) return 0;   // At the centre every direction is perpendicular.
        const double ux = dx / length, uy = dy / length;
        outX[count] = conic.cx + conic.rx * ux; outY[count] = conic.cy + conic.rx * uy; ++count;
        outX[count] = conic.cx - conic.rx * ux; outY[count] = conic.cy - conic.rx * uy; ++count;
        return count;
    }
    double roots[8];
    const size_t rootCount = SnapConicRoots([&](double t) {
        double x = 0.0, y = 0.0, dx = 0.0, dy = 0.0;
        conic.PointAt(t, x, y);
        conic.TangentAt(t, dx, dy);
        return (px - x) * dx + (py - y) * dy;   // Zero exactly where the offset is along the normal.
    }, roots);
    for (size_t i = 0; i < rootCount; ++i) conic.PointAt(roots[i], outX[i], outY[i]);
    return rootCount;
}

// Points of `conic` where the line from (px, py) touches without crossing. Empty when the point is
// inside the curve, where no tangent exists.
size_t SnapConicTangentPoints(const Cad2DSnapConic& conic, double px, double py,
    double outX[8], double outY[8]) {
    if (conic.IsCircle()) {
        const double dx = px - conic.cx, dy = py - conic.cy;
        const double distance = std::sqrt(dx * dx + dy * dy);
        const double radius = std::abs(conic.rx);
        if (distance <= radius + 1.0e-12) return 0;   // Inside or on: no tangent from here.
        const double cosA = radius / distance, sinA = std::sqrt((std::max)(0.0, 1.0 - cosA * cosA));
        const double ux = dx / distance, uy = dy / distance;
        outX[0] = conic.cx + radius * (ux * cosA - uy * sinA);
        outY[0] = conic.cy + radius * (ux * sinA + uy * cosA);
        outX[1] = conic.cx + radius * (ux * cosA + uy * sinA);
        outY[1] = conic.cy + radius * (-ux * sinA + uy * cosA);
        return 2;
    }
    double roots[8];
    const size_t rootCount = SnapConicRoots([&](double t) {
        double x = 0.0, y = 0.0, dx = 0.0, dy = 0.0;
        conic.PointAt(t, x, y);
        conic.TangentAt(t, dx, dy);
        return (px - x) * dy - (py - y) * dx;   // Zero exactly where the chord is along the tangent.
    }, roots);
    for (size_t i = 0; i < rootCount; ++i) conic.PointAt(roots[i], outX[i], outY[i]);
    return rootCount;
}

// Segment x segment, closed form. Parallel segments have no single crossing and are skipped.
bool SnapSegmentIntersection(const Cad2DSnapSegment& a, const Cad2DSnapSegment& b,
    double& outX, double& outY) {
    const double r1x = a.bx - a.ax, r1y = a.by - a.ay;
    const double r2x = b.bx - b.ax, r2y = b.by - b.ay;
    const double denominator = r1x * r2y - r1y * r2x;
    if (std::abs(denominator) <= 1.0e-15) return false;
    const double t = ((b.ax - a.ax) * r2y - (b.ay - a.ay) * r2x) / denominator;
    const double u = ((b.ax - a.ax) * r1y - (b.ay - a.ay) * r1x) / denominator;
    // Both parameters must land inside their own segment: an "intersection" off the end of one of
    // them is an apparent intersection, which is phase 2 and deliberately not offered here.
    if (t < 0.0 || t > 1.0 || u < 0.0 || u > 1.0) return false;
    outX = a.ax + t * r1x;
    outY = a.ay + t * r1y;
    return true;
}

/* Segment x conic, closed form: un-rotate and scale the segment into the frame where the conic is
the unit circle, solve the quadratic there, then map the roots back. Exact for circles AND ellipses,
which is why section 6's "line x circle/arc closed form" costs nothing extra here. Conic x conic
stays deferred - that one really does need a solver. */
size_t SnapSegmentConicIntersections(const Cad2DSnapSegment& segment, const Cad2DSnapConic& conic,
    double outX[2], double outY[2]) {
    const double rx = std::abs(conic.rx), ry = std::abs(conic.ry);
    if (rx <= 1.0e-12 || ry <= 1.0e-12) return 0;
    const double c = std::cos(conic.rotation), s = std::sin(conic.rotation);
    auto toUnit = [&](double x, double y, double& ox, double& oy) {
        const double dx = x - conic.cx, dy = y - conic.cy;
        ox = (dx * c + dy * s) / rx;
        oy = (-dx * s + dy * c) / ry;
    };
    double p0x = 0.0, p0y = 0.0, p1x = 0.0, p1y = 0.0;
    toUnit(segment.ax, segment.ay, p0x, p0y);
    toUnit(segment.bx, segment.by, p1x, p1y);

    const double dx = p1x - p0x, dy = p1y - p0y;
    const double a = dx * dx + dy * dy;
    if (a <= 1.0e-18) return 0;
    const double b = 2.0 * (p0x * dx + p0y * dy);
    const double cc = p0x * p0x + p0y * p0y - 1.0;
    const double discriminant = b * b - 4.0 * a * cc;
    if (discriminant < 0.0) return 0;

    const double root = std::sqrt(discriminant);
    const double parameters[2] = { (-b - root) / (2.0 * a), (-b + root) / (2.0 * a) };
    size_t count = 0;
    for (double t : parameters) {
        if (t < 0.0 || t > 1.0) continue;   // Off the drawn segment.
        const double x = segment.ax + t * (segment.bx - segment.ax);
        const double y = segment.ay + t * (segment.by - segment.ay);
        if (!SnapAngleInSweep(conic, conic.ParameterOf(x, y))) continue;   // Off the drawn sweep.
        outX[count] = x;
        outY[count] = y;
        ++count;
    }
    return count;
}

/* The anchor of whichever tool is running: the point every relative snap and both direction
constraints are measured FROM (section 11). Each tool already holds one privately; this is the one
place that knows where they all keep it. False when no tool has taken its first click yet, and the
resolution loop then skips every relative snap because there is nothing to be relative to.

polylineCreationPoints is guarded by toolDraftMutex, so this must be called with it held. */
bool Cad2DSnapAnchorLocked(const TabCad2DStorage& s, double& outX, double& outY) {
    auto take = [&](double x, double y) { outX = x; outY = y; return true; };
    if (s.lineCreationMode.load(std::memory_order_acquire) &&
        s.lineCreationHasPreviousPoint.load(std::memory_order_acquire)) {
        return take(s.lineCreationPreviousXCU.load(std::memory_order_acquire),
            s.lineCreationPreviousYCU.load(std::memory_order_acquire));
    }
    if (s.polylineCreationMode.load(std::memory_order_acquire) && !s.polylineCreationPoints.empty()) {
        return take(s.polylineCreationPoints.back().x, s.polylineCreationPoints.back().y);
    }
    if (s.polygonCreationMode.load(std::memory_order_acquire) &&
        s.polygonCreationHasCenter.load(std::memory_order_acquire)) {
        return take(s.polygonCreationCenterXCU.load(std::memory_order_acquire),
            s.polygonCreationCenterYCU.load(std::memory_order_acquire));
    }
    if (s.rectangleCreationMode.load(std::memory_order_acquire) &&
        s.rectangleCreationHasFirstCorner.load(std::memory_order_acquire)) {
        return take(s.rectangleCreationFirstXCU.load(std::memory_order_acquire),
            s.rectangleCreationFirstYCU.load(std::memory_order_acquire));
    }
    if (s.circleCreationMode.load(std::memory_order_acquire) &&
        s.circleCreationHasCenter.load(std::memory_order_acquire)) {
        return take(s.circleCreationCenterXCU.load(std::memory_order_acquire),
            s.circleCreationCenterYCU.load(std::memory_order_acquire));
    }
    if (s.ellipseCreationMode.load(std::memory_order_acquire) &&
        s.ellipseCreationStep.load(std::memory_order_acquire) > 0) {
        return take(s.ellipseCreationCenterXCU.load(std::memory_order_acquire),
            s.ellipseCreationCenterYCU.load(std::memory_order_acquire));
    }
    if (s.arcCreationMode.load(std::memory_order_acquire)) {
        const uint32_t step = s.arcCreationStep.load(std::memory_order_acquire);
        // Step 2 measures from the sweep start, not from the centre: that is the point the user is
        // dragging away from.
        if (step >= 2) {
            return take(s.arcCreationStartXCU.load(std::memory_order_acquire),
                s.arcCreationStartYCU.load(std::memory_order_acquire));
        }
        if (step == 1) {
            return take(s.arcCreationCenterXCU.load(std::memory_order_acquire),
                s.arcCreationCenterYCU.load(std::memory_order_acquire));
        }
    }
    if (s.transform2DKind.load(std::memory_order_acquire) != 0) {
        const uint32_t step = s.transform2DStep.load(std::memory_order_acquire);
        if (step >= 2) {
            return take(s.transform2DP2XCU.load(std::memory_order_acquire),
                s.transform2DP2YCU.load(std::memory_order_acquire));
        }
        if (step == 1) {
            return take(s.transform2DP1XCU.load(std::memory_order_acquire),
                s.transform2DP1YCU.load(std::memory_order_acquire));
        }
    }
    return false;
}

// Exports one container's snap points into the gatherer and collects its near curves. Caller holds
// *tab.storageObjectsMutex. The record tables are section 7's, priority for priority.
void Cad2DGatherSnapPointsLocked(const DATASETTAB& tab, uint64_t container,
    const Cad2DSnapGatherer& g, Cad2DSnapScene& scene) {
    auto addConic = [&](const Cad2DSnapConic& conic, bool exportEnds, double sx, double sy,
        double ex, double ey) {
        const double reachX = std::sqrt(conic.rx * conic.rx + conic.ry * conic.ry);
        if (!g.NearBox(conic.cx - reachX, conic.cy - reachX, conic.cx + reachX, conic.cy + reachX)) {
            return;
        }
        g.Offer(conic.cx, conic.cy, SnapKind::Center, 13, conic.objectId);
        for (int q = 0; q < 4; ++q) {
            const double t = kSnapPi * 0.5 * (double)q;
            if (!SnapAngleInSweep(conic, t)) continue;
            double x = 0.0, y = 0.0;
            conic.PointAt(t, x, y);
            g.Offer(x, y, SnapKind::Quadrant, 11, conic.objectId);
        }
        if (exportEnds) {
            g.Offer(sx, sy, SnapKind::End, 14, conic.objectId);
            g.Offer(ex, ey, SnapKind::End, 14, conic.objectId);
            double start = NormalizeAngleTwoPi(conic.startAngle);
            double end = NormalizeAngleTwoPi(conic.endAngle);
            if (end < start) end += kSnapTwoPi;
            double mx = 0.0, my = 0.0;
            conic.PointAt(0.5 * (start + end), mx, my);
            g.Offer(mx, my, SnapKind::Mid, 12, conic.objectId);
        }
        scene.AddConic(conic);
    };

    for (const StoredObject2D& entry : tab.storageObjects2D) {
        if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) {
            continue;
        }
        switch (entry.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
            if (!g.NearBox((std::min)(r.x1, r.x2), (std::min)(r.y1, r.y2),
                (std::max)(r.x1, r.x2), (std::max)(r.y1, r.y2))) break;
            g.Offer(r.x1, r.y1, SnapKind::End, 14, r.memoryID);
            g.Offer(r.x2, r.y2, SnapKind::End, 14, r.memoryID);
            g.Offer((r.x1 + r.x2) * 0.5, (r.y1 + r.y2) * 0.5, SnapKind::Mid, 12, r.memoryID);
            scene.AddSegment(r.x1, r.y1, r.x2, r.y2, r.memoryID);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(entry.object);
            const Cad2DPoint2D* pts = r.points.data();
            const uint32_t cnt = r.points.count();
            for (uint32_t i = 0; i < cnt; ++i) {
                const Cad2DPoint2D& p = pts[i];
                if (i + 1 < cnt) {
                    const Cad2DPoint2D& q = pts[i + 1];
                    if (g.NearBox((std::min)(p.x, q.x), (std::min)(p.y, q.y),
                        (std::max)(p.x, q.x), (std::max)(p.y, q.y))) {
                        g.Offer((p.x + q.x) * 0.5, (p.y + q.y) * 0.5, SnapKind::Mid, 12, r.memoryID);
                        scene.AddSegment(p.x, p.y, q.x, q.y, r.memoryID);
                    }
                }
                if (g.NearBox(p.x, p.y, p.x, p.y)) g.Offer(p.x, p.y, SnapKind::End, 14, r.memoryID);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D: {
            const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(entry.object);
            if (r.radius <= 0.0) break;
            if (!g.NearBox(r.centerX - r.radius, r.centerY - r.radius,
                r.centerX + r.radius, r.centerY + r.radius)) break;
            g.Offer(r.centerX, r.centerY, SnapKind::Center, 13, r.memoryID);
            const uint32_t n = std::clamp(r.lineSegmentCount, 3u, 16u);
            const double step = 360.0 / (double)n;
            for (uint32_t i = 0; i < n; ++i) {
                const double a0 = (r.rotationDegrees + step * i) * kSnapPi / 180.0;
                const double a1 = (r.rotationDegrees + step * ((i + 1) % n)) * kSnapPi / 180.0;
                const double x0 = r.centerX + std::sin(a0) * r.radius;
                const double y0 = r.centerY + std::cos(a0) * r.radius;
                const double x1 = r.centerX + std::sin(a1) * r.radius;
                const double y1 = r.centerY + std::cos(a1) * r.radius;
                g.Offer(x0, y0, SnapKind::End, 14, r.memoryID);
                g.Offer((x0 + x1) * 0.5, (y0 + y1) * 0.5, SnapKind::Mid, 12, r.memoryID);
                scene.AddSegment(x0, y0, x1, y1, r.memoryID);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(entry.object);
            if (r.width <= 0.0 || r.height <= 0.0) break;
            Cad2DDouble2 corners[4]{};
            ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, corners);
            double minX = corners[0].x, maxX = corners[0].x, minY = corners[0].y, maxY = corners[0].y;
            for (int i = 1; i < 4; ++i) {
                minX = (std::min)(minX, corners[i].x); maxX = (std::max)(maxX, corners[i].x);
                minY = (std::min)(minY, corners[i].y); maxY = (std::max)(maxY, corners[i].y);
            }
            if (!g.NearBox(minX, minY, maxX, maxY)) break;
            g.Offer(r.centerX, r.centerY, SnapKind::Center, 13, r.memoryID);
            for (int i = 0; i < 4; ++i) {
                const Cad2DDouble2& a = corners[i];
                const Cad2DDouble2& b = corners[(i + 1) & 3];
                g.Offer(a.x, a.y, SnapKind::End, 14, r.memoryID);
                g.Offer((a.x + b.x) * 0.5, (a.y + b.y) * 0.5, SnapKind::Mid, 12, r.memoryID);
                scene.AddSegment(a.x, a.y, b.x, b.y, r.memoryID);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Point2D: {
            const auto& r = *static_cast<const Cad2DPointRecordCPU*>(entry.object);
            if (!g.NearBox(r.x, r.y, r.x, r.y)) break;
            g.Offer(r.x, r.y, SnapKind::End, 14, r.memoryID);
            g.Offer(r.x, r.y, SnapKind::Center, 13, r.memoryID);
            g.Offer(r.x, r.y, SnapKind::Insertion, 13, r.memoryID);
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(entry.object);
            if (r.radius <= 0.0) break;
            Cad2DSnapConic conic{};
            conic.cx = r.centerX; conic.cy = r.centerY;
            conic.rx = r.radius;  conic.ry = r.radius;
            conic.objectId = r.memoryID;
            addConic(conic, false, 0.0, 0.0, 0.0, 0.0);
            break;
        }
        case VishwakarmaStorage::ObjectType::Ellipse2D: {
            const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(entry.object);
            if (r.radiusX <= 0.0 || r.radiusY <= 0.0) break;
            Cad2DSnapConic conic{};
            conic.cx = r.centerX; conic.cy = r.centerY;
            conic.rx = r.radiusX; conic.ry = r.radiusY;
            conic.rotation = r.rotationRadians;
            conic.objectId = r.memoryID;
            addConic(conic, false, 0.0, 0.0, 0.0, 0.0);
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            const auto& r = *static_cast<const Cad2DArcRecordCPU*>(entry.object);
            if (r.radiusX <= 0.0 || r.radiusY <= 0.0) break;
            Cad2DSnapConic conic{};
            conic.cx = r.centerX; conic.cy = r.centerY;
            conic.rx = r.radiusX; conic.ry = r.radiusY;
            conic.rotation = r.rotationRadians;
            conic.isArc = true;
            conic.objectId = r.memoryID;
            conic.startAngle = conic.ParameterOf(r.startX, r.startY);
            conic.endAngle = conic.ParameterOf(r.endX, r.endY);
            addConic(conic, true, r.startX, r.startY, r.endX, r.endY);
            break;
        }
        case VishwakarmaStorage::ObjectType::Text2D: {
            const auto& r = *static_cast<const Cad2DTextRecordCPU*>(entry.object);
            if (g.NearBox(r.x, r.y, r.x, r.y)) g.Offer(r.x, r.y, SnapKind::Insertion, 13, r.memoryID);
            break;
        }
        case VishwakarmaStorage::ObjectType::Asset2DInsert: {
            const auto& r = *static_cast<const Cad2DAssetInsertRecordCPU*>(entry.object);
            if (g.NearBox(r.x, r.y, r.x, r.y)) g.Offer(r.x, r.y, SnapKind::Insertion, 13, r.memoryID);
            break;
        }
        default:
            break;
        }
    }
}

// The passes that need more than one record, or need the anchor. Runs over the near-set only, so
// its cost is bounded by kSnapMaxNearCurves regardless of drawing size.
void Cad2DGatherDerivedSnaps(const Cad2DSnapScene& scene, const Cad2DSnapGatherer& g,
    bool hasAnchor, double anchorX, double anchorY, uint32_t mask) {
    if (SnapMaskHas(mask, SnapKind::Nearest)) {
        for (size_t i = 0; i < scene.segmentCount; ++i) {
            double x = 0.0, y = 0.0;
            ClosestPointOnSegment(g.cursorXCU, g.cursorYCU, scene.segments[i], x, y);
            g.Offer(x, y, SnapKind::Nearest, 6, scene.segments[i].objectId);
        }
        for (size_t i = 0; i < scene.conicCount; ++i) {
            double xs[8], ys[8];
            const size_t count = SnapConicPerpendicularFeet(scene.conics[i],
                g.cursorXCU, g.cursorYCU, xs, ys);
            for (size_t k = 0; k < count; ++k) {
                if (!SnapAngleInSweep(scene.conics[i], scene.conics[i].ParameterOf(xs[k], ys[k]))) continue;
                g.Offer(xs[k], ys[k], SnapKind::Nearest, 6, scene.conics[i].objectId);
            }
        }
    }

    if (SnapMaskHas(mask, SnapKind::Intersection)) {
        for (size_t i = 0; i < scene.segmentCount; ++i) {
            for (size_t j = i + 1; j < scene.segmentCount; ++j) {
                if (scene.segments[i].objectId == scene.segments[j].objectId) continue;
                double x = 0.0, y = 0.0;
                if (!SnapSegmentIntersection(scene.segments[i], scene.segments[j], x, y)) continue;
                g.Offer(x, y, SnapKind::Intersection, kSnapPriorityIntersection,
                    scene.segments[i].objectId, scene.segments[j].objectId);
            }
            for (size_t j = 0; j < scene.conicCount; ++j) {
                if (scene.segments[i].objectId == scene.conics[j].objectId) continue;
                double xs[2], ys[2];
                const size_t count = SnapSegmentConicIntersections(scene.segments[i],
                    scene.conics[j], xs, ys);
                for (size_t k = 0; k < count; ++k) {
                    g.Offer(xs[k], ys[k], SnapKind::Intersection, kSnapPriorityIntersection,
                        scene.segments[i].objectId, scene.conics[j].objectId);
                }
            }
        }
    }

    // Everything below is measured FROM the anchor, so with no running tool there is nothing to do.
    if (!hasAnchor) return;

    if (SnapMaskHas(mask, SnapKind::Perpendicular)) {
        for (size_t i = 0; i < scene.segmentCount; ++i) {
            const Cad2DSnapSegment& s = scene.segments[i];
            const double vx = s.bx - s.ax, vy = s.by - s.ay;
            const double len2 = vx * vx + vy * vy;
            if (len2 <= 1.0e-18) continue;
            /* Deliberately NOT clamped to the segment: a perpendicular onto the extension of an
            edge is a normal drafting move, and the aperture already rejects a foot the cursor is
            nowhere near. */
            const double t = ((anchorX - s.ax) * vx + (anchorY - s.ay) * vy) / len2;
            g.Offer(s.ax + t * vx, s.ay + t * vy, SnapKind::Perpendicular,
                kSnapPriorityPerpendicular, s.objectId);
        }
        for (size_t i = 0; i < scene.conicCount; ++i) {
            double xs[8], ys[8];
            const size_t count = SnapConicPerpendicularFeet(scene.conics[i], anchorX, anchorY, xs, ys);
            for (size_t k = 0; k < count; ++k) {
                if (!SnapAngleInSweep(scene.conics[i], scene.conics[i].ParameterOf(xs[k], ys[k]))) continue;
                g.Offer(xs[k], ys[k], SnapKind::Perpendicular, kSnapPriorityPerpendicular,
                    scene.conics[i].objectId);
            }
        }
    }

    if (SnapMaskHas(mask, SnapKind::Tangent)) {
        for (size_t i = 0; i < scene.conicCount; ++i) {
            double xs[8], ys[8];
            const size_t count = SnapConicTangentPoints(scene.conics[i], anchorX, anchorY, xs, ys);
            for (size_t k = 0; k < count; ++k) {
                if (!SnapAngleInSweep(scene.conics[i], scene.conics[i].ParameterOf(xs[k], ys[k]))) continue;
                g.Offer(xs[k], ys[k], SnapKind::Tangent, kSnapPriorityTangent,
                    scene.conics[i].objectId);
            }
        }
    }
}

bool BuildTransform2DPreviewGpu(DATASETTAB& tab, Cad2DTransformKind kind,
    double p1x, double p1y, double p2x, double p2y, double p3x, double p3y,
    Cad2DPreviewGpu& out);

Cad2DLineGPURecord MakePreviewLineGpu(double ax, double ay, double bx, double by) {
    return ToGpuLineRecord(ax, ay, bx, by, 1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR);
}

/* Preview for the armed EDIT_* transform: resolves selected IDs in O(|selected| log N) through
storageObjects2D (no 100k record cap!) and writes parametric GPU records directly into `out`. */
void AppendTransformPreview(DATASETTAB& tab, TabCad2DStorage& s, double xCU, double yCU,
    Cad2DPreviewGpu& out) {
    const auto kind =
        static_cast<Cad2DTransformKind>(s.transform2DKind.load(std::memory_order_acquire));
    if (kind == Cad2DTransformKind::None) return;
    if (s.transform2DStep.load(std::memory_order_acquire) == 0) return;

    const double p1x = s.transform2DP1XCU.load(std::memory_order_acquire);
    const double p1y = s.transform2DP1YCU.load(std::memory_order_acquire);
    if (std::hypot(xCU - p1x, yCU - p1y) <= 1.0e-9) return;

    const bool needsThree = kind == Cad2DTransformKind::Rotate || kind == Cad2DTransformKind::Scale;
    double p2x = xCU, p2y = yCU, p3x = 0.0, p3y = 0.0;
    if (needsThree) {
        if (s.transform2DStep.load(std::memory_order_acquire) < 2) {
            out.lines.push_back(MakePreviewLineGpu(p1x, p1y, xCU, yCU));
            return;
        }
        p2x = s.transform2DP2XCU.load(std::memory_order_acquire);
        p2y = s.transform2DP2YCU.load(std::memory_order_acquire);
        p3x = xCU;
        p3y = yCU;
    }

    if (!BuildTransform2DPreviewGpu(tab, kind, p1x, p1y, p2x, p2y, p3x, p3y, out)) {
        return;
    }

    if (kind == Cad2DTransformKind::Mirror || needsThree) {
        out.lines.push_back(MakePreviewLineGpu(p1x, p1y, xCU, yCU));
    }
}

// Forward declarations for Trim/Extend CPU helpers (defined right after marquee selection).
void AppendTrimHoverPreview(DATASETTAB& tab, TabCad2DStorage& s, double xCU, double yCU, Cad2DPreviewGpu& out);
void AppendExtendHoverPreview(DATASETTAB& tab, TabCad2DStorage& s, double xCU, double yCU, Cad2DPreviewGpu& out);

/* Publishes baked parametric GPU preview via lock-free RCU pointer exchange (zero mutexes on
render threads, zero MemoryID burns on mouse moves). Engineering thread only. */
void PublishToolPreview(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) {
        Cad2DClearPreview(s);
        return;
    }

    Cad2DPreviewGpu* out = Cad2DAcquirePreviewBuffer(s);
    out->containerMemoryId = container;
    out->subTabSlot = InputViewSlot(tab);

    if (s.lineCreationMode.load(std::memory_order_acquire)) {
        PreviewLineParams p{};
        if (ComputeLineCreationParams(s, xCU, yCU, p)) {
            out->lines.push_back(ToGpuLineRecord(p.x1, p.y1, p.x2, p.y2,
                1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
        }
    }
    else if (s.polylineCreationMode.load(std::memory_order_acquire)) {
        double lastX = 0.0, lastY = 0.0;
        bool hasLast = false;
        {
            std::lock_guard<std::mutex> lock(s.toolDraftMutex);
            if (!s.polylineCreationPoints.empty()) {
                lastX = s.polylineCreationPoints.back().x;
                lastY = s.polylineCreationPoints.back().y;
                hasLast = true;
            }
        }
        if (hasLast) out->lines.push_back(MakePreviewLineGpu(lastX, lastY, xCU, yCU));
    }
    else if (s.polygonCreationMode.load(std::memory_order_acquire)) {
        PreviewPolygonParams p{};
        if (ComputePolygonCreationParams(s, xCU, yCU, p)) {
            AppendPolygonLineRecords(p.cx, p.cy, p.radius, p.segs, p.rotDeg,
                1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR, out->lines);
        }
    }
    else if (s.rectangleCreationMode.load(std::memory_order_acquire)) {
        if (s.rectangleCreationHasFirstCorner.load(std::memory_order_acquire)) {
            const double x0 = s.rectangleCreationFirstXCU.load(std::memory_order_acquire);
            const double y0 = s.rectangleCreationFirstYCU.load(std::memory_order_acquire);
            const double w = std::abs(xCU - x0), h = std::abs(yCU - y0);
            if (w > 1.0e-6 && h > 1.0e-6) {
                AppendRectangleLineRecords((x0 + xCU) * 0.5, (y0 + yCU) * 0.5, w, h, 0.0,
                    1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR, out->lines);
            }
        }
    }
    else if (s.pointCreationMode.load(std::memory_order_acquire)) {
        AppendPointLineRecords(xCU, yCU, 5.0f, kCad2DPreviewColorABGR, out->lines);
    }
    else if (s.trimMode.load(std::memory_order_acquire)) {
        AppendTrimHoverPreview(tab, s, xCU, yCU, *out);
    }
    else if (s.extendMode.load(std::memory_order_acquire)) {
        AppendExtendHoverPreview(tab, s, xCU, yCU, *out);
    }
    else if (s.circleCreationMode.load(std::memory_order_acquire)) {
        PreviewCircleParams p{};
        if (ComputeCircleCreationParams(s, xCU, yCU, p)) {
            out->curves.push_back(ToGpuCircleRecord(p.cx, p.cy, p.radius,
                1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
        }
    }
    else if (s.ellipseCreationMode.load(std::memory_order_acquire)) {
        if (s.ellipseCreationStep.load(std::memory_order_acquire) == 1) {
            out->lines.push_back(MakePreviewLineGpu(
                s.ellipseCreationCenterXCU.load(std::memory_order_acquire),
                s.ellipseCreationCenterYCU.load(std::memory_order_acquire), xCU, yCU));
        }
        else {
            PreviewEllipseParams p{};
            if (ComputeEllipseCreationParams(s, xCU, yCU, p)) {
                out->curves.push_back(ToGpuEllipseRecord(p.cx, p.cy, p.rx, p.ry, 0.0,
                    1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
            }
        }
    }
    else if (s.arcCreationMode.load(std::memory_order_acquire)) {
        if (s.arcCreationStep.load(std::memory_order_acquire) == 1) {
            out->lines.push_back(MakePreviewLineGpu(
                s.arcCreationCenterXCU.load(std::memory_order_acquire),
                s.arcCreationCenterYCU.load(std::memory_order_acquire), xCU, yCU));
        }
        else {
            PreviewArcParams p{};
            if (ComputeArcCreationParams(s, xCU, yCU, p)) {
                out->curves.push_back(ToGpuArcRecord(p.cx, p.cy, p.radius, p.radius, 0.0,
                    p.startX, p.startY, p.endX, p.endY,
                    1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
            }
        }
    }
    else if (s.transform2DKind.load(std::memory_order_acquire) != 0) {
        AppendTransformPreview(tab, s, xCU, yCU, *out);
    }

    if (out->Empty()) {
        s.freePreviews.push_back(out);
        Cad2DClearPreview(s);
    } else {
        Cad2DPublishPreviewBuffer(s, out);
    }
}

bool Cad2DResolveSnap(DATASETTAB& tab, const ACTION_DETAILS& input,
    double& outXCU, double& outYCU, SnapResult& outResult) {
    outResult = SnapResult{};
    double rawX = 0.0, rawY = 0.0;
    if (!Page2DCoordinateFromInput(tab, input, rawX, rawY)) return false;

    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(
        (double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
        (double)kCad2DZoomMinPixelsPerCU);
    const double step = Page2DAmbientStepCU(zoom);
    const double dpiScale = SnapDpiScaleForTab(tab);

    const bool objectSnapsOn = tab.snapObjectEnabled2D.load(std::memory_order_acquire) &&
        !tab.isShiftDown;
    const uint32_t mask = objectSnapsOn ? tab.snapMask2D.load(std::memory_order_acquire) : 0u;

    double anchorX = 0.0, anchorY = 0.0;
    bool hasAnchor = false;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);

    SnapCandidateSet candidates(mask, dpiScale);
    Cad2DSnapGatherer gatherer{};
    gatherer.set = &candidates;
    gatherer.zoom = zoom;
    gatherer.reachCU = kApertureMaxPx * dpiScale / zoom;
    gatherer.cursorXCU = rawX;
    gatherer.cursorYCU = rawY;

    if (tab.cad2d && tab.storageObjectsMutex && container != 0) {
        TabCad2DStorage& s = *tab.cad2d;
        Cad2DSnapScene scene;
        {
            std::lock_guard<std::mutex> draftLock(s.toolDraftMutex);
            hasAnchor = Cad2DSnapAnchorLocked(s, anchorX, anchorY);
        }
        if (hasAnchor && tab.snapOrtho2D.load(std::memory_order_acquire)) {
            const double dx = rawX - anchorX, dy = rawY - anchorY;
            const bool alongX = std::abs(dx) >= std::abs(dy);
            gatherer.orthoActive = true;
            gatherer.anchorXCU = anchorX;
            gatherer.anchorYCU = anchorY;
            gatherer.orthoDirX = alongX ? 1.0 : 0.0;
            gatherer.orthoDirY = alongX ? 0.0 : 1.0;
            gatherer.cursorXCU = alongX ? rawX : anchorX;
            gatherer.cursorYCU = alongX ? anchorY : rawY;
        }
        {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            Cad2DGatherSnapPointsLocked(tab, container, gatherer, scene);
            Cad2DGatherDerivedSnaps(scene, gatherer, hasAnchor, anchorX, anchorY, mask);
        }
    }

    if (candidates.Resolve(outResult)) {
        outXCU = outResult.x;
        outYCU = outResult.y;
        return true;
    }

    const bool gridSnapOn = tab.snapGridEnabled2D.load(std::memory_order_acquire);
    outXCU = gridSnapOn ? SnapToStep(gatherer.cursorXCU, step) : gatherer.cursorXCU;
    outYCU = gridSnapOn ? SnapToStep(gatherer.cursorYCU, step) : gatherer.cursorYCU;
    if (gatherer.orthoActive) {
        if (gatherer.orthoDirX != 0.0) outYCU = anchorY;
        else outXCU = anchorX;
    }
    outResult.hit = true;
    outResult.kind = gatherer.orthoActive ? SnapKind::Ortho : (gridSnapOn ? SnapKind::AmbientGrid : SnapKind::None);
    outResult.priority = 0;
    outResult.x = outXCU;
    outResult.y = outYCU;
    return true;
}

void Cad2DHandleSelectionClick(DATASETTAB& tab, double xCU, double yCU) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    TabCad2DStorage& s = *tab.cad2d;

    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(
        (double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
        (double)kCad2DZoomMinPixelsPerCU);
    const double tolCU = 6.0 / zoom; // ~6 pixel pick tolerance in CAD units.
    uint64_t bestId = 0;
    uint64_t bestParentId = 0;
    double bestDist = tolCU;
    std::vector<uint64_t> hitGroup;

    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        auto consider = [&](double d, uint64_t id, uint64_t parentId) {
            if (d < bestDist) { bestDist = d; bestId = id; bestParentId = parentId; }
        };
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) {
                continue;
            }
            switch (entry.objectType) {
            case VishwakarmaStorage::ObjectType::Line2D: {
                const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
                consider(DistPointToSegment(xCU, yCU, r.x1, r.y1, r.x2, r.y2), r.memoryID, r.memoryIDGenerator);
                break;
            }
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                const uint32_t cnt = r.points.count();
                for (uint32_t i = 1; i < cnt; ++i) {
                    consider(DistPointToSegment(xCU, yCU, pts[i - 1].x, pts[i - 1].y,
                        pts[i].x, pts[i].y), r.memoryID, r.memoryIDGenerator);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(entry.object);
                if (r.radius <= 0.0) break;
                const uint32_t n = std::clamp(r.lineSegmentCount, 3u, 16u);
                const double step = 360.0 / (double)n;
                for (uint32_t i = 0; i < n; ++i) {
                    const double a0 = (r.rotationDegrees + step * i) * 3.14159265358979323846 / 180.0;
                    const double a1 = (r.rotationDegrees + step * ((i + 1) % n)) * 3.14159265358979323846 / 180.0;
                    consider(DistPointToSegment(xCU, yCU,
                        r.centerX + std::sin(a0) * r.radius, r.centerY + std::cos(a0) * r.radius,
                        r.centerX + std::sin(a1) * r.radius, r.centerY + std::cos(a1) * r.radius),
                        r.memoryID, r.memoryIDGenerator);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(entry.object);
                if (r.width <= 0.0 || r.height <= 0.0) break;
                Cad2DDouble2 corners[4]{};
                ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, corners);
                for (int i = 0; i < 4; ++i) {
                    const Cad2DDouble2& a = corners[i];
                    const Cad2DDouble2& b = corners[(i + 1) & 3];
                    consider(DistPointToSegment(xCU, yCU, a.x, a.y, b.x, b.y), r.memoryID, r.memoryIDGenerator);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                const auto& r = *static_cast<const Cad2DPointRecordCPU*>(entry.object);
                const double ptTol = (std::max)(6.0, static_cast<double>(r.sizePx) + 2.0) / zoom;
                const double d = std::hypot(xCU - r.x, yCU - r.y);
                if (d < ptTol && d < bestDist) {
                    bestDist = d;
                    bestId = r.memoryID;
                    bestParentId = r.memoryIDGenerator;
                } else if (d < ptTol && bestId == 0) {
                    bestDist = d;
                    bestId = r.memoryID;
                    bestParentId = r.memoryIDGenerator;
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(entry.object);
                consider(DistPointToCircle(xCU, yCU, r.centerX, r.centerY, r.radius), r.memoryID,
                    r.memoryIDGenerator);
                break;
            }
            case VishwakarmaStorage::ObjectType::Ellipse2D: {
                const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(entry.object);
                consider(DistPointToEllipse(xCU, yCU, r.centerX, r.centerY, r.radiusX, r.radiusY,
                    r.rotationRadians), r.memoryID, r.memoryIDGenerator);
                break;
            }
            case VishwakarmaStorage::ObjectType::Arc2D: {
                const auto& r = *static_cast<const Cad2DArcRecordCPU*>(entry.object);
                consider(DistPointToArc2D(xCU, yCU, r), r.memoryID, r.memoryIDGenerator);
                break;
            }
            case VishwakarmaStorage::ObjectType::Text2D: {
                const auto& r = *static_cast<const Cad2DTextRecordCPU*>(entry.object);
                consider(DistPointToText2D(xCU, yCU, r), r.memoryID, r.memoryIDGenerator);
                break;
            }
            default:
                break;
            }
        }

        if (bestId != 0) {
            bool parentIsAssetInsert = false;
            if (bestParentId != 0) {
                ResolvedObject parent = FindGeometryObject2D(tab, bestParentId);
                parentIsAssetInsert = parent && !parent.object->isDeleted &&
                    parent.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert;
            }
            if (parentIsAssetInsert) {
                for (const StoredObject2D& entry : tab.storageObjects2D) {
                    if (!entry.object || entry.object->isDeleted) continue;
                    if (VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType) &&
                        entry.object->memoryIDGenerator == bestParentId) {
                        hitGroup.push_back(entry.memoryId);
                    }
                }
            } else {
                hitGroup.push_back(bestId);
            }
        }
    }

    std::unordered_set<uint64_t> prevSelected;
    std::unordered_set<uint64_t> newSelected;
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        prevSelected = s.selectedObjectIds;
        if (!tab.isCtrlDown) s.selectedObjectIds.clear();
        if (!hitGroup.empty()) {
            bool allAlreadySelected = tab.isCtrlDown;
            for (uint64_t id : hitGroup) {
                if (s.selectedObjectIds.count(id) == 0) { allAlreadySelected = false; break; }
            }
            for (uint64_t id : hitGroup) {
                if (allAlreadySelected) s.selectedObjectIds.erase(id);
                else s.selectedObjectIds.insert(id);
            }
        }
        newSelected = s.selectedObjectIds;
    }
    Cad2DCommitSelectionChange(tab, container, prevSelected, newSelected);
}

void Cad2DHandleMarqueeSelection(DATASETTAB& tab, double axCU, double ayCU, double bxCU, double byCU,
    bool isCrossing) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    TabCad2DStorage& s = *tab.cad2d;

    const Cad2DBox2D box{
        (std::min)(axCU, bxCU), (std::min)(ayCU, byCU),
        (std::max)(axCU, bxCU), (std::max)(ayCU, byCU)
    };

    std::unordered_set<uint64_t> matchedIds;
    std::unordered_map<uint64_t, bool> insertAllMatched;
    std::unordered_set<uint64_t> insertAnyMatched;

    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        auto matchEntry = [&](const StoredObject2D& entry) -> bool {
            switch (entry.objectType) {
            case VishwakarmaStorage::ObjectType::Line2D: {
                const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
                return isCrossing
                    ? SegmentIntersectsBox2D(r.x1, r.y1, r.x2, r.y2, box)
                    : (PointInBox2D(r.x1, r.y1, box) && PointInBox2D(r.x2, r.y2, box));
            }
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                const uint32_t cnt = r.points.count();
                if (cnt == 0) return false;
                if (!isCrossing) {
                    for (uint32_t i = 0; i < cnt; ++i) {
                        if (!PointInBox2D(pts[i].x, pts[i].y, box)) return false;
                    }
                    return true;
                }
                if (cnt == 1) return PointInBox2D(pts[0].x, pts[0].y, box);
                for (uint32_t i = 1; i < cnt; ++i) {
                    if (SegmentIntersectsBox2D(pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y, box)) {
                        return true;
                    }
                }
                return false;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(entry.object);
                if (r.radius <= 0.0) return false;
                const uint32_t n = std::clamp(r.lineSegmentCount, 3u, 16u);
                Cad2DDouble2 corners[16]{};
                const double step = 360.0 / static_cast<double>(n);
                for (uint32_t i = 0; i < n; ++i) {
                    const double a = (r.rotationDegrees + step * i) * kDegreesToRadians;
                    corners[i] = { r.centerX + std::sin(a) * r.radius,
                                   r.centerY + std::cos(a) * r.radius };
                }
                return ConvexPolyMatchesBox2D(corners, n, box, isCrossing);
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(entry.object);
                if (r.width <= 0.0 || r.height <= 0.0) return false;
                Cad2DDouble2 corners[4]{};
                ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, corners);
                return ConvexPolyMatchesBox2D(corners, 4, box, isCrossing);
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                const auto& r = *static_cast<const Cad2DPointRecordCPU*>(entry.object);
                return PointInBox2D(r.x, r.y, box);
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(entry.object);
                if (r.radius <= 0.0) return false;
                const bool enclosed = (r.centerX - r.radius >= box.minX) &&
                    (r.centerX + r.radius <= box.maxX) &&
                    (r.centerY - r.radius >= box.minY) &&
                    (r.centerY + r.radius <= box.maxY);
                if (enclosed) return true;
                if (!isCrossing) return false;
                const double cx = std::clamp(r.centerX, box.minX, box.maxX);
                const double cy = std::clamp(r.centerY, box.minY, box.maxY);
                const double dMin = std::hypot(r.centerX - cx, r.centerY - cy);
                if (dMin > r.radius) return false;
                const double fx = (r.centerX - box.minX > box.maxX - r.centerX) ? box.minX : box.maxX;
                const double fy = (r.centerY - box.minY > box.maxY - r.centerY) ? box.minY : box.maxY;
                const double dMax = std::hypot(r.centerX - fx, r.centerY - fy);
                return dMax >= r.radius;
            }
            case VishwakarmaStorage::ObjectType::Ellipse2D: {
                const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(entry.object);
                if (r.radiusX <= 0.0 || r.radiusY <= 0.0) return false;
                return SampleConicMatchesBox2D(r.centerX, r.centerY, r.radiusX, r.radiusY,
                    r.rotationRadians, false, 0.0, 0.0, 0.0, 0.0, box, isCrossing);
            }
            case VishwakarmaStorage::ObjectType::Arc2D: {
                const auto& r = *static_cast<const Cad2DArcRecordCPU*>(entry.object);
                if (r.radiusX <= 0.0 || r.radiusY <= 0.0) return false;
                return SampleConicMatchesBox2D(r.centerX, r.centerY, r.radiusX, r.radiusY,
                    r.rotationRadians, true, r.startX, r.startY, r.endX, r.endY, box, isCrossing);
            }
            case VishwakarmaStorage::ObjectType::Text2D: {
                const auto& r = *static_cast<const Cad2DTextRecordCPU*>(entry.object);
                Cad2DDouble2 corners[4]{};
                ComputeText2DCorners(r, corners);
                return ConvexPolyMatchesBox2D(corners, 4, box, isCrossing);
            }
            default:
                return false;
            }
        };

        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) {
                continue;
            }
            if (!VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType)) continue;
            const bool hit = matchEntry(entry);
            const uint64_t genId = entry.object->memoryIDGenerator;
            bool isAssetMember = false;
            if (genId != 0) {
                ResolvedObject parent = FindGeometryObject2D(tab, genId);
                isAssetMember = parent && !parent.object->isDeleted &&
                    parent.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert;
            }
            if (isAssetMember) {
                auto it = insertAllMatched.find(genId);
                if (it == insertAllMatched.end()) insertAllMatched[genId] = hit;
                else if (!hit) it->second = false;
                if (hit) insertAnyMatched.insert(genId);
            } else if (hit) {
                matchedIds.insert(entry.memoryId);
            }
        }

        // Expand matched Asset2DInsert groups (crossing = any member; window = all live members).
        for (const auto& [genId, allHit] : insertAllMatched) {
            const bool selectInsert = isCrossing ? (insertAnyMatched.count(genId) != 0) : allHit;
            if (!selectInsert) continue;
            for (const StoredObject2D& entry : tab.storageObjects2D) {
                if (!entry.object || entry.object->isDeleted) continue;
                if (VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType) &&
                    entry.object->memoryIDGenerator == genId) {
                    matchedIds.insert(entry.memoryId);
                }
            }
        }
    }

    std::unordered_set<uint64_t> prevSelected;
    std::unordered_set<uint64_t> newSelected;
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        prevSelected = s.selectedObjectIds;
        if (!tab.isCtrlDown) s.selectedObjectIds.clear();
        for (uint64_t id : matchedIds) s.selectedObjectIds.insert(id);
        newSelected = s.selectedObjectIds;
    }
    Cad2DCommitSelectionChange(tab, container, prevSelected, newSelected);
}

// --- CPU Trim & Extend (Commands::EDIT_TRIM, Commands::EDIT_EXTEND) ---------------------------

struct Cad2DBoundarySet {
    std::vector<Cad2DSnapSegment> segments;
    std::vector<Cad2DSnapConic> conics;
};

void CollectTrimExtendBoundariesLocked(const DATASETTAB& tab, const TabCad2DStorage& s,
    uint64_t container, uint64_t excludeObjectId, Cad2DBoundarySet& out) {
    const bool filterBySet = !s.trimExtendBoundaryIds.empty();
    for (const StoredObject2D& entry : tab.storageObjects2D) {
        if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) continue;
        if (entry.memoryId == excludeObjectId) continue;
        if (filterBySet && s.trimExtendBoundaryIds.count(entry.memoryId) == 0) continue;
        switch (entry.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
            out.segments.push_back({ r.x1, r.y1, r.x2, r.y2, r.memoryID });
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(entry.object);
            const Cad2DPoint2D* pts = r.points.data();
            const uint32_t cnt = r.points.count();
            for (uint32_t i = 1; i < cnt; ++i) {
                out.segments.push_back({ pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y, r.memoryID });
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D: {
            const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(entry.object);
            if (r.radius <= 0.0) break;
            const uint32_t n = ClampedPolygonLineSegmentCount(r.lineSegmentCount);
            const double step = 360.0 / static_cast<double>(n);
            for (uint32_t i = 0; i < n; ++i) {
                const double a0 = (r.rotationDegrees + step * i) * kDegreesToRadians;
                const double a1 = (r.rotationDegrees + step * ((i + 1) % n)) * kDegreesToRadians;
                out.segments.push_back({
                    r.centerX + std::sin(a0) * r.radius, r.centerY + std::cos(a0) * r.radius,
                    r.centerX + std::sin(a1) * r.radius, r.centerY + std::cos(a1) * r.radius,
                    r.memoryID });
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(entry.object);
            if (r.width <= 0.0 || r.height <= 0.0) break;
            Cad2DDouble2 c[4]{};
            ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, c);
            for (int i = 0; i < 4; ++i) {
                out.segments.push_back({ c[i].x, c[i].y, c[(i + 1) & 3].x, c[(i + 1) & 3].y, r.memoryID });
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(entry.object);
            if (r.radius <= 0.0) break;
            Cad2DSnapConic k{};
            k.cx = r.centerX; k.cy = r.centerY; k.rx = r.radius; k.ry = r.radius;
            k.objectId = r.memoryID;
            out.conics.push_back(k);
            break;
        }
        case VishwakarmaStorage::ObjectType::Ellipse2D: {
            const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(entry.object);
            if (r.radiusX <= 0.0 || r.radiusY <= 0.0) break;
            Cad2DSnapConic k{};
            k.cx = r.centerX; k.cy = r.centerY; k.rx = r.radiusX; k.ry = r.radiusY;
            k.rotation = r.rotationRadians; k.objectId = r.memoryID;
            out.conics.push_back(k);
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            const auto& r = *static_cast<const Cad2DArcRecordCPU*>(entry.object);
            if (r.radiusX <= 0.0 || r.radiusY <= 0.0) break;
            Cad2DSnapConic k{};
            k.cx = r.centerX; k.cy = r.centerY; k.rx = r.radiusX; k.ry = r.radiusY;
            k.rotation = r.rotationRadians; k.isArc = true;
            k.startAngle = k.ParameterOf(r.startX, r.startY);
            k.endAngle = k.ParameterOf(r.endX, r.endY);
            k.objectId = r.memoryID;
            out.conics.push_back(k);
            break;
        }
        default: break;
        }
    }
}

void DedupeSortedDoubles(std::vector<double>& v, double eps = 1.0e-6) {
    std::sort(v.begin(), v.end());
    size_t write = 0;
    for (size_t i = 0; i < v.size(); ++i) {
        if (write == 0 || v[i] - v[write - 1] > eps) v[write++] = v[i];
    }
    v.resize(write);
}

// Closed-form circle x circle (also handles arc-vs-circle when radii match). Falls back to
// coarse-sample + bisection for general ellipses.
size_t ConicConicIntersections(const Cad2DSnapConic& a, const Cad2DSnapConic& b,
    double outX[4], double outY[4]) {
    if (a.IsCircle() && b.IsCircle()) {
        const double dx = b.cx - a.cx, dy = b.cy - a.cy;
        const double d = std::hypot(dx, dy);
        const double r0 = std::abs(a.rx), r1 = std::abs(b.rx);
        if (d <= 1.0e-12 || d > r0 + r1 + 1.0e-9 || d < std::abs(r0 - r1) - 1.0e-9) return 0;
        const double dist = (r0 * r0 - r1 * r1 + d * d) / (2.0 * d);
        const double h2 = (std::max)(0.0, r0 * r0 - dist * dist);
        const double h = std::sqrt(h2);
        const double mx = a.cx + dist * dx / d;
        const double my = a.cy + dist * dy / d;
        const double px = -dy / d * h, py = dx / d * h;
        size_t count = 0;
        auto push = [&](double x, double y) {
            if (SnapAngleInSweep(a, a.ParameterOf(x, y)) &&
                SnapAngleInSweep(b, b.ParameterOf(x, y))) {
                outX[count] = x; outY[count] = y; ++count;
            }
        };
        push(mx + px, my + py);
        if (h > 1.0e-9) push(mx - px, my - py);
        return count;
    }
    // General ellipse/conic sampling fallback (up to 4 crossings).
    auto signedDistB = [&](double x, double y) {
        const double dx = x - b.cx, dy = y - b.cy;
        const double c = std::cos(b.rotation), s = std::sin(b.rotation);
        const double lx = (dx * c + dy * s) / (std::max)(std::abs(b.rx), 1.0e-12);
        const double ly = (-dx * s + dy * c) / (std::max)(std::abs(b.ry), 1.0e-12);
        return lx * lx + ly * ly - 1.0;
    };
    constexpr int kN = 128;
    double prevT = 0.0, x = 0.0, y = 0.0;
    a.PointAt(prevT, x, y);
    double prevF = signedDistB(x, y);
    size_t count = 0;
    for (int i = 1; i <= kN && count < 4; ++i) {
        const double t = kSnapTwoPi * (static_cast<double>(i) / static_cast<double>(kN));
        a.PointAt(t, x, y);
        const double f = signedDistB(x, y);
        if ((prevF <= 0.0 && f >= 0.0) || (prevF >= 0.0 && f <= 0.0)) {
            double lo = prevT, hi = t, flo = prevF;
            for (int it = 0; it < 20; ++it) {
                const double mid = 0.5 * (lo + hi);
                a.PointAt(mid, x, y);
                const double fm = signedDistB(x, y);
                if ((flo <= 0.0 && fm <= 0.0) || (flo >= 0.0 && fm >= 0.0)) { lo = mid; flo = fm; }
                else hi = mid;
            }
            const double tm = 0.5 * (lo + hi);
            a.PointAt(tm, x, y);
            if (SnapAngleInSweep(a, tm) && SnapAngleInSweep(b, b.ParameterOf(x, y))) {
                bool dup = false;
                for (size_t k = 0; k < count; ++k) {
                    if (std::hypot(x - outX[k], y - outY[k]) < 1.0e-5) { dup = true; break; }
                }
                if (!dup) { outX[count] = x; outY[count] = y; ++count; }
            }
        }
        prevT = t; prevF = f;
    }
    return count;
}

void CollectSegmentCutTs(const Cad2DSnapSegment& seg, const Cad2DBoundarySet& bounds,
    std::vector<double>& outTs) {
    const double dx = seg.bx - seg.ax, dy = seg.by - seg.ay;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 1.0e-18) return;
    auto pushPt = [&](double ix, double iy) {
        const double t = ((ix - seg.ax) * dx + (iy - seg.ay) * dy) / len2;
        if (t > 1.0e-6 && t < 1.0 - 1.0e-6) outTs.push_back(t);
    };
    for (const Cad2DSnapSegment& b : bounds.segments) {
        double ix = 0.0, iy = 0.0;
        if (SnapSegmentIntersection(seg, b, ix, iy)) pushPt(ix, iy);
    }
    for (const Cad2DSnapConic& k : bounds.conics) {
        double ix[2]{}, iy[2]{};
        const size_t n = SnapSegmentConicIntersections(seg, k, ix, iy);
        for (size_t i = 0; i < n; ++i) pushPt(ix[i], iy[i]);
    }
    DedupeSortedDoubles(outTs, 1.0e-6);
}

void CollectConicCutAngles(const Cad2DSnapConic& conic, const Cad2DBoundarySet& bounds,
    std::vector<double>& outAngles) {
    auto pushPt = [&](double ix, double iy) {
        const double a = NormalizeAngleTwoPi(conic.ParameterOf(ix, iy));
        if (SnapAngleInSweep(conic, a)) outAngles.push_back(a);
    };
    for (const Cad2DSnapSegment& b : bounds.segments) {
        double ix[2]{}, iy[2]{};
        const size_t n = SnapSegmentConicIntersections(b, conic, ix, iy);
        for (size_t i = 0; i < n; ++i) pushPt(ix[i], iy[i]);
    }
    for (const Cad2DSnapConic& k : bounds.conics) {
        double ix[4]{}, iy[4]{};
        const size_t n = ConicConicIntersections(conic, k, ix, iy);
        for (size_t i = 0; i < n; ++i) pushPt(ix[i], iy[i]);
    }
    DedupeSortedDoubles(outAngles, 1.0e-5);
}

bool BracketSegmentTrim(const Cad2DSnapSegment& seg, double px, double py,
    const Cad2DBoundarySet& bounds, double& outTLo, double& outTHi) {
    std::vector<double> ts;
    CollectSegmentCutTs(seg, bounds, ts);
    if (ts.empty()) return false;
    const double dx = seg.bx - seg.ax, dy = seg.by - seg.ay;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 1.0e-18) return false;
    const double tClick = std::clamp(((px - seg.ax) * dx + (py - seg.ay) * dy) / len2, 0.0, 1.0);
    outTLo = 0.0;
    outTHi = 1.0;
    for (double t : ts) {
        if (t < tClick) outTLo = t;
        else if (t > tClick) { outTHi = t; break; }
    }
    return (outTLo > 1.0e-6 || outTHi < 1.0 - 1.0e-6) && (outTHi - outTLo > 1.0e-6);
}

// Ray from (ox, oy) along unit (dx, dy) intersected with segment and conic boundaries.
bool FindNearestRayHit(double ox, double oy, double dx, double dy,
    const Cad2DBoundarySet& bounds, double& outX, double& outY) {
    double bestT = DBL_MAX;
    bool found = false;
    for (const Cad2DSnapSegment& b : bounds.segments) {
        const double sx = b.bx - b.ax, sy = b.by - b.ay;
        const double denom = dx * sy - dy * sx;
        if (std::abs(denom) <= 1.0e-15) continue;
        const double t = ((b.ax - ox) * sy - (b.ay - oy) * sx) / denom;
        const double u = ((b.ax - ox) * dy - (b.ay - oy) * dx) / denom;
        if (t > 1.0e-5 && u >= -1.0e-6 && u <= 1.0 + 1.0e-6 && t < bestT) {
            bestT = t; found = true;
        }
    }
    for (const Cad2DSnapConic& k : bounds.conics) {
        const double rx = std::abs(k.rx), ry = std::abs(k.ry);
        if (rx <= 1.0e-12 || ry <= 1.0e-12) continue;
        const double c = std::cos(k.rotation), s = std::sin(k.rotation);
        const double px = ox - k.cx, py = oy - k.cy;
        const double p0x = (px * c + py * s) / rx, p0y = (-px * s + py * c) / ry;
        const double dux = (dx * c + dy * s) / rx, duy = (-dx * s + dy * c) / ry;
        const double a = dux * dux + duy * duy;
        if (a <= 1.0e-18) continue;
        const double bb = 2.0 * (p0x * dux + p0y * duy);
        const double cc = p0x * p0x + p0y * p0y - 1.0;
        const double disc = bb * bb - 4.0 * a * cc;
        if (disc < 0.0) continue;
        const double root = std::sqrt(disc);
        const double roots[2] = { (-bb - root) / (2.0 * a), (-bb + root) / (2.0 * a) };
        for (double t : roots) {
            if (t <= 1.0e-5 || t >= bestT) continue;
            const double hx = ox + t * dx, hy = oy + t * dy;
            if (!SnapAngleInSweep(k, k.ParameterOf(hx, hy))) continue;
            bestT = t; found = true;
        }
    }
    if (!found) return false;
    outX = ox + bestT * dx;
    outY = oy + bestT * dy;
    return true;
}

bool FindNearestArcExtendHit(const Cad2DArcRecordCPU& r, bool extendEnd,
    const Cad2DBoundarySet& bounds, double& outX, double& outY) {
    Cad2DSnapConic full{};
    full.cx = r.centerX; full.cy = r.centerY; full.rx = r.radiusX; full.ry = r.radiusY;
    full.rotation = r.rotationRadians; full.isArc = false; full.objectId = r.memoryID;
    std::vector<double> angles;
    CollectConicCutAngles(full, bounds, angles);
    if (angles.empty()) return false;
    const double aStart = NormalizeAngleTwoPi(full.ParameterOf(r.startX, r.startY));
    const double aEnd = NormalizeAngleTwoPi(full.ParameterOf(r.endX, r.endY));
    double bestDelta = DBL_MAX;
    double bestAngle = 0.0;
    for (double a : angles) {
        const double delta = extendEnd
            ? NormalizeAngleTwoPi(a - aEnd)
            : NormalizeAngleTwoPi(aStart - a);
        if (delta > 1.0e-5 && delta < kSnapTwoPi - 1.0e-5 && delta < bestDelta) {
            bestDelta = delta;
            bestAngle = a;
        }
    }
    if (bestDelta == DBL_MAX) return false;
    full.PointAt(bestAngle, outX, outY);
    return true;
}

struct Cad2DPickTarget {
    VishwakarmaStorage::ObjectType type = VishwakarmaStorage::ObjectType::Unknown;
    META_DATA* obj = nullptr;
    uint32_t segIndex = 0;
};

bool FindNearestTrimTargetLocked(const DATASETTAB& tab, uint64_t container,
    double xCU, double yCU, double tolCU, bool forExtend, Cad2DPickTarget& out) {
    out = Cad2DPickTarget{};
    double bestDist = tolCU;
    for (const StoredObject2D& entry : tab.storageObjects2D) {
        if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) continue;
        switch (entry.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
            const double d = DistPointToSegment(xCU, yCU, r.x1, r.y1, r.x2, r.y2);
            if (d < bestDist) { bestDist = d; out = { entry.objectType, entry.object, 0 }; }
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(entry.object);
            const Cad2DPoint2D* pts = r.points.data();
            const uint32_t cnt = r.points.count();
            for (uint32_t i = 1; i < cnt; ++i) {
                const double d = DistPointToSegment(xCU, yCU, pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y);
                if (d < bestDist) { bestDist = d; out = { entry.objectType, entry.object, i - 1 }; }
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D: {
            if (forExtend) break;
            const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(entry.object);
            if (r.radius <= 0.0) break;
            const uint32_t n = ClampedPolygonLineSegmentCount(r.lineSegmentCount);
            const double step = 360.0 / static_cast<double>(n);
            for (uint32_t i = 0; i < n; ++i) {
                const double a0 = (r.rotationDegrees + step * i) * kDegreesToRadians;
                const double a1 = (r.rotationDegrees + step * ((i + 1) % n)) * kDegreesToRadians;
                const double d = DistPointToSegment(xCU, yCU,
                    r.centerX + std::sin(a0) * r.radius, r.centerY + std::cos(a0) * r.radius,
                    r.centerX + std::sin(a1) * r.radius, r.centerY + std::cos(a1) * r.radius);
                if (d < bestDist) { bestDist = d; out = { entry.objectType, entry.object, i }; }
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            if (forExtend) break;
            const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(entry.object);
            if (r.width <= 0.0 || r.height <= 0.0) break;
            Cad2DDouble2 c[4]{};
            ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, c);
            for (uint32_t i = 0; i < 4; ++i) {
                const double d = DistPointToSegment(xCU, yCU, c[i].x, c[i].y, c[(i + 1) & 3].x, c[(i + 1) & 3].y);
                if (d < bestDist) { bestDist = d; out = { entry.objectType, entry.object, i }; }
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            if (forExtend) break;
            const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(entry.object);
            const double d = DistPointToCircle(xCU, yCU, r.centerX, r.centerY, r.radius);
            if (d < bestDist) { bestDist = d; out = { entry.objectType, entry.object, 0 }; }
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            const auto& r = *static_cast<const Cad2DArcRecordCPU*>(entry.object);
            const double d = DistPointToArc2D(xCU, yCU, r);
            if (d < bestDist) { bestDist = d; out = { entry.objectType, entry.object, 0 }; }
            break;
        }
        default: break;
        }
    }
    return out.obj != nullptr;
}

void AppendTrimHoverPreview(DATASETTAB& tab, TabCad2DStorage& s, double xCU, double yCU, Cad2DPreviewGpu& out) {
    if (!tab.storageObjectsMutex) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(static_cast<double>(view.zoomPixelsPerCU.load(std::memory_order_acquire)),
        static_cast<double>(kCad2DZoomMinPixelsPerCU));
    const double tolCU = 8.0 / zoom;

    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
    Cad2DPickTarget target{};
    if (!FindNearestTrimTargetLocked(tab, container, xCU, yCU, tolCU, false, target)) return;
    Cad2DBoundarySet bounds;
    CollectTrimExtendBoundariesLocked(tab, s, container, target.obj->memoryID, bounds);

    auto previewSeg = [&](const Cad2DSnapSegment& seg) {
        double tLo = 0.0, tHi = 1.0;
        if (!BracketSegmentTrim(seg, xCU, yCU, bounds, tLo, tHi)) return;
        const double dx = seg.bx - seg.ax, dy = seg.by - seg.ay;
        out.lines.push_back(ToGpuLineRecord(
            seg.ax + tLo * dx, seg.ay + tLo * dy, seg.ax + tHi * dx, seg.ay + tHi * dy,
            2.5f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
    };

    switch (target.type) {
    case VishwakarmaStorage::ObjectType::Line2D: {
        const auto& r = *static_cast<const Cad2DLineRecordCPU*>(target.obj);
        previewSeg({ r.x1, r.y1, r.x2, r.y2, r.memoryID });
        break;
    }
    case VishwakarmaStorage::ObjectType::Polyline2D: {
        const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(target.obj);
        const Cad2DPoint2D* pts = r.points.data();
        if (target.segIndex + 1 < r.points.count()) {
            previewSeg({ pts[target.segIndex].x, pts[target.segIndex].y,
                         pts[target.segIndex + 1].x, pts[target.segIndex + 1].y, r.memoryID });
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Polygon2D: {
        const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(target.obj);
        const uint32_t n = ClampedPolygonLineSegmentCount(r.lineSegmentCount);
        const double step = 360.0 / static_cast<double>(n);
        const double a0 = (r.rotationDegrees + step * target.segIndex) * kDegreesToRadians;
        const double a1 = (r.rotationDegrees + step * ((target.segIndex + 1) % n)) * kDegreesToRadians;
        previewSeg({ r.centerX + std::sin(a0) * r.radius, r.centerY + std::cos(a0) * r.radius,
                     r.centerX + std::sin(a1) * r.radius, r.centerY + std::cos(a1) * r.radius, r.memoryID });
        break;
    }
    case VishwakarmaStorage::ObjectType::Rectangle2D: {
        const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(target.obj);
        Cad2DDouble2 c[4]{};
        ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, c);
        const Cad2DDouble2& a = c[target.segIndex & 3];
        const Cad2DDouble2& b = c[(target.segIndex + 1) & 3];
        previewSeg({ a.x, a.y, b.x, b.y, r.memoryID });
        break;
    }
    case VishwakarmaStorage::ObjectType::Circle2D: {
        const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(target.obj);
        Cad2DSnapConic k{}; k.cx = r.centerX; k.cy = r.centerY; k.rx = r.radius; k.ry = r.radius; k.objectId = r.memoryID;
        std::vector<double> angles;
        CollectConicCutAngles(k, bounds, angles);
        if (angles.size() < 2) break;
        const double aClick = NormalizeAngleTwoPi(k.ParameterOf(xCU, yCU));
        size_t idx = 0;
        for (size_t i = 0; i < angles.size(); ++i) {
            if (angles[i] <= aClick) idx = i;
        }
        const double aLo = angles[idx];
        const double aHi = angles[(idx + 1) % angles.size()];
        double sx = 0.0, sy = 0.0, ex = 0.0, ey = 0.0;
        k.PointAt(aLo, sx, sy); k.PointAt(aHi, ex, ey);
        out.curves.push_back(ToGpuArcRecord(r.centerX, r.centerY, r.radius, r.radius, 0.0,
            sx, sy, ex, ey, 2.5f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
        break;
    }
    case VishwakarmaStorage::ObjectType::Arc2D: {
        const auto& r = *static_cast<const Cad2DArcRecordCPU*>(target.obj);
        Cad2DSnapConic k{}; k.cx = r.centerX; k.cy = r.centerY; k.rx = r.radiusX; k.ry = r.radiusY;
        k.rotation = r.rotationRadians; k.isArc = true;
        k.startAngle = k.ParameterOf(r.startX, r.startY);
        k.endAngle = k.ParameterOf(r.endX, r.endY);
        k.objectId = r.memoryID;
        std::vector<double> cuts;
        CollectConicCutAngles(k, bounds, cuts);
        const double aS = NormalizeAngleTwoPi(k.startAngle);
        const double sweep = NormalizeAngleTwoPi(k.endAngle - aS);
        std::vector<double> rel;
        for (double a : cuts) {
            const double d = NormalizeAngleTwoPi(a - aS);
            if (d > 1.0e-5 && d < sweep - 1.0e-5) rel.push_back(d);
        }
        if (rel.empty()) break;
        DedupeSortedDoubles(rel, 1.0e-5);
        const double clickRel = NormalizeAngleTwoPi(k.ParameterOf(xCU, yCU) - aS);
        double lo = 0.0, hi = sweep;
        for (double d : rel) {
            if (d < clickRel) lo = d;
            else if (d > clickRel) { hi = d; break; }
        }
        double sx = 0.0, sy = 0.0, ex = 0.0, ey = 0.0;
        k.PointAt(aS + lo, sx, sy); k.PointAt(aS + hi, ex, ey);
        out.curves.push_back(ToGpuArcRecord(r.centerX, r.centerY, r.radiusX, r.radiusY, r.rotationRadians,
            sx, sy, ex, ey, 2.5f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
        break;
    }
    default: break;
    }
}

void AppendExtendHoverPreview(DATASETTAB& tab, TabCad2DStorage& s, double xCU, double yCU, Cad2DPreviewGpu& out) {
    if (!tab.storageObjectsMutex) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(static_cast<double>(view.zoomPixelsPerCU.load(std::memory_order_acquire)),
        static_cast<double>(kCad2DZoomMinPixelsPerCU));
    const double tolCU = 8.0 / zoom;

    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
    Cad2DPickTarget target{};
    if (!FindNearestTrimTargetLocked(tab, container, xCU, yCU, tolCU, true, target)) return;
    Cad2DBoundarySet bounds;
    CollectTrimExtendBoundariesLocked(tab, s, container, target.obj->memoryID, bounds);

    auto previewRay = [&](double ox, double oy, double otherX, double otherY) {
        const double vx = ox - otherX, vy = oy - otherY;
        const double len = std::hypot(vx, vy);
        if (len <= 1.0e-12) return;
        double hx = 0.0, hy = 0.0;
        if (FindNearestRayHit(ox, oy, vx / len, vy / len, bounds, hx, hy)) {
            out.lines.push_back(ToGpuLineRecord(ox, oy, hx, hy,
                2.5f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
        }
    };

    switch (target.type) {
    case VishwakarmaStorage::ObjectType::Line2D: {
        const auto& r = *static_cast<const Cad2DLineRecordCPU*>(target.obj);
        if (std::hypot(xCU - r.x1, yCU - r.y1) <= std::hypot(xCU - r.x2, yCU - r.y2)) {
            previewRay(r.x1, r.y1, r.x2, r.y2);
        } else {
            previewRay(r.x2, r.y2, r.x1, r.y1);
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Polyline2D: {
        const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(target.obj);
        const uint32_t cnt = r.points.count();
        if (cnt < 2) break;
        const Cad2DPoint2D* pts = r.points.data();
        const double dStart = std::hypot(xCU - pts[0].x, yCU - pts[0].y);
        const double dEnd = std::hypot(xCU - pts[cnt - 1].x, yCU - pts[cnt - 1].y);
        if (dStart <= dEnd) previewRay(pts[0].x, pts[0].y, pts[1].x, pts[1].y);
        else previewRay(pts[cnt - 1].x, pts[cnt - 1].y, pts[cnt - 2].x, pts[cnt - 2].y);
        break;
    }
    case VishwakarmaStorage::ObjectType::Arc2D: {
        const auto& r = *static_cast<const Cad2DArcRecordCPU*>(target.obj);
        const bool extendEnd = std::hypot(xCU - r.endX, yCU - r.endY) < std::hypot(xCU - r.startX, yCU - r.startY);
        double hx = 0.0, hy = 0.0;
        if (FindNearestArcExtendHit(r, extendEnd, bounds, hx, hy)) {
            out.curves.push_back(ToGpuArcRecord(r.centerX, r.centerY, r.radiusX, r.radiusY, r.rotationRadians,
                extendEnd ? r.endX : hx, extendEnd ? r.endY : hy,
                extendEnd ? hx : r.startX, extendEnd ? hy : r.startY,
                2.5f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR));
        }
        break;
    }
    default: break;
    }
}

void HandleTrim2DClick(DATASETTAB& tab, double xCU, double yCU) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(static_cast<double>(view.zoomPixelsPerCU.load(std::memory_order_acquire)),
        static_cast<double>(kCad2DZoomMinPixelsPerCU));
    const double tolCU = 8.0 / zoom;

    std::vector<CommandToCopyThread2D> gpuCmds;
    uint64_t softDeletedId = 0;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        Cad2DPickTarget target{};
        if (!FindNearestTrimTargetLocked(tab, container, xCU, yCU, tolCU, false, target)) return;
        Cad2DBoundarySet bounds;
        CollectTrimExtendBoundariesLocked(tab, s, container, target.obj->memoryID, bounds);

        auto pushNewLine = [&](double x1, double y1, double x2, double y2,
            float lw, Cad2DLineWeightMode lwm, uint32_t col) {
            if (std::hypot(x2 - x1, y2 - y1) <= 1.0e-7) return;
            auto* l = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
            l->memoryIDContainer = container;
            l->x1 = x1; l->y1 = y1; l->x2 = x2; l->y2 = y2;
            l->lineWeight = lw; l->lineWeightMode = lwm; l->colorABGR = col;
            l->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
            tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Line2D, l->memoryID, l });
            tab.allIDsInThisTab.push_back(l->memoryID);
            RecordObjectChange(tab, l->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Line2D);
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab.tabID, VishwakarmaStorage::ObjectType::Line2D, l, false, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        };

        auto hideTarget = [&]() {
            RecordObjectChange(tab, target.obj->memoryID, TransactionOpType::SoftDelete, target.type);
            target.obj->isDeleted = true;
            target.obj->dataVersion++;
            softDeletedId = target.obj->memoryID;
            CommandToCopyThread2D cmd{};
            cmd.type = CommandToCopyThread2DType::HideObject;
            cmd.id = target.obj->memoryID; cmd.tabID = tab.tabID; cmd.containerMemoryId = container;
            gpuCmds.push_back(std::move(cmd));
        };

        auto updateTarget = [&]() {
            target.obj->dataVersion++;
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab.tabID, target.type, target.obj, true, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        };

        switch (target.type) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            auto* r = static_cast<Cad2DLineRecordCPU*>(target.obj);
            double tLo = 0.0, tHi = 1.0;
            if (!BracketSegmentTrim({ r->x1, r->y1, r->x2, r->y2, r->memoryID }, xCU, yCU, bounds, tLo, tHi)) return;
            const double x1 = r->x1, y1 = r->y1, x2 = r->x2, y2 = r->y2;
            const double dx = x2 - x1, dy = y2 - y1;
            const float lw = r->lineWeight; const Cad2DLineWeightMode lwm = r->lineWeightMode; const uint32_t col = r->colorABGR;
            TransactionBegin(tab, Commands::EDIT_TRIM, TransactionKind::UserEdit);
            if (tLo <= 1.0e-6) {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                r->x1 = x1 + tHi * dx; r->y1 = y1 + tHi * dy;
                updateTarget();
            } else if (tHi >= 1.0 - 1.0e-6) {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                r->x2 = x1 + tLo * dx; r->y2 = y1 + tLo * dy;
                updateTarget();
            } else {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                r->x2 = x1 + tLo * dx; r->y2 = y1 + tLo * dy;
                updateTarget();
                pushNewLine(x1 + tHi * dx, y1 + tHi * dy, x2, y2, lw, lwm, col);
            }
            TransactionCommit(tab);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            auto* r = static_cast<Cad2DPolylineRecordCPU*>(target.obj);
            const uint32_t cnt = r->points.count();
            if (target.segIndex + 1 >= cnt) return;
            std::vector<Cad2DPoint2D> pts(r->points.data(), r->points.data() + cnt);
            const uint32_t si = target.segIndex;
            const Cad2DSnapSegment seg{ pts[si].x, pts[si].y, pts[si + 1].x, pts[si + 1].y, r->memoryID };
            double tLo = 0.0, tHi = 1.0;
            if (!BracketSegmentTrim(seg, xCU, yCU, bounds, tLo, tHi)) return;
            const double dx = seg.bx - seg.ax, dy = seg.by - seg.ay;
            std::vector<Cad2DPoint2D> leftPts(pts.begin(), pts.begin() + si + 1);
            if (tLo > 1.0e-6) leftPts.push_back({ seg.ax + tLo * dx, seg.ay + tLo * dy });
            std::vector<Cad2DPoint2D> rightPts;
            if (tHi < 1.0 - 1.0e-6) rightPts.push_back({ seg.ax + tHi * dx, seg.ay + tHi * dy });
            rightPts.insert(rightPts.end(), pts.begin() + si + 1, pts.end());

            const float lw = r->lineWeight; const Cad2DLineWeightMode lwm = r->lineWeightMode; const uint32_t col = r->colorABGR;
            const uint16_t sv = r->schemaVersion;
            TransactionBegin(tab, Commands::EDIT_TRIM, TransactionKind::UserEdit);
            if (leftPts.size() >= 2 && rightPts.size() >= 2) {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                r->setPoints(leftPts);
                updateTarget();
                auto* np = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
                np->memoryIDContainer = container;
                np->setPoints(rightPts);
                np->lineWeight = lw; np->lineWeightMode = lwm; np->colorABGR = col; np->schemaVersion = sv;
                tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Polyline2D, np->memoryID, np });
                tab.allIDsInThisTab.push_back(np->memoryID);
                RecordObjectChange(tab, np->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Polyline2D);
                CommandToCopyThread2D cmd{};
                if (BuildGpuCommandFor2DObject(tab.tabID, VishwakarmaStorage::ObjectType::Polyline2D, np, false, cmd)) {
                    gpuCmds.push_back(std::move(cmd));
                }
            } else if (leftPts.size() >= 2) {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                r->setPoints(leftPts);
                updateTarget();
            } else if (rightPts.size() >= 2) {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                r->setPoints(rightPts);
                updateTarget();
            } else {
                hideTarget();
            }
            TransactionCommit(tab);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D:
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            std::vector<Cad2DDouble2> corners;
            float lw = 1.0f; Cad2DLineWeightMode lwm = Cad2DLineWeightMode::ScreenPixel; uint32_t col = 0xFF000000u;
            if (target.type == VishwakarmaStorage::ObjectType::Polygon2D) {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(target.obj);
                const uint32_t n = ClampedPolygonLineSegmentCount(r.lineSegmentCount);
                const double step = 360.0 / static_cast<double>(n);
                corners.resize(n);
                for (uint32_t i = 0; i < n; ++i) {
                    const double a = (r.rotationDegrees + step * i) * kDegreesToRadians;
                    corners[i] = { r.centerX + std::sin(a) * r.radius, r.centerY + std::cos(a) * r.radius };
                }
                lw = r.lineWeight; lwm = r.lineWeightMode; col = r.colorABGR;
            } else {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(target.obj);
                corners.resize(4);
                ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, corners.data());
                lw = r.lineWeight; lwm = r.lineWeightMode; col = r.colorABGR;
            }
            const uint32_t n = static_cast<uint32_t>(corners.size());
            const uint32_t si = target.segIndex % n;
            const Cad2DSnapSegment seg{ corners[si].x, corners[si].y, corners[(si + 1) % n].x, corners[(si + 1) % n].y, target.obj->memoryID };
            double tLo = 0.0, tHi = 1.0;
            if (!BracketSegmentTrim(seg, xCU, yCU, bounds, tLo, tHi)) return;
            const double dx = seg.bx - seg.ax, dy = seg.by - seg.ay;
            TransactionBegin(tab, Commands::EDIT_TRIM, TransactionKind::UserEdit);
            hideTarget();
            for (uint32_t i = 0; i < n; ++i) {
                if (i == si) {
                    if (tLo > 1.0e-6) pushNewLine(seg.ax, seg.ay, seg.ax + tLo * dx, seg.ay + tLo * dy, lw, lwm, col);
                    if (tHi < 1.0 - 1.0e-6) pushNewLine(seg.ax + tHi * dx, seg.ay + tHi * dy, seg.bx, seg.by, lw, lwm, col);
                } else {
                    const Cad2DDouble2& a = corners[i]; const Cad2DDouble2& b = corners[(i + 1) % n];
                    pushNewLine(a.x, a.y, b.x, b.y, lw, lwm, col);
                }
            }
            TransactionCommit(tab);
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(target.obj);
            Cad2DSnapConic k{}; k.cx = r.centerX; k.cy = r.centerY; k.rx = r.radius; k.ry = r.radius; k.objectId = r.memoryID;
            std::vector<double> angles;
            CollectConicCutAngles(k, bounds, angles);
            if (angles.size() < 2) return;
            const double aClick = NormalizeAngleTwoPi(k.ParameterOf(xCU, yCU));
            size_t idx = 0;
            for (size_t i = 0; i < angles.size(); ++i) if (angles[i] <= aClick) idx = i;
            const double aKeepStart = angles[(idx + 1) % angles.size()];
            const double aKeepEnd = angles[idx];
            double sx = 0.0, sy = 0.0, ex = 0.0, ey = 0.0;
            k.PointAt(aKeepStart, sx, sy); k.PointAt(aKeepEnd, ex, ey);
            const double cx = r.centerX, cy = r.centerY, rad = r.radius;
            const float lw = r.lineWeight; const Cad2DLineWeightMode lwm = r.lineWeightMode; const uint32_t col = r.colorABGR;
            TransactionBegin(tab, Commands::EDIT_TRIM, TransactionKind::UserEdit);
            hideTarget();
            auto* arc = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
            arc->memoryIDContainer = container;
            arc->centerX = cx; arc->centerY = cy; arc->radiusX = rad; arc->radiusY = rad;
            arc->rotationRadians = 0.0;
            arc->startX = sx; arc->startY = sy; arc->endX = ex; arc->endY = ey;
            arc->lineWeight = lw; arc->lineWeightMode = lwm; arc->colorABGR = col;
            arc->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
            tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Arc2D, arc->memoryID, arc });
            tab.allIDsInThisTab.push_back(arc->memoryID);
            RecordObjectChange(tab, arc->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Arc2D);
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab.tabID, VishwakarmaStorage::ObjectType::Arc2D, arc, false, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
            TransactionCommit(tab);
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            auto* r = static_cast<Cad2DArcRecordCPU*>(target.obj);
            Cad2DSnapConic k{}; k.cx = r->centerX; k.cy = r->centerY; k.rx = r->radiusX; k.ry = r->radiusY;
            k.rotation = r->rotationRadians; k.isArc = true;
            k.startAngle = k.ParameterOf(r->startX, r->startY);
            k.endAngle = k.ParameterOf(r->endX, r->endY);
            k.objectId = r->memoryID;
            std::vector<double> cuts;
            CollectConicCutAngles(k, bounds, cuts);
            const double aS = NormalizeAngleTwoPi(k.startAngle);
            const double sweep = NormalizeAngleTwoPi(k.endAngle - aS);
            std::vector<double> rel;
            for (double a : cuts) {
                const double d = NormalizeAngleTwoPi(a - aS);
                if (d > 1.0e-5 && d < sweep - 1.0e-5) rel.push_back(d);
            }
            if (rel.empty()) return;
            DedupeSortedDoubles(rel, 1.0e-5);
            const double clickRel = NormalizeAngleTwoPi(k.ParameterOf(xCU, yCU) - aS);
            double lo = 0.0, hi = sweep;
            for (double d : rel) {
                if (d < clickRel) lo = d;
                else if (d > clickRel) { hi = d; break; }
            }
            const double oldEndX = r->endX, oldEndY = r->endY;
            const double cx = r->centerX, cy = r->centerY, rx = r->radiusX, ry = r->radiusY, rot = r->rotationRadians;
            const float lw = r->lineWeight; const Cad2DLineWeightMode lwm = r->lineWeightMode; const uint32_t col = r->colorABGR;
            TransactionBegin(tab, Commands::EDIT_TRIM, TransactionKind::UserEdit);
            if (lo <= 1.0e-5) {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                k.PointAt(aS + hi, r->startX, r->startY);
                updateTarget();
            } else if (hi >= sweep - 1.0e-5) {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                k.PointAt(aS + lo, r->endX, r->endY);
                updateTarget();
            } else {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                k.PointAt(aS + lo, r->endX, r->endY);
                updateTarget();
                double sx2 = 0.0, sy2 = 0.0;
                k.PointAt(aS + hi, sx2, sy2);
                auto* a2 = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
                a2->memoryIDContainer = container;
                a2->centerX = cx; a2->centerY = cy; a2->radiusX = rx; a2->radiusY = ry;
                a2->rotationRadians = rot;
                a2->startX = sx2; a2->startY = sy2; a2->endX = oldEndX; a2->endY = oldEndY;
                a2->lineWeight = lw; a2->lineWeightMode = lwm; a2->colorABGR = col;
                a2->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
                tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Arc2D, a2->memoryID, a2 });
                tab.allIDsInThisTab.push_back(a2->memoryID);
                RecordObjectChange(tab, a2->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Arc2D);
                CommandToCopyThread2D cmd{};
                if (BuildGpuCommandFor2DObject(tab.tabID, VishwakarmaStorage::ObjectType::Arc2D, a2, false, cmd)) {
                    gpuCmds.push_back(std::move(cmd));
                }
            }
            TransactionCommit(tab);
            break;
        }
        default: break;
        }
    }
    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
    if (softDeletedId != 0) {
        std::unordered_set<uint64_t> prevSel;
        std::unordered_set<uint64_t> newSel;
        bool wasSelected = false;
        {
            std::lock_guard<std::mutex> lock(s.selection2DMutex);
            if (s.selectedObjectIds.count(softDeletedId) != 0) {
                prevSel = s.selectedObjectIds;
                s.selectedObjectIds.erase(softDeletedId);
                newSel = s.selectedObjectIds;
                wasSelected = true;
            }
        }
        if (wasSelected) Cad2DCommitSelectionChange(tab, container, prevSel, newSel);
    }
}

void HandleExtend2DClick(DATASETTAB& tab, double xCU, double yCU) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(static_cast<double>(view.zoomPixelsPerCU.load(std::memory_order_acquire)),
        static_cast<double>(kCad2DZoomMinPixelsPerCU));
    const double tolCU = 8.0 / zoom;

    std::vector<CommandToCopyThread2D> gpuCmds;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        Cad2DPickTarget target{};
        if (!FindNearestTrimTargetLocked(tab, container, xCU, yCU, tolCU, true, target)) return;
        Cad2DBoundarySet bounds;
        CollectTrimExtendBoundariesLocked(tab, s, container, target.obj->memoryID, bounds);

        auto updateTarget = [&]() {
            target.obj->dataVersion++;
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab.tabID, target.type, target.obj, true, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        };

        switch (target.type) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            auto* r = static_cast<Cad2DLineRecordCPU*>(target.obj);
            const bool moveStart = std::hypot(xCU - r->x1, yCU - r->y1) <= std::hypot(xCU - r->x2, yCU - r->y2);
            const double ox = moveStart ? r->x1 : r->x2, oy = moveStart ? r->y1 : r->y2;
            const double vx = ox - (moveStart ? r->x2 : r->x1), vy = oy - (moveStart ? r->y2 : r->y1);
            const double len = std::hypot(vx, vy);
            if (len <= 1.0e-12) return;
            double hx = 0.0, hy = 0.0;
            if (!FindNearestRayHit(ox, oy, vx / len, vy / len, bounds, hx, hy)) return;
            TransactionBegin(tab, Commands::EDIT_EXTEND, TransactionKind::UserEdit);
            RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
            if (moveStart) { r->x1 = hx; r->y1 = hy; }
            else { r->x2 = hx; r->y2 = hy; }
            updateTarget();
            TransactionCommit(tab);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            auto* r = static_cast<Cad2DPolylineRecordCPU*>(target.obj);
            const uint32_t cnt = r->points.count();
            if (cnt < 2) return;
            Cad2DPoint2D* pts = r->points.data();
            const bool moveStart = std::hypot(xCU - pts[0].x, yCU - pts[0].y) <=
                std::hypot(xCU - pts[cnt - 1].x, yCU - pts[cnt - 1].y);
            const uint32_t idx = moveStart ? 0u : cnt - 1u;
            const uint32_t adj = moveStart ? 1u : cnt - 2u;
            const double vx = pts[idx].x - pts[adj].x, vy = pts[idx].y - pts[adj].y;
            const double len = std::hypot(vx, vy);
            if (len <= 1.0e-12) return;
            double hx = 0.0, hy = 0.0;
            if (!FindNearestRayHit(pts[idx].x, pts[idx].y, vx / len, vy / len, bounds, hx, hy)) return;
            TransactionBegin(tab, Commands::EDIT_EXTEND, TransactionKind::UserEdit);
            RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
            pts[idx] = { hx, hy };
            updateTarget();
            TransactionCommit(tab);
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            auto* r = static_cast<Cad2DArcRecordCPU*>(target.obj);
            const bool extendEnd = std::hypot(xCU - r->endX, yCU - r->endY) <
                std::hypot(xCU - r->startX, yCU - r->startY);
            double hx = 0.0, hy = 0.0;
            if (!FindNearestArcExtendHit(*r, extendEnd, bounds, hx, hy)) return;
            TransactionBegin(tab, Commands::EDIT_EXTEND, TransactionKind::UserEdit);
            RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
            if (extendEnd) { r->endX = hx; r->endY = hy; }
            else { r->startX = hx; r->startY = hy; }
            updateTarget();
            TransactionCommit(tab);
            break;
        }
        default: break;
        }
    }
    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
}


// --- Selection transforms (Commands::EDIT_COPY/OFFSET/MIRROR/ROTATE/MOVE) -----------------------

constexpr double kPi2D = 3.14159265358979323846;

// Rigid point map p' = base + M * (p - pivot); covers translation, rotation and reflection.
struct Cad2DPointMapper {
    double pivotX = 0.0, pivotY = 0.0;
    double baseX = 0.0, baseY = 0.0;
    double m00 = 1.0, m01 = 0.0, m10 = 0.0, m11 = 1.0;

    Cad2DPoint2D Map(double x, double y) const {
        const double vx = x - pivotX, vy = y - pivotY;
        return { baseX + m00 * vx + m01 * vy, baseY + m10 * vx + m11 * vy };
    }
};

// Offset side for a polyline: +1 = left of the direction of travel, -1 = right, decided by which
// side of the segment nearest to the pick point the pick falls on.
bool PolylineOffsetSideFromPick(const std::vector<Cad2DPoint2D>& points, double px, double py,
    double& outSign) {
    double bestDist = 0.0;
    size_t bestSegment = points.size(); // Sentinel: no segment found yet.
    for (size_t i = 0; i + 1 < points.size(); ++i) {
        const double d = DistPointToSegment(px, py, points[i].x, points[i].y,
            points[i + 1].x, points[i + 1].y);
        if (bestSegment == points.size() || d < bestDist) { bestDist = d; bestSegment = i; }
    }
    if (bestSegment == points.size()) return false;
    const Cad2DPoint2D& a = points[bestSegment];
    const Cad2DPoint2D& b = points[bestSegment + 1];
    const double side = (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x);
    if (std::abs(side) <= 1.0e-12) return false; // Pick exactly on the line: side undefined.
    outSign = side > 0.0 ? 1.0 : -1.0;
    return true;
}

std::vector<Cad2DPoint2D> CleanPolylinePoints(const Cad2DPoint2D* points, uint32_t count) {
    std::vector<Cad2DPoint2D> cleaned;
    cleaned.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const Cad2DPoint2D& p = points[i];
        if (!cleaned.empty() &&
            std::hypot(p.x - cleaned.back().x, p.y - cleaned.back().y) <= 1.0e-12) continue;
        cleaned.push_back(p);
    }
    return cleaned;
}

// Offsets an open polyline to one side (sign: +1 left of travel, -1 right) with miter joins.
// Returns false when a segment is degenerate.
bool OffsetPolylinePoints(const std::vector<Cad2DPoint2D>& points, double distance, double sign,
    std::vector<Cad2DPoint2D>& outPoints) {
    if (points.size() < 2) return false;
    const size_t segmentCount = points.size() - 1;
    std::vector<Cad2DPoint2D> dirs(segmentCount);   // Unit segment directions.
    std::vector<Cad2DPoint2D> starts(segmentCount); // Offset segment start points.
    for (size_t i = 0; i < segmentCount; ++i) {
        const double dx = points[i + 1].x - points[i].x, dy = points[i + 1].y - points[i].y;
        const double len = std::hypot(dx, dy);
        if (len <= 1.0e-12) return false;
        dirs[i] = { dx / len, dy / len };
        starts[i] = { points[i].x - dirs[i].y * sign * distance,
                      points[i].y + dirs[i].x * sign * distance };
    }

    outPoints.resize(points.size());
    outPoints.front() = starts.front();
    outPoints.back() = { points.back().x - dirs.back().y * sign * distance,
                         points.back().y + dirs.back().x * sign * distance };
    for (size_t j = 1; j < segmentCount; ++j) {
        const Cad2DPoint2D& d0 = dirs[j - 1];
        const Cad2DPoint2D& d1 = dirs[j];
        const double cross = d0.x * d1.y - d0.y * d1.x;
        if (std::abs(cross) <= 1.0e-9) { // Nearly collinear: plain perpendicular offset.
            outPoints[j] = starts[j];
            continue;
        }
        // Miter join: intersect offset lines (starts[j-1] + t*d0) and (starts[j] + u*d1).
        const double wx = starts[j].x - starts[j - 1].x;
        const double wy = starts[j].y - starts[j - 1].y;
        const double t = (wx * d1.y - wy * d1.x) / cross;
        outPoints[j] = { starts[j - 1].x + d0.x * t, starts[j - 1].y + d0.y * t };
    }
    return true;
}

struct Cad2DTransformParams {
    Cad2DTransformKind kind = Cad2DTransformKind::None;
    bool makesCopy = false;
    double p2x = 0.0, p2y = 0.0;
    double offsetDistance = 0.0;
    double rotationDeltaRadians = 0.0;
    double mirrorLineAngleRadians = 0.0;
    double scaleFactor = 1.0;
    Cad2DPointMapper map{};
};

bool ComputeTransformParams(Cad2DTransformKind kind,
    double p1x, double p1y, double p2x, double p2y, double p3x, double p3y,
    Cad2DTransformParams& out) {
    out = Cad2DTransformParams{};
    out.kind = kind;
    out.makesCopy = kind == Cad2DTransformKind::Copy ||
        kind == Cad2DTransformKind::Offset || kind == Cad2DTransformKind::Mirror;
    out.p2x = p2x;
    out.p2y = p2y;
    out.offsetDistance = std::hypot(p2x - p1x, p2y - p1y);

    if (kind == Cad2DTransformKind::Copy || kind == Cad2DTransformKind::Move) {
        out.map.pivotX = p1x; out.map.pivotY = p1y; out.map.baseX = p2x; out.map.baseY = p2y;
    } else if (kind == Cad2DTransformKind::Rotate) {
        out.rotationDeltaRadians = std::atan2(p3y - p1y, p3x - p1x) - std::atan2(p2y - p1y, p2x - p1x);
        const double c = std::cos(out.rotationDeltaRadians), sn = std::sin(out.rotationDeltaRadians);
        out.map.pivotX = p1x; out.map.pivotY = p1y; out.map.baseX = p1x; out.map.baseY = p1y;
        out.map.m00 = c; out.map.m01 = -sn; out.map.m10 = sn; out.map.m11 = c;
    } else if (kind == Cad2DTransformKind::Mirror) {
        const double len = std::hypot(p2x - p1x, p2y - p1y);
        if (len <= 1.0e-9) return false;
        const double ux = (p2x - p1x) / len, uy = (p2y - p1y) / len;
        out.mirrorLineAngleRadians = std::atan2(uy, ux);
        out.map.pivotX = p1x; out.map.pivotY = p1y; out.map.baseX = p1x; out.map.baseY = p1y;
        out.map.m00 = 2.0 * ux * ux - 1.0; out.map.m01 = 2.0 * ux * uy;
        out.map.m10 = 2.0 * ux * uy;       out.map.m11 = 2.0 * uy * uy - 1.0;
    } else if (kind == Cad2DTransformKind::Scale) {
        const double d0 = std::hypot(p2x - p1x, p2y - p1y);
        const double d1 = std::hypot(p3x - p1x, p3y - p1y);
        if (d0 <= 1.0e-9 || d1 <= 1.0e-9) return false;
        out.scaleFactor = d1 / d0;
        out.map.pivotX = p1x; out.map.pivotY = p1y; out.map.baseX = p1x; out.map.baseY = p1y;
        out.map.m00 = out.scaleFactor; out.map.m01 = 0.0;
        out.map.m10 = 0.0;             out.map.m11 = out.scaleFactor;
    } else if (out.offsetDistance <= 1.0e-9) {
        return false;
    }
    return true;
}

bool TransformLineGeometry(const Cad2DLineRecordCPU& r, const Cad2DTransformParams& tp,
    double& ox1, double& oy1, double& ox2, double& oy2) {
    if (tp.kind == Cad2DTransformKind::Offset) {
        const double dirX = r.x2 - r.x1, dirY = r.y2 - r.y1;
        const double len = std::hypot(dirX, dirY);
        if (len <= 1.0e-12) return false;
        const double side = dirX * (tp.p2y - r.y1) - dirY * (tp.p2x - r.x1);
        if (std::abs(side) <= 1.0e-12) return false;
        const double sign = side > 0.0 ? 1.0 : -1.0;
        const double nx = -dirY / len * sign * tp.offsetDistance;
        const double ny = dirX / len * sign * tp.offsetDistance;
        ox1 = r.x1 + nx; oy1 = r.y1 + ny; ox2 = r.x2 + nx; oy2 = r.y2 + ny;
        return true;
    }
    const Cad2DPoint2D a = tp.map.Map(r.x1, r.y1);
    const Cad2DPoint2D b = tp.map.Map(r.x2, r.y2);
    ox1 = a.x; oy1 = a.y; ox2 = b.x; oy2 = b.y;
    return true;
}

bool TransformPolylineGeometry(const Cad2DPolylineRecordCPU& r, const Cad2DTransformParams& tp,
    std::vector<Cad2DPoint2D>& outPoints) {
    if (tp.kind == Cad2DTransformKind::Offset) {
        const std::vector<Cad2DPoint2D> cleaned = CleanPolylinePoints(r.points.data(), r.points.count());
        double sign = 0.0;
        if (!PolylineOffsetSideFromPick(cleaned, tp.p2x, tp.p2y, sign)) return false;
        return OffsetPolylinePoints(cleaned, tp.offsetDistance, sign, outPoints);
    }
    const uint32_t cnt = r.points.count();
    const Cad2DPoint2D* pts = r.points.data();
    outPoints.resize(cnt);
    for (uint32_t i = 0; i < cnt; ++i) outPoints[i] = tp.map.Map(pts[i].x, pts[i].y);
    return cnt >= 2;
}

bool TransformPolygonGeometry(const Cad2DPolygonRecordCPU& r, const Cad2DTransformParams& tp,
    double& ocx, double& ocy, double& orad, double& orotDeg) {
    ocx = r.centerX; ocy = r.centerY; orad = r.radius; orotDeg = r.rotationDegrees;
    if (tp.kind == Cad2DTransformKind::Offset) {
        if (r.radius <= 0.0) return false;
        const uint32_t n = std::clamp(r.lineSegmentCount, 3u, 16u);
        const double cosHalf = (std::max)(std::cos(kPi2D / (double)n), 1.0e-9);
        const double grow =
            std::hypot(tp.p2x - r.centerX, tp.p2y - r.centerY) > r.radius ? 1.0 : -1.0;
        orad = r.radius + grow * tp.offsetDistance / cosHalf;
        return orad > kMinPolygonRadiusCU;
    }
    const Cad2DPoint2D c = tp.map.Map(r.centerX, r.centerY);
    ocx = c.x; ocy = c.y;
    if (tp.kind == Cad2DTransformKind::Rotate) {
        orotDeg = r.rotationDegrees - tp.rotationDeltaRadians * 180.0 / kPi2D;
    } else if (tp.kind == Cad2DTransformKind::Mirror) {
        orotDeg = 180.0 - 2.0 * tp.mirrorLineAngleRadians * 180.0 / kPi2D - r.rotationDegrees;
    } else if (tp.kind == Cad2DTransformKind::Scale) {
        orad = r.radius * tp.scaleFactor;
        return orad > kMinPolygonRadiusCU;
    }
    return true;
}

bool TransformRectangleGeometry(const Cad2DRectangleRecordCPU& r, const Cad2DTransformParams& tp,
    double& ocx, double& ocy, double& ow, double& oh, double& orot) {
    ocx = r.centerX; ocy = r.centerY; ow = r.width; oh = r.height; orot = r.rotationRadians;
    if (tp.kind == Cad2DTransformKind::Offset) {
        const double dx = tp.p2x - r.centerX, dy = tp.p2y - r.centerY;
        const double cr = std::cos(r.rotationRadians), sr = std::sin(r.rotationRadians);
        const double lx = std::abs(dx * cr + dy * sr);
        const double ly = std::abs(-dx * sr + dy * cr);
        const double grow = (lx > r.width * 0.5 || ly > r.height * 0.5) ? 1.0 : -1.0;
        ow = r.width + grow * 2.0 * tp.offsetDistance;
        oh = r.height + grow * 2.0 * tp.offsetDistance;
        return ow > 1.0e-6 && oh > 1.0e-6;
    }
    const Cad2DPoint2D c = tp.map.Map(r.centerX, r.centerY);
    ocx = c.x; ocy = c.y;
    if (tp.kind == Cad2DTransformKind::Rotate) {
        orot = r.rotationRadians + tp.rotationDeltaRadians;
    } else if (tp.kind == Cad2DTransformKind::Mirror) {
        orot = 2.0 * tp.mirrorLineAngleRadians - r.rotationRadians;
    } else if (tp.kind == Cad2DTransformKind::Scale) {
        ow = r.width * tp.scaleFactor;
        oh = r.height * tp.scaleFactor;
        return ow > 1.0e-6 && oh > 1.0e-6;
    }
    return true;
}

bool TransformPointGeometry(const Cad2DPointRecordCPU& r, const Cad2DTransformParams& tp,
    double& ox, double& oy) {
    if (tp.kind == Cad2DTransformKind::Offset) return false;
    const Cad2DPoint2D p = tp.map.Map(r.x, r.y);
    ox = p.x; oy = p.y;
    return true;
}

bool TransformCircleGeometry(const Cad2DCircleRecordCPU& r, const Cad2DTransformParams& tp,
    double& ocx, double& ocy, double& orad) {
    ocx = r.centerX; ocy = r.centerY; orad = r.radius;
    if (tp.kind == Cad2DTransformKind::Offset) {
        const double grow =
            std::hypot(tp.p2x - r.centerX, tp.p2y - r.centerY) > r.radius ? 1.0 : -1.0;
        orad = r.radius + grow * tp.offsetDistance;
        return orad > kMinCurveRadiusCU;
    }
    const Cad2DPoint2D c = tp.map.Map(r.centerX, r.centerY);
    ocx = c.x; ocy = c.y;
    if (tp.kind == Cad2DTransformKind::Scale) {
        orad = r.radius * tp.scaleFactor;
        return orad > kMinCurveRadiusCU;
    }
    return true;
}

bool TransformEllipseGeometry(const Cad2DEllipseRecordCPU& r, const Cad2DTransformParams& tp,
    double& ocx, double& ocy, double& orx, double& ory, double& orot) {
    ocx = r.centerX; ocy = r.centerY; orx = r.radiusX; ory = r.radiusY; orot = r.rotationRadians;
    if (tp.kind == Cad2DTransformKind::Offset) {
        const double sx = (std::max)(std::abs(r.radiusX), 1.0e-9);
        const double sy = (std::max)(std::abs(r.radiusY), 1.0e-9);
        const double dx = tp.p2x - r.centerX, dy = tp.p2y - r.centerY;
        const double cr = std::cos(r.rotationRadians), sr = std::sin(r.rotationRadians);
        const double nx = (dx * cr + dy * sr) / sx;
        const double ny = (-dx * sr + dy * cr) / sy;
        const double grow = nx * nx + ny * ny > 1.0 ? 1.0 : -1.0;
        orx = r.radiusX + grow * tp.offsetDistance;
        ory = r.radiusY + grow * tp.offsetDistance;
        return orx > kMinCurveRadiusCU && ory > kMinCurveRadiusCU;
    }
    const Cad2DPoint2D c = tp.map.Map(r.centerX, r.centerY);
    ocx = c.x; ocy = c.y;
    if (tp.kind == Cad2DTransformKind::Rotate) {
        orot = r.rotationRadians + tp.rotationDeltaRadians;
    } else if (tp.kind == Cad2DTransformKind::Mirror) {
        orot = 2.0 * tp.mirrorLineAngleRadians - r.rotationRadians;
    } else if (tp.kind == Cad2DTransformKind::Scale) {
        orx = r.radiusX * tp.scaleFactor;
        ory = r.radiusY * tp.scaleFactor;
        return orx > kMinCurveRadiusCU && ory > kMinCurveRadiusCU;
    }
    return true;
}

bool TransformArcGeometry(const Cad2DArcRecordCPU& r, const Cad2DTransformParams& tp,
    double& ocx, double& ocy, double& orx, double& ory, double& orot,
    double& osx, double& osy, double& oex, double& oey) {
    ocx = r.centerX; ocy = r.centerY; orx = r.radiusX; ory = r.radiusY; orot = r.rotationRadians;
    osx = r.startX; osy = r.startY; oex = r.endX; oey = r.endY;
    if (tp.kind == Cad2DTransformKind::Offset) {
        const double sx = (std::max)(std::abs(r.radiusX), 1.0e-9);
        const double sy = (std::max)(std::abs(r.radiusY), 1.0e-9);
        const double cr = std::cos(r.rotationRadians), sr = std::sin(r.rotationRadians);
        const double dx = tp.p2x - r.centerX, dy = tp.p2y - r.centerY;
        const double nx = (dx * cr + dy * sr) / sx;
        const double ny = (-dx * sr + dy * cr) / sy;
        const double grow = nx * nx + ny * ny > 1.0 ? 1.0 : -1.0;
        orx = r.radiusX + grow * tp.offsetDistance;
        ory = r.radiusY + grow * tp.offsetDistance;
        if (orx <= kMinCurveRadiusCU || ory <= kMinCurveRadiusCU) return false;
        auto rescale = [&](double wx, double wy, double& ox, double& oy) {
            const double ex = wx - r.centerX, ey = wy - r.centerY;
            const double lx = (ex * cr + ey * sr) * (orx / sx);
            const double ly = (-ex * sr + ey * cr) * (ory / sy);
            ox = r.centerX + lx * cr - ly * sr;
            oy = r.centerY + lx * sr + ly * cr;
        };
        rescale(r.startX, r.startY, osx, osy);
        rescale(r.endX, r.endY, oex, oey);
        return true;
    }
    const Cad2DPoint2D c = tp.map.Map(r.centerX, r.centerY);
    const Cad2DPoint2D st = tp.map.Map(r.startX, r.startY);
    const Cad2DPoint2D en = tp.map.Map(r.endX, r.endY);
    ocx = c.x; ocy = c.y;
    if (tp.kind == Cad2DTransformKind::Rotate) {
        orot = r.rotationRadians + tp.rotationDeltaRadians;
    }
    if (tp.kind == Cad2DTransformKind::Scale) {
        orx = r.radiusX * tp.scaleFactor;
        ory = r.radiusY * tp.scaleFactor;
        if (orx <= kMinCurveRadiusCU || ory <= kMinCurveRadiusCU) return false;
    }
    if (tp.kind == Cad2DTransformKind::Mirror) {
        orot = 2.0 * tp.mirrorLineAngleRadians - r.rotationRadians;
        osx = en.x; osy = en.y; oex = st.x; oey = st.y;
    } else {
        osx = st.x; osy = st.y; oex = en.x; oey = en.y;
    }
    return true;
}

bool TransformTextGeometry(const Cad2DTextRecordCPU& r, const Cad2DTransformParams& tp,
    double& ox, double& oy, float& orot) {
    if (tp.kind == Cad2DTransformKind::Offset) return false;
    const Cad2DPoint2D o = tp.map.Map(r.x + (double)r.xOffsetCU, r.y + (double)r.yOffsetCU);
    const double offsetScale = tp.kind == Cad2DTransformKind::Scale ? tp.scaleFactor : 1.0;
    ox = o.x - (double)r.xOffsetCU * offsetScale;
    oy = o.y - (double)r.yOffsetCU * offsetScale;
    orot = r.rotationRadians;
    if (tp.kind == Cad2DTransformKind::Rotate) {
        orot = r.rotationRadians + (float)tp.rotationDeltaRadians;
    } else if (tp.kind == Cad2DTransformKind::Mirror) {
        orot = (float)(2.0 * tp.mirrorLineAngleRadians - (double)r.rotationRadians);
    }
    return true;
}

/* Preview path for EDIT_* transforms: resolves only the selected IDs in O(|selected| log N)
through storageObjects2D and appends parametric GPU records directly into `out` — zero arena
allocations, zero MemoryID burns on mouse moves. */
bool BuildTransform2DPreviewGpu(DATASETTAB& tab, Cad2DTransformKind kind,
    double p1x, double p1y, double p2x, double p2y, double p3x, double p3y,
    Cad2DPreviewGpu& out) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return false;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return false;

    std::vector<uint64_t> selectedIds;
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        if (s.selectedObjectIds.empty()) return false;
        selectedIds.assign(s.selectedObjectIds.begin(), s.selectedObjectIds.end());
    }

    Cad2DTransformParams tp{};
    if (!ComputeTransformParams(kind, p1x, p1y, p2x, p2y, p3x, p3y, tp)) return false;

    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
    std::vector<Cad2DPoint2D> polyPts;
    for (uint64_t id : selectedIds) {
        ResolvedObject res = FindGeometryObject2D(tab, id);
        if (!res || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
        switch (res.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& r = *static_cast<const Cad2DLineRecordCPU*>(res.object);
            double x1, y1, x2, y2;
            if (TransformLineGeometry(r, tp, x1, y1, x2, y2)) {
                out.lines.push_back(ToGpuLineRecord(x1, y1, x2, y2,
                    r.lineWeight, r.lineWeightMode, kCad2DPreviewColorABGR));
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(res.object);
            if (TransformPolylineGeometry(r, tp, polyPts)) {
                AppendPolylineLineRecords(polyPts.data(), (uint32_t)polyPts.size(),
                    r.lineWeight, r.lineWeightMode, kCad2DPreviewColorABGR, out.lines);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D: {
            const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
            double cx, cy, rad, rotDeg;
            if (TransformPolygonGeometry(r, tp, cx, cy, rad, rotDeg)) {
                AppendPolygonLineRecords(cx, cy, rad, r.lineSegmentCount, rotDeg,
                    r.lineWeight, r.lineWeightMode, kCad2DPreviewColorABGR, out.lines);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
            double cx, cy, w, h, rot;
            if (TransformRectangleGeometry(r, tp, cx, cy, w, h, rot)) {
                AppendRectangleLineRecords(cx, cy, w, h, rot,
                    r.lineWeight, r.lineWeightMode, kCad2DPreviewColorABGR, out.lines);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Point2D: {
            const auto& r = *static_cast<const Cad2DPointRecordCPU*>(res.object);
            double px, py;
            if (TransformPointGeometry(r, tp, px, py)) {
                AppendPointLineRecords(px, py, r.sizePx, kCad2DPreviewColorABGR, out.lines);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(res.object);
            double cx, cy, rad;
            if (TransformCircleGeometry(r, tp, cx, cy, rad)) {
                out.curves.push_back(ToGpuCircleRecord(cx, cy, rad,
                    r.lineWeight, r.lineWeightMode, kCad2DPreviewColorABGR));
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Ellipse2D: {
            const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(res.object);
            double cx, cy, rx, ry, rot;
            if (TransformEllipseGeometry(r, tp, cx, cy, rx, ry, rot)) {
                out.curves.push_back(ToGpuEllipseRecord(cx, cy, rx, ry, rot,
                    r.lineWeight, r.lineWeightMode, kCad2DPreviewColorABGR));
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            const auto& r = *static_cast<const Cad2DArcRecordCPU*>(res.object);
            double cx, cy, rx, ry, rot, sx, sy, ex, ey;
            if (TransformArcGeometry(r, tp, cx, cy, rx, ry, rot, sx, sy, ex, ey)) {
                out.curves.push_back(ToGpuArcRecord(cx, cy, rx, ry, rot, sx, sy, ex, ey,
                    r.lineWeight, r.lineWeightMode, kCad2DPreviewColorABGR));
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Text2D: {
            const auto& r = *static_cast<const Cad2DTextRecordCPU*>(res.object);
            double tx, ty;
            float trot;
            if (TransformTextGeometry(r, tp, tx, ty, trot)) {
                const float hScale = tp.kind == Cad2DTransformKind::Scale ? static_cast<float>(tp.scaleFactor) : 1.0f;
                AppendTextGeometry(tx, ty, r.textHeightCU * hScale, trot, kCad2DPreviewColorABGR, r.font,
                    r.justification, r.xOffsetCU * hScale, r.yOffsetCU * hScale, r.text.view(),
                    out.textVertices, out.textIndices);
            }
            break;
        }
        default: break;
        }
    }
    return true;
}

// Applies the armed transform to every selected object of the active Page2D. Move/Rotate update
// the arena records in place (ids preserved); Copy/Offset/Mirror allocate fresh arena objects.
void ApplyTransform2DToSelection(DATASETTAB& tab, Cad2DTransformKind kind,
    double p1x, double p1y, double p2x, double p2y, double p3x, double p3y) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;

    std::vector<uint64_t> selectedIds;
    {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        if (s.selectedObjectIds.empty()) return;
        selectedIds.assign(s.selectedObjectIds.begin(), s.selectedObjectIds.end());
    }

    Cad2DTransformParams tp{};
    if (!ComputeTransformParams(kind, p1x, p1y, p2x, p2y, p3x, p3y, tp)) return;

    std::vector<CommandToCopyThread2D> gpuCmds;
    bool needTextRebuild = false;

    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        // Snapshot pointers first so copying transforms can safely append to storageObjects2D.
        std::vector<ResolvedObject> targets;
        targets.reserve(selectedIds.size());
        for (uint64_t id : selectedIds) {
            ResolvedObject res = FindGeometryObject2D(tab, id);
            if (!res || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
            targets.push_back(res);
        }

        auto commandForKind = [](Cad2DTransformKind k) -> Commands {
            switch (k) {
            case Cad2DTransformKind::Move:   return Commands::EDIT_MOVE;
            case Cad2DTransformKind::Rotate: return Commands::EDIT_ROTATE;
            case Cad2DTransformKind::Copy:   return Commands::EDIT_COPY;
            case Cad2DTransformKind::Offset: return Commands::EDIT_OFFSET;
            case Cad2DTransformKind::Mirror: return Commands::EDIT_MIRROR;
            case Cad2DTransformKind::Scale:  return Commands::EDIT_SCALE;
            default:                         return Commands::INVALID;
            }
        };
        TransactionBegin(tab, commandForKind(kind), TransactionKind::UserEdit);

        auto appendCopy = [&](VishwakarmaStorage::ObjectType type, META_DATA* obj) {
            obj->memoryIDContainer = container;
            obj->memoryIDGenerator = 0; // Copies detach from any asset instance.
            tab.storageObjects2D.push_back({ type, obj->memoryID, obj });
            if (type == VishwakarmaStorage::ObjectType::Text2D) {
                tab.textObjects2D.push_back(static_cast<Cad2DTextRecordCPU*>(obj));
            }
            tab.allIDsInThisTab.push_back(obj->memoryID);
            RecordObjectChange(tab, obj->memoryID, TransactionOpType::Insert, type);
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab.tabID, type, obj, false, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        };

        auto emitModify = [&](VishwakarmaStorage::ObjectType type, META_DATA* obj) {
            obj->dataVersion++;
            if (type == VishwakarmaStorage::ObjectType::Text2D) {
                needTextRebuild = true;
                return;
            }
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab.tabID, type, obj, true, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        };

        std::vector<Cad2DPoint2D> polyPts;
        gpuCmds.reserve(targets.size());
        for (const ResolvedObject& res : targets) {
            switch (res.objectType) {
            case VishwakarmaStorage::ObjectType::Line2D: {
                auto* r = static_cast<Cad2DLineRecordCPU*>(res.object);
                double x1, y1, x2, y2;
                if (!TransformLineGeometry(*r, tp, x1, y1, x2, y2)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
                    c->x1 = x1; c->y1 = y1; c->x2 = x2; c->y2 = y2;
                    c->lineWeight = r->lineWeight; c->lineWeightMode = r->lineWeightMode;
                    c->colorABGR = r->colorABGR; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Line2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Line2D);
                    r->x1 = x1; r->y1 = y1; r->x2 = x2; r->y2 = y2;
                    emitModify(VishwakarmaStorage::ObjectType::Line2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                auto* r = static_cast<Cad2DPolylineRecordCPU*>(res.object);
                if (!TransformPolylineGeometry(*r, tp, polyPts)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
                    c->setPoints(polyPts);
                    c->lineWeight = r->lineWeight; c->lineWeightMode = r->lineWeightMode;
                    c->colorABGR = r->colorABGR; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Polyline2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Polyline2D);
                    r->setPoints(polyPts);
                    emitModify(VishwakarmaStorage::ObjectType::Polyline2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                auto* r = static_cast<Cad2DPolygonRecordCPU*>(res.object);
                double cx, cy, rad, rotDeg;
                if (!TransformPolygonGeometry(*r, tp, cx, cy, rad, rotDeg)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolygonRecordCPU();
                    c->lineSegmentCount = r->lineSegmentCount;
                    c->centerX = cx; c->centerY = cy; c->radius = rad; c->rotationDegrees = rotDeg;
                    c->lineWeight = r->lineWeight; c->lineWeightMode = r->lineWeightMode;
                    c->colorABGR = r->colorABGR; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Polygon2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Polygon2D);
                    r->centerX = cx; r->centerY = cy; r->radius = rad; r->rotationDegrees = rotDeg;
                    emitModify(VishwakarmaStorage::ObjectType::Polygon2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                auto* r = static_cast<Cad2DRectangleRecordCPU*>(res.object);
                double cx, cy, w, h, rot;
                if (!TransformRectangleGeometry(*r, tp, cx, cy, w, h, rot)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DRectangleRecordCPU();
                    c->centerX = cx; c->centerY = cy; c->width = w; c->height = h; c->rotationRadians = rot;
                    c->lineWeight = r->lineWeight; c->lineWeightMode = r->lineWeightMode;
                    c->colorABGR = r->colorABGR; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Rectangle2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Rectangle2D);
                    r->centerX = cx; r->centerY = cy; r->width = w; r->height = h; r->rotationRadians = rot;
                    emitModify(VishwakarmaStorage::ObjectType::Rectangle2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                auto* r = static_cast<Cad2DPointRecordCPU*>(res.object);
                double px, py;
                if (!TransformPointGeometry(*r, tp, px, py)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
                    c->x = px; c->y = py; c->sizePx = r->sizePx;
                    c->colorABGR = r->colorABGR; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Point2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Point2D);
                    r->x = px; r->y = py;
                    emitModify(VishwakarmaStorage::ObjectType::Point2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                auto* r = static_cast<Cad2DCircleRecordCPU*>(res.object);
                double cx, cy, rad;
                if (!TransformCircleGeometry(*r, tp, cx, cy, rad)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
                    c->centerX = cx; c->centerY = cy; c->radius = rad;
                    c->lineWeight = r->lineWeight; c->lineWeightMode = r->lineWeightMode;
                    c->colorABGR = r->colorABGR; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Circle2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Circle2D);
                    r->centerX = cx; r->centerY = cy; r->radius = rad;
                    emitModify(VishwakarmaStorage::ObjectType::Circle2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Ellipse2D: {
                auto* r = static_cast<Cad2DEllipseRecordCPU*>(res.object);
                double cx, cy, rx, ry, rot;
                if (!TransformEllipseGeometry(*r, tp, cx, cy, rx, ry, rot)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DEllipseRecordCPU();
                    c->centerX = cx; c->centerY = cy; c->radiusX = rx; c->radiusY = ry;
                    c->rotationRadians = rot;
                    c->lineWeight = r->lineWeight; c->lineWeightMode = r->lineWeightMode;
                    c->colorABGR = r->colorABGR; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Ellipse2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Ellipse2D);
                    r->centerX = cx; r->centerY = cy; r->radiusX = rx; r->radiusY = ry;
                    r->rotationRadians = rot;
                    emitModify(VishwakarmaStorage::ObjectType::Ellipse2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Arc2D: {
                auto* r = static_cast<Cad2DArcRecordCPU*>(res.object);
                double cx, cy, rx, ry, rot, sx, sy, ex, ey;
                if (!TransformArcGeometry(*r, tp, cx, cy, rx, ry, rot, sx, sy, ex, ey)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
                    c->centerX = cx; c->centerY = cy; c->radiusX = rx; c->radiusY = ry;
                    c->rotationRadians = rot;
                    c->startX = sx; c->startY = sy; c->endX = ex; c->endY = ey;
                    c->lineWeight = r->lineWeight; c->lineWeightMode = r->lineWeightMode;
                    c->colorABGR = r->colorABGR; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Arc2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Arc2D);
                    r->centerX = cx; r->centerY = cy; r->radiusX = rx; r->radiusY = ry;
                    r->rotationRadians = rot;
                    r->startX = sx; r->startY = sy; r->endX = ex; r->endY = ey;
                    emitModify(VishwakarmaStorage::ObjectType::Arc2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Text2D: {
                auto* r = static_cast<Cad2DTextRecordCPU*>(res.object);
                double tx, ty;
                float trot;
                if (!TransformTextGeometry(*r, tp, tx, ty, trot)) break;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
                    c->x = tx; c->y = ty; c->textHeightCU = r->textHeightCU;
                    c->rotationRadians = trot; c->colorABGR = r->colorABGR;
                    c->font = r->font; c->justification = r->justification;
                    c->xOffsetCU = r->xOffsetCU; c->yOffsetCU = r->yOffsetCU;
                    c->setText(r->text.view());
                    c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Text2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Text2D);
                    r->x = tx; r->y = ty; r->rotationRadians = trot;
                    if (tp.kind == Cad2DTransformKind::Scale) {
                        r->textHeightCU = static_cast<float>(static_cast<double>(r->textHeightCU) * tp.scaleFactor);
                        r->xOffsetCU = static_cast<float>(static_cast<double>(r->xOffsetCU) * tp.scaleFactor);
                        r->yOffsetCU = static_cast<float>(static_cast<double>(r->yOffsetCU) * tp.scaleFactor);
                    }
                    emitModify(VishwakarmaStorage::ObjectType::Text2D, r);
                }
                break;
            }
            default: break;
            }
        }
        TransactionCommit(tab);
    }

    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
    if (needTextRebuild) Cad2DRebuildContainerTextForGpu(tab, container);
}

void HandleTransform2DClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    const auto kind = static_cast<Cad2DTransformKind>(s.transform2DKind.load(std::memory_order_acquire));
    if (kind == Cad2DTransformKind::None) return;
    const uint32_t step = s.transform2DStep.load(std::memory_order_acquire);
    const uint32_t pointsNeeded = (kind == Cad2DTransformKind::Rotate || kind == Cad2DTransformKind::Scale) ? 3u : 2u;

    if (step == 0) {
        s.transform2DP1XCU.store(xCU, std::memory_order_release);
        s.transform2DP1YCU.store(yCU, std::memory_order_release);
        s.transform2DStep.store(1, std::memory_order_release);
        return;
    }

    const double p1x = s.transform2DP1XCU.load(std::memory_order_acquire);
    const double p1y = s.transform2DP1YCU.load(std::memory_order_acquire);
    if (std::hypot(xCU - p1x, yCU - p1y) <= 1.0e-9) return; // Coincident with the first point.

    if (step == 1 && pointsNeeded == 3) {
        s.transform2DP2XCU.store(xCU, std::memory_order_release);
        s.transform2DP2YCU.store(yCU, std::memory_order_release);
        s.transform2DStep.store(2, std::memory_order_release);
        return;
    }

    double p2x = xCU, p2y = yCU, p3x = 0.0, p3y = 0.0;
    if (pointsNeeded == 3) {
        p2x = s.transform2DP2XCU.load(std::memory_order_acquire);
        p2y = s.transform2DP2YCU.load(std::memory_order_acquire);
        p3x = xCU; p3y = yCU;
    }

    ApplyTransform2DToSelection(tab, kind, p1x, p1y, p2x, p2y, p3x, p3y);
    s.transform2DKind.store(0, std::memory_order_release); // One-shot; re-arm from the ribbon.
    s.transform2DStep.store(0, std::memory_order_release);
}

// Places one instance of the asset chosen in the Insert Asset pane at the clicked point (defaults
// to the first definition). The mode stays armed for repeated placing.
void HandleAssetInsertClick(DATASETTAB& tab, double xCU, double yCU) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;

    uint64_t definitionId = 0;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        const uint64_t wantedId = s.assetInsertSelectedDefinitionId.load(std::memory_order_acquire);
        for (const Cad2DAssetDefinitionRecordCPU* d : tab.assetDefinitions2D) {
            if (!d || d->isDeleted) continue;
            if (definitionId == 0) definitionId = d->memoryID;
            if (wantedId != 0 && d->memoryID == wantedId) { definitionId = d->memoryID; break; }
        }
    }
    if (definitionId == 0) return;
    Cad2DInstantiateAsset(tab, container, definitionId, xCU, yCU);
}

// Declared near Page2DCoordinateFromInput; see the contract there.
static bool Page2DSnappedPointFromInput(DATASETTAB& tab, const ACTION_DETAILS& input,
    double& outXCU, double& outYCU, SnapResult* outResult) {
    SnapResult result{};
    if (!Cad2DResolveSnap(tab, input, outXCU, outYCU, result)) return false;
    if (outResult) *outResult = result;
    return true;
}
} // namespace

/* Publishes the two things one cursor position decides: the hover marker (snapping.md section 12)
and the in-progress creation preview (2Drendering.md). Engineering thread writes, render threads
read, one frame stale and one direction only - a click never reads either back.

Resolution here is the SAME call the click makes, so neither the marker nor the preview can promise
a point the click would not commit, and it happens ONCE for both: the candidate scan is the
expensive part, and two scans could not even disagree usefully. Section 8's other mitigation is the
caller's - this runs once per drain of the input queue, from the coalesced snapHoverInput, not once
per mouse report. */
void Cad2DPublishHoverAndPreview(DATASETTAB& tab, const ACTION_DETAILS& input) {
    if (!tab.cad2d) {
        tab.snapHover.Clear();
        return;
    }
    if (!Cad2DIsActivePage2D(tab) || tab.mouseMiddleDown) {
        tab.snapHover.Clear();
        Cad2DClearPreview(*tab.cad2d);
        return;
    }

    double xCU = 0.0, yCU = 0.0;
    SnapResult result{};
    const bool isTrimOrExtend = tab.cad2d->trimMode.load(std::memory_order_acquire) ||
        tab.cad2d->extendMode.load(std::memory_order_acquire);
    if (isTrimOrExtend) {
        if (!Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
            tab.snapHover.Clear();
            Cad2DClearPreview(*tab.cad2d);
            return;
        }
        tab.snapHover.Clear();
        PublishToolPreview(tab, xCU, yCU);
        return;
    }
    if (!Cad2DResolveSnap(tab, input, xCU, yCU, result)) {
        tab.snapHover.Clear();
        Cad2DClearPreview(*tab.cad2d);
        return;
    }

    /* The preview follows the resolved point whether or not a snap CANDIDATE won it: with nothing
    in reach the point is the ambient-grid one, and that is still exactly where a click would land.
    Only the MARKER needs a hit - without one there is no glyph to draw. */
    PublishToolPreview(tab, xCU, yCU);

    if (!result.hit) {
        tab.snapHover.Clear();
        return;
    }

    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop)) {
        tab.snapHover.Clear();
        return;
    }
    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(
        (double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
        (double)kCad2DZoomMinPixelsPerCU);
    const double centerX = view.centerXCU.load(std::memory_order_acquire);
    const double centerY = view.centerYCU.load(std::memory_order_acquire);
    // The inverse of Page2DCoordinateFromInput: CU back to the client pixel the marker is drawn at.
    const int screenX = (int)std::lround((xCU - centerX) * zoom + (double)viewportWidth * 0.5);
    const int screenY = (int)std::lround((double)viewportTop + (double)viewportHeight * 0.5 -
        (yCU - centerY) * zoom);

    const uint8_t kind = static_cast<uint8_t>(result.kind);
    // GetTickCount64 is the timestamp this codebase already shares between the engineering and
    // render threads (SelectionState::lastNavInteractionMs). The label delay compares a value
    // written here against one read there, so the two MUST be the same clock.
    const uint64_t nowMs = GetTickCount64();
    // The label delay times how long THIS point has been the answer, so a cursor sweeping a dense
    // drawing does not strobe labels; sliding along one edge still shows one after 400 ms.
    const bool sameAsBefore = tab.snapHover.valid.load(std::memory_order_acquire) &&
        tab.snapHover.kind.load(std::memory_order_acquire) == kind &&
        tab.snapHover.screenX.load(std::memory_order_acquire) == screenX &&
        tab.snapHover.screenY.load(std::memory_order_acquire) == screenY;
    if (!sameAsBefore) tab.snapHover.sinceMs.store(nowMs, std::memory_order_release);

    tab.snapHover.screenX.store(screenX, std::memory_order_release);
    tab.snapHover.screenY.store(screenY, std::memory_order_release);
    tab.snapHover.kind.store(kind, std::memory_order_release);
    tab.snapHover.subTabSlot.store(InputViewSlot(tab), std::memory_order_release);
    tab.snapHover.valid.store(true, std::memory_order_release);
}

bool Cad2DInstantiateAsset(DATASETTAB& tab, uint64_t containerMemoryId, uint64_t definitionObjectId,
    double xCU, double yCU, double scaleX, double scaleY, double rotationDegrees) {
    if (!tab.cad2d || !tab.storageObjectsMutex || containerMemoryId == 0 || definitionObjectId == 0) return false;
    if (!std::isfinite(scaleX) || !std::isfinite(scaleY) || !std::isfinite(rotationDegrees) ||
        std::abs(scaleX) < 1.0e-9 || std::abs(scaleY) < 1.0e-9) {
        return false;
    }

    std::vector<CommandToCopyThread2D> gpuCmds;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        ResolvedObject defRes = FindGeometryObject2D(tab, definitionObjectId);
        if (!defRes || defRes.object->isDeleted ||
            defRes.objectType != VishwakarmaStorage::ObjectType::Asset2DDefinition) {
            return false;
        }
        const auto& def = *static_cast<const Cad2DAssetDefinitionRecordCPU*>(defRes.object);
        const double baseX = def.baseX;
        const double baseY = def.baseY;

        // Collect master geometry entries first before mutating tab.storageObjects2D.
        std::vector<StoredObject2D> masters;
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted) continue;
            if (VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType) &&
                entry.object->memoryIDGenerator == definitionObjectId) {
                masters.push_back(entry);
            }
        }

        const bool ownsTx = !tab.undoLog.openTx.active;
        if (ownsTx) {
            TransactionBegin(tab, Commands::INSERT_ASSET2D, TransactionKind::UserEdit);
        }

        auto appendLocked = [&](VishwakarmaStorage::ObjectType type, META_DATA* obj) {
            tab.storageObjects2D.push_back({ type, obj->memoryID, obj });
            if (type == VishwakarmaStorage::ObjectType::Text2D) {
                tab.textObjects2D.push_back(static_cast<Cad2DTextRecordCPU*>(obj));
            }
            tab.allIDsInThisTab.push_back(obj->memoryID);
            if (tab.undoLog.openTx.active) {
                RecordObjectChange(tab, obj->memoryID, TransactionOpType::Insert, type);
            }
        };

        auto* insert = new (tab.tabNo, ArenaPageType::World2D) Cad2DAssetInsertRecordCPU();
        insert->memoryIDContainer = containerMemoryId;
        insert->definitionObjectId = definitionObjectId;
        insert->x = xCU;
        insert->y = yCU;
        insert->scaleX = scaleX;
        insert->scaleY = scaleY;
        insert->rotationDegrees = rotationDegrees;
        insert->schemaVersion = VishwakarmaStorage::kAsset2DInsertSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Asset2DInsert, insert);

        const double theta = rotationDegrees * kPi2D / 180.0;
        const double cosT = std::cos(theta), sinT = std::sin(theta);
        const double m00 = cosT * scaleX, m01 = -sinT * scaleY;
        const double m10 = sinT * scaleX, m11 = cosT * scaleY;
        auto mapPoint = [&](double px, double py) -> Cad2DPoint2D {
            const double vx = px - baseX, vy = py - baseY;
            return { xCU + m00 * vx + m01 * vy, yCU + m10 * vx + m11 * vy };
        };

        const bool negX = scaleX < 0.0, negY = scaleY < 0.0;
        const bool mirrored = negX != negY;
        const double thetaEff = (negX && negY) ? theta + kPi2D : theta;
        const double mirrorPhi = negX ? kPi2D / 2.0 : 0.0;
        auto mapRotationRadians = [&](double rot) {
            return mirrored ? (2.0 * mirrorPhi - rot) + thetaEff : rot + thetaEff;
        };
        auto mapPolygonDegrees = [&](double a) {
            const double thetaEffDeg = thetaEff * 180.0 / kPi2D;
            return mirrored ? (180.0 - 2.0 * mirrorPhi * 180.0 / kPi2D - a) - thetaEffDeg
                            : a - thetaEffDeg;
        };
        const double absX = std::abs(scaleX), absY = std::abs(scaleY);
        const double radiusScale = (std::max)(absX, absY);

        gpuCmds.reserve(masters.size());
        for (const StoredObject2D& src : masters) {
            META_DATA* member = nullptr;
            switch (src.objectType) {
            case VishwakarmaStorage::ObjectType::Line2D: {
                const auto& r = *static_cast<const Cad2DLineRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
                const Cad2DPoint2D a = mapPoint(r.x1, r.y1);
                const Cad2DPoint2D b = mapPoint(r.x2, r.y2);
                m->x1 = a.x; m->y1 = a.y; m->x2 = b.x; m->y2 = b.y;
                m->lineWeight = r.lineWeight; m->lineWeightMode = r.lineWeightMode;
                m->colorABGR = r.colorABGR; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
                const Cad2DPoint2D* pts = r.points.data();
                const uint32_t cnt = r.points.count();
                std::vector<Cad2DPoint2D> mapped(cnt);
                for (uint32_t i = 0; i < cnt; ++i) mapped[i] = mapPoint(pts[i].x, pts[i].y);
                m->setPoints(mapped);
                m->lineWeight = r.lineWeight; m->lineWeightMode = r.lineWeightMode;
                m->colorABGR = r.colorABGR; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolygonRecordCPU();
                const Cad2DPoint2D c = mapPoint(r.centerX, r.centerY);
                m->lineSegmentCount = r.lineSegmentCount;
                m->centerX = c.x; m->centerY = c.y;
                m->radius = r.radius * radiusScale;
                m->rotationDegrees = mapPolygonDegrees(r.rotationDegrees);
                m->lineWeight = r.lineWeight; m->lineWeightMode = r.lineWeightMode;
                m->colorABGR = r.colorABGR; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DRectangleRecordCPU();
                const Cad2DPoint2D c = mapPoint(r.centerX, r.centerY);
                m->centerX = c.x; m->centerY = c.y;
                m->width = r.width * absX; m->height = r.height * absY;
                m->rotationRadians = mapRotationRadians(r.rotationRadians);
                m->lineWeight = r.lineWeight; m->lineWeightMode = r.lineWeightMode;
                m->colorABGR = r.colorABGR; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                const auto& r = *static_cast<const Cad2DPointRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
                const Cad2DPoint2D p = mapPoint(r.x, r.y);
                m->x = p.x; m->y = p.y; m->sizePx = r.sizePx;
                m->colorABGR = r.colorABGR; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
                const Cad2DPoint2D c = mapPoint(r.centerX, r.centerY);
                m->centerX = c.x; m->centerY = c.y; m->radius = r.radius * radiusScale;
                m->lineWeight = r.lineWeight; m->lineWeightMode = r.lineWeightMode;
                m->colorABGR = r.colorABGR; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Ellipse2D: {
                const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DEllipseRecordCPU();
                const Cad2DPoint2D c = mapPoint(r.centerX, r.centerY);
                m->centerX = c.x; m->centerY = c.y;
                m->radiusX = r.radiusX * absX; m->radiusY = r.radiusY * absY;
                m->rotationRadians = mapRotationRadians(r.rotationRadians);
                m->lineWeight = r.lineWeight; m->lineWeightMode = r.lineWeightMode;
                m->colorABGR = r.colorABGR; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Arc2D: {
                const auto& r = *static_cast<const Cad2DArcRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
                const Cad2DPoint2D c = mapPoint(r.centerX, r.centerY);
                const Cad2DPoint2D st = mapPoint(r.startX, r.startY);
                const Cad2DPoint2D en = mapPoint(r.endX, r.endY);
                m->centerX = c.x; m->centerY = c.y;
                m->radiusX = r.radiusX * absX; m->radiusY = r.radiusY * absY;
                m->rotationRadians = mapRotationRadians(r.rotationRadians);
                if (mirrored) { m->startX = en.x; m->startY = en.y; m->endX = st.x; m->endY = st.y; }
                else          { m->startX = st.x; m->startY = st.y; m->endX = en.x; m->endY = en.y; }
                m->lineWeight = r.lineWeight; m->lineWeightMode = r.lineWeightMode;
                m->colorABGR = r.colorABGR; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Text2D: {
                const auto& r = *static_cast<const Cad2DTextRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
                const Cad2DPoint2D o = mapPoint(r.x + (double)r.xOffsetCU, r.y + (double)r.yOffsetCU);
                m->x = o.x - (double)r.xOffsetCU; m->y = o.y - (double)r.yOffsetCU;
                m->textHeightCU = (float)((double)r.textHeightCU * absY);
                m->rotationRadians = (float)mapRotationRadians((double)r.rotationRadians);
                m->colorABGR = r.colorABGR; m->font = r.font; m->justification = r.justification;
                m->xOffsetCU = r.xOffsetCU; m->yOffsetCU = r.yOffsetCU;
                m->schemaVersion = r.schemaVersion;
                m->setText(r.text.view());
                member = m;
                break;
            }
            default:
                continue;
            }
            member->memoryIDGenerator = insert->memoryID;
            member->memoryIDContainer = containerMemoryId;
            appendLocked(src.objectType, member);

            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab.tabID, src.objectType, member, false, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        }
        if (ownsTx) {
            TransactionCommit(tab);
        }
    }

    EnqueueCad2DGpuCommandBatch(gpuCmds);
    return true;
}

uint64_t Cad2DCreateAssetDefinitionFromImported(DATASETTAB& tab,
    const ExtensionCommunications::ImportedAsset2DDefinition& src) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return 0;
    if (src.lines.empty() && src.texts.empty() && src.polygons.empty()) return 0;

    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);

    auto appendLocked = [&](VishwakarmaStorage::ObjectType type, META_DATA* obj) {
        tab.storageObjects2D.push_back({ type, obj->memoryID, obj });
        if (type == VishwakarmaStorage::ObjectType::Asset2DDefinition) {
            tab.assetDefinitions2D.push_back(static_cast<Cad2DAssetDefinitionRecordCPU*>(obj));
        } else if (type == VishwakarmaStorage::ObjectType::Text2D) {
            tab.textObjects2D.push_back(static_cast<Cad2DTextRecordCPU*>(obj));
        }
        tab.allIDsInThisTab.push_back(obj->memoryID);
        if (tab.undoLog.openTx.active) {
            RecordObjectChange(tab, obj->memoryID, TransactionOpType::Insert, type);
        }
    };

    // Allocate & append definition FIRST, then master members in strict monotonic ID order.
    auto* def = new (tab.tabNo, ArenaPageType::World2D) Cad2DAssetDefinitionRecordCPU();
    def->assetNumber = GenerateUniqueAssetNumberLocked(tab);
    def->baseX = src.baseX;
    def->baseY = src.baseY;
    def->schemaVersion = VishwakarmaStorage::kAsset2DDefinitionSchemaVersion;
    appendLocked(VishwakarmaStorage::ObjectType::Asset2DDefinition, def);

    for (const auto& line : src.lines) {
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        m->x1 = line.x1; m->y1 = line.y1; m->x2 = line.x2; m->y2 = line.y2;
        m->lineWeight = 1.0f;
        m->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
        m->colorABGR = 0xFF000000u;
        m->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Line2D, m);
    }
    for (const auto& text : src.texts) {
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        m->x = text.x; m->y = text.y;
        m->textHeightCU = text.heightCU;
        m->rotationRadians = text.rotationRadians;
        m->colorABGR = 0xFF000000u;
        m->font = 0;
        m->justification = static_cast<Cad2DTextJustification>(text.justification);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DTextSchemaVersion;
        m->setText(text.textUtf8);
        appendLocked(VishwakarmaStorage::ObjectType::Text2D, m);
    }
    for (const auto& poly : src.polygons) {
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolygonRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        m->lineSegmentCount = poly.segmentCount;
        m->centerX = poly.centerX; m->centerY = poly.centerY;
        m->radius = poly.radius; m->rotationDegrees = poly.rotationDegrees;
        m->lineWeight = 1.0f;
        m->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
        m->colorABGR = 0xFF000000u;
        m->schemaVersion = VishwakarmaStorage::kGeometry2DPolygonSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Polygon2D, m);
    }
    return def->memoryID;
}

bool Cad2DHandleInput(DATASETTAB& tab, const ACTION_DETAILS& input) {
    if (!tab.cad2d) return false;
    if (!Cad2DIsActivePage2D(tab)) {
        const bool anyCreationMode =
            tab.cad2d->lineCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->polylineCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->polygonCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->rectangleCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->pointCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->trimMode.load(std::memory_order_acquire) ||
            tab.cad2d->extendMode.load(std::memory_order_acquire) ||
            tab.cad2d->circleCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->ellipseCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->arcCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->textCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->assetInsertMode.load(std::memory_order_acquire) ||
            tab.cad2d->transform2DKind.load(std::memory_order_acquire) != 0;
        if (input.actionType == ACTION_TYPE::KEYDOWN && input.x == VK_ESCAPE && anyCreationMode) {
            ClearLineCreationState(tab);
            return true;
        }
        return false;
    }

    switch (input.actionType) {
    case ACTION_TYPE::KEYDOWN:
        /* The industry-standard snapping function keys, so muscle memory transfers (section 13).
        F3 is the master object-snap switch and F8 is ortho; the ambient grid has no key because it
        has no off state. Checked before the text-creation swallow below - a user typing a text
        string still expects F8 to mean ortho, not a character. */
        if (input.x == VK_F3) {
            const bool wasOn = tab.snapObjectEnabled2D.load(std::memory_order_acquire);
            tab.snapObjectEnabled2D.store(!wasOn, std::memory_order_release);
            return true;
        }
        if (input.x == VK_F8) {
            const bool wasOn = tab.snapOrtho2D.load(std::memory_order_acquire);
            tab.snapOrtho2D.store(!wasOn, std::memory_order_release);
            return true;
        }
        if (input.x == VK_F7) {
            const bool wasOn = tab.snapGridEnabled2D.load(std::memory_order_acquire);
            tab.snapGridEnabled2D.store(!wasOn, std::memory_order_release);
            return true;
        }
        if (input.x == VK_ESCAPE &&
            (tab.cad2d->lineCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->polylineCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->polygonCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->rectangleCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->pointCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->trimMode.load(std::memory_order_acquire) ||
                tab.cad2d->extendMode.load(std::memory_order_acquire) ||
                tab.cad2d->circleCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->ellipseCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->arcCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->textCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->assetInsertMode.load(std::memory_order_acquire) ||
                tab.cad2d->transform2DKind.load(std::memory_order_acquire) != 0 ||
                tab.cad2d->marqueeActive.load(std::memory_order_acquire) ||
                tab.cad2d->marqueePending)) {
            ClearLineCreationState(tab);
            return true;
        }
        if (tab.cad2d->textCreationMode.load(std::memory_order_acquire)) {
            return true;
        }
        if (tab.isCtrlDown && input.x == 'A') {
            Cad2DSelectAll(tab);
            return true;
        }
        break;
    case ACTION_TYPE::KEYUP:
        if (tab.cad2d->textCreationMode.load(std::memory_order_acquire)) {
            return true;
        }
        break;
    case ACTION_TYPE::CHAR:
        if (tab.cad2d->textCreationMode.load(std::memory_order_acquire)) {
            return HandleTextCreationChar(tab, input.x);
        }
        break;
    case ACTION_TYPE::MOUSEMOVE:
    {
        const int dx = input.x - tab.lastMouseX;
        const int dy = input.y - tab.lastMouseY;
        if (tab.mouseMiddleDown) {
            Cad2DViewState& view = Cad2DInputView(tab);
            const float zoom = (std::max)(view.zoomPixelsPerCU.load(std::memory_order_acquire),
                kCad2DZoomMinPixelsPerCU);
            const double currentX = view.centerXCU.load(std::memory_order_acquire);
            const double currentY = view.centerYCU.load(std::memory_order_acquire);
            view.centerXCU.store(currentX - (double)dx / (double)zoom, std::memory_order_release);
            view.centerYCU.store(currentY + (double)dy / (double)zoom, std::memory_order_release);
        }
        if (tab.cad2d->marqueePending && tab.mouseLeftDown) {
            tab.cad2d->marqueeCurXPx.store(input.x, std::memory_order_release);
            tab.cad2d->marqueeCurYPx.store(input.y, std::memory_order_release);
            const int32_t mdx = std::abs(input.x - tab.cad2d->marqueeDownXPx);
            const int32_t mdy = std::abs(input.y - tab.cad2d->marqueeDownYPx);
            if (mdx > 4 || mdy > 4) {
                tab.cad2d->marqueeActive.store(true, std::memory_order_release);
            }
        }
        tab.lastMouseX = input.x;
        tab.lastMouseY = input.y;
        // Coalesced, not resolved here: a 1000 Hz mouse would otherwise run a full candidate
        // scan per report for a marker the screen redraws 60 times a second (section 8).
        tab.snapHoverPending = true;
        tab.snapHoverInput = input;
        return true;
    }
    case ACTION_TYPE::MOUSEWHEEL:
    {
        Cad2DViewState& view = Cad2DInputView(tab);
        const float wheelSteps = input.delta / (float)WHEEL_DELTA;
        const float currentZoom = view.zoomPixelsPerCU.load(std::memory_order_acquire);
        const float zoomFactor = std::pow(1.12f, wheelSteps);
        const float nextZoom = std::clamp(currentZoom * zoomFactor,
            kCad2DZoomMinPixelsPerCU, kCad2DZoomMaxPixelsPerCU);
        const double currentX = view.centerXCU.load(std::memory_order_acquire);
        const double currentY = view.centerYCU.load(std::memory_order_acquire);
        int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
        if (GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop)) {
            const double mouseX = std::clamp((double)input.x, 0.0, (double)viewportWidth);
            const double mouseY = std::clamp((double)(input.y - viewportTop), 0.0, (double)viewportHeight);
            const double offsetX = mouseX - (double)viewportWidth * 0.5;
            const double offsetY = (double)viewportHeight * 0.5 - mouseY;
            const double cursorX = currentX + offsetX / (double)currentZoom;
            const double cursorY = currentY + offsetY / (double)currentZoom;
            view.centerXCU.store(cursorX - offsetX / (double)nextZoom, std::memory_order_release);
            view.centerYCU.store(cursorY - offsetY / (double)nextZoom, std::memory_order_release);
        }
        view.zoomPixelsPerCU.store(nextZoom, std::memory_order_release);
        // The ambient step is derived from the zoom, so a wheel notch moves the marker even though
        // the cursor did not.
        tab.snapHoverPending = true;
        tab.snapHoverInput = input;
        return true;
    }
    case ACTION_TYPE::MBUTTONDOWN:
        tab.mouseMiddleDown = true;
        tab.lastMouseX = input.x;
        tab.lastMouseY = input.y;
        return true;
    case ACTION_TYPE::MBUTTONUP:
        tab.mouseMiddleDown = false;
        tab.lastMouseX = input.x;
        tab.lastMouseY = input.y;
        return true;
    case ACTION_TYPE::LBUTTONDOWN:
        tab.mouseLeftDown = true;
        if (tab.cad2d->lineCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleLineCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->polylineCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandlePolylineCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->polygonCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandlePolygonCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->rectangleCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleRectangleCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->pointCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandlePointCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->trimMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                HandleTrim2DClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->extendMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                HandleExtend2DClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->circleCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleCircleCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->ellipseCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleEllipseCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->arcCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleArcCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->textCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleTextCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->assetInsertMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleAssetInsertClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->transform2DKind.load(std::memory_order_acquire) != 0) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleTransform2DClick(tab, xCU, yCU);
            }
        }
        else {
            // No creation tool active: arm marquee/click selection (committed on LBUTTONUP).
            double xCU = 0.0, yCU = 0.0;
            if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                tab.cad2d->marqueePending = true;
                tab.cad2d->marqueeDownXPx = input.x;
                tab.cad2d->marqueeDownYPx = input.y;
                tab.cad2d->marqueeDownXCU = xCU;
                tab.cad2d->marqueeDownYCU = yCU;
                tab.cad2d->marqueeSubTabSlot.store(InputViewSlot(tab), std::memory_order_release);
                tab.cad2d->marqueeStartXPx.store(input.x, std::memory_order_release);
                tab.cad2d->marqueeStartYPx.store(input.y, std::memory_order_release);
                tab.cad2d->marqueeCurXPx.store(input.x, std::memory_order_release);
                tab.cad2d->marqueeCurYPx.store(input.y, std::memory_order_release);
                tab.cad2d->marqueeActive.store(false, std::memory_order_release);
            }
        }
        /* Re-publish from this same pixel at the end of the drain. The click just changed WHICH
        entity the tool is building - a new anchor, or none at all - and without this the rubber
        band from before the click would stay on screen until the mouse next moved. */
        tab.snapHoverPending = true;
        tab.snapHoverInput = input;
        return true;
    case ACTION_TYPE::LBUTTONUP:
        tab.mouseLeftDown = false;
        if (tab.cad2d->marqueePending) {
            tab.cad2d->marqueePending = false;
            const bool wasDragging = tab.cad2d->marqueeActive.exchange(false, std::memory_order_acq_rel);
            if (wasDragging) {
                const bool isCrossing = input.x < tab.cad2d->marqueeDownXPx;
                double endXCU = tab.cad2d->marqueeDownXCU;
                double endYCU = tab.cad2d->marqueeDownYCU;
                // Map the end pixel using the same formula without viewport-clip failure if dragged to edge.
                int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
                if (GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop)) {
                    const Cad2DViewState& view = Cad2DInputView(tab);
                    const double zoom = (std::max)(
                        (double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
                        (double)kCad2DZoomMinPixelsPerCU);
                    const double centerX = view.centerXCU.load(std::memory_order_acquire);
                    const double centerY = view.centerYCU.load(std::memory_order_acquire);
                    endXCU = centerX + ((double)input.x - (double)viewportWidth * 0.5) / zoom;
                    endYCU = centerY + ((double)viewportHeight * 0.5 - (double)(input.y - viewportTop)) / zoom;
                }
                Cad2DHandleMarqueeSelection(tab,
                    tab.cad2d->marqueeDownXCU, tab.cad2d->marqueeDownYCU,
                    endXCU, endYCU, isCrossing);
            } else {
                Cad2DHandleSelectionClick(tab, tab.cad2d->marqueeDownXCU, tab.cad2d->marqueeDownYCU);
            }
        }
        return true;
    case ACTION_TYPE::RBUTTONDOWN:
        tab.mouseRightDown = true;
        return true;
    case ACTION_TYPE::RBUTTONUP:
        tab.mouseRightDown = false;
        return true;
    case ACTION_TYPE::CAPTURECHANGED:
    case ACTION_TYPE::INPUT:
        tab.mouseLeftDown = false;
        tab.mouseMiddleDown = false;
        tab.mouseRightDown = false;
        tab.cad2d->marqueePending = false;
        tab.cad2d->marqueeActive.store(false, std::memory_order_release);
        // Lost capture means the cursor is no longer ours to reason about; a marker or a rubber
        // band left behind would sit on the drawing claiming a point that is not being offered.
        tab.snapHover.Clear();
        Cad2DClearPreview(*tab.cad2d);
        return true;
    default:
        break;
    }

    return false;
}

void Cad2DAutoGenerateDemoContent(DATASETTAB& tab) {
    if (!tab.cad2d) return;

    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    if (!tab.cad2d->demoTextQueued.exchange(true, std::memory_order_acq_rel)) {
        auto* text = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
        text->memoryIDContainer = page2DMemoryId;
        text->x = -180.0;
        text->y = 110.0;
        text->textHeightCU = 9.0f;
        text->rotationRadians = 0.0f;
        text->colorABGR = 0xFF000000u;
        text->font = 0;
        text->justification = Cad2DTextJustification::Center;
        text->schemaVersion = VishwakarmaStorage::kGeometry2DTextSchemaVersion;
        text->setText("Page2D GPU text - Noto Sans");
        Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Text2D, text);
        Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Text2D, text, false);
    }

    const uint32_t n = tab.cad2d->demoLineCounter.fetch_add(1, std::memory_order_acq_rel);
    const double a0 = (double)n * 0.319;
    const double a1 = a0 + 1.15 + (double)(n % 7) * 0.071;
    const double r0 = 45.0 + (double)(n % 23) * 8.0;
    const double r1 = 70.0 + (double)((n * 5) % 29) * 6.0;
    const double cx = ((double)(n % 9) - 4.0) * 18.0;
    const double cy = ((double)((n / 9) % 7) - 3.0) * 16.0;

    auto* line = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
    line->memoryIDContainer = page2DMemoryId;
    line->x1 = cx + std::cos(a0) * r0;
    line->y1 = cy + std::sin(a0) * r0;
    line->x2 = cx + std::cos(a1) * r1;
    line->y2 = cy + std::sin(a1) * r1;
    line->lineWeight = 1.0f;
    line->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
    line->colorABGR = 0xFF000000u;
    line->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Line2D, line);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Line2D, line, false);
}

void Cad2DGenerateBulkLines(DATASETTAB& tab, uint32_t count) {
    if (!tab.cad2d || !tab.storageObjectsMutex || count == 0) return;
    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;

    constexpr uint32_t kColumns = 1000;
    constexpr double kCellCU = 10.0;
    const uint32_t firstCell = tab.cad2d->bulkLineCounter.fetch_add(count, std::memory_order_acq_rel);
    const auto start = std::chrono::steady_clock::now();

    // Fast-track bulk allocation: pre-commit all needed 4 MB World2D pages under one lock hold.
    cpu.PrecommitPages(tab.tabNo, ArenaPageType::World2D,
        static_cast<uint64_t>(count) * ArenaAlignUp8(8ULL + sizeof(Cad2DLineRecordCPU)));

    std::vector<CommandToCopyThread2D> gpuCmds;
    gpuCmds.reserve(count);
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        tab.storageObjects2D.reserve(tab.storageObjects2D.size() + count);
        tab.allIDsInThisTab.reserve(tab.allIDsInThisTab.size() + count);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t cell = firstCell + i;
            const double cellX = static_cast<double>(cell % kColumns) * kCellCU;
            const double cellY = static_cast<double>(cell / kColumns) * kCellCU;
            const bool backslash = (cell & 1u) != 0;

            auto* line = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
            line->memoryIDContainer = page2DMemoryId;
            line->x1 = cellX + 1.0;
            line->y1 = backslash ? cellY + 9.0 : cellY + 1.0;
            line->x2 = cellX + 9.0;
            line->y2 = backslash ? cellY + 1.0 : cellY + 9.0;
            line->lineWeight = 1.0f;
            line->lineWeightMode = Cad2DLineWeightMode::ScreenPixel;
            line->colorABGR = 0xFF000000u;
            line->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;

            tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Line2D, line->memoryID, line });
            tab.allIDsInThisTab.push_back(line->memoryID);

            CommandToCopyThread2D command{};
            command.type = CommandToCopyThread2DType::UpsertLine;
            command.id = line->memoryID;
            command.tabID = tab.tabID;
            command.containerMemoryId = page2DMemoryId;
            command.line = ToGpuLineRecord(*line);
            gpuCmds.push_back(std::move(command));
        }
    }
    EnqueueCad2DGpuCommandBatch(gpuCmds);

    const double queueMs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count() / 1000.0;
    std::cout << "[cad2d][stress] allocated+queued " << count << " arena lines, cells " << firstCell << ".."
              << (firstCell + count - 1) << ", in " << queueMs << " ms" << std::endl;
}

void Cad2DModifyBulkLines(DATASETTAB& tab, uint32_t count) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    const uint64_t page2DMemoryId = Cad2DFindTargetPage2DMemoryId(tab);
    if (page2DMemoryId == 0) return;
    if (count == 0) count = UINT32_MAX;

    const auto start = std::chrono::steady_clock::now();
    std::vector<CommandToCopyThread2D> gpuCmds;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        gpuCmds.reserve((std::min)(static_cast<size_t>(count), tab.storageObjects2D.size()));
        for (size_t i = tab.storageObjects2D.size(); i-- > 0 && gpuCmds.size() < count; ) {
            const StoredObject2D& entry = tab.storageObjects2D[i];
            if (entry.objectType != VishwakarmaStorage::ObjectType::Line2D || !entry.object) continue;
            auto& line = *static_cast<Cad2DLineRecordCPU*>(entry.object);
            if (line.isDeleted || line.memoryIDContainer != page2DMemoryId) continue;
            line.y1 += 0.5;
            line.y2 += 0.5;
            ++line.dataVersion;

            CommandToCopyThread2D command{};
            command.type = CommandToCopyThread2DType::UpsertLine;
            command.id = line.memoryID;
            command.tabID = tab.tabID;
            command.containerMemoryId = page2DMemoryId;
            command.line = ToGpuLineRecord(line);
            gpuCmds.push_back(std::move(command));
        }
    }
    if (gpuCmds.empty()) return;
    const size_t modifiedCount = gpuCmds.size();
    EnqueueCad2DGpuCommandBatch(gpuCmds);

    const double queueMs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count() / 1000.0;
    std::cout << "[cad2d][stress] modified+queued " << modifiedCount << " arena lines, in "
              << queueMs << " ms" << std::endl;
}

void Cad2DZoomToExtents(DATASETTAB& tab, bool selectedOnly) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) {
#ifdef _DEBUG
        std::cout << "[cad2d][dbg] zoom-extents: no target Page2D container." << std::endl;
#endif
        return;
    }

    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop) ||
        viewportWidth <= 0 || viewportHeight <= 0) {
#ifdef _DEBUG
        std::cout << "[cad2d][dbg] zoom-extents container=" << container
                  << ": no visible viewport (" << viewportWidth << "x" << viewportHeight
                  << ")." << std::endl;
#endif
        return;
    }

    TabCad2DStorage& s = *tab.cad2d;

    std::unordered_set<uint64_t> selected;
    if (selectedOnly) {
        std::lock_guard<std::mutex> lock(s.selection2DMutex);
        selected = s.selectedObjectIds;
    }
    const bool filterBySelection = selectedOnly && !selected.empty();

    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    bool hasBounds = false;
    auto include = [&](double x, double y) {
        if (!hasBounds) { minX = maxX = x; minY = maxY = y; hasBounds = true; return; }
        minX = (std::min)(minX, x); maxX = (std::max)(maxX, x);
        minY = (std::min)(minY, y); maxY = (std::max)(maxY, y);
    };

    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) {
                continue;
            }
            if (filterBySelection && selected.count(entry.memoryId) == 0) continue;
            switch (entry.objectType) {
            case VishwakarmaStorage::ObjectType::Line2D: {
                const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
                include(r.x1, r.y1); include(r.x2, r.y2);
                break;
            }
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                for (uint32_t i = 0; i < r.points.count(); ++i) include(pts[i].x, pts[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(entry.object);
                include(r.centerX - r.radius, r.centerY - r.radius);
                include(r.centerX + r.radius, r.centerY + r.radius);
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(entry.object);
                Cad2DDouble2 corners[4]{};
                ComputeRectangle2DCorners(r.centerX, r.centerY, r.width, r.height, r.rotationRadians, corners);
                for (int i = 0; i < 4; ++i) include(corners[i].x, corners[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                const auto& r = *static_cast<const Cad2DPointRecordCPU*>(entry.object);
                include(r.x, r.y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(entry.object);
                include(r.centerX - r.radius, r.centerY - r.radius);
                include(r.centerX + r.radius, r.centerY + r.radius);
                break;
            }
            case VishwakarmaStorage::ObjectType::Ellipse2D: {
                const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(entry.object);
                const double c = std::cos(r.rotationRadians), sn = std::sin(r.rotationRadians);
                const double hx = std::sqrt(r.radiusX * c * r.radiusX * c + r.radiusY * sn * r.radiusY * sn);
                const double hy = std::sqrt(r.radiusX * sn * r.radiusX * sn + r.radiusY * c * r.radiusY * c);
                include(r.centerX - hx, r.centerY - hy);
                include(r.centerX + hx, r.centerY + hy);
                break;
            }
            case VishwakarmaStorage::ObjectType::Arc2D: {
                const auto& r = *static_cast<const Cad2DArcRecordCPU*>(entry.object);
                const double radius = (std::max)(std::abs(r.radiusX), std::abs(r.radiusY));
                include(r.centerX - radius, r.centerY - radius);
                include(r.centerX + radius, r.centerY + radius);
                break;
            }
            case VishwakarmaStorage::ObjectType::Text2D: {
                const auto& r = *static_cast<const Cad2DTextRecordCPU*>(entry.object);
                include(r.x, r.y); include(r.x, r.y + (double)r.textHeightCU);
                break;
            }
            default:
                break;
            }
        }
    }
    if (!hasBounds) {
#ifdef _DEBUG
        std::cout << "[cad2d][dbg] zoom-extents container=" << container
                  << ": no records to fit (selectedOnly=" << selectedOnly << ")." << std::endl;
#endif
        return;
    }

#ifdef _DEBUG
    if ((maxX - minX) > 1.0e8 || (maxY - minY) > 1.0e8) {
        int reported = 0;
        auto suspicious = [](double v) { return std::abs(v) > 1.0e8; };
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (reported >= 8) break;
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) {
                continue;
            }
            if (entry.objectType == VishwakarmaStorage::ObjectType::Line2D) {
                const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
                if (suspicious(r.x1) || suspicious(r.y1) || suspicious(r.x2) || suspicious(r.y2)) {
                    std::cout << "[cad2d][dbg] OUTLIER line objectId=" << r.memoryID
                              << " (" << r.x1 << ", " << r.y1 << ") -> (" << r.x2 << ", " << r.y2
                              << ")" << std::endl;
                    ++reported;
                }
            }
        }
    }
#endif

    // Recenter the view on the extents, then pick the largest zoom that still fits them.
    Cad2DViewState& view = Cad2DInputView(tab);
    view.centerXCU.store((minX + maxX) * 0.5, std::memory_order_release);
    view.centerYCU.store((minY + maxY) * 0.5, std::memory_order_release);
    const double halfW = (maxX - minX) * 0.5;
    const double halfH = (maxY - minY) * 0.5;
    if (halfW < 1.0e-9 && halfH < 1.0e-9) return; // Single point; recentered, keep the zoom.

    const double margin = 0.95; // Keep a small breathing border around the extents.
    double zoom = (double)kCad2DZoomMaxPixelsPerCU;
    if (halfW > 1.0e-9) zoom = (std::min)(zoom, (double)viewportWidth * 0.5 * margin / halfW);
    if (halfH > 1.0e-9) zoom = (std::min)(zoom, (double)viewportHeight * 0.5 * margin / halfH);
    view.zoomPixelsPerCU.store((float)std::clamp(zoom,
        (double)kCad2DZoomMinPixelsPerCU, (double)kCad2DZoomMaxPixelsPerCU), std::memory_order_release);
#ifdef _DEBUG
    std::cout << "[cad2d][dbg] zoom-extents container=" << container
              << " bounds X[" << minX << " .. " << maxX << "] Y[" << minY << " .. " << maxY
              << "] viewport " << viewportWidth << "x" << viewportHeight
              << " -> view slot " << InputViewSlot(tab)
              << " center(" << (minX + maxX) * 0.5 << ", " << (minY + maxY) * 0.5
              << ") zoom=" << view.zoomPixelsPerCU.load(std::memory_order_acquire) << std::endl;
#endif
}

void Cad2DZoomToWindow(DATASETTAB& tab, int x0, int y0, int x1, int y1) {
    if (!tab.cad2d) return;
    if (Cad2DFindTargetPage2DMemoryId(tab) == 0) return;

    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop)) return;
    if (viewportWidth <= 0 || viewportHeight <= 0) return;

    Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(
        (double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
        (double)kCad2DZoomMinPixelsPerCU);
    const double centerX = view.centerXCU.load(std::memory_order_acquire);
    const double centerY = view.centerYCU.load(std::memory_order_acquire);
    // Same pixel -> CAD-unit mapping as Page2DCoordinateFromInput / the wheel zoom.
    auto toCU = [&](int px, int py, double& outX, double& outY) {
        const double offsetX = (double)px - (double)viewportWidth * 0.5;
        const double offsetY = (double)viewportHeight * 0.5 - (double)(py - viewportTop);
        outX = centerX + offsetX / zoom;
        outY = centerY + offsetY / zoom;
    };
    double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
    toCU(x0, y0, ax, ay);
    toCU(x1, y1, bx, by);

    const double halfW = std::abs(bx - ax) * 0.5;
    const double halfH = std::abs(by - ay) * 0.5;
    if (halfW < 1.0e-9 && halfH < 1.0e-9) return; // Degenerate window; ignore.

    double newZoom = (double)kCad2DZoomMaxPixelsPerCU;
    if (halfW > 1.0e-9) newZoom = (std::min)(newZoom, (double)viewportWidth * 0.5 / halfW);
    if (halfH > 1.0e-9) newZoom = (std::min)(newZoom, (double)viewportHeight * 0.5 / halfH);
    view.centerXCU.store((ax + bx) * 0.5, std::memory_order_release);
    view.centerYCU.store((ay + by) * 0.5, std::memory_order_release);
    view.zoomPixelsPerCU.store((float)std::clamp(newZoom,
        (double)kCad2DZoomMinPixelsPerCU, (double)kCad2DZoomMaxPixelsPerCU), std::memory_order_release);
}
