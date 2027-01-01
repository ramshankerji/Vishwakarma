// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <random>
#include <set>
#include <string_view>
#include <utility>

#include "CommonNamedNumbers.h"
#include "GPUPlatformSelector.h"
#include "colors.h"
#include "DataTreeView.h"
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
constexpr uint32_t kMinPolygonLineSegmentCount = 3;
constexpr uint32_t kMaxPolygonLineSegmentCount = 16;
constexpr double kMinPolygonRadiusCU = 1.0e-9;
constexpr double kMinCurveRadiusCU = 1.0e-9;
constexpr float kDefaultTextHeightCU = 9.0f;
constexpr uint32_t kCad2DSelectedColorABGR = 0xFFA6260Du; // Matches Shader2D_Line/CurveVertex.
constexpr double kDegreesToRadians = 3.14159265358979323846 / 180.0;
constexpr double kRadiansToDegrees = 180.0 / 3.14159265358979323846;
constexpr uint32_t kCurveTypeCircle = 0;
constexpr uint32_t kCurveTypeEllipse = 1;
constexpr uint32_t kCurveTypeArc = 2;
constexpr uint32_t kLineWeightModePointX1 = 10u; // Shader2D_LineVertex screen-space 'X' diagonal \.
constexpr uint32_t kLineWeightModePointX2 = 11u; // Shader2D_LineVertex screen-space 'X' diagonal /.

constexpr uint32_t PackGpuLineWeightAndType(Cad2DPrintThicknessMode mode, Cad2DLineType lineType) noexcept {
    return (static_cast<uint32_t>(mode) & 0xFFu) |
           ((static_cast<uint32_t>(lineType) & 0xFFu) << 8);
}

double DistPointToSegment(double px, double py, double ax, double ay, double bx, double by);
void CommitHatchLoops(DATASETTAB& tab, const std::vector<std::vector<Cad2DPoint2D>>& loops);

struct ResolvedCad2DStyle {
    uint32_t colorABGR = 0xFF000000u;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    bool layerHidden = false;
    bool layerLocked = false;
};

const Cad2DLayerRecordCPU* FindLayer2DLocked(const DATASETTAB& tab,
    uint64_t containerMemoryId, uint16_t layerIndex) {
    if (layerIndex < tab.layers2D.size()) {
        const Cad2DLayerRecordCPU* direct = tab.layers2D[layerIndex];
        if (direct && !direct->isDeleted &&
            direct->memoryIDContainer == containerMemoryId && direct->layerIndex == layerIndex) {
            return direct;
        }
    }
    for (const Cad2DLayerRecordCPU* layer : tab.layers2D) {
        if (!layer || layer->isDeleted) continue;
        if (layer->memoryIDContainer == containerMemoryId && layer->layerIndex == layerIndex) {
            return layer;
        }
    }
    return nullptr;
}

bool IsObjectLayerHiddenLocked(const DATASETTAB& tab, const META_DATA* object, uint16_t layerIndex) {
    if (!object || object->memoryIDContainer == 0) return false;
    const Cad2DLayerRecordCPU* layer = FindLayer2DLocked(tab, object->memoryIDContainer, layerIndex);
    return layer && layer->isVisible == 0;
}

bool IsObjectLayerLockedLocked(const DATASETTAB& tab, const META_DATA* object, uint16_t layerIndex) {
    if (!object || object->memoryIDContainer == 0) return false;
    const Cad2DLayerRecordCPU* layer = FindLayer2DLocked(tab, object->memoryIDContainer, layerIndex);
    return layer && layer->isLocked != 0;
}

uint16_t LayerIndexOfObject(VishwakarmaStorage::ObjectType type, const META_DATA* object) {
    if (!object) return 0;
    switch (type) {
    case VishwakarmaStorage::ObjectType::Line2D:      return static_cast<const Cad2DLineRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Polyline2D:  return static_cast<const Cad2DPolylineRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Polygon2D:   return static_cast<const Cad2DPolygonRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Rectangle2D: return static_cast<const Cad2DRectangleRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Point2D:     return static_cast<const Cad2DPointRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Circle2D:    return static_cast<const Cad2DCircleRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Ellipse2D:   return static_cast<const Cad2DEllipseRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Arc2D:       return static_cast<const Cad2DArcRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Text2D:      return static_cast<const Cad2DTextRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Dimension2D: return static_cast<const Cad2DDimensionRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Leader2D:    return static_cast<const Cad2DLeaderRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Hatch2D:     return static_cast<const Cad2DHatchRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Nurbs2D:     return static_cast<const Cad2DNurbsRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Grid2D:      return static_cast<const Cad2DGridRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::RevCloud2D:  return static_cast<const Cad2DRevCloudRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Table2D:     return static_cast<const Cad2DTableRecordCPU*>(object)->layerIndex;
    case VishwakarmaStorage::ObjectType::Paragraph2D: return static_cast<const Cad2DParagraphRecordCPU*>(object)->layerIndex;
    default:                                          return 0;
    }
}

ResolvedCad2DStyle ResolveCad2DStyleLocked(const DATASETTAB& tab,
    uint64_t containerMemoryId, uint64_t /*generatorMemoryId*/,
    uint64_t objColorRGBA12, Cad2DLineType objLineType,
    float objThickness, Cad2DPrintThicknessMode objThicknessMode,
    uint16_t layerIndex, uint32_t propertyMode) {
    ResolvedCad2DStyle out;
    const Cad2DLayerRecordCPU* layer = FindLayer2DLocked(tab, containerMemoryId, layerIndex);
    if (layer) {
        out.layerHidden = (layer->isVisible == 0);
        out.layerLocked = (layer->isLocked != 0);
    }

    const PAGE2D* page = nullptr;
    if (containerMemoryId != 0) {
        ResolvedObject pRes = FindLogicalObject(tab, containerMemoryId);
        if (pRes && pRes.objectType == VishwakarmaStorage::ObjectType::Page2D) {
            page = static_cast<const PAGE2D*>(pRes.object);
        }
    }

    // Color
    uint64_t colorRGBA12 = objColorRGBA12;
    switch (Cad2DGetColorSource(propertyMode)) {
    case Cad2DPropertySource::ByLayer:
        if (layer) colorRGBA12 = layer->colorRGBA12;
        break;
    case Cad2DPropertySource::ByPage2D:
        if (page) colorRGBA12 = page->defaultColorRGBA12;
        break;
    case Cad2DPropertySource::ByFile:
        colorRGBA12 = tab.default2DColorRGBA12;
        break;
    case Cad2DPropertySource::ByGenerator:
    case Cad2DPropertySource::ByUser:
    default:
        break;
    }
    out.colorABGR = Cad2DColorToABGR8(colorRGBA12);

    // LineType
    Cad2DLineType lineType = objLineType;
    switch (Cad2DGetLineTypeSource(propertyMode)) {
    case Cad2DPropertySource::ByLayer:
        if (layer) lineType = layer->lineType;
        break;
    case Cad2DPropertySource::ByPage2D:
        if (page && page->defaultLineType <= 6u) lineType = static_cast<Cad2DLineType>(page->defaultLineType);
        break;
    case Cad2DPropertySource::ByFile:
        if (tab.default2DLineType <= 6u) lineType = static_cast<Cad2DLineType>(tab.default2DLineType);
        break;
    case Cad2DPropertySource::ByGenerator:
    case Cad2DPropertySource::ByUser:
    default:
        break;
    }
    out.lineType = lineType;

    // PrintThickness + Mode
    float thickness = objThickness;
    Cad2DPrintThicknessMode thicknessMode = objThicknessMode;
    switch (Cad2DGetPrintThicknessSource(propertyMode)) {
    case Cad2DPropertySource::ByLayer:
        if (layer) {
            thickness = layer->printThickness;
            thicknessMode = layer->printThicknessMode;
        }
        break;
    case Cad2DPropertySource::ByPage2D:
        if (page) {
            thickness = page->defaultPrintThickness;
            thicknessMode = static_cast<Cad2DPrintThicknessMode>(page->defaultPrintThicknessMode <= 2u ? page->defaultPrintThicknessMode : 2u);
        }
        break;
    case Cad2DPropertySource::ByFile:
        thickness = tab.default2DPrintThickness;
        thicknessMode = static_cast<Cad2DPrintThicknessMode>(tab.default2DPrintThicknessMode <= 2u ? tab.default2DPrintThicknessMode : 2u);
        break;
    case Cad2DPropertySource::ByGenerator:
    case Cad2DPropertySource::ByUser:
    default:
        break;
    }
    out.printThickness = thickness > 0.0f ? thickness : 0.25f;
    out.printThicknessMode = thicknessMode;
    return out;
}

std::string FormatCad2DNumber(double value) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.2f", value);
    std::string s(buf);
    while (s.size() > 1 && s.find('.') != std::string::npos && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

struct Dimension2DTextLayout {
    double x = 0.0;
    double y = 0.0;
    float rotationRadians = 0.0f;
    Cad2DTextJustification justification = Cad2DTextJustification::BottomCenter;
    std::string text;
};

void AppendChevronArrow(double tipX, double tipY, double dirX, double dirY, double sizeCU,
    float thickness, Cad2DPrintThicknessMode mode, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& gpuLines) {
    const double len = std::hypot(dirX, dirY);
    if (len < 1.0e-9 || sizeCU <= 1.0e-6) return;
    const double ux = dirX / len;
    const double uy = dirY / len;
    const double nx = -uy;
    const double ny = ux;
    const double w = sizeCU * 0.35;
    const double ax = tipX - ux * sizeCU + nx * w;
    const double ay = tipY - uy * sizeCU + ny * w;
    const double bx = tipX - ux * sizeCU - nx * w;
    const double by = tipY - uy * sizeCU - ny * w;
    Cad2DLineGPURecord l1{};
    l1.x1 = static_cast<float>(tipX); l1.y1 = static_cast<float>(tipY);
    l1.x2 = static_cast<float>(ax);   l1.y2 = static_cast<float>(ay);
    l1.lineWeight = thickness; l1.lineWeightMode = PackGpuLineWeightAndType(mode, Cad2DLineType::Solid);
    l1.colorABGR = colorABGR;
    Cad2DLineGPURecord l2 = l1;
    l2.x2 = static_cast<float>(bx); l2.y2 = static_cast<float>(by);
    gpuLines.push_back(l1);
    gpuLines.push_back(l2);
}

void BuildDimension2DGeometry(Cad2DDimensionKind kind,
    double p1X, double p1Y, double p2X, double p2Y, double dimLineX, double dimLineY,
    float textHeightCU, float arrowSizeCU, std::string_view textOverride,
    float thickness, Cad2DPrintThicknessMode mode, Cad2DLineType lineType, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>* outLines, Dimension2DTextLayout* outText) {
    const double arrow = arrowSizeCU > 0.0f ? static_cast<double>(arrowSizeCU) : 2.5;
    const double gap = arrow * 0.35;
    const double ext = arrow * 0.6;
    const uint32_t packed = PackGpuLineWeightAndType(mode, lineType);
    auto pushLine = [&](double ax, double ay, double bx, double by) {
        if (!outLines) return;
        Cad2DLineGPURecord gl{};
        gl.x1 = static_cast<float>(ax); gl.y1 = static_cast<float>(ay);
        gl.x2 = static_cast<float>(bx); gl.y2 = static_cast<float>(by);
        gl.lineWeight = thickness; gl.lineWeightMode = packed; gl.colorABGR = colorABGR;
        outLines->push_back(gl);
    };
    const double pi = 3.14159265358979323846;

    if (kind == Cad2DDimensionKind::Radius) {
        const double dx = p2X - p1X;
        const double dy = p2Y - p1Y;
        const double r = std::hypot(dx, dy);
        if (r < 1.0e-6) return;
        const double ux = dx / r, uy = dy / r;
        const double tDim = (dimLineX - p1X) * ux + (dimLineY - p1Y) * uy;
        const double endX = tDim > r ? (p1X + ux * tDim) : p2X;
        const double endY = tDim > r ? (p1Y + uy * tDim) : p2Y;
        pushLine(p1X, p1Y, endX, endY);
        if (outLines) {
            AppendChevronArrow(p2X, p2Y, ux, uy, arrow, thickness, mode, colorABGR, *outLines);
        }
        if (outText) {
            double ang = std::atan2(uy, ux);
            if (ang > pi * 0.5 || ang < -pi * 0.5) ang += pi;
            const double tx = tDim > r ? (p2X + endX) * 0.5 : (p1X + p2X) * 0.5;
            const double ty = tDim > r ? (p2Y + endY) * 0.5 : (p1Y + p2Y) * 0.5;
            const double nx = -std::sin(ang), ny = std::cos(ang);
            outText->x = tx + nx * (arrow * 0.35);
            outText->y = ty + ny * (arrow * 0.35);
            outText->rotationRadians = static_cast<float>(ang);
            outText->justification = Cad2DTextJustification::BottomCenter;
            outText->text = textOverride.empty() ? ("R " + FormatCad2DNumber(r)) : std::string(textOverride);
        }
        return;
    }

    double aX = 0.0, aY = 0.0, bX = 0.0, bY = 0.0;
    double value = 0.0;
    double angle = 0.0;

    if (kind == Cad2DDimensionKind::LinearHorizontal) {
        aX = p1X; aY = dimLineY;
        bX = p2X; bY = dimLineY;
        const double s1 = (dimLineY >= p1Y) ? 1.0 : -1.0;
        const double s2 = (dimLineY >= p2Y) ? 1.0 : -1.0;
        pushLine(p1X, p1Y + s1 * gap, aX, aY + s1 * ext);
        pushLine(p2X, p2Y + s2 * gap, bX, bY + s2 * ext);
        value = std::abs(p2X - p1X);
        angle = 0.0;
    } else if (kind == Cad2DDimensionKind::LinearVertical) {
        aX = dimLineX; aY = p1Y;
        bX = dimLineX; bY = p2Y;
        const double s1 = (dimLineX >= p1X) ? 1.0 : -1.0;
        const double s2 = (dimLineX >= p2X) ? 1.0 : -1.0;
        pushLine(p1X + s1 * gap, p1Y, aX + s1 * ext, aY);
        pushLine(p2X + s2 * gap, p2Y, bX + s2 * ext, bY);
        value = std::abs(p2Y - p1Y);
        angle = pi * 0.5;
    } else { // Aligned
        const double dx = p2X - p1X;
        const double dy = p2Y - p1Y;
        value = std::hypot(dx, dy);
        if (value < 1.0e-6) return;
        const double ux = dx / value, uy = dy / value;
        const double nx = -uy, ny = ux;
        const double offset = (dimLineX - p1X) * nx + (dimLineY - p1Y) * ny;
        const double s = offset >= 0.0 ? 1.0 : -1.0;
        aX = p1X + nx * offset; aY = p1Y + ny * offset;
        bX = p2X + nx * offset; bY = p2Y + ny * offset;
        pushLine(p1X + nx * s * gap, p1Y + ny * s * gap, aX + nx * s * ext, aY + ny * s * ext);
        pushLine(p2X + nx * s * gap, p2Y + ny * s * gap, bX + nx * s * ext, bY + ny * s * ext);
        angle = std::atan2(uy, ux);
        if (angle > pi * 0.5 || angle < -pi * 0.5) angle += pi;
    }

    pushLine(aX, aY, bX, bY);
    if (outLines) {
        const double dx = bX - aX, dy = bY - aY;
        const double len = std::hypot(dx, dy);
        if (len > 1.0e-6) {
            AppendChevronArrow(aX, aY, -dx, -dy, arrow, thickness, mode, colorABGR, *outLines);
            AppendChevronArrow(bX, bY, dx, dy, arrow, thickness, mode, colorABGR, *outLines);
        }
    }
    if (outText) {
        const double nx = -std::sin(angle), ny = std::cos(angle);
        outText->x = (aX + bX) * 0.5 + nx * (arrow * 0.35 + textHeightCU * 0.1);
        outText->y = (aY + bY) * 0.5 + ny * (arrow * 0.35 + textHeightCU * 0.1);
        outText->rotationRadians = static_cast<float>(angle);
        outText->justification = Cad2DTextJustification::BottomCenter;
        outText->text = textOverride.empty() ? FormatCad2DNumber(value) : std::string(textOverride);
    }
}

void BuildLeader2DGeometry(const Cad2DPoint2D* pts, uint32_t count,
    std::string_view textView, float textHeightCU, float arrowSizeCU,
    float thickness, Cad2DPrintThicknessMode mode, Cad2DLineType lineType, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>* outLines, Dimension2DTextLayout* outText) {
    if (!pts || count < 2) return;
    const uint32_t packed = PackGpuLineWeightAndType(mode, lineType);
    if (outLines) {
        for (uint32_t i = 1; i < count; ++i) {
            Cad2DLineGPURecord gl{};
            gl.x1 = static_cast<float>(pts[i - 1].x); gl.y1 = static_cast<float>(pts[i - 1].y);
            gl.x2 = static_cast<float>(pts[i].x);     gl.y2 = static_cast<float>(pts[i].y);
            gl.lineWeight = thickness; gl.lineWeightMode = packed; gl.colorABGR = colorABGR;
            outLines->push_back(gl);
        }
        const double arrow = arrowSizeCU > 0.0f ? static_cast<double>(arrowSizeCU) : 2.5;
        AppendChevronArrow(pts[0].x, pts[0].y, pts[0].x - pts[1].x, pts[0].y - pts[1].y,
            arrow, thickness, mode, colorABGR, *outLines);
    }
    if (outText && !textView.empty()) {
        const Cad2DPoint2D& prev = pts[count - 2];
        const Cad2DPoint2D& last = pts[count - 1];
        const bool goingRight = (last.x >= prev.x);
        const double pad = (std::max)(1.0, static_cast<double>(textHeightCU) * 0.35);
        outText->x = last.x + (goingRight ? pad : -pad);
        outText->y = last.y;
        outText->rotationRadians = 0.0f;
        outText->justification = goingRight
            ? Cad2DTextJustification::MiddleLeft
            : Cad2DTextJustification::MiddleRight;
        outText->text.assign(textView);
    }
}

struct FilletChamferResult {
    bool valid = false;
    bool isFillet = false;
    bool createEntity = false;
    // Updated endpoints for line 1 and line 2
    double l1x1 = 0.0, l1y1 = 0.0, l1x2 = 0.0, l1y2 = 0.0;
    double l2x1 = 0.0, l2y1 = 0.0, l2x2 = 0.0, l2y2 = 0.0;
    // Fillet arc (when isFillet && createEntity)
    double arcCX = 0.0, arcCY = 0.0, arcR = 0.0;
    double arcStartX = 0.0, arcStartY = 0.0, arcEndX = 0.0, arcEndY = 0.0;
    // Chamfer bevel line (when !isFillet && createEntity)
    double chX1 = 0.0, chY1 = 0.0, chX2 = 0.0, chY2 = 0.0;
};

FilletChamferResult ComputeFilletOrChamferGeometry(
    const Cad2DLineRecordCPU& l1, double c1x, double c1y,
    const Cad2DLineRecordCPU& l2, double c2x, double c2y,
    bool isFillet, double param1, double param2) {
    FilletChamferResult res;
    res.isFillet = isFillet;
    const double d1x = l1.x2 - l1.x1, d1y = l1.y2 - l1.y1;
    const double d2x = l2.x2 - l2.x1, d2y = l2.y2 - l2.y1;
    const double denom = d1x * d2y - d1y * d2x;
    if (std::abs(denom) < 1.0e-9) return res; // Parallel / collinear.

    const double rx = l2.x1 - l1.x1, ry = l2.y1 - l1.y1;
    const double t = (rx * d2y - ry * d2x) / denom;
    const double ix = l1.x1 + t * d1x;
    const double iy = l1.y1 + t * d1y;

    auto pickKeptSide = [&](const Cad2DLineRecordCPU& ln, double cx, double cy,
        bool& keepP2, double& ux, double& uy, double& farLen) -> bool {
        const double v1x = ln.x1 - ix, v1y = ln.y1 - iy;
        const double v2x = ln.x2 - ix, v2y = ln.y2 - iy;
        const double cvx = cx - ix, cvy = cy - iy;
        const double len1 = std::hypot(v1x, v1y);
        const double len2 = std::hypot(v2x, v2y);
        const double ldx = ln.x2 - ln.x1, ldy = ln.y2 - ln.y1;
        const double lLen = std::hypot(ldx, ldy);
        if (lLen < 1.0e-9) return false;
        const double nux = ldx / lLen, nuy = ldy / lLen;
        const double p1 = v1x * nux + v1y * nuy;
        const double p2 = v2x * nux + v2y * nuy;
        const double pc = cvx * nux + cvy * nuy;
        if (p1 * p2 < 0.0) {
            // Crossing line: keep the clicked side.
            keepP2 = (pc >= 0.0);
        } else {
            // Non-crossing line: keep the whole segment pointing away from intersection.
            keepP2 = (len2 >= len1);
        }
        if (keepP2) {
            ux = nux; uy = nuy;
            farLen = p2;
        } else {
            ux = -nux; uy = -nuy;
            farLen = -p1;
        }
        return farLen > 1.0e-6;
    };

    bool keep1P2 = true, keep2P2 = true;
    double u1x = 0.0, u1y = 0.0, far1 = 0.0;
    double u2x = 0.0, u2y = 0.0, far2 = 0.0;
    if (!pickKeptSide(l1, c1x, c1y, keep1P2, u1x, u1y, far1)) return res;
    if (!pickKeptSide(l2, c2x, c2y, keep2P2, u2x, u2y, far2)) return res;

    double dist1 = 0.0, dist2 = 0.0;
    if (isFillet) {
        if (param1 > 1.0e-6) {
            const double cosT = std::clamp(u1x * u2x + u1y * u2y, -0.999999, 0.999999);
            const double halfT = 0.5 * std::acos(cosT);
            const double tanH = std::tan(halfT);
            const double sinH = std::sin(halfT);
            if (tanH < 1.0e-6 || sinH < 1.0e-6) return res;
            dist1 = dist2 = param1 / tanH;
            if (dist1 > far1 + 1.0e-6 || dist2 > far2 + 1.0e-6) return res;
            const double bx = u1x + u2x, by = u1y + u2y;
            const double blen = std::hypot(bx, by);
            if (blen < 1.0e-9) return res;
            const double cDist = param1 / sinH;
            res.arcCX = ix + (bx / blen) * cDist;
            res.arcCY = iy + (by / blen) * cDist;
            res.arcR = param1;
            const double t1x = ix + u1x * dist1, t1y = iy + u1y * dist1;
            const double t2x = ix + u2x * dist2, t2y = iy + u2y * dist2;
            const double cr = (t1x - res.arcCX) * (t2y - res.arcCY) - (t1y - res.arcCY) * (t2x - res.arcCX);
            if (cr >= 0.0) {
                res.arcStartX = t1x; res.arcStartY = t1y; res.arcEndX = t2x; res.arcEndY = t2y;
            } else {
                res.arcStartX = t2x; res.arcStartY = t2y; res.arcEndX = t1x; res.arcEndY = t1y;
            }
            res.createEntity = true;
        }
    } else {
        if (param1 > 1.0e-6 || param2 > 1.0e-6) {
            dist1 = (std::max)(0.0, param1);
            dist2 = (std::max)(0.0, param2);
            if (dist1 > far1 + 1.0e-6 || dist2 > far2 + 1.0e-6) return res;
            res.chX1 = ix + u1x * dist1; res.chY1 = iy + u1y * dist1;
            res.chX2 = ix + u2x * dist2; res.chY2 = iy + u2y * dist2;
            res.createEntity = (std::hypot(res.chX2 - res.chX1, res.chY2 - res.chY1) > 1.0e-6);
        }
    }

    const double new1x = ix + u1x * dist1, new1y = iy + u1y * dist1;
    const double new2x = ix + u2x * dist2, new2y = iy + u2y * dist2;
    if (keep1P2) { res.l1x1 = new1x; res.l1y1 = new1y; res.l1x2 = l1.x2; res.l1y2 = l1.y2; }
    else         { res.l1x1 = l1.x1; res.l1y1 = l1.y1; res.l1x2 = new1x; res.l1y2 = new1y; }
    if (keep2P2) { res.l2x1 = new2x; res.l2y1 = new2y; res.l2x2 = l2.x2; res.l2y2 = l2.y2; }
    else         { res.l2x1 = l2.x1; res.l2y1 = l2.y1; res.l2x2 = new2x; res.l2y2 = new2y; }
    res.valid = true;
    return res;
}

/* ---- Parametric GPU record converters (engineering thread) ------------------------------------
Lines, polylines, polygons -> 32-byte Cad2DLineGPURecord (start/end endpoints; expanded on GPU).
Circles, ellipses, arcs    -> 64-byte Cad2DCurveGPURecord (analytic parameters; evaluated on GPU).
Text                       -> 24-byte Cad2DTextVertex MSDF glyph quads (read-only glyphLookup). */

uint32_t ClampedPolygonLineSegmentCount(uint32_t lineSegmentCount) {
    return std::clamp(lineSegmentCount, kMinPolygonLineSegmentCount, kMaxPolygonLineSegmentCount);
}

Cad2DLineGPURecord ToGpuLineRecord(double x1, double y1, double x2, double y2,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    Cad2DLineType lineType = Cad2DLineType::Solid) {
    Cad2DLineGPURecord gpuLine{};
    gpuLine.x1 = static_cast<float>(x1);
    gpuLine.y1 = static_cast<float>(y1);
    gpuLine.x2 = static_cast<float>(x2);
    gpuLine.y2 = static_cast<float>(y2);
    gpuLine.lineWeight = lineWeight;
    gpuLine.lineWeightMode = PackGpuLineWeightAndType(mode, lineType);
    gpuLine.colorABGR = colorABGR;
    return gpuLine;
}

Cad2DLineGPURecord ToGpuLineRecord(const Cad2DLineRecordCPU& line,
    const ResolvedCad2DStyle* style = nullptr) {
    if (style) {
        return ToGpuLineRecord(line.x1, line.y1, line.x2, line.y2,
            style->printThickness, style->printThicknessMode, style->colorABGR, style->lineType);
    }
    return ToGpuLineRecord(line.x1, line.y1, line.x2, line.y2,
        line.printThickness, line.printThicknessMode, Cad2DColorToABGR8(line.colorRGBA12), line.lineType);
}

void AppendPolylineLineRecords(const Cad2DPoint2D* pts, uint32_t count,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& gpuLines,
    Cad2DLineType lineType = Cad2DLineType::Solid,
    bool isClosed = false) {
    if (!pts || count < 2) return;
    const bool closeLoop = isClosed && count >= 3;
    gpuLines.reserve(gpuLines.size() + (closeLoop ? count : (count - 1)));
    for (uint32_t i = 1; i < count; ++i) {
        gpuLines.push_back(ToGpuLineRecord(pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y,
            lineWeight, mode, colorABGR, lineType));
    }
    if (closeLoop) {
        gpuLines.push_back(ToGpuLineRecord(pts[count - 1].x, pts[count - 1].y, pts[0].x, pts[0].y,
            lineWeight, mode, colorABGR, lineType));
    }
}

void AppendPolylineLineRecords(const Cad2DPolylineRecordCPU& polyline,
    std::vector<Cad2DLineGPURecord>& gpuLines, const ResolvedCad2DStyle* style = nullptr) {
    const bool closed = polyline.isClosed != 0;
    if (style) {
        AppendPolylineLineRecords(polyline.points.data(), polyline.points.count(),
            style->printThickness, style->printThicknessMode, style->colorABGR, gpuLines, style->lineType, closed);
    } else {
        AppendPolylineLineRecords(polyline.points.data(), polyline.points.count(),
            polyline.printThickness, polyline.printThicknessMode, Cad2DColorToABGR8(polyline.colorRGBA12),
            gpuLines, polyline.lineType, closed);
    }
}

void AppendPolygonLineRecords(double centerX, double centerY, double radius,
    uint32_t rawSegmentCount, double rotationDegrees,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& gpuLines,
    Cad2DLineType lineType = Cad2DLineType::Solid) {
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
            lineWeight, mode, colorABGR, lineType));
    }
}

void AppendPolygonLineRecords(const Cad2DPolygonRecordCPU& polygon,
    std::vector<Cad2DLineGPURecord>& gpuLines, const ResolvedCad2DStyle* style = nullptr) {
    if (style) {
        AppendPolygonLineRecords(polygon.centerX, polygon.centerY, polygon.radius,
            polygon.lineSegmentCount, polygon.rotationDegrees,
            style->printThickness, style->printThicknessMode, style->colorABGR, gpuLines, style->lineType);
    } else {
        AppendPolygonLineRecords(polygon.centerX, polygon.centerY, polygon.radius,
            polygon.lineSegmentCount, polygon.rotationDegrees,
            polygon.printThickness, polygon.printThicknessMode, Cad2DColorToABGR8(polygon.colorRGBA12),
            gpuLines, polygon.lineType);
    }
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

void ComputeRectangle2DCorners(const Cad2DRectangleRecordCPU& rect, Cad2DDouble2 out[4]) {
    double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
    rect.GetCenterAndSize(cx, cy, w, h);
    ComputeRectangle2DCorners(cx, cy, w, h, rect.rotationRadians, out);
}

void AppendRectangleLineRecords(double centerX, double centerY, double width, double height,
    double rotationRadians, float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& gpuLines,
    Cad2DLineType lineType = Cad2DLineType::Solid) {
    if (width <= 0.0 || height <= 0.0) return;
    Cad2DDouble2 corners[4]{};
    ComputeRectangle2DCorners(centerX, centerY, width, height, rotationRadians, corners);
    gpuLines.reserve(gpuLines.size() + 4);
    for (int i = 0; i < 4; ++i) {
        const Cad2DDouble2& a = corners[i];
        const Cad2DDouble2& b = corners[(i + 1) & 3];
        gpuLines.push_back(ToGpuLineRecord(a.x, a.y, b.x, b.y, lineWeight, mode, colorABGR, lineType));
    }
}

void AppendRectangleLineRecords(const Cad2DRectangleRecordCPU& rect,
    std::vector<Cad2DLineGPURecord>& gpuLines, const ResolvedCad2DStyle* style = nullptr) {
    double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
    rect.GetCenterAndSize(cx, cy, w, h);
    if (style) {
        AppendRectangleLineRecords(cx, cy, w, h,
            rect.rotationRadians, style->printThickness, style->printThicknessMode, style->colorABGR,
            gpuLines, style->lineType);
    } else {
        AppendRectangleLineRecords(cx, cy, w, h,
            rect.rotationRadians, rect.printThickness, rect.printThicknessMode,
            Cad2DColorToABGR8(rect.colorRGBA12), gpuLines, rect.lineType);
    }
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
    std::vector<Cad2DLineGPURecord>& gpuLines, const ResolvedCad2DStyle* style = nullptr) {
    AppendPointLineRecords(pt.x, pt.y, pt.sizePx,
        style ? style->colorABGR : Cad2DColorToABGR8(pt.colorRGBA12), gpuLines);
}

Cad2DCurveGPURecord ToGpuCircleRecord(double centerX, double centerY, double radius,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    Cad2DLineType lineType = Cad2DLineType::Solid) {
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
    gpuCurve.lineWeightMode = PackGpuLineWeightAndType(mode, lineType);
    gpuCurve.colorABGR = colorABGR;
    gpuCurve.curveType = kCurveTypeCircle;
    return gpuCurve;
}

Cad2DCurveGPURecord ToGpuCircleRecord(const Cad2DCircleRecordCPU& circle,
    const ResolvedCad2DStyle* style = nullptr) {
    if (style) {
        return ToGpuCircleRecord(circle.centerX, circle.centerY, circle.radius,
            style->printThickness, style->printThicknessMode, style->colorABGR, style->lineType);
    }
    return ToGpuCircleRecord(circle.centerX, circle.centerY, circle.radius,
        circle.printThickness, circle.printThicknessMode, Cad2DColorToABGR8(circle.colorRGBA12), circle.lineType);
}

Cad2DCurveGPURecord ToGpuEllipseRecord(double centerX, double centerY,
    double radiusX, double radiusY, double rotationRadians,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    Cad2DLineType lineType = Cad2DLineType::Solid) {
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
    gpuCurve.lineWeightMode = PackGpuLineWeightAndType(mode, lineType);
    gpuCurve.colorABGR = colorABGR;
    gpuCurve.curveType = kCurveTypeEllipse;
    gpuCurve.rotationRadians = static_cast<float>(rotationRadians);
    return gpuCurve;
}

Cad2DCurveGPURecord ToGpuEllipseRecord(const Cad2DEllipseRecordCPU& ellipse,
    const ResolvedCad2DStyle* style = nullptr) {
    if (style) {
        return ToGpuEllipseRecord(ellipse.centerX, ellipse.centerY,
            ellipse.radiusX, ellipse.radiusY, ellipse.rotationRadians,
            style->printThickness, style->printThicknessMode, style->colorABGR, style->lineType);
    }
    return ToGpuEllipseRecord(ellipse.centerX, ellipse.centerY,
        ellipse.radiusX, ellipse.radiusY, ellipse.rotationRadians,
        ellipse.printThickness, ellipse.printThicknessMode, Cad2DColorToABGR8(ellipse.colorRGBA12), ellipse.lineType);
}

Cad2DCurveGPURecord ToGpuArcRecord(double centerX, double centerY,
    double radiusX, double radiusY, double rotationRadians,
    double startX, double startY, double endX, double endY,
    float lineWeight, Cad2DLineWeightMode mode, uint32_t colorABGR,
    Cad2DLineType lineType = Cad2DLineType::Solid) {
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
    gpuCurve.lineWeightMode = PackGpuLineWeightAndType(mode, lineType);
    gpuCurve.colorABGR = colorABGR;
    gpuCurve.curveType = kCurveTypeArc;
    gpuCurve.rotationRadians = static_cast<float>(rotationRadians);
    return gpuCurve;
}

Cad2DCurveGPURecord ToGpuArcRecord(const Cad2DArcRecordCPU& arc,
    const ResolvedCad2DStyle* style = nullptr) {
    if (style) {
        return ToGpuArcRecord(arc.centerX, arc.centerY, arc.radiusX, arc.radiusY,
            arc.rotationRadians, arc.startX, arc.startY, arc.endX, arc.endY,
            style->printThickness, style->printThicknessMode, style->colorABGR, style->lineType);
    }
    return ToGpuArcRecord(arc.centerX, arc.centerY, arc.radiusX, arc.radiusY,
        arc.rotationRadians, arc.startX, arc.startY, arc.endX, arc.endY,
        arc.printThickness, arc.printThicknessMode, Cad2DColorToABGR8(arc.colorRGBA12), arc.lineType);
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
    uint32_t colorOverride = 0, bool useColorOverride = false,
    const ResolvedCad2DStyle* style = nullptr) {
    const uint32_t baseColor = style ? style->colorABGR : Cad2DColorToABGR8(text.colorRGBA12);
    AppendTextGeometry(text.x, text.y, text.textHeightCU, text.rotationRadians,
        useColorOverride ? colorOverride : baseColor,
        text.font, text.justification, text.xOffsetCU, text.yOffsetCU, text.text.view(),
        vertices, indices);
}

// ============================================================================
// Option A Pure Geometry Builders (MultilineText, Hatch2D, Nurbs2D, Grid2D,
// RevCloud2D, Paragraph2D, Table2D)
// ============================================================================

struct MultilineTextBounds {
    double widthCU = 0.0;
    double heightCU = 0.0;
    std::vector<std::string> lines;
};

float MeasureSingleLineTextWidthCU(std::string_view sv, float textHeightCU) {
    if (sv.empty() || textHeightCU <= 0.0f) return 0.0f;
    const float scale = textHeightCU / NotoSansMSDF_Size;
    float w = 0.0f;
    for (unsigned char c : sv) {
        if (c > 0x7F) continue;
        auto it = glyphLookup.find(static_cast<char32_t>(c));
        if (it != glyphLookup.end()) w += static_cast<float>(it->second.advanceX) * scale;
    }
    return w;
}

MultilineTextBounds WrapMultilineText2D(std::string_view text, float textHeightCU, float boxWidthCU) {
    MultilineTextBounds res;
    if (textHeightCU <= 0.0f) return res;
    const bool wrap = boxWidthCU > textHeightCU * 0.5f;

    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view para = text.substr(pos, nl - pos);
        if (!para.empty() && para.back() == '\r') para.remove_suffix(1);
        pos = nl + 1;

        if (!wrap || para.empty()) {
            res.lines.emplace_back(para);
        } else {
            std::string cur;
            size_t wp = 0;
            while (wp < para.size()) {
                size_t sp = para.find_first_of(" \t", wp);
                if (sp == std::string_view::npos) sp = para.size();
                std::string_view word = para.substr(wp, sp - wp);
                std::string_view sep = (sp < para.size()) ? para.substr(sp, 1) : std::string_view{};
                wp = (sp < para.size()) ? sp + 1 : para.size();

                std::string cand = cur;
                cand.append(word);
                if (!cur.empty() && MeasureSingleLineTextWidthCU(cand, textHeightCU) > boxWidthCU) {
                    res.lines.push_back(std::move(cur));
                    cur.assign(word);
                    while (!cur.empty() && MeasureSingleLineTextWidthCU(cur, textHeightCU) > boxWidthCU && cur.size() > 1) {
                        size_t fit = cur.size() - 1;
                        while (fit > 1 && MeasureSingleLineTextWidthCU(std::string_view(cur.data(), fit), textHeightCU) > boxWidthCU) --fit;
                        res.lines.emplace_back(cur.data(), fit);
                        cur.erase(0, fit);
                    }
                    cur.append(sep);
                } else {
                    cur = std::move(cand);
                    cur.append(sep);
                }
            }
            res.lines.push_back(std::move(cur));
        }
        if (nl == text.size()) break;
    }
    if (res.lines.empty()) res.lines.emplace_back();

    for (auto& ln : res.lines) {
        while (!ln.empty() && (ln.back() == ' ' || ln.back() == '\t')) ln.pop_back();
        const double w = static_cast<double>(MeasureSingleLineTextWidthCU(ln, textHeightCU));
        if (w > res.widthCU) res.widthCU = w;
    }
    if (wrap) res.widthCU = (std::max)(res.widthCU, static_cast<double>(boxWidthCU));
    return res;
}

MultilineTextBounds EmitMultilineTextGeometry(double originX, double originY,
    float textHeightCU, float rotationRadians, float boxWidthCU, float lineSpacingFactor,
    uint32_t colorABGR, uint32_t font, Cad2DTextJustification just, std::string_view text,
    std::vector<Cad2DTextVertex>* outVerts, std::vector<uint32_t>* outIndices) {
    const float ls = (std::max)(0.8f, lineSpacingFactor);
    MultilineTextBounds b = WrapMultilineText2D(text, textHeightCU, boxWidthCU);
    const size_t nLines = b.lines.size();
    const double lineStep = static_cast<double>(textHeightCU) * static_cast<double>(ls);
    b.heightCU = (nLines > 0) ? (static_cast<double>(textHeightCU) + static_cast<double>(nLines - 1) * lineStep) : 0.0;

    if (!outVerts || !outIndices) return b;

    const double c = std::cos(static_cast<double>(rotationRadians));
    const double s = std::sin(static_cast<double>(rotationRadians));

    const bool isTop = (just == Cad2DTextJustification::TopLeft || just == Cad2DTextJustification::TopMiddle || just == Cad2DTextJustification::TopRight);
    const bool isBot = (just == Cad2DTextJustification::BottomLeft || just == Cad2DTextJustification::BottomCenter || just == Cad2DTextJustification::BottomRight);
    const bool isMidH = (just == Cad2DTextJustification::TopMiddle || just == Cad2DTextJustification::Center || just == Cad2DTextJustification::BottomCenter);
    const bool isRight = (just == Cad2DTextJustification::TopRight || just == Cad2DTextJustification::MiddleRight || just == Cad2DTextJustification::BottomRight);

    double topOffsetY = isTop ? 0.0 : (isBot ? b.heightCU : b.heightCU * 0.5);
    double localX = isMidH ? 0.0 : (isRight ? -b.widthCU : 0.0);
    // Align each individual line inside the block width using its horizontal justification mode.
    double lineLocalX = isMidH ? (localX + b.widthCU * 0.5) : (isRight ? (localX + b.widthCU) : localX);

    for (size_t i = 0; i < nLines; ++i) {
        if (b.lines[i].empty()) continue;
        const double ly = topOffsetY - static_cast<double>(textHeightCU) * 0.5 - static_cast<double>(i) * lineStep;
        const double wx = originX + lineLocalX * c - ly * s;
        const double wy = originY + lineLocalX * s + ly * c;
        Cad2DTextJustification lineJust = isMidH ? Cad2DTextJustification::Center
            : (isRight ? Cad2DTextJustification::MiddleRight : Cad2DTextJustification::MiddleLeft);
        AppendTextGeometry(wx, wy, textHeightCU, rotationRadians, colorABGR, font,
            lineJust, 0.0f, 0.0f, b.lines[i], *outVerts, *outIndices);
    }
    return b;
}

void BuildParagraph2DBorder(const Cad2DParagraphRecordCPU& r, double blockW, double blockH,
    uint32_t colorABGR, float lw, Cad2DPrintThicknessMode lwm, Cad2DLineType lt,
    std::vector<Cad2DLineGPURecord>& outLines) {
    const double pad = static_cast<double>(r.borderPaddingCU);
    const bool isTop = (r.justification == Cad2DTextJustification::TopLeft || r.justification == Cad2DTextJustification::TopMiddle || r.justification == Cad2DTextJustification::TopRight);
    const bool isBot = (r.justification == Cad2DTextJustification::BottomLeft || r.justification == Cad2DTextJustification::BottomCenter || r.justification == Cad2DTextJustification::BottomRight);
    const bool isMidH = (r.justification == Cad2DTextJustification::TopMiddle || r.justification == Cad2DTextJustification::Center || r.justification == Cad2DTextJustification::BottomCenter);
    const bool isRight = (r.justification == Cad2DTextJustification::TopRight || r.justification == Cad2DTextJustification::MiddleRight || r.justification == Cad2DTextJustification::BottomRight);

    const double lx0 = (isMidH ? -blockW * 0.5 : (isRight ? -blockW : 0.0)) - pad;
    const double lx1 = lx0 + blockW + pad * 2.0;
    const double ly1 = (isTop ? 0.0 : (isBot ? blockH : blockH * 0.5)) + pad;
    const double ly0 = ly1 - blockH - pad * 2.0;

    const double c = std::cos(static_cast<double>(r.rotationRadians));
    const double s = std::sin(static_cast<double>(r.rotationRadians));
    auto rot = [&](double lx, double ly) -> Cad2DPoint2D {
        return { r.x + lx * c - ly * s, r.y + lx * s + ly * c };
    };
    const Cad2DPoint2D p0 = rot(lx0, ly0), p1 = rot(lx1, ly0), p2 = rot(lx1, ly1), p3 = rot(lx0, ly1);
    outLines.push_back(ToGpuLineRecord(p0.x, p0.y, p1.x, p1.y, lw, lwm, colorABGR, lt));
    outLines.push_back(ToGpuLineRecord(p1.x, p1.y, p2.x, p2.y, lw, lwm, colorABGR, lt));
    outLines.push_back(ToGpuLineRecord(p2.x, p2.y, p3.x, p3.y, lw, lwm, colorABGR, lt));
    outLines.push_back(ToGpuLineRecord(p3.x, p3.y, p0.x, p0.y, lw, lwm, colorABGR, lt));
}

// ---- Hatch2D: Signed Area, Nesting, Hole-Bridging, Ear-Clipping, PSLG Pick-Point ----

double LoopSignedArea2D(const std::vector<Cad2DPoint2D>& loop) {
    const size_t n = loop.size();
    if (n < 3) return 0.0;
    double a = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const auto& p0 = loop[i];
        const auto& p1 = loop[(i + 1) % n];
        a += p0.x * p1.y - p1.x * p0.y;
    }
    return a * 0.5;
}

bool PointInPolygon2D(double px, double py, const std::vector<Cad2DPoint2D>& poly) {
    const size_t n = poly.size();
    if (n < 3) return false;
    bool inside = false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const double yi = poly[i].y, yj = poly[j].y;
        const bool straddles = (yi > py) != (yj > py);
        if (straddles) {
            const double xInt = (poly[j].x - poly[i].x) * (py - yi) / (yj - yi) + poly[i].x;
            if (px < xInt) inside = !inside;
        }
    }
    return inside;
}

double Cross2D(const Cad2DPoint2D& a, const Cad2DPoint2D& b, const Cad2DPoint2D& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool PointInTriangle2D(const Cad2DPoint2D& p, const Cad2DPoint2D& a, const Cad2DPoint2D& b, const Cad2DPoint2D& c) {
    const double c1 = Cross2D(a, b, p);
    const double c2 = Cross2D(b, c, p);
    const double c3 = Cross2D(c, a, p);
    return c1 >= -1.0e-12 && c2 >= -1.0e-12 && c3 >= -1.0e-12;
}

std::vector<Cad2DPoint2D> BridgeHoleIntoOuter(std::vector<Cad2DPoint2D> outer, const std::vector<Cad2DPoint2D>& hole) {
    if (outer.size() < 3 || hole.size() < 3) return outer;
    // Rightmost hole vertex M.
    size_t mIdx = 0;
    for (size_t i = 1; i < hole.size(); ++i) {
        if (hole[i].x > hole[mIdx].x || (hole[i].x == hole[mIdx].x && hole[i].y < hole[mIdx].y)) mIdx = i;
    }
    const Cad2DPoint2D M = hole[mIdx];

    // Shoot +X ray from M to closest edge intersection on outer.
    double bestX = DBL_MAX;
    size_t bestEdge = 0;
    bool found = false;
    for (size_t i = 0; i < outer.size(); ++i) {
        const Cad2DPoint2D a = outer[i];
        const Cad2DPoint2D b = outer[(i + 1) % outer.size()];
        if ((a.y <= M.y && b.y > M.y) || (b.y <= M.y && a.y > M.y)) {
            const double ix = a.x + (M.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (ix >= M.x - 1.0e-10 && ix < bestX) {
                bestX = ix; bestEdge = i; found = true;
            }
        }
    }
    size_t bridgeIdx = 0;
    if (found) {
        const Cad2DPoint2D a = outer[bestEdge];
        const Cad2DPoint2D b = outer[(bestEdge + 1) % outer.size()];
        const Cad2DPoint2D I = { bestX, M.y };
        bridgeIdx = (a.x >= b.x) ? bestEdge : ((bestEdge + 1) % outer.size());
        const Cad2DPoint2D P = outer[bridgeIdx];
        // Pick reflex vertex strictly inside triangle (M, I, P) with smallest angle to +X.
        double bestAngle = DBL_MAX;
        double bestDist = DBL_MAX;
        for (size_t i = 0; i < outer.size(); ++i) {
            const Cad2DPoint2D v = outer[i];
            if (v.x < M.x - 1.0e-10) continue;
            const bool inTri = (P.y >= M.y)
                ? PointInTriangle2D(v, M, I, P)
                : PointInTriangle2D(v, M, P, I);
            if (inTri && i != bridgeIdx) {
                const double ang = std::abs(std::atan2(v.y - M.y, v.x - M.x));
                const double d = std::hypot(v.x - M.x, v.y - M.y);
                if (ang < bestAngle - 1.0e-9 || (std::abs(ang - bestAngle) <= 1.0e-9 && d < bestDist)) {
                    bestAngle = ang; bestDist = d; bridgeIdx = i;
                }
            }
        }
    } else {
        double bestD = DBL_MAX;
        for (size_t i = 0; i < outer.size(); ++i) {
            const double d = std::hypot(outer[i].x - M.x, outer[i].y - M.y);
            if (d < bestD) { bestD = d; bridgeIdx = i; }
        }
    }

    std::vector<Cad2DPoint2D> merged;
    merged.reserve(outer.size() + hole.size() + 2);
    for (size_t i = 0; i <= bridgeIdx; ++i) merged.push_back(outer[i]);
    for (size_t k = 0; k <= hole.size(); ++k) merged.push_back(hole[(mIdx + k) % hole.size()]);
    for (size_t i = bridgeIdx; i < outer.size(); ++i) merged.push_back(outer[i]);
    return merged;
}

void TriangulateSimplePolygonCCW(std::vector<Cad2DPoint2D> poly,
    std::vector<std::array<Cad2DPoint2D, 3>>& outTris) {
    // Strip consecutive duplicates.
    if (poly.size() < 3) return;
    std::vector<Cad2DPoint2D> clean;
    clean.reserve(poly.size());
    for (const auto& p : poly) {
        if (clean.empty() || std::hypot(p.x - clean.back().x, p.y - clean.back().y) > 1.0e-9) {
            clean.push_back(p);
        }
    }
    if (clean.size() >= 2 && std::hypot(clean.front().x - clean.back().x, clean.front().y - clean.back().y) <= 1.0e-9) {
        clean.pop_back();
    }
    if (clean.size() < 3) return;

    int maxIters = static_cast<int>(clean.size()) * 4 + 16;
    while (clean.size() > 3 && maxIters-- > 0) {
        const size_t n = clean.size();
        bool clipped = false;
        for (size_t i = 0; i < n; ++i) {
            const Cad2DPoint2D& prev = clean[(i + n - 1) % n];
            const Cad2DPoint2D& curr = clean[i];
            const Cad2DPoint2D& next = clean[(i + 1) % n];
            if (Cross2D(prev, curr, next) <= 1.0e-12) continue;
            bool hasInside = false;
            for (size_t j = 0; j < n; ++j) {
                if (j == i || j == (i + n - 1) % n || j == (i + 1) % n) continue;
                const Cad2DPoint2D& p = clean[j];
                if (std::hypot(p.x - prev.x, p.y - prev.y) <= 1.0e-9 ||
                    std::hypot(p.x - curr.x, p.y - curr.y) <= 1.0e-9 ||
                    std::hypot(p.x - next.x, p.y - next.y) <= 1.0e-9) continue;
                if (PointInTriangle2D(p, prev, curr, next)) { hasInside = true; break; }
            }
            if (!hasInside) {
                outTris.push_back({ prev, curr, next });
                clean.erase(clean.begin() + static_cast<ptrdiff_t>(i));
                clipped = true;
                break;
            }
        }
        if (!clipped) {
            // Remove nearly collinear vertex so degenerate bridges don't stall.
            bool removed = false;
            for (size_t i = 0; i < n; ++i) {
                const Cad2DPoint2D& prev = clean[(i + n - 1) % n];
                const Cad2DPoint2D& curr = clean[i];
                const Cad2DPoint2D& next = clean[(i + 1) % n];
                if (std::abs(Cross2D(prev, curr, next)) <= 1.0e-8) {
                    clean.erase(clean.begin() + static_cast<ptrdiff_t>(i));
                    removed = true;
                    break;
                }
            }
            if (!removed) break;
        }
    }
    if (clean.size() == 3 && Cross2D(clean[0], clean[1], clean[2]) > 1.0e-12) {
        outTris.push_back({ clean[0], clean[1], clean[2] });
    }
}

void TriangulateHatchLoops(const std::vector<std::vector<Cad2DPoint2D>>& rawLoops,
    std::vector<std::array<Cad2DPoint2D, 3>>& outTris) {
    outTris.clear();
    if (rawLoops.empty()) return;
    // Normalize loop 0 CCW, holes CW; nest multiple outer loops cleanly.
    const size_t n = rawLoops.size();
    std::vector<std::vector<Cad2DPoint2D>> loops = rawLoops;
    std::vector<double> absAreas(n, 0.0);
    for (size_t i = 0; i < n; ++i) absAreas[i] = std::abs(LoopSignedArea2D(loops[i]));

    std::vector<int> depth(n, 0);
    std::vector<int> parent(n, -1);
    for (size_t i = 0; i < n; ++i) {
        if (loops[i].size() < 3) continue;
        double bestParentArea = DBL_MAX;
        for (size_t j = 0; j < n; ++j) {
            if (i == j || loops[j].size() < 3 || absAreas[j] <= absAreas[i]) continue;
            if (PointInPolygon2D(loops[i][0].x, loops[i][0].y, loops[j])) {
                ++depth[i];
                if (absAreas[j] < bestParentArea) { bestParentArea = absAreas[j]; parent[i] = static_cast<int>(j); }
            }
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (loops[i].size() < 3) continue;
        const bool wantCCW = (depth[i] % 2 == 0);
        const double area = LoopSignedArea2D(loops[i]);
        if ((wantCCW && area < 0.0) || (!wantCCW && area > 0.0)) {
            std::reverse(loops[i].begin(), loops[i].end());
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (loops[i].size() < 3 || (depth[i] % 2 != 0)) continue;
        std::vector<size_t> holes;
        for (size_t j = 0; j < n; ++j) {
            if (parent[j] == static_cast<int>(i) && (depth[j] % 2 == 1) && loops[j].size() >= 3) {
                holes.push_back(j);
            }
        }
        std::sort(holes.begin(), holes.end(), [&](size_t a, size_t b) {
            double maxA = -DBL_MAX, maxB = -DBL_MAX;
            for (const auto& p : loops[a]) if (p.x > maxA) maxA = p.x;
            for (const auto& p : loops[b]) if (p.x > maxB) maxB = p.x;
            return maxA > maxB;
        });
        std::vector<Cad2DPoint2D> merged = loops[i];
        for (size_t hi : holes) merged = BridgeHoleIntoOuter(std::move(merged), loops[hi]);
        TriangulateSimplePolygonCCW(std::move(merged), outTris);
    }
}

void AppendHatchFillRecords(const std::vector<std::vector<Cad2DPoint2D>>& loops,
    Cad2DHatchPattern pattern, float patternScale, float patternAngleDeg,
    double originX, double originY, float lw, Cad2DPrintThicknessMode lwm, uint32_t colorABGR,
    std::vector<Cad2DFillGPURecord>& outFills) {
    std::vector<std::array<Cad2DPoint2D, 3>> tris;
    TriangulateHatchLoops(loops, tris);
    if (tris.empty()) return;
    const uint32_t packed = (static_cast<uint32_t>(pattern) & 0xFFFFu) |
                            ((static_cast<uint32_t>(lwm) & 0xFFu) << 16);
    const float angleRad = static_cast<float>(static_cast<double>(patternAngleDeg) * kDegreesToRadians);
    const float safeScale = (patternScale > 0.001f) ? patternScale : 1.0f;
    outFills.reserve(outFills.size() + tris.size());
    for (const auto& t : tris) {
        Cad2DFillGPURecord rec{};
        rec.x0 = static_cast<float>(t[0].x); rec.y0 = static_cast<float>(t[0].y);
        rec.x1 = static_cast<float>(t[1].x); rec.y1 = static_cast<float>(t[1].y);
        rec.x2 = static_cast<float>(t[2].x); rec.y2 = static_cast<float>(t[2].y);
        rec.originX = static_cast<float>(originX); rec.originY = static_cast<float>(originY);
        rec.patternScale = safeScale;
        rec.patternAngleRad = angleRad;
        rec.lineWeight = lw;
        rec.patternAndMode = packed;
        rec.colorABGR = colorABGR;
        outFills.push_back(rec);
    }
}

void ClipHatchPatternSegments(const std::vector<std::vector<Cad2DPoint2D>>& loops,
    Cad2DHatchPattern pattern, float patternScale, float patternAngleDeg,
    double originX, double originY,
    std::vector<std::pair<Cad2DPoint2D, Cad2DPoint2D>>& outSegs,
    std::vector<Cad2DPoint2D>& outDots, size_t maxCount = 50000) {
    outSegs.clear(); outDots.clear();
    if (loops.empty() || pattern == Cad2DHatchPattern::Solid) return;
    const double scale = (std::max)(0.01, static_cast<double>(patternScale));
    const double sp = 5.0 * scale;
    const double baseAng = static_cast<double>(patternAngleDeg) * kDegreesToRadians;

    auto emitFamily = [&](double angOffsetRad, double phaseOffset) {
        const double ang = baseAng + angOffsetRad;
        const double c = std::cos(-ang), s = std::sin(-ang);
        const double ci = std::cos(ang), si = std::sin(ang);
        double minY = DBL_MAX, maxY = -DBL_MAX;
        std::vector<std::vector<Cad2DPoint2D>> rotLoops(loops.size());
        for (size_t li = 0; li < loops.size(); ++li) {
            rotLoops[li].reserve(loops[li].size());
            for (const auto& p : loops[li]) {
                const double dx = p.x - originX, dy = p.y - originY;
                const double ry = dx * s + dy * c;
                rotLoops[li].push_back({ dx * c - dy * s, ry });
                if (ry < minY) minY = ry;
                if (ry > maxY) maxY = ry;
            }
        }
        const double kStart = std::floor((minY - phaseOffset) / sp) * sp + phaseOffset;
        std::vector<double> xs;
        for (double y = kStart; y <= maxY && outSegs.size() < maxCount; y += sp) {
            xs.clear();
            for (const auto& rl : rotLoops) {
                for (size_t i = 0, j = rl.size() - 1; i < rl.size(); j = i++) {
                    if ((rl[i].y <= y && rl[j].y > y) || (rl[j].y <= y && rl[i].y > y)) {
                        const double ix = rl[i].x + (y - rl[i].y) * (rl[j].x - rl[i].x) / (rl[j].y - rl[i].y);
                        xs.push_back(ix);
                    }
                }
            }
            std::sort(xs.begin(), xs.end());
            for (size_t k = 0; k + 1 < xs.size() && outSegs.size() < maxCount; k += 2) {
                if (xs[k + 1] - xs[k] <= 1.0e-6) continue;
                Cad2DPoint2D a{ originX + xs[k] * ci - y * si, originY + xs[k] * si + y * ci };
                Cad2DPoint2D b{ originX + xs[k + 1] * ci - y * si, originY + xs[k + 1] * si + y * ci };
                outSegs.emplace_back(a, b);
            }
        }
    };

    constexpr double kPi4 = 3.14159265358979323846 * 0.25;
    constexpr double kPi2 = 3.14159265358979323846 * 0.5;
    switch (pattern) {
    case Cad2DHatchPattern::Ansi31:     emitFamily(kPi4, 0.0); break;
    case Cad2DHatchPattern::Ansi32:     emitFamily(kPi4, 0.0); emitFamily(kPi4, sp * 0.45); break;
    case Cad2DHatchPattern::Cross:      emitFamily(0.0, 0.0); emitFamily(kPi2, 0.0); break;
    case Cad2DHatchPattern::DiagCross:  emitFamily(kPi4, 0.0); emitFamily(-kPi4, 0.0); break;
    case Cad2DHatchPattern::Horizontal: emitFamily(0.0, 0.0); break;
    case Cad2DHatchPattern::Vertical:   emitFamily(kPi2, 0.0); break;
    case Cad2DHatchPattern::Dots: {
        double minX = DBL_MAX, minY = DBL_MAX, maxX = -DBL_MAX, maxY = -DBL_MAX;
        for (const auto& l : loops) for (const auto& p : l) {
            minX = (std::min)(minX, p.x); maxX = (std::max)(maxX, p.x);
            minY = (std::min)(minY, p.y); maxY = (std::max)(maxY, p.y);
        }
        int rowIdx = 0;
        for (double y = std::floor((minY - originY) / sp) * sp + originY; y <= maxY && outDots.size() < maxCount; y += sp, ++rowIdx) {
            const double shift = (rowIdx & 1) ? (sp * 0.5) : 0.0;
            for (double x = std::floor((minX - originX - shift) / sp) * sp + originX + shift; x <= maxX && outDots.size() < maxCount; x += sp) {
                int insideCount = 0;
                for (const auto& l : loops) if (PointInPolygon2D(x, y, l)) ++insideCount;
                if (insideCount & 1) outDots.push_back({ x, y });
            }
        }
        break;
    }
    default: break;
    }
}

// ---- Nurbs2D (3A): Cox-de Boor, Centripetal Fit-Point Solver, Adaptive Subdivision ----

double LineTypePeriodCU(Cad2DLineType lt) {
    switch (lt) {
    case Cad2DLineType::Dashed:  return 9.0;
    case Cad2DLineType::Center:  return 18.0;
    case Cad2DLineType::Hidden:  return 4.5;
    case Cad2DLineType::DashDot: return 12.8;
    case Cad2DLineType::Dotted:  return 3.0;
    case Cad2DLineType::Phantom: return 22.0;
    default:                     return 0.0;
    }
}

void BuildCanonicalNurbsKnots(uint32_t numCps, uint32_t degree, bool isClosed, std::vector<double>& outKnots) {
    outKnots.clear();
    if (numCps < 2) return;
    const uint32_t p = (std::min)(degree, numCps - 1);
    if (isClosed && numCps >= 3) {
        const uint32_t nWrap = numCps + p;
        const uint32_t m = nWrap + p + 1;
        outKnots.resize(m);
        for (uint32_t i = 0; i < m; ++i) outKnots[i] = static_cast<double>(i);
    } else {
        const uint32_t m = numCps + p + 1;
        outKnots.resize(m, 0.0);
        const uint32_t inner = m - 2 * (p + 1);
        for (uint32_t i = 0; i < inner; ++i) {
            outKnots[p + 1 + i] = static_cast<double>(i + 1) / static_cast<double>(inner + 1);
        }
        for (uint32_t i = numCps; i < m; ++i) outKnots[i] = 1.0;
    }
}

void EvaluateNurbsBasis(uint32_t span, double u, uint32_t p, const std::vector<double>& knots, std::vector<double>& N) {
    N.assign(p + 1, 0.0);
    std::vector<double> left(p + 1, 0.0), right(p + 1, 0.0);
    N[0] = 1.0;
    for (uint32_t j = 1; j <= p; ++j) {
        left[j] = u - knots[span + 1 - j];
        right[j] = knots[span + j] - u;
        double saved = 0.0;
        for (uint32_t r = 0; r < j; ++r) {
            const double denom = right[r + 1] + left[j - r];
            const double temp = (std::abs(denom) > 1.0e-15) ? (N[r] / denom) : 0.0;
            N[r] = saved + right[r + 1] * temp;
            saved = left[j - r] * temp;
        }
        N[j] = saved;
    }
}

uint32_t FindKnotSpan(uint32_t n, uint32_t p, double u, const std::vector<double>& knots) {
    if (u >= knots[n]) return n - 1;
    if (u <= knots[p]) return p;
    uint32_t low = p, high = n, mid = (low + high) / 2;
    while (u < knots[mid] || u >= knots[mid + 1]) {
        if (u < knots[mid]) high = mid;
        else low = mid;
        mid = (low + high) / 2;
        if (high - low <= 1) break;
    }
    return mid;
}

Cad2DPoint2D EvaluateNurbsPoint(const Cad2DNurbsControlPoint* cps, uint32_t numCps,
    const std::vector<double>& knots, uint32_t degree, bool isClosed, double u) {
    if (!cps || numCps == 0) return { 0.0, 0.0 };
    if (numCps == 1) return { cps[0].x, cps[0].y };
    const uint32_t p = (std::min)(degree, numCps - 1);
    const uint32_t nEff = (isClosed && numCps >= 3) ? (numCps + p) : numCps;
    if (knots.size() < nEff + p + 1) return { cps[0].x, cps[0].y };
    const double uClamped = std::clamp(u, knots[p], knots[nEff]);
    const uint32_t span = FindKnotSpan(nEff, p, uClamped, knots);
    std::vector<double> N;
    EvaluateNurbsBasis(span, uClamped, p, knots, N);
    double wx = 0.0, wy = 0.0, wSum = 0.0;
    for (uint32_t j = 0; j <= p; ++j) {
        const uint32_t idx = (span - p + j) % numCps;
        const double w = (cps[idx].weight > 0.0) ? cps[idx].weight : 1.0;
        const double bw = N[j] * w;
        wx += bw * cps[idx].x;
        wy += bw * cps[idx].y;
        wSum += bw;
    }
    if (std::abs(wSum) <= 1.0e-15) return { cps[0].x, cps[0].y };
    return { wx / wSum, wy / wSum };
}

bool SolveLinearSystem(std::vector<double>& A, std::vector<double>& bx, std::vector<double>& by, uint32_t n) {
    for (uint32_t col = 0; col < n; ++col) {
        uint32_t piv = col;
        double maxAbs = std::abs(A[col * n + col]);
        for (uint32_t r = col + 1; r < n; ++r) {
            const double v = std::abs(A[r * n + col]);
            if (v > maxAbs) { maxAbs = v; piv = r; }
        }
        if (maxAbs <= 1.0e-14) return false;
        if (piv != col) {
            for (uint32_t k = col; k < n; ++k) std::swap(A[col * n + k], A[piv * n + k]);
            std::swap(bx[col], bx[piv]);
            std::swap(by[col], by[piv]);
        }
        const double diag = A[col * n + col];
        for (uint32_t r = col + 1; r < n; ++r) {
            const double f = A[r * n + col] / diag;
            if (std::abs(f) <= 1.0e-15) continue;
            for (uint32_t k = col + 1; k < n; ++k) A[r * n + k] -= f * A[col * n + k];
            bx[r] -= f * bx[col];
            by[r] -= f * by[col];
        }
    }
    for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
        double sx = bx[static_cast<size_t>(i)], sy = by[static_cast<size_t>(i)];
        for (uint32_t k = static_cast<uint32_t>(i) + 1; k < n; ++k) {
            sx -= A[static_cast<size_t>(i) * n + k] * bx[k];
            sy -= A[static_cast<size_t>(i) * n + k] * by[k];
        }
        const double diag = A[static_cast<size_t>(i) * n + static_cast<size_t>(i)];
        bx[static_cast<size_t>(i)] = sx / diag;
        by[static_cast<size_t>(i)] = sy / diag;
    }
    return true;
}

bool FitNurbsFromPoints(const std::vector<Cad2DDouble2>& fitPts, uint32_t degree, bool isClosed,
    std::vector<Cad2DNurbsControlPoint>& outCps, std::vector<double>& outKnots) {
    outCps.clear(); outKnots.clear();
    const uint32_t n = static_cast<uint32_t>(fitPts.size());
    if (n < 2) return false;
    const uint32_t p = (std::min)(degree, n - 1);
    if (isClosed && n >= 3) {
        // Periodic uniform knot collocation (smooth closed C^(p-1) spline through fit points).
        BuildCanonicalNurbsKnots(n, p, true, outKnots);
        const uint32_t nEff = n + p;
        std::vector<double> A(static_cast<size_t>(n) * n, 0.0), bx(n, 0.0), by(n, 0.0), N;
        for (uint32_t i = 0; i < n; ++i) {
            const double u = outKnots[p] + (outKnots[nEff] - outKnots[p]) * (static_cast<double>(i) / static_cast<double>(n));
            const uint32_t span = FindKnotSpan(nEff, p, u, outKnots);
            EvaluateNurbsBasis(span, u, p, outKnots, N);
            for (uint32_t j = 0; j <= p; ++j) A[static_cast<size_t>(i) * n + ((span - p + j) % n)] += N[j];
            bx[i] = fitPts[i].x; by[i] = fitPts[i].y;
        }
        if (n <= 250 && SolveLinearSystem(A, bx, by, n)) {
            outCps.resize(n);
            for (uint32_t i = 0; i < n; ++i) outCps[i] = { bx[i], by[i], 1.0 };
            return true;
        }
        // Fallback: use points directly.
        outCps.resize(n);
        for (uint32_t i = 0; i < n; ++i) outCps[i] = { fitPts[i].x, fitPts[i].y, 1.0 };
        return true;
    }

    // Centripetal parameterization (Piegl & Tiller Eq. 9.6).
    std::vector<double> t(n, 0.0);
    double total = 0.0;
    for (uint32_t i = 1; i < n; ++i) {
        const double d = std::sqrt(std::hypot(fitPts[i].x - fitPts[i - 1].x, fitPts[i].y - fitPts[i - 1].y));
        total += (d > 1.0e-9) ? d : 1.0e-3;
        t[i] = total;
    }
    if (total > 1.0e-12) for (uint32_t i = 0; i < n; ++i) t[i] /= total;
    t.back() = 1.0;

    // Knot averaging (Piegl & Tiller Eq. 9.8).
    outKnots.assign(n + p + 1, 0.0);
    for (uint32_t j = 1; j < n - p; ++j) {
        double sum = 0.0;
        for (uint32_t i = j; i < j + p; ++i) sum += t[i];
        outKnots[j + p] = sum / static_cast<double>(p);
    }
    for (uint32_t i = n; i < n + p + 1; ++i) outKnots[i] = 1.0;

    if (n <= 250) {
        std::vector<double> A(static_cast<size_t>(n) * n, 0.0), bx(n, 0.0), by(n, 0.0), N;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t span = FindKnotSpan(n, p, t[i], outKnots);
            EvaluateNurbsBasis(span, t[i], p, outKnots, N);
            for (uint32_t j = 0; j <= p; ++j) A[static_cast<size_t>(i) * n + (span - p + j)] = N[j];
            bx[i] = fitPts[i].x; by[i] = fitPts[i].y;
        }
        if (SolveLinearSystem(A, bx, by, n)) {
            outCps.resize(n);
            for (uint32_t i = 0; i < n; ++i) outCps[i] = { bx[i], by[i], 1.0 };
            return true;
        }
    }
    outCps.resize(n);
    for (uint32_t i = 0; i < n; ++i) outCps[i] = { fitPts[i].x, fitPts[i].y, 1.0 };
    return true;
}

void FlattenNurbs2D(const Cad2DNurbsControlPoint* cps, uint32_t numCps,
    const double* rawKnots, uint32_t numKnots, uint32_t degree, bool isClosed,
    std::vector<Cad2DPoint2D>& outPts) {
    outPts.clear();
    if (!cps || numCps < 2) return;
    const uint32_t p = (std::min)(degree, numCps - 1);
    const bool closed = isClosed && numCps >= 3;
    const uint32_t nEff = closed ? (numCps + p) : numCps;
    std::vector<double> knots;
    if (rawKnots && numKnots >= nEff + p + 1) knots.assign(rawKnots, rawKnots + numKnots);
    else BuildCanonicalNurbsKnots(numCps, p, closed, knots);

    double minX = cps[0].x, maxX = cps[0].x, minY = cps[0].y, maxY = cps[0].y;
    for (uint32_t i = 1; i < numCps; ++i) {
        minX = (std::min)(minX, cps[i].x); maxX = (std::max)(maxX, cps[i].x);
        minY = (std::min)(minY, cps[i].y); maxY = (std::max)(maxY, cps[i].y);
    }
    const double diag = std::hypot(maxX - minX, maxY - minY);
    const double tolCU = std::clamp(diag * 2.0e-4, 1.0e-3, 0.25);

    auto eval = [&](double u) { return EvaluateNurbsPoint(cps, numCps, knots, p, closed, u); };
    constexpr size_t kMaxSegs = 4096;

    std::function<void(double, const Cad2DPoint2D&, double, const Cad2DPoint2D&, int)> subdiv =
        [&](double u0, const Cad2DPoint2D& p0, double u1, const Cad2DPoint2D& p1, int depth) {
            if (outPts.size() >= kMaxSegs) return;
            const double um = 0.5 * (u0 + u1);
            const Cad2DPoint2D pm = eval(um);
            double maxErr = DistPointToSegment(pm.x, pm.y, p0.x, p0.y, p1.x, p1.y);
            if (depth == 0) {
                const Cad2DPoint2D pq1 = eval(0.25 * (3.0 * u0 + u1));
                const Cad2DPoint2D pq3 = eval(0.25 * (u0 + 3.0 * u1));
                maxErr = (std::max)(maxErr, DistPointToSegment(pq1.x, pq1.y, p0.x, p0.y, p1.x, p1.y));
                maxErr = (std::max)(maxErr, DistPointToSegment(pq3.x, pq3.y, p0.x, p0.y, p1.x, p1.y));
            }
            if (depth < 6 && maxErr > tolCU && outPts.size() < kMaxSegs) {
                subdiv(u0, p0, um, pm, depth + 1);
                subdiv(um, pm, u1, p1, depth + 1);
            } else {
                outPts.push_back(p1);
            }
        };

    bool started = false;
    for (uint32_t span = p; span < nEff && outPts.size() < kMaxSegs; ++span) {
        const double u0 = knots[span], u1 = knots[span + 1];
        if (u1 - u0 <= 1.0e-12) continue;
        const Cad2DPoint2D p0 = eval(u0), p1 = eval(u1);
        if (!started) { outPts.push_back(p0); started = true; }
        subdiv(u0, p0, u1, p1, 0);
    }
    if (closed && outPts.size() >= 3) {
        outPts.back() = outPts.front();
    }
}

void AppendNurbsLineRecords(const Cad2DNurbsControlPoint* cps, uint32_t numCps,
    const double* rawKnots, uint32_t numKnots, uint32_t degree, bool isClosed,
    float lw, Cad2DPrintThicknessMode lwm, Cad2DLineType lt, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>& outLines) {
    std::vector<Cad2DPoint2D> pts;
    FlattenNurbs2D(cps, numCps, rawKnots, numKnots, degree, isClosed, pts);
    if (pts.size() < 2) return;
    const double period = LineTypePeriodCU(lt);
    double cumLen = 0.0;
    const uint32_t baseMode = PackGpuLineWeightAndType(lwm, lt);
    outLines.reserve(outLines.size() + pts.size() - 1);
    for (size_t i = 1; i < pts.size(); ++i) {
        const double segLen = std::hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y);
        if (segLen <= 1.0e-9) continue;
        Cad2DLineGPURecord rec{};
        rec.x1 = static_cast<float>(pts[i - 1].x);
        rec.y1 = static_cast<float>(pts[i - 1].y);
        rec.x2 = static_cast<float>(pts[i].x);
        rec.y2 = static_cast<float>(pts[i].y);
        rec.lineWeight = lw;
        uint32_t phase16 = 0u;
        if (period > 0.0) {
            const double wrapped = std::fmod(cumLen, period);
            phase16 = static_cast<uint32_t>(std::clamp(std::lround(wrapped * 2048.0), 0L, 65535L));
        }
        rec.lineWeightMode = baseMode | (phase16 << 16);
        rec.colorABGR = colorABGR;
        outLines.push_back(rec);
        cumLen += segLen;
    }
}

// ---- Grid2D (4A): Centerlines + 24-seg Solid Bubble Rings + Centered MSDF Labels ----

void ParseGridLabelsCSV(std::string_view sv, uint32_t count, bool alphaDefault, std::vector<std::string>& out) {
    out.clear();
    size_t pos = 0;
    while (pos < sv.size()) {
        size_t comma = sv.find(',', pos);
        if (comma == std::string_view::npos) comma = sv.size();
        std::string_view tok = sv.substr(pos, comma - pos);
        while (!tok.empty() && tok.front() == ' ') tok.remove_prefix(1);
        while (!tok.empty() && tok.back() == ' ') tok.remove_suffix(1);
        if (!tok.empty()) out.emplace_back(tok);
        pos = (comma < sv.size()) ? comma + 1 : sv.size();
    }
    while (out.size() < count) {
        const uint32_t idx = static_cast<uint32_t>(out.size());
        if (alphaDefault) {
            std::string lbl;
            uint32_t v = idx;
            do { lbl.insert(lbl.begin(), static_cast<char>('A' + (v % 26))); v = v / 26; } while (v > 0 && (v--, true));
            out.push_back(std::move(lbl));
        } else {
            out.push_back(std::to_string(idx + 1));
        }
    }
}

void BuildGrid2DGeometry(double originX, double originY, double rotRad,
    const double* xSp, uint32_t xSpCount, const double* ySp, uint32_t ySpCount,
    std::string_view xLabelsStr, std::string_view yLabelsStr,
    float bubbleRadiusCU, float extensionCU, float textHeightCU, uint8_t bubbleSides,
    float lw, Cad2DPrintThicknessMode lwm, Cad2DLineType lt, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>* outLines,
    std::vector<Dimension2DTextLayout>* outLabels) {
    std::vector<double> xs{ 0.0 }, ys{ 0.0 };
    double cx = 0.0, cy = 0.0;
    for (uint32_t i = 0; i < xSpCount; ++i) { cx += xSp[i]; xs.push_back(cx); }
    for (uint32_t i = 0; i < ySpCount; ++i) { cy += ySp[i]; ys.push_back(cy); }
    const double maxX = xs.back(), maxY = ys.back();
    const double ext = (std::max)(0.0, static_cast<double>(extensionCU));
    const double br = (std::max)(1.0, static_cast<double>(bubbleRadiusCU));
    const double c = std::cos(rotRad), s = std::sin(rotRad);
    auto tf = [&](double lx, double ly) -> Cad2DPoint2D {
        return { originX + lx * c - ly * s, originY + lx * s + ly * c };
    };
    auto addBubble = [&](double bx, double by, const std::string& lbl) {
        if (outLines) {
            constexpr int kSegs = 24;
            for (int k = 0; k < kSegs; ++k) {
                const double a0 = (static_cast<double>(k) / kSegs) * 2.0 * 3.14159265358979323846;
                const double a1 = (static_cast<double>(k + 1) / kSegs) * 2.0 * 3.14159265358979323846;
                const Cad2DPoint2D p0 = tf(bx + std::cos(a0) * br, by + std::sin(a0) * br);
                const Cad2DPoint2D p1 = tf(bx + std::cos(a1) * br, by + std::sin(a1) * br);
                outLines->push_back(ToGpuLineRecord(p0.x, p0.y, p1.x, p1.y, lw, lwm, colorABGR, Cad2DLineType::Solid));
            }
        }
        if (outLabels && !lbl.empty()) {
            const Cad2DPoint2D cp = tf(bx, by);
            Dimension2DTextLayout lay{};
            lay.x = cp.x; lay.y = cp.y;
            lay.rotationRadians = 0.0f;
            lay.justification = Cad2DTextJustification::Center;
            lay.text = lbl;
            outLabels->push_back(std::move(lay));
        }
    };

    std::vector<std::string> xLabels, yLabels;
    ParseGridLabelsCSV(xLabelsStr, static_cast<uint32_t>(xs.size()), true, xLabels);
    ParseGridLabelsCSV(yLabelsStr, static_cast<uint32_t>(ys.size()), false, yLabels);

    const double yLo = -ext, yHi = maxY + ext;
    for (size_t i = 0; i < xs.size(); ++i) {
        if (outLines) {
            const Cad2DPoint2D p0 = tf(xs[i], yLo), p1 = tf(xs[i], yHi);
            outLines->push_back(ToGpuLineRecord(p0.x, p0.y, p1.x, p1.y, lw, lwm, colorABGR, lt));
        }
        if (bubbleSides & 0x01u) addBubble(xs[i], yLo - br, xLabels[i]);
        if (bubbleSides & 0x02u) addBubble(xs[i], yHi + br, xLabels[i]);
    }
    const double xLo = -ext, xHi = maxX + ext;
    for (size_t j = 0; j < ys.size(); ++j) {
        if (outLines) {
            const Cad2DPoint2D p0 = tf(xLo, ys[j]), p1 = tf(xHi, ys[j]);
            outLines->push_back(ToGpuLineRecord(p0.x, p0.y, p1.x, p1.y, lw, lwm, colorABGR, lt));
        }
        if (bubbleSides & 0x04u) addBubble(xLo - br, ys[j], yLabels[j]);
        if (bubbleSides & 0x08u) addBubble(xHi + br, ys[j], yLabels[j]);
    }
    (void)textHeightCU;
}

// ---- RevCloud2D (4A): Analytic Circular Scallop Arcs (UpsertMultiCurves) ----

void BuildRevCloud2DArcs(const Cad2DPoint2D* pts, uint32_t count,
    float arcLengthCU, float bulgeRatio, bool isClosed, bool invertBulge,
    float lw, Cad2DPrintThicknessMode lwm, Cad2DLineType lt, uint32_t colorABGR,
    std::vector<Cad2DCurveGPURecord>& outArcs) {
    outArcs.clear();
    if (!pts || count < 2) return;
    const double targetChord = (std::max)(0.5, static_cast<double>(arcLengthCU));
    const double b = std::clamp(static_cast<double>(bulgeRatio), 0.1, 1.0);

    bool flipSign = invertBulge;
    if (isClosed && count >= 3) {
        double area = 0.0;
        for (uint32_t i = 0; i < count; ++i) {
            const auto& p0 = pts[i];
            const auto& p1 = pts[(i + 1) % count];
            area += p0.x * p1.y - p1.x * p0.y;
        }
        // For CCW polygon, outward normal is RIGHT of edge (dy, -dx); invert flips to LEFT.
        if (area < 0.0) flipSign = !flipSign;
    }

    const uint32_t edgeCount = (isClosed && count >= 3) ? count : (count - 1);
    for (uint32_t e = 0; e < edgeCount; ++e) {
        const Cad2DPoint2D A = pts[e];
        const Cad2DPoint2D B = pts[(e + 1) % count];
        const double ex = B.x - A.x, ey = B.y - A.y;
        const double L = std::hypot(ex, ey);
        if (L <= 1.0e-6) continue;
        const uint32_t N = (std::max)(1u, static_cast<uint32_t>(std::lround(L / targetChord)));
        const double chord = L / static_cast<double>(N);
        const double halfC = chord * 0.5;
        const double R = halfC * (1.0 + b * b) / (2.0 * b);
        const double dCenter = halfC * (1.0 - b * b) / (2.0 * b);
        const double ux = ex / L, uy = ey / L;
        // Outward normal: right-hand (uy, -ux) for CCW; left-hand (-uy, ux) if flipped.
        const double nx = flipSign ? -uy : uy;
        const double ny = flipSign ? ux : -ux;

        for (uint32_t i = 0; i < N; ++i) {
            const Cad2DPoint2D p0 = { A.x + ux * (chord * i), A.y + uy * (chord * i) };
            const Cad2DPoint2D p1 = { A.x + ux * (chord * (i + 1)), A.y + uy * (chord * (i + 1)) };
            const double mx = 0.5 * (p0.x + p1.x), my = 0.5 * (p0.y + p1.y);
            const double cx = mx - nx * dCenter, cy = my - ny * dCenter;
            // Shader2D_Curve sweeps CCW from start -> end. Order endpoints so the arc bows along +n.
            if (!flipSign) {
                outArcs.push_back(ToGpuArcRecord(cx, cy, R, R, 0.0, p1.x, p1.y, p0.x, p0.y, lw, lwm, colorABGR, lt));
            } else {
                outArcs.push_back(ToGpuArcRecord(cx, cy, R, R, 0.0, p0.x, p0.y, p1.x, p1.y, lw, lwm, colorABGR, lt));
            }
        }
    }
}

// ---- Table2D (5B): Grid Lines (Header Double Rule + Merged Cells) + Cell Text ----

struct Table2DCellTextEmit {
    double x = 0.0, y = 0.0;
    float rotationRadians = 0.0f;
    float boxWidthCU = 0.0f;
    float textHeightCU = 3.5f;
    Cad2DTextJustification justification = Cad2DTextJustification::MiddleLeft;
    std::string text;
};

void BuildTable2DGeometry(const Cad2DTableRecordCPU& r,
    float lw, Cad2DPrintThicknessMode lwm, Cad2DLineType lt, uint32_t colorABGR,
    std::vector<Cad2DLineGPURecord>* outLines,
    std::vector<Table2DCellTextEmit>* outCells) {
    const uint16_t rows = (std::max<uint16_t>)(1, r.rowCount);
    const uint16_t cols = (std::max<uint16_t>)(1, r.colCount);
    std::vector<float> cw, rh;
    std::vector<Cad2DTableMerge> merges;
    r.layoutBlob.unpack(cw, rh, merges);
    if (cw.size() != cols) cw.assign(cols, (std::max)(1.0f, r.defaultColWidthCU));
    if (rh.size() != rows) rh.assign(rows, (std::max)(1.0f, r.defaultRowHeightCU));

    std::vector<double> colX(cols + 1, 0.0), rowY(rows + 1, 0.0);
    for (uint16_t c = 0; c < cols; ++c) colX[c + 1] = colX[c] + static_cast<double>((std::max)(1.0f, cw[c]));
    for (uint16_t rw = 0; rw < rows; ++rw) rowY[rw + 1] = rowY[rw] - static_cast<double>((std::max)(1.0f, rh[rw]));

    const double cs = std::cos(static_cast<double>(r.rotationRadians));
    const double sn = std::sin(static_cast<double>(r.rotationRadians));
    auto tf = [&](double lx, double ly) -> Cad2DPoint2D {
        return { r.x + lx * cs - ly * sn, r.y + lx * sn + ly * cs };
    };

    auto isMergedCover = [&](uint16_t rr, uint16_t cc, uint16_t& rs, uint16_t& csp) -> bool {
        for (const auto& m : merges) {
            if (rr >= m.row && rr < m.row + m.rowSpan && cc >= m.col && cc < m.col + m.colSpan) {
                rs = m.rowSpan; csp = m.colSpan;
                return !(rr == m.row && cc == m.col);
            }
        }
        rs = 1; csp = 1;
        return false;
    };

    if (outLines) {
        auto addSeg = [&](double lx0, double ly0, double lx1, double ly1) {
            const Cad2DPoint2D p0 = tf(lx0, ly0), p1 = tf(lx1, ly1);
            outLines->push_back(ToGpuLineRecord(p0.x, p0.y, p1.x, p1.y, lw, lwm, colorABGR, lt));
        };
        auto sameMerge = [&](int r0, int c0, int r1, int c1) -> bool {
            if (r0 < 0 || c0 < 0 || r0 >= rows || c0 >= cols || r1 < 0 || c1 < 0 || r1 >= rows || c1 >= cols) return false;
            for (const auto& m : merges) {
                if (r0 >= m.row && r0 < m.row + m.rowSpan && c0 >= m.col && c0 < m.col + m.colSpan &&
                    r1 >= m.row && r1 < m.row + m.rowSpan && c1 >= m.col && c1 < m.col + m.colSpan) return true;
            }
            return false;
        };
        for (uint16_t rw = 0; rw <= rows; ++rw) {
            for (uint16_t c = 0; c < cols; ++c) {
                if (!sameMerge(static_cast<int>(rw) - 1, c, rw, c)) {
                    addSeg(colX[c], rowY[rw], colX[c + 1], rowY[rw]);
                }
            }
        }
        for (uint16_t c = 0; c <= cols; ++c) {
            for (uint16_t rw = 0; rw < rows; ++rw) {
                if (!sameMerge(rw, static_cast<int>(c) - 1, rw, c)) {
                    addSeg(colX[c], rowY[rw], colX[c], rowY[rw + 1]);
                }
            }
        }
        if (r.headerRowCount > 0 && r.headerRowCount < rows) {
            const double hy = rowY[r.headerRowCount] + 0.8;
            addSeg(colX[0], hy, colX[cols], hy);
        }
    }

    if (outCells) {
        const double pad = static_cast<double>(r.cellPaddingCU);
        for (uint16_t rw = 0; rw < rows; ++rw) {
            for (uint16_t c = 0; c < cols; ++c) {
                uint16_t rs = 1, csp = 1;
                if (isMergedCover(rw, c, rs, csp)) continue;
                const uint32_t idx = static_cast<uint32_t>(rw) * cols + c;
                const std::string_view tv = r.cellsBlob.cellView(idx);
                if (tv.empty()) continue;
                const double x0 = colX[c], x1 = colX[(std::min<uint16_t>)(cols, c + csp)];
                const double y0 = rowY[rw], y1 = rowY[(std::min<uint16_t>)(rows, rw + rs)];
                const bool isHeader = (rw < r.headerRowCount);
                const double lx = isHeader ? (0.5 * (x0 + x1)) : (x0 + pad);
                const double ly = 0.5 * (y0 + y1);
                const Cad2DPoint2D wp = tf(lx, ly);
                Table2DCellTextEmit emit;
                emit.x = wp.x; emit.y = wp.y;
                emit.rotationRadians = r.rotationRadians;
                emit.boxWidthCU = static_cast<float>((std::max)(1.0, (x1 - x0) - 2.0 * pad));
                emit.textHeightCU = r.textHeightCU;
                emit.justification = isHeader ? Cad2DTextJustification::Center : Cad2DTextJustification::MiddleLeft;
                emit.text.assign(tv.data(), tv.size());
                outCells->push_back(std::move(emit));
            }
        }
    }
}

// ---- Hatch2D Closed Entity Loop Extraction & Pick Internal Point (2A) ----

void FlattenCircleLoop(double cx, double cy, double rx, double ry, double rotRad, int segs, std::vector<Cad2DPoint2D>& out) {
    out.clear();
    out.reserve(static_cast<size_t>(segs));
    const double c = std::cos(rotRad), s = std::sin(rotRad);
    for (int i = 0; i < segs; ++i) {
        const double a = (static_cast<double>(i) / segs) * 2.0 * 3.14159265358979323846;
        const double lx = std::cos(a) * rx, ly = std::sin(a) * ry;
        out.push_back({ cx + lx * c - ly * s, cy + lx * s + ly * c });
    }
}

bool ExtractClosedLoopFromEntity(const ResolvedObject& res, std::vector<Cad2DPoint2D>& out) {
    out.clear();
    if (!res || !res.object || res.object->isDeleted) return false;
    switch (res.objectType) {
    case VishwakarmaStorage::ObjectType::Rectangle2D: {
        const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
        double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
        r.GetCenterAndSize(cx, cy, w, h);
        if (w <= 1.0e-6 || h <= 1.0e-6) return false;
        Cad2DDouble2 corners[4]{};
        ComputeRectangle2DCorners(cx, cy, w, h, r.rotationRadians, corners);
        for (int i = 0; i < 4; ++i) out.push_back({ corners[i].x, corners[i].y });
        return true;
    }
    case VishwakarmaStorage::ObjectType::Polygon2D: {
        const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
        if (r.radius <= 1.0e-6) return false;
        const uint32_t n = ClampedPolygonLineSegmentCount(r.lineSegmentCount);
        const double step = 360.0 / static_cast<double>(n);
        for (uint32_t i = 0; i < n; ++i) {
            const double a = (r.rotationDegrees + step * i) * kDegreesToRadians;
            out.push_back({ r.centerX + std::sin(a) * r.radius, r.centerY + std::cos(a) * r.radius });
        }
        return true;
    }
    case VishwakarmaStorage::ObjectType::Circle2D: {
        const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(res.object);
        if (r.radius <= 1.0e-6) return false;
        FlattenCircleLoop(r.centerX, r.centerY, r.radius, r.radius, 0.0, 64, out);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Ellipse2D: {
        const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(res.object);
        if (r.radiusX <= 1.0e-6 || r.radiusY <= 1.0e-6) return false;
        FlattenCircleLoop(r.centerX, r.centerY, r.radiusX, r.radiusY, r.rotationRadians, 72, out);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Polyline2D: {
        const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(res.object);
        const uint32_t cnt = r.points.count();
        if (cnt < 3) return false;
        const Cad2DPoint2D* pts = r.points.data();
        const bool closed = r.isClosed != 0 || std::hypot(pts[0].x - pts[cnt - 1].x, pts[0].y - pts[cnt - 1].y) <= 1.0e-4;
        if (!closed) return false;
        out.assign(pts, pts + cnt);
        if (std::hypot(out.front().x - out.back().x, out.front().y - out.back().y) <= 1.0e-6) out.pop_back();
        return out.size() >= 3;
    }
    default:
        return false;
    }
}

// PSLG Pick-Internal-Point minimal enclosing face extraction (supports loose lines/polylines/arcs).
bool ExtractFaceLoopsAtPointLocked(const DATASETTAB& tab, uint64_t container,
    double pickX, double pickY, std::vector<std::vector<Cad2DPoint2D>>& outLoops) {
    outLoops.clear();
    struct Seg { Cad2DPoint2D a, b; };
    std::vector<Seg> rawSegs;
    rawSegs.reserve(256);

    auto addSeg = [&](double x0, double y0, double x1, double y1) {
        if (std::hypot(x1 - x0, y1 - y0) > 1.0e-6 && rawSegs.size() < 2048) {
            rawSegs.push_back({ { x0, y0 }, { x1, y1 } });
        }
    };

    for (const StoredObject2D& e : tab.storageObjects2D) {
        if (!e.object || e.object->isDeleted || e.object->memoryIDContainer != container) continue;
        if (IsObjectLayerHiddenLocked(tab, e.object, LayerIndexOfObject(e.objectType, e.object))) continue;
        switch (e.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& r = *static_cast<const Cad2DLineRecordCPU*>(e.object);
            addSeg(r.x1, r.y1, r.x2, r.y2);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(e.object);
            const uint32_t cnt = r.points.count();
            const Cad2DPoint2D* pts = r.points.data();
            for (uint32_t i = 1; i < cnt; ++i) addSeg(pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y);
            if (r.isClosed && cnt >= 3) addSeg(pts[cnt - 1].x, pts[cnt - 1].y, pts[0].x, pts[0].y);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D:
        case VishwakarmaStorage::ObjectType::Rectangle2D:
        case VishwakarmaStorage::ObjectType::Circle2D:
        case VishwakarmaStorage::ObjectType::Ellipse2D: {
            std::vector<Cad2DPoint2D> lp;
            if (ExtractClosedLoopFromEntity({ e.objectType, e.object }, lp)) {
                for (size_t i = 0; i < lp.size(); ++i) addSeg(lp[i].x, lp[i].y, lp[(i + 1) % lp.size()].x, lp[(i + 1) % lp.size()].y);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            const auto& r = *static_cast<const Cad2DArcRecordCPU*>(e.object);
            const double c = std::cos(-r.rotationRadians), s = std::sin(-r.rotationRadians);
            auto toParam = [&](double px, double py) {
                const double dx = px - r.centerX, dy = py - r.centerY;
                return std::atan2((dx * s + dy * c) / r.radiusY, (dx * c - dy * s) / r.radiusX);
            };
            double a0 = toParam(r.startX, r.startY), a1 = toParam(r.endX, r.endY);
            if (a1 <= a0) a1 += 2.0 * 3.14159265358979323846;
            const int segs = 24;
            const double cf = std::cos(r.rotationRadians), sf = std::sin(r.rotationRadians);
            Cad2DPoint2D prev{};
            for (int i = 0; i <= segs; ++i) {
                const double a = a0 + (a1 - a0) * (static_cast<double>(i) / segs);
                const double lx = std::cos(a) * r.radiusX, ly = std::sin(a) * r.radiusY;
                Cad2DPoint2D cur{ r.centerX + lx * cf - ly * sf, r.centerY + lx * sf + ly * cf };
                if (i > 0) addSeg(prev.x, prev.y, cur.x, cur.y);
                prev = cur;
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Nurbs2D: {
            const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(e.object);
            std::vector<Cad2DPoint2D> lp;
            FlattenNurbs2D(r.controlPoints.data(), r.controlPoints.count(), r.knots.data(), r.knots.count(),
                r.degree, r.isClosed != 0, lp);
            for (size_t i = 1; i < lp.size(); ++i) addSeg(lp[i - 1].x, lp[i - 1].y, lp[i].x, lp[i].y);
            break;
        }
        default: break;
        }
    }
    if (rawSegs.size() < 3) return false;

    // Split segments at pairwise intersections.
    std::vector<std::vector<double>> splits(rawSegs.size());
    for (size_t i = 0; i < rawSegs.size(); ++i) { splits[i].push_back(0.0); splits[i].push_back(1.0); }
    for (size_t i = 0; i < rawSegs.size(); ++i) {
        const auto& s1 = rawSegs[i];
        const double d1x = s1.b.x - s1.a.x, d1y = s1.b.y - s1.a.y;
        for (size_t j = i + 1; j < rawSegs.size(); ++j) {
            const auto& s2 = rawSegs[j];
            const double d2x = s2.b.x - s2.a.x, d2y = s2.b.y - s2.a.y;
            const double denom = d1x * d2y - d1y * d2x;
            if (std::abs(denom) <= 1.0e-12) continue;
            const double rx = s2.a.x - s1.a.x, ry = s2.a.y - s1.a.y;
            const double t = (rx * d2y - ry * d2x) / denom;
            const double u = (rx * d1y - ry * d1x) / denom;
            if (t >= -1.0e-6 && t <= 1.0 + 1.0e-6 && u >= -1.0e-6 && u <= 1.0 + 1.0e-6) {
                splits[i].push_back(std::clamp(t, 0.0, 1.0));
                splits[j].push_back(std::clamp(u, 0.0, 1.0));
            }
        }
    }

    // Build welded vertex graph + undirected edges.
    std::vector<Cad2DPoint2D> verts;
    auto weld = [&](const Cad2DPoint2D& p) -> int {
        for (size_t i = 0; i < verts.size(); ++i) {
            if (std::hypot(verts[i].x - p.x, verts[i].y - p.y) <= 1.0e-3) return static_cast<int>(i);
        }
        verts.push_back(p);
        return static_cast<int>(verts.size() - 1);
    };
    struct HE { int from, to, twin; double ang; bool used = false; };
    std::vector<HE> hes;
    std::set<std::pair<int, int>> edgeSet;
    for (size_t i = 0; i < rawSegs.size(); ++i) {
        auto& ts = splits[i];
        std::sort(ts.begin(), ts.end());
        const auto& s = rawSegs[i];
        for (size_t k = 1; k < ts.size(); ++k) {
            if (ts[k] - ts[k - 1] <= 1.0e-6) continue;
            const Cad2DPoint2D p0{ s.a.x + (s.b.x - s.a.x) * ts[k - 1], s.a.y + (s.b.y - s.a.y) * ts[k - 1] };
            const Cad2DPoint2D p1{ s.a.x + (s.b.x - s.a.x) * ts[k],     s.a.y + (s.b.y - s.a.y) * ts[k] };
            const int u = weld(p0), v = weld(p1);
            if (u == v) continue;
            const auto key = (u < v) ? std::make_pair(u, v) : std::make_pair(v, u);
            if (!edgeSet.insert(key).second) continue;
            const int h0 = static_cast<int>(hes.size());
            hes.push_back({ u, v, h0 + 1, std::atan2(verts[v].y - verts[u].y, verts[v].x - verts[u].x), false });
            hes.push_back({ v, u, h0,     std::atan2(verts[u].y - verts[v].y, verts[u].x - verts[v].x), false });
        }
    }
    if (hes.size() < 6) return false;

    std::vector<std::vector<int>> adj(verts.size());
    for (int i = 0; i < static_cast<int>(hes.size()); ++i) adj[hes[i].from].push_back(i);
    for (auto& list : adj) {
        std::sort(list.begin(), list.end(), [&](int a, int b) { return hes[a].ang < hes[b].ang; });
    }

    // Walk all minimal CCW bounded faces (area > 0).
    std::vector<std::vector<Cad2DPoint2D>> faces;
    for (int i = 0; i < static_cast<int>(hes.size()); ++i) {
        if (hes[i].used) continue;
        std::vector<Cad2DPoint2D> poly;
        int cur = i;
        int guard = 0;
        while (!hes[cur].used && guard++ < static_cast<int>(hes.size()) + 4) {
            hes[cur].used = true;
            poly.push_back(verts[hes[cur].from]);
            const int tw = hes[cur].twin;
            const auto& outList = adj[hes[cur].to];
            auto it = std::find(outList.begin(), outList.end(), tw);
            if (it == outList.end() || outList.empty()) break;
            const size_t pos = static_cast<size_t>(it - outList.begin());
            const size_t nextPos = (pos + outList.size() - 1) % outList.size(); // Most CCW turn = minimal left face
            cur = outList[nextPos];
        }
        if (poly.size() >= 3 && LoopSignedArea2D(poly) > 1.0e-5) {
            faces.push_back(std::move(poly));
        }
    }

    // Find smallest enclosing face containing (pickX, pickY).
    int bestFace = -1;
    double bestArea = DBL_MAX;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i) {
        if (PointInPolygon2D(pickX, pickY, faces[i])) {
            const double a = std::abs(LoopSignedArea2D(faces[i]));
            if (a < bestArea) { bestArea = a; bestFace = i; }
        }
    }
    if (bestFace < 0) return false;
    outLoops.push_back(std::move(faces[bestFace]));

    // Also include closed single-entity islands strictly inside the outer face (not enclosing pick point).
    for (const StoredObject2D& e : tab.storageObjects2D) {
        if (!e.object || e.object->isDeleted || e.object->memoryIDContainer != container) continue;
        std::vector<Cad2DPoint2D> lp;
        if (!ExtractClosedLoopFromEntity({ e.objectType, e.object }, lp)) continue;
        if (std::abs(LoopSignedArea2D(lp)) >= bestArea * 0.999) continue;
        if (PointInPolygon2D(lp[0].x, lp[0].y, outLoops[0]) && !PointInPolygon2D(pickX, pickY, lp)) {
            outLoops.push_back(std::move(lp));
        }
    }
    return true;
}

// Builds a pure GPU command from an arena-resident 2D object. Caller holds storageObjectsMutex
// when layer style lookup is active. Returns false when nothing should be emitted.
bool BuildGpuCommandFor2DObject(const DATASETTAB& tab, VishwakarmaStorage::ObjectType type,
    const META_DATA* object, bool isModify, CommandToCopyThread2D& out) {
    if (!object || object->memoryIDContainer == 0) return false;
    out = CommandToCopyThread2D{};
    out.id = object->memoryID;
    out.tabID = tab.tabID;
    out.containerMemoryId = object->memoryIDContainer;

    if (object->isDeleted) {
        if (!isModify) return false;
        out.type = CommandToCopyThread2DType::HideObject;
        return true;
    }

    switch (type) {
    case VishwakarmaStorage::ObjectType::Line2D: {
        const auto& r = *static_cast<const Cad2DLineRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertLine;
        out.line = ToGpuLineRecord(r, &st);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Polyline2D: {
        const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        AppendPolylineLineRecords(r, out.multiLines, &st);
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
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        AppendPolygonLineRecords(r, out.multiLines, &st);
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
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        AppendRectangleLineRecords(r, out.multiLines, &st);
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
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, Cad2DLineType::Solid, 1.0f, Cad2DPrintThicknessMode::ScreenPixel, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        AppendPointLineRecords(r, out.multiLines, &st);
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Circle2D: {
        const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden || r.radius <= 0.0) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertCurve;
        out.curve = ToGpuCircleRecord(r, &st);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Ellipse2D: {
        const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden || r.radiusX <= 0.0 || r.radiusY <= 0.0) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertCurve;
        out.curve = ToGpuEllipseRecord(r, &st);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Arc2D: {
        const auto& r = *static_cast<const Cad2DArcRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden || r.radiusX <= 0.0 || r.radiusY <= 0.0) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertCurve;
        out.curve = ToGpuArcRecord(r, &st);
        return true;
    }
    case VishwakarmaStorage::ObjectType::Dimension2D: {
        const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        BuildDimension2DGeometry(r.kind, r.p1X, r.p1Y, r.p2X, r.p2Y, r.dimLineX, r.dimLineY,
            r.textHeightCU, r.arrowSizeCU, r.textOverride.view(),
            st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR,
            &out.multiLines, nullptr);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Leader2D: {
        const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        BuildLeader2DGeometry(r.points.data(), r.points.count(), r.text.view(),
            r.textHeightCU, r.arrowSizeCU,
            st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR,
            &out.multiLines, nullptr);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Text2D: {
        const auto& r = *static_cast<const Cad2DTextRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, Cad2DLineType::Solid, 1.0f, Cad2DPrintThicknessMode::ScreenPixel, r.layerIndex, r.propertyMode);
        if (st.layerHidden) return false;
        AppendTextRecordGeometry(r, out.textVertices, out.textIndices, 0, false, &st);
        if (out.textIndices.empty()) return false;
        out.type = CommandToCopyThread2DType::AppendText;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Hatch2D: {
        const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, Cad2DLineType::Solid, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        std::vector<std::vector<Cad2DPoint2D>> loops;
        r.loops.unpack(loops);
        AppendHatchFillRecords(loops, r.pattern, r.patternScale, r.patternAngleDeg,
            r.originX, r.originY, st.printThickness, st.printThicknessMode, st.colorABGR, out.fills);
        if (out.fills.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertFill;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Nurbs2D: {
        const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        AppendNurbsLineRecords(r.controlPoints.data(), r.controlPoints.count(),
            r.knots.data(), r.knots.count(), r.degree, r.isClosed != 0,
            st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR, out.multiLines);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Grid2D: {
        const auto& r = *static_cast<const Cad2DGridRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        BuildGrid2DGeometry(r.originX, r.originY, r.rotationRadians,
            r.xSpacings.data(), r.xSpacings.count(), r.ySpacings.data(), r.ySpacings.count(),
            r.xLabels.view(), r.yLabels.view(),
            r.bubbleRadiusCU, r.extensionCU, r.textHeightCU, r.bubbleSides,
            st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR,
            &out.multiLines, nullptr);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::RevCloud2D: {
        const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        BuildRevCloud2DArcs(r.points.data(), r.points.count(),
            r.arcLengthCU, r.bulgeRatio, r.isClosed != 0, r.invertBulge != 0,
            st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR, out.multiCurves);
        if (out.multiCurves.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiCurves;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Table2D: {
        const auto& r = *static_cast<const Cad2DTableRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        BuildTable2DGeometry(r, st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR,
            &out.multiLines, nullptr);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    case VishwakarmaStorage::ObjectType::Paragraph2D: {
        const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(object);
        const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, r.memoryIDContainer, r.memoryIDGenerator,
            r.colorRGBA12, r.lineType, r.printThickness, r.printThicknessMode, r.layerIndex, r.propertyMode);
        if (st.layerHidden || r.showBorder == 0) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        MultilineTextBounds b = WrapMultilineText2D(r.text.view(), r.textHeightCU, r.boxWidthCU);
        const float ls = (std::max)(0.8f, r.lineSpacingFactor);
        const double lineStep = static_cast<double>(r.textHeightCU) * static_cast<double>(ls);
        b.heightCU = (b.lines.empty() ? 0.0 : (static_cast<double>(r.textHeightCU) + static_cast<double>(b.lines.size() - 1) * lineStep));
        BuildParagraph2DBorder(r, b.widthCU, b.heightCU, st.colorABGR, st.printThickness,
            st.printThicknessMode, st.lineType, out.multiLines);
        if (out.multiLines.empty()) {
            if (!isModify) return false;
            out.type = CommandToCopyThread2DType::HideObject;
            return true;
        }
        out.type = CommandToCopyThread2DType::UpsertMultiLines;
        return true;
    }
    default:
        return false; // Layer2D / Asset definitions / inserts never reach the GPU.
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

void ResetNumericInput2D(DATASETTAB& tab);
void PublishNumericOverlay2D(DATASETTAB& tab);
void ClearLineCreationState(DATASETTAB& tab);
void CommitPendingParagraphDraft(DATASETTAB& tab);

bool CloseAndCommitPendingPolylineDraft(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return false;
    TabCad2DStorage& storage = *tab.cad2d;
    uint64_t polyId = 0;
    {
        std::lock_guard<std::mutex> lock(storage.toolDraftMutex);
        if (storage.polylineCreationPoints.size() < 3 || storage.polylineCreationObjectId == 0) {
            return false;
        }
        polyId = storage.polylineCreationObjectId;
    }

    Cad2DPolylineRecordCPU* poly = nullptr;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        ResolvedObject res = FindGeometryObject2D(tab, polyId);
        if (res && res.object && !res.object->isDeleted &&
            res.objectType == VishwakarmaStorage::ObjectType::Polyline2D) {
            poly = static_cast<Cad2DPolylineRecordCPU*>(res.object);
            if (poly->points.count() >= 3) {
                poly->isClosed = 1;
                ++poly->dataVersion;
            }
        }
    }
    if (poly) {
        Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Polyline2D, poly, true);
    }
    CommitPendingPolylineDraft(tab);
    Cad2DClearPreview(storage);
    ResetNumericInput2D(tab);
    PublishNumericOverlay2D(tab);
    return true;
}

void FinishOpenPendingPolylineDraft(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    TabCad2DStorage& storage = *tab.cad2d;
    size_t pointCount = 0;
    {
        std::lock_guard<std::mutex> lock(storage.toolDraftMutex);
        pointCount = storage.polylineCreationPoints.size();
        if (pointCount == 1) {
            storage.polylineCreationPoints.clear();
            storage.polylineCreationObjectId = 0;
        }
    }
    if (pointCount >= 2) {
        CommitPendingPolylineDraft(tab);
        Cad2DClearPreview(storage);
        ResetNumericInput2D(tab);
        PublishNumericOverlay2D(tab);
    } else if (pointCount == 1) {
        Cad2DClearPreview(storage);
        ResetNumericInput2D(tab);
        PublishNumericOverlay2D(tab);
    } else {
        ClearLineCreationState(tab);
    }
}

void ClearLineCreationState(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    CommitPendingPolylineDraft(tab);
    CommitPendingTextDraft(tab);
    CommitPendingParagraphDraft(tab);
    TabCad2DStorage& storage = *tab.cad2d;
    ResetNumericInput2D(tab);
    PublishNumericOverlay2D(tab);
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
    storage.dimensionCreationMode.store(false, std::memory_order_release);
    storage.dimensionCreationStep.store(0, std::memory_order_release);
    storage.radiusDimCreationMode.store(false, std::memory_order_release);
    storage.radiusDimHasCircle.store(false, std::memory_order_release);
    storage.leaderCreationMode.store(false, std::memory_order_release);
    storage.leaderTextEntryMode.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> draftLock(storage.toolDraftMutex);
        storage.leaderCreationPoints.clear();
        storage.leaderCreationDraft.clear();
    }
    storage.filletMode.store(false, std::memory_order_release);
    storage.chamferMode.store(false, std::memory_order_release);
    storage.filletChamferFirstLineId = 0;
    storage.assetInsertMode.store(false, std::memory_order_release);
    storage.transform2DKind.store(0, std::memory_order_release);
    storage.transform2DStep.store(0, std::memory_order_release);
    storage.transform2DP1XCU.store(0.0, std::memory_order_release);
    storage.transform2DP1YCU.store(0.0, std::memory_order_release);
    storage.transform2DP2XCU.store(0.0, std::memory_order_release);
    storage.transform2DP2YCU.store(0.0, std::memory_order_release);
    storage.stretchMode.store(false, std::memory_order_release);
    storage.stretchStep.store(0, std::memory_order_release);
    storage.stretchP1XCU.store(0.0, std::memory_order_release);
    storage.stretchP1YCU.store(0.0, std::memory_order_release);
    storage.stretchWindowDragging = false;
    storage.stretchTargets.clear();
    storage.arrayMode.store(false, std::memory_order_release);
    storage.arrayPolarHasCenter.store(false, std::memory_order_release);
    storage.arrayPreviewDirty.store(false, std::memory_order_release);
    storage.arraySourceIds.clear();
    storage.hatchCreationMode.store(false, std::memory_order_release);
    storage.hatchPreviewDirty.store(false, std::memory_order_release);
    storage.nurbsCreationMode.store(false, std::memory_order_release);
    storage.grid2DCreationMode.store(false, std::memory_order_release);
    storage.revCloudCreationMode.store(false, std::memory_order_release);
    storage.revCloudHasFirstCorner.store(false, std::memory_order_release);
    storage.revCloudFreehandDragging = false;
    storage.paragraphCreationMode.store(false, std::memory_order_release);
    storage.paragraphCreationStep.store(0, std::memory_order_release);
    storage.tableCreationMode.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> draftLock(storage.toolDraftMutex);
        storage.hatchBoundaryIds.clear();
        storage.nurbsCreationPoints.clear();
        storage.revCloudPoints.clear();
        storage.paragraphCreationObjectId = 0;
        storage.paragraphCreationDraft.clear();
    }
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
    const double dx = xCU - out.cx;
    const double dy = yCU - out.cy;
    out.radius = std::hypot(dx, dy);
    if (out.radius <= kMinPolygonRadiusCU) return false;
    out.segs = ClampedPolygonLineSegmentCount(
        storage.polygonCreationSegmentCount.load(std::memory_order_acquire));
    out.rotDeg = std::atan2(dx, dy) * kRadiansToDegrees;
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
    line->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
    line->x1 = p.x1;
    line->y1 = p.y1;
    line->x2 = p.x2;
    line->y2 = p.y2;
    line->printThickness = 1.0f;
    line->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
    line->colorRGBA12 = kCad2DDefaultColorRGBA12;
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

    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(static_cast<double>(view.zoomPixelsPerCU.load(std::memory_order_acquire)),
        static_cast<double>(kCad2DZoomMinPixelsPerCU));
    const double closeTolCU = (std::max)(1.0e-6, 6.0 / zoom);

    std::vector<Cad2DPoint2D> pts;
    uint64_t existingId = 0;
    bool shouldClose = false;
    {
        TabCad2DStorage& storage = *tab.cad2d;
        std::lock_guard<std::mutex> lock(storage.toolDraftMutex);
        if (storage.polylineCreationPoints.size() >= 3 && storage.polylineCreationObjectId != 0) {
            const Cad2DDouble2& first = storage.polylineCreationPoints.front();
            if (std::hypot(xCU - first.x, yCU - first.y) <= closeTolCU) {
                shouldClose = true;
            }
        }
        if (!shouldClose) {
            storage.polylineCreationPoints.push_back({ xCU, yCU });
            if (storage.polylineCreationPoints.size() < 2) return;
            existingId = storage.polylineCreationObjectId;
            pts.reserve(storage.polylineCreationPoints.size());
            for (const Cad2DDouble2& p : storage.polylineCreationPoints) pts.push_back({ p.x, p.y });
        }
    }
    if (shouldClose) {
        CloseAndCommitPendingPolylineDraft(tab);
        return;
    }

    if (existingId == 0) {
        auto* poly = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
        poly->memoryIDContainer = page2DMemoryId;
        poly->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
        poly->setPoints(pts);
        poly->printThickness = 1.0f;
        poly->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
        poly->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    polygon->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
    polygon->lineSegmentCount = p.segs;
    polygon->centerX = p.cx;
    polygon->centerY = p.cy;
    polygon->radius = p.radius;
    polygon->rotationDegrees = p.rotDeg;
    polygon->printThickness = 1.0f;
    polygon->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
    polygon->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    const uint8_t cpType = storage.rectangleCreationControlPointType.load(std::memory_order_acquire);

    auto* rect = new (tab.tabNo, ArenaPageType::World2D) Cad2DRectangleRecordCPU();
    rect->memoryIDContainer = page2DMemoryId;
    rect->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
    rect->controlPointType = (cpType == 1) ? 1 : 0;

    if (rect->controlPointType == 1) {
        const double width = std::abs(xCU - x0);
        const double height = std::abs(yCU - y0);
        if (width <= 1.0e-6 || height <= 1.0e-6) return;
        rect->corners.corner1X = x0;
        rect->corners.corner1Y = y0;
        rect->corners.corner2X = xCU;
        rect->corners.corner2Y = yCU;
    } else {
        const double width = 2.0 * std::abs(xCU - x0);
        const double height = 2.0 * std::abs(yCU - y0);
        if (width <= 1.0e-6 || height <= 1.0e-6) return;
        rect->centerSize.centerX = x0;
        rect->centerSize.centerY = y0;
        rect->centerSize.width = width;
        rect->centerSize.height = height;
    }

    rect->rotationRadians = 0.0;
    rect->printThickness = 1.0f;
    rect->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
    rect->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    pt->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
    pt->x = xCU;
    pt->y = yCU;
    pt->sizePx = 5.0f;
    pt->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    circle->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
    circle->centerX = p.cx;
    circle->centerY = p.cy;
    circle->radius = p.radius;
    circle->printThickness = 1.0f;
    circle->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
    circle->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    ellipse->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
    ellipse->centerX = p.cx;
    ellipse->centerY = p.cy;
    ellipse->radiusX = p.rx;
    ellipse->radiusY = p.ry;
    ellipse->printThickness = 1.0f;
    ellipse->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
    ellipse->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    arc->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
    arc->centerX = p.cx;
    arc->centerY = p.cy;
    arc->radiusX = p.radius;
    arc->radiusY = p.radius;
    arc->startX = p.startX;
    arc->startY = p.startY;
    arc->endX = p.endX;
    arc->endY = p.endY;
    arc->printThickness = 1.0f;
    arc->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
    arc->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
            text->layerIndex = Cad2DGetActiveLayerIndex(tab, page2DMemoryId);
            text->x = storage.textCreationXCU.load(std::memory_order_acquire);
            text->y = storage.textCreationYCU.load(std::memory_order_acquire);
            text->textHeightCU = kDefaultTextHeightCU;
            text->rotationRadians = 0.0f;
            text->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    } else if (type == VishwakarmaStorage::ObjectType::Layer2D) {
        tab.layers2D.push_back(static_cast<Cad2DLayerRecordCPU*>(object));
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
            const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, t->memoryIDContainer, t->memoryIDGenerator,
                t->colorRGBA12, Cad2DLineType::Solid, 1.0f, Cad2DPrintThicknessMode::ScreenPixel, t->layerIndex, t->propertyMode);
            if (st.layerHidden) continue;
            const bool isSelected = selectedSnapshot.count(t->memoryID) != 0;
            AppendTextRecordGeometry(*t, cmd.textVertices, cmd.textIndices,
                kCad2DSelectedColorABGR, isSelected, &st);
        }
        // Also emit measurement labels for Dimension2D and note text for Leader2D.
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != containerMemoryId) continue;
            if (entry.objectType == VishwakarmaStorage::ObjectType::Dimension2D) {
                const auto& d = *static_cast<const Cad2DDimensionRecordCPU*>(entry.object);
                const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, d.memoryIDContainer, d.memoryIDGenerator,
                    d.colorRGBA12, d.lineType, d.printThickness, d.printThicknessMode, d.layerIndex, d.propertyMode);
                if (st.layerHidden) continue;
                Dimension2DTextLayout layout{};
                BuildDimension2DGeometry(d.kind, d.p1X, d.p1Y, d.p2X, d.p2Y, d.dimLineX, d.dimLineY,
                    d.textHeightCU, d.arrowSizeCU, d.textOverride.view(),
                    st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR,
                    nullptr, &layout);
                if (!layout.text.empty()) {
                    const uint32_t col = selectedSnapshot.count(d.memoryID) ? kCad2DSelectedColorABGR : st.colorABGR;
                    AppendTextGeometry(layout.x, layout.y, d.textHeightCU, layout.rotationRadians,
                        col, 0, layout.justification, 0.0f, 0.0f, layout.text,
                        cmd.textVertices, cmd.textIndices);
                }
            } else if (entry.objectType == VishwakarmaStorage::ObjectType::Leader2D) {
                const auto& ld = *static_cast<const Cad2DLeaderRecordCPU*>(entry.object);
                const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, ld.memoryIDContainer, ld.memoryIDGenerator,
                    ld.colorRGBA12, ld.lineType, ld.printThickness, ld.printThicknessMode, ld.layerIndex, ld.propertyMode);
                if (st.layerHidden) continue;
                Dimension2DTextLayout layout{};
                BuildLeader2DGeometry(ld.points.data(), ld.points.count(), ld.text.view(),
                    ld.textHeightCU, ld.arrowSizeCU,
                    st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR,
                    nullptr, &layout);
                if (!layout.text.empty()) {
                    const uint32_t col = selectedSnapshot.count(ld.memoryID) ? kCad2DSelectedColorABGR : st.colorABGR;
                    AppendTextGeometry(layout.x, layout.y, ld.textHeightCU, layout.rotationRadians,
                        col, 0, layout.justification, 0.0f, 0.0f, layout.text,
                        cmd.textVertices, cmd.textIndices);
                }
            } else if (entry.objectType == VishwakarmaStorage::ObjectType::Grid2D) {
                const auto& g = *static_cast<const Cad2DGridRecordCPU*>(entry.object);
                const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, g.memoryIDContainer, g.memoryIDGenerator,
                    g.colorRGBA12, g.lineType, g.printThickness, g.printThicknessMode, g.layerIndex, g.propertyMode);
                if (st.layerHidden) continue;
                std::vector<Dimension2DTextLayout> labels;
                BuildGrid2DGeometry(g.originX, g.originY, g.rotationRadians,
                    g.xSpacings.data(), g.xSpacings.count(), g.ySpacings.data(), g.ySpacings.count(),
                    g.xLabels.view(), g.yLabels.view(),
                    g.bubbleRadiusCU, g.extensionCU, g.textHeightCU, g.bubbleSides,
                    st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR,
                    nullptr, &labels);
                const uint32_t col = selectedSnapshot.count(g.memoryID) ? kCad2DSelectedColorABGR : st.colorABGR;
                for (const auto& lay : labels) {
                    if (!lay.text.empty()) {
                        AppendTextGeometry(lay.x, lay.y, g.textHeightCU, lay.rotationRadians,
                            col, 0, lay.justification, 0.0f, 0.0f, lay.text,
                            cmd.textVertices, cmd.textIndices);
                    }
                }
            } else if (entry.objectType == VishwakarmaStorage::ObjectType::Paragraph2D) {
                const auto& p = *static_cast<const Cad2DParagraphRecordCPU*>(entry.object);
                const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, p.memoryIDContainer, p.memoryIDGenerator,
                    p.colorRGBA12, p.lineType, p.printThickness, p.printThicknessMode, p.layerIndex, p.propertyMode);
                if (st.layerHidden) continue;
                const uint32_t col = selectedSnapshot.count(p.memoryID) ? kCad2DSelectedColorABGR : st.colorABGR;
                EmitMultilineTextGeometry(p.x, p.y, p.textHeightCU, p.rotationRadians,
                    p.boxWidthCU, p.lineSpacingFactor, col, p.font, p.justification, p.text.view(),
                    &cmd.textVertices, &cmd.textIndices);
            } else if (entry.objectType == VishwakarmaStorage::ObjectType::Table2D) {
                const auto& t = *static_cast<const Cad2DTableRecordCPU*>(entry.object);
                const ResolvedCad2DStyle st = ResolveCad2DStyleLocked(tab, t.memoryIDContainer, t.memoryIDGenerator,
                    t.colorRGBA12, t.lineType, t.printThickness, t.printThicknessMode, t.layerIndex, t.propertyMode);
                if (st.layerHidden) continue;
                std::vector<Table2DCellTextEmit> cells;
                BuildTable2DGeometry(t, st.printThickness, st.printThicknessMode, st.lineType, st.colorABGR,
                    nullptr, &cells);
                const uint32_t col = selectedSnapshot.count(t.memoryID) ? kCad2DSelectedColorABGR : st.colorABGR;
                for (const auto& cell : cells) {
                    EmitMultilineTextGeometry(cell.x, cell.y, cell.textHeightCU, cell.rotationRadians,
                        cell.boxWidthCU, 1.2f, col, 0, cell.justification, cell.text,
                        &cmd.textVertices, &cmd.textIndices);
                }
            }
        }
    }
    EnqueueCad2DGpuCommand(std::move(cmd));
}

// Publishes a 2D selection change to the GPU copy thread and rebuilds container text only when at
// least one Text2D, Dimension2D, or Leader2D on `container` entered or left the selection set.
void Cad2DCommitSelectionChange(DATASETTAB& tab, uint64_t container,
    const std::unordered_set<uint64_t>& prevSelected,
    const std::unordered_set<uint64_t>& newSelected) {
    std::vector<uint64_t> snapshotVec(newSelected.begin(), newSelected.end());
    EnqueueCad2DSelectionSnapshot(tab.tabID, container, std::move(snapshotVec));

    if (!tab.storageObjectsMutex || container == 0) return;
    bool textSelectionChanged = false;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const StoredObject2D& e : tab.storageObjects2D) {
            if (!e.object || e.object->isDeleted || e.object->memoryIDContainer != container) continue;
            if (e.objectType != VishwakarmaStorage::ObjectType::Text2D &&
                e.objectType != VishwakarmaStorage::ObjectType::Dimension2D &&
                e.objectType != VishwakarmaStorage::ObjectType::Leader2D &&
                e.objectType != VishwakarmaStorage::ObjectType::Grid2D &&
                e.objectType != VishwakarmaStorage::ObjectType::Table2D &&
                e.objectType != VishwakarmaStorage::ObjectType::Paragraph2D) {
                continue;
            }
            const bool wasSel = prevSelected.count(e.memoryId) != 0;
            const bool nowSel = newSelected.count(e.memoryId) != 0;
            if (wasSel != nowSel) { textSelectionChanged = true; break; }
        }
    }
    if (textSelectionChanged) Cad2DRebuildContainerTextForGpu(tab, container);
}

bool Cad2DBuildGpuCommandForObject(const DATASETTAB& tab, VishwakarmaStorage::ObjectType type,
    const META_DATA* object, bool isModify, CommandToCopyThread2D& outCmd) {
    return BuildGpuCommandFor2DObject(tab, type, object, isModify, outCmd);
}

void Cad2DEnqueueObjectForGpu(DATASETTAB& tab, VishwakarmaStorage::ObjectType type,
    const META_DATA* object, bool isModify) {
    if (!object || object->memoryIDContainer == 0) return;
    if (type == VishwakarmaStorage::ObjectType::Text2D) {
        if (isModify) {
            Cad2DRebuildContainerTextForGpu(tab, object->memoryIDContainer);
            return;
        }
    }
    CommandToCopyThread2D cmd{};
    bool built = false;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        built = BuildGpuCommandFor2DObject(tab, type, object, isModify, cmd);
    }
    if (built) EnqueueCad2DGpuCommand(std::move(cmd));
    if (type == VishwakarmaStorage::ObjectType::Dimension2D ||
        type == VishwakarmaStorage::ObjectType::Leader2D ||
        type == VishwakarmaStorage::ObjectType::Grid2D ||
        type == VishwakarmaStorage::ObjectType::Table2D ||
        type == VishwakarmaStorage::ObjectType::Paragraph2D) {
        Cad2DRebuildContainerTextForGpu(tab, object->memoryIDContainer);
    }
}

void Cad2DEnqueueObjectsBatchForGpu(DATASETTAB& tab, const std::vector<StoredObject2D>& objects) {
    if (objects.empty()) return;
    std::vector<CommandToCopyThread2D> cmds;
    cmds.reserve(objects.size());
    std::unordered_set<uint64_t> dimLeaderContainers;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const StoredObject2D& entry : objects) {
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, entry.objectType, entry.object, false, cmd)) {
                cmds.push_back(std::move(cmd));
            }
            if ((entry.objectType == VishwakarmaStorage::ObjectType::Dimension2D ||
                 entry.objectType == VishwakarmaStorage::ObjectType::Leader2D ||
                 entry.objectType == VishwakarmaStorage::ObjectType::Grid2D ||
                 entry.objectType == VishwakarmaStorage::ObjectType::Table2D ||
                 entry.objectType == VishwakarmaStorage::ObjectType::Paragraph2D) &&
                entry.object && entry.object->memoryIDContainer != 0) {
                dimLeaderContainers.insert(entry.object->memoryIDContainer);
            }
        }
    }
    EnqueueCad2DGpuCommandBatch(cmds);
    for (uint64_t cid : dimLeaderContainers) {
        Cad2DRebuildContainerTextForGpu(tab, cid);
    }
}

void Cad2DRefreshPageForLayer(DATASETTAB& tab, uint64_t pageMemoryId, uint16_t layerIndex) {
    if (pageMemoryId == 0 || !tab.storageObjectsMutex) return;
    std::vector<CommandToCopyThread2D> cmds;
    bool needTextRebuild = false;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != pageMemoryId) continue;
            if (!VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType)) continue;
            if (LayerIndexOfObject(entry.objectType, entry.object) != layerIndex) continue;
            if (entry.objectType == VishwakarmaStorage::ObjectType::Text2D) {
                needTextRebuild = true;
                continue;
            }
            if (entry.objectType == VishwakarmaStorage::ObjectType::Dimension2D ||
                entry.objectType == VishwakarmaStorage::ObjectType::Leader2D ||
                entry.objectType == VishwakarmaStorage::ObjectType::Grid2D ||
                entry.objectType == VishwakarmaStorage::ObjectType::Table2D ||
                entry.objectType == VishwakarmaStorage::ObjectType::Paragraph2D) {
                needTextRebuild = true;
            }
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, entry.objectType, entry.object, true, cmd)) {
                cmds.push_back(std::move(cmd));
            }
        }
    }
    if (!cmds.empty()) EnqueueCad2DGpuCommandBatch(cmds);
    if (needTextRebuild) Cad2DRebuildContainerTextForGpu(tab, pageMemoryId);
}

void Cad2DRefreshPageAllObjects(DATASETTAB& tab, uint64_t pageMemoryId) {
    if (pageMemoryId == 0 || !tab.storageObjectsMutex) return;
    std::vector<CommandToCopyThread2D> cmds;
    bool needTextRebuild = false;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != pageMemoryId) continue;
            if (!VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType)) continue;
            if (entry.objectType == VishwakarmaStorage::ObjectType::Text2D) {
                needTextRebuild = true;
                continue;
            }
            if (entry.objectType == VishwakarmaStorage::ObjectType::Dimension2D ||
                entry.objectType == VishwakarmaStorage::ObjectType::Leader2D ||
                entry.objectType == VishwakarmaStorage::ObjectType::Grid2D ||
                entry.objectType == VishwakarmaStorage::ObjectType::Table2D ||
                entry.objectType == VishwakarmaStorage::ObjectType::Paragraph2D) {
                needTextRebuild = true;
            }
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, entry.objectType, entry.object, true, cmd)) {
                cmds.push_back(std::move(cmd));
            }
        }
    }
    if (!cmds.empty()) EnqueueCad2DGpuCommandBatch(cmds);
    if (needTextRebuild) Cad2DRebuildContainerTextForGpu(tab, pageMemoryId);
}

void Cad2DCreateDefaultLayerForPage(DATASETTAB& tab, uint64_t pageMemoryId) {
    if (pageMemoryId == 0) return;
    auto* layer = new (tab.tabNo, ArenaPageType::World2D) Cad2DLayerRecordCPU();
    layer->memoryIDContainer = pageMemoryId;
    layer->layerIndex = 0;
    std::snprintf(layer->name, sizeof(layer->name), "Default");
    layer->colorRGBA12 = kCad2DDefaultColorRGBA12;
    layer->printThickness = 0.25f;
    layer->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    layer->lineType = Cad2DLineType::Solid;
    layer->isVisible = 1;
    layer->isLocked = 0;
    layer->schemaVersion = VishwakarmaStorage::kLayer2DSchemaVersion;
    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Layer2D, layer);
    RecordObjectChange(tab, layer->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Layer2D);
}

void Cad2DCreateNewLayer(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex || !Cad2DIsActivePage2D(tab)) return;
    const uint64_t pageId = Cad2DFindTargetPage2DMemoryId(tab);
    if (pageId == 0) return;

    uint16_t nextIdx = 0;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const Cad2DLayerRecordCPU* l : tab.layers2D) {
            if (!l || l->isDeleted || l->memoryIDContainer != pageId) continue;
            if (l->layerIndex >= nextIdx) nextIdx = static_cast<uint16_t>(l->layerIndex + 1);
        }
    }

    auto* layer = new (tab.tabNo, ArenaPageType::World2D) Cad2DLayerRecordCPU();
    layer->memoryIDContainer = pageId;
    layer->layerIndex = nextIdx;
    std::snprintf(layer->name, sizeof(layer->name), "Layer %u", static_cast<unsigned>(nextIdx));
    layer->colorRGBA12 = kCad2DDefaultColorRGBA12;
    layer->printThickness = 0.25f;
    layer->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    layer->lineType = Cad2DLineType::Solid;
    layer->isVisible = 1;
    layer->isLocked = 0;
    layer->schemaVersion = VishwakarmaStorage::kLayer2DSchemaVersion;

    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Layer2D, layer);
    TransactionBegin(tab, Commands::CREATE_LAYER2D, TransactionKind::UserEdit);
    RecordObjectChange(tab, layer->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Layer2D);
    TransactionCommit(tab);

    // Clear 2D viewport selection first (lock order invariant), then focus the new layer in tree/Properties.
    {
        std::lock_guard<std::mutex> selLock(tab.cad2d->selection2DMutex);
        tab.cad2d->selectedObjectIds.clear();
    }
    EnqueueCad2DSelectionSnapshot(tab.tabID, pageId, {});
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        tab.selectedLogicalObjectId = layer->memoryID;
        ResolvedObject pageRes = FindLogicalObject(tab, pageId);
        if (pageRes && pageRes.object && !pageRes.object->isDeleted &&
            pageRes.objectType == VishwakarmaStorage::ObjectType::Page2D) {
            static_cast<PAGE2D*>(pageRes.object)->activeLayerIndex = layer->layerIndex;
        }
        const uint64_t layersFolderId = DataTreeView::MakePage2DCategoryNodeId(
            pageId, DataTreeView::Page2DCategoryTag::Layers);
        if (std::find(tab.expandedDataTreeNodeIds.begin(), tab.expandedDataTreeNodeIds.end(), pageId) ==
            tab.expandedDataTreeNodeIds.end()) {
            tab.expandedDataTreeNodeIds.push_back(pageId);
        }
        if (std::find(tab.expandedDataTreeNodeIds.begin(), tab.expandedDataTreeNodeIds.end(), layersFolderId) ==
            tab.expandedDataTreeNodeIds.end()) {
            tab.expandedDataTreeNodeIds.push_back(layersFolderId);
        }
    }
    Cad2DPublishActiveLayerStatus(tab);
}

uint16_t Cad2DGetActiveLayerIndex(DATASETTAB& tab, uint64_t pageMemoryId) {
    if (pageMemoryId == 0 || !tab.storageObjectsMutex) return 0;
    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
    ResolvedObject pageRes = FindLogicalObject(tab, pageMemoryId);
    if (!pageRes || !pageRes.object || pageRes.object->isDeleted ||
        pageRes.objectType != VishwakarmaStorage::ObjectType::Page2D) {
        return 0;
    }
    const uint16_t idx = static_cast<const PAGE2D*>(pageRes.object)->activeLayerIndex;
    if (FindLayer2DLocked(tab, pageMemoryId, idx) != nullptr) return idx;
    return 0;
}

void Cad2DSetActiveLayer(DATASETTAB& tab, uint64_t layerMemoryId) {
    if (layerMemoryId == 0 || !tab.storageObjectsMutex) return;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        ResolvedObject layerRes = FindGeometryObject2D(tab, layerMemoryId);
        if (!layerRes || !layerRes.object || layerRes.object->isDeleted ||
            layerRes.objectType != VishwakarmaStorage::ObjectType::Layer2D) {
            return;
        }
        const auto* layer = static_cast<const Cad2DLayerRecordCPU*>(layerRes.object);
        ResolvedObject pageRes = FindLogicalObject(tab, layer->memoryIDContainer);
        if (!pageRes || !pageRes.object || pageRes.object->isDeleted ||
            pageRes.objectType != VishwakarmaStorage::ObjectType::Page2D) {
            return;
        }
        static_cast<PAGE2D*>(pageRes.object)->activeLayerIndex = layer->layerIndex;
    }
    Cad2DPublishActiveLayerStatus(tab);
}

void Cad2DPublishActiveLayerStatus(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    TabCad2DStorage::ActiveLayerStatusSnapshot snap{};
    const uint64_t pageId = Cad2DIsActivePage2D(tab) ? Cad2DFindTargetPage2DMemoryId(tab) : 0;
    if (pageId != 0) {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        snap.pageMemoryId = pageId;
        uint16_t activeIdx = 0;
        ResolvedObject pageRes = FindLogicalObject(tab, pageId);
        if (pageRes && pageRes.object && !pageRes.object->isDeleted &&
            pageRes.objectType == VishwakarmaStorage::ObjectType::Page2D) {
            activeIdx = static_cast<const PAGE2D*>(pageRes.object)->activeLayerIndex;
        }
        const Cad2DLayerRecordCPU* layer = FindLayer2DLocked(tab, pageId, activeIdx);
        if (!layer && activeIdx != 0) {
            activeIdx = 0;
            layer = FindLayer2DLocked(tab, pageId, 0);
        }
        snap.layerIndex = activeIdx;
        if (layer) {
            snap.isVisible = layer->isVisible;
            snap.isLocked = layer->isLocked;
            std::snprintf(snap.name, sizeof(snap.name), "%s",
                layer->name[0] ? layer->name : "Default");
        } else {
            snap.isVisible = 1;
            snap.isLocked = 0;
            std::snprintf(snap.name, sizeof(snap.name), "Default");
        }
    }
    const auto prev = tab.cad2d->activeLayerStatus.Read();
    if (prev.pageMemoryId != snap.pageMemoryId ||
        prev.layerIndex != snap.layerIndex ||
        prev.isVisible != snap.isVisible ||
        prev.isLocked != snap.isLocked ||
        std::strncmp(prev.name, snap.name, sizeof(snap.name)) != 0) {
        tab.cad2d->activeLayerStatus.Publish(snap);
    }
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

void Cad2DBeginPolygonCreation(DATASETTAB& tab, uint32_t segmentCount) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->polygonCreationSegmentCount.store(
        ClampedPolygonLineSegmentCount(segmentCount), std::memory_order_release);
    tab.cad2d->polygonCreationMode.store(true, std::memory_order_release);
    tab.cad2d->polygonCreationHasCenter.store(false, std::memory_order_release);
}

void Cad2DBeginRectangleCreation(DATASETTAB& tab, uint8_t controlPointType) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;

    ClearLineCreationState(tab);
    tab.cad2d->rectangleCreationControlPointType.store(controlPointType == 1 ? 1 : 0, std::memory_order_release);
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

void Cad2DBeginDimensionCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->dimensionCreationMode.store(true, std::memory_order_release);
    tab.cad2d->dimensionCreationStep.store(0, std::memory_order_release);
}

void Cad2DBeginRadiusDimCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->radiusDimCreationMode.store(true, std::memory_order_release);
    tab.cad2d->radiusDimHasCircle.store(false, std::memory_order_release);
}

void Cad2DBeginLeaderCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->leaderCreationMode.store(true, std::memory_order_release);
    tab.cad2d->leaderTextEntryMode.store(false, std::memory_order_release);
}

void Cad2DBeginFillet2D(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->filletChamferFirstLineId = 0;
    tab.cad2d->filletMode.store(true, std::memory_order_release);
}

void Cad2DBeginChamfer2D(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->filletChamferFirstLineId = 0;
    tab.cad2d->chamferMode.store(true, std::memory_order_release);
}

void Cad2DBeginHatchCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    TabCad2DStorage& s = *tab.cad2d;
    {
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        s.hatchBoundaryIds.clear();
    }
    s.hatchCreationMode.store(true, std::memory_order_release);
    s.hatchPreviewDirty.store(true, std::memory_order_release);
}

void Cad2DCommitHatchDraft(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex || !Cad2DIsActivePage2D(tab)) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    std::vector<uint64_t> boundaryIds;
    {
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        boundaryIds = std::move(s.hatchBoundaryIds);
        s.hatchBoundaryIds.clear();
    }
    if (boundaryIds.empty()) return;
    std::vector<std::vector<Cad2DPoint2D>> loops;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (uint64_t id : boundaryIds) {
            ResolvedObject res = FindGeometryObject2D(tab, id);
            if (!res || !res.object || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
            std::vector<Cad2DPoint2D> lp;
            if (ExtractClosedLoopFromEntity(res, lp) && lp.size() >= 3) {
                loops.push_back(std::move(lp));
            }
        }
    }
    if (!loops.empty()) {
        CommitHatchLoops(tab, loops);
    }
    s.hatchPreviewDirty.store(true, std::memory_order_release);
    Cad2DClearPreview(s);
}

void Cad2DBeginNurbsCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->nurbsCreationMode.store(true, std::memory_order_release);
}

void Cad2DBeginGrid2DCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->grid2DCreationMode.store(true, std::memory_order_release);
}

void Cad2DBeginRevCloudCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->revCloudCreationMode.store(true, std::memory_order_release);
}

void Cad2DBeginSpecialTextCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->paragraphCreationStep.store(0, std::memory_order_release);
    tab.cad2d->paragraphCreationMode.store(true, std::memory_order_release);
}

void Cad2DBeginTableCreation(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    ClearLineCreationState(tab);
    tab.cad2d->tableCreationMode.store(true, std::memory_order_release);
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
                const uint16_t li = LayerIndexOfObject(entry.objectType, entry.object);
                if (IsObjectLayerHiddenLocked(tab, entry.object, li) ||
                    IsObjectLayerLockedLocked(tab, entry.object, li)) {
                    continue;
                }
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
    bool needTextRebuild = false;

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
            if (res.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert ||
                res.objectType == VishwakarmaStorage::ObjectType::Array2D) {
                assetInsertIds.insert(res.object->memoryID);
                continue;
            }
            if (res.object->memoryIDGenerator != 0) {
                ResolvedObject gen = FindGeometryObject2D(tab, res.object->memoryIDGenerator);
                if (gen && gen.object && !gen.object->isDeleted &&
                    (gen.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert ||
                     gen.objectType == VishwakarmaStorage::ObjectType::Array2D)) {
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
            float lineWeight, Cad2DLineWeightMode mode, uint64_t colorRGBA12,
            Cad2DLineType lineType = Cad2DLineType::Solid, uint16_t layerIndex = 0, uint32_t propMode = 0) {
            if (std::hypot(x2 - x1, y2 - y1) <= 1.0e-9) return;
            auto* line = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
            line->memoryIDContainer = container;
            line->x1 = x1; line->y1 = y1; line->x2 = x2; line->y2 = y2;
            line->printThickness = lineWeight; line->printThicknessMode = mode; line->colorRGBA12 = colorRGBA12;
            line->lineType = lineType; line->layerIndex = layerIndex; line->propertyMode = propMode;
            line->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
            tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Line2D, line->memoryID, line });
            tab.allIDsInThisTab.push_back(line->memoryID);
            RecordObjectChange(tab, line->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Line2D);
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Line2D, line, false, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
            resultingSelection.insert(line->memoryID);
            changed = true;
        };
        auto pushNewText = [&](double x, double y, float heightCU, float rotRad,
            uint64_t colorRGBA12, Cad2DTextJustification just, std::string_view body,
            uint16_t layerIndex, uint32_t propMode) {
            if (body.empty()) return;
            auto* txt = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
            txt->memoryIDContainer = container;
            txt->x = x; txt->y = y; txt->textHeightCU = heightCU;
            txt->rotationRadians = rotRad; txt->colorRGBA12 = colorRGBA12;
            txt->font = 0; txt->justification = just;
            txt->layerIndex = layerIndex; txt->propertyMode = propMode;
            txt->setText(body);
            txt->schemaVersion = VishwakarmaStorage::kGeometry2DTextSchemaVersion;
            tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Text2D, txt->memoryID, txt });
            tab.textObjects2D.push_back(txt);
            tab.allIDsInThisTab.push_back(txt->memoryID);
            RecordObjectChange(tab, txt->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Text2D);
            resultingSelection.insert(txt->memoryID);
            needTextRebuild = true;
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
                const float lw = r.printThickness;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                const bool closed = r.isClosed != 0 && cnt >= 3;
                hideAndSoftDelete(res);
                for (uint32_t i = 1; i < cnt; ++i) {
                    pushNewLine(pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y, lw, lwm, col, lt, li, pm);
                }
                if (closed) {
                    pushNewLine(pts[cnt - 1].x, pts[cnt - 1].y, pts[0].x, pts[0].y, lw, lwm, col, lt, li, pm);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
                if (r.radius <= 0.0) { resultingSelection.insert(res.object->memoryID); break; }
                const uint32_t n = ClampedPolygonLineSegmentCount(r.lineSegmentCount);
                const double cx = r.centerX, cy = r.centerY, rad = r.radius, rot = r.rotationDegrees;
                const float lw = r.printThickness;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                hideAndSoftDelete(res);
                const double step = 360.0 / static_cast<double>(n);
                for (uint32_t i = 0; i < n; ++i) {
                    const double a0 = (rot + step * i) * kDegreesToRadians;
                    const double a1 = (rot + step * ((i + 1) % n)) * kDegreesToRadians;
                    pushNewLine(cx + std::sin(a0) * rad, cy + std::cos(a0) * rad,
                                cx + std::sin(a1) * rad, cy + std::cos(a1) * rad, lw, lwm, col, lt, li, pm);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
                if (!r.IsValidGeometry()) { resultingSelection.insert(res.object->memoryID); break; }
                Cad2DDouble2 corners[4]{};
                ComputeRectangle2DCorners(r, corners);
                const float lw = r.printThickness;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                hideAndSoftDelete(res);
                for (int i = 0; i < 4; ++i) {
                    const Cad2DDouble2& a = corners[i];
                    const Cad2DDouble2& b = corners[(i + 1) & 3];
                    pushNewLine(a.x, a.y, b.x, b.y, lw, lwm, col, lt, li, pm);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(res.object);
                std::vector<Cad2DLineGPURecord> segs;
                Dimension2DTextLayout lay{};
                BuildDimension2DGeometry(r.kind, r.p1X, r.p1Y, r.p2X, r.p2Y, r.dimLineX, r.dimLineY,
                    r.textHeightCU, r.arrowSizeCU, r.textOverride.view(),
                    r.printThickness, r.printThicknessMode, r.lineType, Cad2DColorToABGR8(r.colorRGBA12),
                    &segs, &lay);
                const float lw = r.printThickness, th = r.textHeightCU;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                hideAndSoftDelete(res);
                needTextRebuild = true;
                for (const auto& sg : segs) {
                    const Cad2DLineType segLt = static_cast<Cad2DLineType>((sg.lineWeightMode >> 8) & 0xFFu);
                    pushNewLine(sg.x1, sg.y1, sg.x2, sg.y2, lw, lwm, col, segLt == Cad2DLineType::Solid ? segLt : lt, li, pm);
                }
                pushNewText(lay.x, lay.y, th, lay.rotationRadians, col, lay.justification, lay.text, li, pm);
                break;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(res.object);
                std::vector<Cad2DLineGPURecord> segs;
                Dimension2DTextLayout lay{};
                BuildLeader2DGeometry(r.points.data(), r.points.count(), r.text.view(),
                    r.textHeightCU, r.arrowSizeCU,
                    r.printThickness, r.printThicknessMode, r.lineType, Cad2DColorToABGR8(r.colorRGBA12),
                    &segs, &lay);
                const float lw = r.printThickness, th = r.textHeightCU;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                hideAndSoftDelete(res);
                needTextRebuild = true;
                for (const auto& sg : segs) {
                    const Cad2DLineType segLt = static_cast<Cad2DLineType>((sg.lineWeightMode >> 8) & 0xFFu);
                    pushNewLine(sg.x1, sg.y1, sg.x2, sg.y2, lw, lwm, col, segLt == Cad2DLineType::Solid ? segLt : lt, li, pm);
                }
                pushNewText(lay.x, lay.y, th, lay.rotationRadians, col, lay.justification, lay.text, li, pm);
                break;
            }
            case VishwakarmaStorage::ObjectType::Hatch2D: {
                const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(res.object);
                std::vector<std::vector<Cad2DPoint2D>> loops;
                r.loops.unpack(loops);
                const auto pat = r.pattern;
                const float sc = r.patternScale, ang = r.patternAngleDeg, lw = r.printThickness;
                const double ox = r.originX, oy = r.originY;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                hideAndSoftDelete(res);
                if (pat == Cad2DHatchPattern::Solid) {
                    for (const auto& lp : loops) {
                        if (lp.size() < 3) continue;
                        auto* pl = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
                        pl->memoryIDContainer = container;
                        pl->setPoints(lp); pl->isClosed = 1u;
                        pl->printThickness = lw; pl->printThicknessMode = lwm;
                        pl->colorRGBA12 = col; pl->layerIndex = li; pl->propertyMode = pm;
                        pl->schemaVersion = VishwakarmaStorage::kGeometry2DPolylineSchemaVersion;
                        tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Polyline2D, pl->memoryID, pl });
                        tab.allIDsInThisTab.push_back(pl->memoryID);
                        RecordObjectChange(tab, pl->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Polyline2D);
                        CommandToCopyThread2D cmd{};
                        if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Polyline2D, pl, false, cmd)) gpuCmds.push_back(std::move(cmd));
                        resultingSelection.insert(pl->memoryID);
                    }
                } else {
                    std::vector<std::pair<Cad2DPoint2D, Cad2DPoint2D>> segs;
                    std::vector<Cad2DPoint2D> dots;
                    ClipHatchPatternSegments(loops, pat, sc, ang, ox, oy, segs, dots, 50000);
                    for (const auto& sg : segs) pushNewLine(sg.first.x, sg.first.y, sg.second.x, sg.second.y, lw, lwm, col, Cad2DLineType::Solid, li, pm);
                    for (const auto& dt : dots) {
                        auto* pt = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
                        pt->memoryIDContainer = container; pt->x = dt.x; pt->y = dt.y; pt->sizePx = 4.0f;
                        pt->colorRGBA12 = col; pt->layerIndex = li; pt->propertyMode = pm;
                        pt->schemaVersion = VishwakarmaStorage::kGeometry2DPointSchemaVersion;
                        tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Point2D, pt->memoryID, pt });
                        tab.allIDsInThisTab.push_back(pt->memoryID);
                        RecordObjectChange(tab, pt->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Point2D);
                        CommandToCopyThread2D cmd{};
                        if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Point2D, pt, false, cmd)) gpuCmds.push_back(std::move(cmd));
                        resultingSelection.insert(pt->memoryID);
                    }
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(res.object);
                std::vector<Cad2DPoint2D> pts;
                FlattenNurbs2D(r.controlPoints.data(), r.controlPoints.count(), r.knots.data(), r.knots.count(),
                    r.degree, r.isClosed != 0, pts);
                const float lw = r.printThickness;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                const uint8_t cl = r.isClosed;
                hideAndSoftDelete(res);
                if (cl && pts.size() >= 3 && std::hypot(pts.front().x - pts.back().x, pts.front().y - pts.back().y) <= 1.0e-6) pts.pop_back();
                if (pts.size() >= 2) {
                    auto* pl = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
                    pl->memoryIDContainer = container; pl->setPoints(pts); pl->isClosed = (cl && pts.size() >= 3) ? 1u : 0u;
                    pl->printThickness = lw; pl->printThicknessMode = lwm; pl->lineType = lt;
                    pl->colorRGBA12 = col; pl->layerIndex = li; pl->propertyMode = pm;
                    pl->schemaVersion = VishwakarmaStorage::kGeometry2DPolylineSchemaVersion;
                    tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Polyline2D, pl->memoryID, pl });
                    tab.allIDsInThisTab.push_back(pl->memoryID);
                    RecordObjectChange(tab, pl->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Polyline2D);
                    CommandToCopyThread2D cmd{};
                    if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Polyline2D, pl, false, cmd)) gpuCmds.push_back(std::move(cmd));
                    resultingSelection.insert(pl->memoryID);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Grid2D: {
                const auto& r = *static_cast<const Cad2DGridRecordCPU*>(res.object);
                std::vector<double> xSp(r.xSpacings.data(), r.xSpacings.data() + r.xSpacings.count());
                std::vector<double> ySp(r.ySpacings.data(), r.ySpacings.data() + r.ySpacings.count());
                std::string xLbl(r.xLabels.view()), yLbl(r.yLabels.view());
                const double ox = r.originX, oy = r.originY, rot = r.rotationRadians;
                const float br = r.bubbleRadiusCU, ext = r.extensionCU, th = r.textHeightCU, lw = r.printThickness;
                const uint8_t bs = r.bubbleSides;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                hideAndSoftDelete(res);
                needTextRebuild = true;
                std::vector<double> xs{ 0.0 }, ys{ 0.0 };
                double cx = 0.0, cy = 0.0;
                for (double d : xSp) { cx += d; xs.push_back(cx); }
                for (double d : ySp) { cy += d; ys.push_back(cy); }
                const double c = std::cos(rot), sn = std::sin(rot);
                auto tf = [&](double lx, double ly) -> Cad2DPoint2D { return { ox + lx * c - ly * sn, oy + lx * sn + ly * c }; };
                auto emitCirc = [&](double lx, double ly) {
                    const Cad2DPoint2D p = tf(lx, ly);
                    auto* cr = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
                    cr->memoryIDContainer = container; cr->centerX = p.x; cr->centerY = p.y; cr->radius = br;
                    cr->printThickness = lw; cr->printThicknessMode = lwm; cr->lineType = Cad2DLineType::Solid;
                    cr->colorRGBA12 = col; cr->layerIndex = li; cr->propertyMode = pm;
                    cr->schemaVersion = VishwakarmaStorage::kGeometry2DCircleSchemaVersion;
                    tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Circle2D, cr->memoryID, cr });
                    tab.allIDsInThisTab.push_back(cr->memoryID);
                    RecordObjectChange(tab, cr->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Circle2D);
                    CommandToCopyThread2D cmd{};
                    if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Circle2D, cr, false, cmd)) gpuCmds.push_back(std::move(cmd));
                    resultingSelection.insert(cr->memoryID);
                };
                std::vector<std::string> xl, yl;
                ParseGridLabelsCSV(xLbl, static_cast<uint32_t>(xs.size()), true, xl);
                ParseGridLabelsCSV(yLbl, static_cast<uint32_t>(ys.size()), false, yl);
                const double yLo = -ext, yHi = ys.back() + ext, xLo = -ext, xHi = xs.back() + ext;
                for (size_t i = 0; i < xs.size(); ++i) {
                    const auto p0 = tf(xs[i], yLo), p1 = tf(xs[i], yHi);
                    pushNewLine(p0.x, p0.y, p1.x, p1.y, lw, lwm, col, lt, li, pm);
                    if (bs & 0x01u) { emitCirc(xs[i], yLo - br); const auto cp = tf(xs[i], yLo - br); pushNewText(cp.x, cp.y, th, 0.0f, col, Cad2DTextJustification::Center, xl[i], li, pm); }
                    if (bs & 0x02u) { emitCirc(xs[i], yHi + br); const auto cp = tf(xs[i], yHi + br); pushNewText(cp.x, cp.y, th, 0.0f, col, Cad2DTextJustification::Center, xl[i], li, pm); }
                }
                for (size_t j = 0; j < ys.size(); ++j) {
                    const auto p0 = tf(xLo, ys[j]), p1 = tf(xHi, ys[j]);
                    pushNewLine(p0.x, p0.y, p1.x, p1.y, lw, lwm, col, lt, li, pm);
                    if (bs & 0x04u) { emitCirc(xLo - br, ys[j]); const auto cp = tf(xLo - br, ys[j]); pushNewText(cp.x, cp.y, th, 0.0f, col, Cad2DTextJustification::Center, yl[j], li, pm); }
                    if (bs & 0x08u) { emitCirc(xHi + br, ys[j]); const auto cp = tf(xHi + br, ys[j]); pushNewText(cp.x, cp.y, th, 0.0f, col, Cad2DTextJustification::Center, yl[j], li, pm); }
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::RevCloud2D: {
                const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(res.object);
                std::vector<Cad2DCurveGPURecord> arcs;
                BuildRevCloud2DArcs(r.points.data(), r.points.count(), r.arcLengthCU, r.bulgeRatio,
                    r.isClosed != 0, r.invertBulge != 0, r.printThickness, r.printThicknessMode, r.lineType,
                    Cad2DColorToABGR8(r.colorRGBA12), arcs);
                const float lw = r.printThickness;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                hideAndSoftDelete(res);
                for (const auto& ac : arcs) {
                    auto* a = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
                    a->memoryIDContainer = container;
                    a->centerX = ac.centerX; a->centerY = ac.centerY;
                    a->radiusX = ac.radiusX; a->radiusY = ac.radiusY; a->rotationRadians = 0.0f;
                    a->startX = ac.startX; a->startY = ac.startY; a->endX = ac.endX; a->endY = ac.endY;
                    a->printThickness = lw; a->printThicknessMode = lwm; a->lineType = lt;
                    a->colorRGBA12 = col; a->layerIndex = li; a->propertyMode = pm;
                    a->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
                    tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Arc2D, a->memoryID, a });
                    tab.allIDsInThisTab.push_back(a->memoryID);
                    RecordObjectChange(tab, a->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Arc2D);
                    CommandToCopyThread2D cmd{};
                    if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Arc2D, a, false, cmd)) gpuCmds.push_back(std::move(cmd));
                    resultingSelection.insert(a->memoryID);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Table2D: {
                const auto& r = *static_cast<const Cad2DTableRecordCPU*>(res.object);
                std::vector<Cad2DLineGPURecord> segs;
                std::vector<Table2DCellTextEmit> cells;
                BuildTable2DGeometry(r, r.printThickness, r.printThicknessMode, r.lineType, Cad2DColorToABGR8(r.colorRGBA12), &segs, &cells);
                const float lw = r.printThickness;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                hideAndSoftDelete(res);
                needTextRebuild = true;
                for (const auto& sg : segs) pushNewLine(sg.x1, sg.y1, sg.x2, sg.y2, lw, lwm, col, lt, li, pm);
                for (const auto& cell : cells) pushNewText(cell.x, cell.y, cell.textHeightCU, cell.rotationRadians, col, cell.justification, cell.text, li, pm);
                break;
            }
            case VishwakarmaStorage::ObjectType::Paragraph2D: {
                const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(res.object);
                MultilineTextBounds b = WrapMultilineText2D(r.text.view(), r.textHeightCU, r.boxWidthCU);
                const float ls = (std::max)(0.8f, r.lineSpacingFactor);
                const double lineStep = static_cast<double>(r.textHeightCU) * static_cast<double>(ls);
                b.heightCU = b.lines.empty() ? 0.0 : (static_cast<double>(r.textHeightCU) + static_cast<double>(b.lines.size() - 1) * lineStep);
                std::vector<Cad2DLineGPURecord> border;
                if (r.showBorder) BuildParagraph2DBorder(r, b.widthCU, b.heightCU, Cad2DColorToABGR8(r.colorRGBA12), r.printThickness, r.printThicknessMode, r.lineType, border);
                const double ox = r.x, oy = r.y, rot = r.rotationRadians;
                const float th = r.textHeightCU, lw = r.printThickness;
                const Cad2DLineWeightMode lwm = r.printThicknessMode;
                const uint64_t col = r.colorRGBA12;
                const Cad2DLineType lt = r.lineType;
                const uint16_t li = r.layerIndex;
                const uint32_t pm = r.propertyMode;
                const Cad2DTextJustification just = r.justification;
                hideAndSoftDelete(res);
                needTextRebuild = true;
                for (const auto& sg : border) pushNewLine(sg.x1, sg.y1, sg.x2, sg.y2, lw, lwm, col, lt, li, pm);
                const double c = std::cos(rot), sn = std::sin(rot);
                for (size_t i = 0; i < b.lines.size(); ++i) {
                    if (b.lines[i].empty()) continue;
                    const double ly = -static_cast<double>(th) * 0.5 - static_cast<double>(i) * lineStep;
                    pushNewText(ox - ly * sn, oy + ly * c, th, static_cast<float>(rot), col, just, b.lines[i], li, pm);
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
    if (needTextRebuild) Cad2DRebuildContainerTextForGpu(tab, container);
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

void Cad2DBeginStretch2D(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    const bool wasArmed = tab.cad2d->stretchMode.load(std::memory_order_acquire);
    ClearLineCreationState(tab);
    if (wasArmed) return; // Clicking the ribbon button while armed toggles off.
    tab.cad2d->stretchMode.store(true, std::memory_order_release);
    tab.cad2d->stretchStep.store(0, std::memory_order_release);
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
            ComputeRectangle2DCorners(r, corners);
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
            m->printThickness = orig.printThickness; m->printThicknessMode = orig.printThicknessMode;
            m->lineType = orig.lineType; m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
            m->colorRGBA12 = orig.colorRGBA12; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& orig = *static_cast<const Cad2DPolylineRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
            m->setPoints(orig.points.data(), orig.points.count());
            m->isClosed = orig.isClosed;
            m->printThickness = orig.printThickness; m->printThicknessMode = orig.printThicknessMode;
            m->lineType = orig.lineType; m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
            m->colorRGBA12 = orig.colorRGBA12; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D: {
            const auto& orig = *static_cast<const Cad2DPolygonRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolygonRecordCPU();
            m->lineSegmentCount = orig.lineSegmentCount;
            m->centerX = orig.centerX; m->centerY = orig.centerY;
            m->radius = orig.radius; m->rotationDegrees = orig.rotationDegrees;
            m->printThickness = orig.printThickness; m->printThicknessMode = orig.printThicknessMode;
            m->lineType = orig.lineType; m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
            m->colorRGBA12 = orig.colorRGBA12; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            const auto& orig = *static_cast<const Cad2DRectangleRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DRectangleRecordCPU();
            m->controlPointType = orig.controlPointType;
            if (orig.controlPointType == 1) {
                m->corners = orig.corners;
            } else {
                m->centerSize = orig.centerSize;
            }
            m->rotationRadians = orig.rotationRadians;
            m->printThickness = orig.printThickness; m->printThicknessMode = orig.printThicknessMode;
            m->lineType = orig.lineType; m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
            m->colorRGBA12 = orig.colorRGBA12; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Point2D: {
            const auto& orig = *static_cast<const Cad2DPointRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
            m->x = orig.x; m->y = orig.y; m->sizePx = orig.sizePx;
            m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
            m->colorRGBA12 = orig.colorRGBA12; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            const auto& orig = *static_cast<const Cad2DCircleRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
            m->centerX = orig.centerX; m->centerY = orig.centerY; m->radius = orig.radius;
            m->printThickness = orig.printThickness; m->printThicknessMode = orig.printThicknessMode;
            m->lineType = orig.lineType; m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
            m->colorRGBA12 = orig.colorRGBA12; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Ellipse2D: {
            const auto& orig = *static_cast<const Cad2DEllipseRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DEllipseRecordCPU();
            m->centerX = orig.centerX; m->centerY = orig.centerY;
            m->radiusX = orig.radiusX; m->radiusY = orig.radiusY;
            m->rotationRadians = orig.rotationRadians;
            m->printThickness = orig.printThickness; m->printThicknessMode = orig.printThicknessMode;
            m->lineType = orig.lineType; m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
            m->colorRGBA12 = orig.colorRGBA12; m->schemaVersion = orig.schemaVersion;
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
            m->printThickness = orig.printThickness; m->printThicknessMode = orig.printThicknessMode;
            m->lineType = orig.lineType; m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
            m->colorRGBA12 = orig.colorRGBA12; m->schemaVersion = orig.schemaVersion;
            master = m;
            break;
        }
        case VishwakarmaStorage::ObjectType::Text2D: {
            const auto& orig = *static_cast<const Cad2DTextRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
            m->x = orig.x; m->y = orig.y; m->textHeightCU = orig.textHeightCU;
            m->rotationRadians = orig.rotationRadians; m->colorRGBA12 = orig.colorRGBA12;
            m->font = orig.font; m->justification = orig.justification;
            m->xOffsetCU = orig.xOffsetCU; m->yOffsetCU = orig.yOffsetCU;
            m->layerIndex = orig.layerIndex; m->propertyMode = orig.propertyMode;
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
            if (res.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert ||
                res.objectType == VishwakarmaStorage::ObjectType::Array2D) {
                insertIds.insert(res.object->memoryID);
                addTarget(res);
            } else {
                addTarget(res);
                if (res.object->memoryIDGenerator != 0) {
                    ResolvedObject gen = FindGeometryObject2D(tab, res.object->memoryIDGenerator);
                    if (gen && gen.object && !gen.object->isDeleted &&
                        (gen.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert ||
                         gen.objectType == VishwakarmaStorage::ObjectType::Array2D)) {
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
                    if (res.objectType == VishwakarmaStorage::ObjectType::Dimension2D ||
                        res.objectType == VishwakarmaStorage::ObjectType::Leader2D) {
                        needTextRebuild = true;
                    }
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
    if (s.stretchMode.load(std::memory_order_acquire) &&
        s.stretchStep.load(std::memory_order_acquire) >= 3) {
        return take(s.stretchP1XCU.load(std::memory_order_acquire),
            s.stretchP1YCU.load(std::memory_order_acquire));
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
            if (r.isClosed && cnt >= 3) {
                const Cad2DPoint2D& p = pts[cnt - 1];
                const Cad2DPoint2D& q = pts[0];
                if (g.NearBox((std::min)(p.x, q.x), (std::min)(p.y, q.y),
                    (std::max)(p.x, q.x), (std::max)(p.y, q.y))) {
                    g.Offer((p.x + q.x) * 0.5, (p.y + q.y) * 0.5, SnapKind::Mid, 12, r.memoryID);
                    scene.AddSegment(p.x, p.y, q.x, q.y, r.memoryID);
                }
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
            double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
            r.GetCenterAndSize(cx, cy, w, h);
            if (w <= 0.0 || h <= 0.0) break;
            Cad2DDouble2 corners[4]{};
            ComputeRectangle2DCorners(cx, cy, w, h, r.rotationRadians, corners);
            double minX = corners[0].x, maxX = corners[0].x, minY = corners[0].y, maxY = corners[0].y;
            for (int i = 1; i < 4; ++i) {
                minX = (std::min)(minX, corners[i].x); maxX = (std::max)(maxX, corners[i].x);
                minY = (std::min)(minY, corners[i].y); maxY = (std::max)(maxY, corners[i].y);
            }
            if (!g.NearBox(minX, minY, maxX, maxY)) break;
            g.Offer(cx, cy, SnapKind::Center, 13, r.memoryID);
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
        case VishwakarmaStorage::ObjectType::Grid2D: {
            const auto& r = *static_cast<const Cad2DGridRecordCPU*>(entry.object);
            std::vector<double> xs{ 0.0 }, ys{ 0.0 };
            double cx = 0.0, cy = 0.0;
            const double* xsp = r.xSpacings.data();
            for (uint32_t i = 0; i < r.xSpacings.count(); ++i) { cx += xsp[i]; xs.push_back(cx); }
            const double* ysp = r.ySpacings.data();
            for (uint32_t i = 0; i < r.ySpacings.count(); ++i) { cy += ysp[i]; ys.push_back(cy); }
            const double c = std::cos(r.rotationRadians), sn = std::sin(r.rotationRadians);
            auto tf = [&](double lx, double ly) -> Cad2DPoint2D {
                return { r.originX + lx * c - ly * sn, r.originY + lx * sn + ly * c };
            };
            const double ext = static_cast<double>(r.extensionCU);
            for (double lx : xs) {
                const auto p0 = tf(lx, -ext), p1 = tf(lx, ys.back() + ext);
                if (g.NearBox((std::min)(p0.x, p1.x), (std::min)(p0.y, p1.y), (std::max)(p0.x, p1.x), (std::max)(p0.y, p1.y))) {
                    scene.AddSegment(p0.x, p0.y, p1.x, p1.y, r.memoryID);
                }
            }
            for (double ly : ys) {
                const auto p0 = tf(-ext, ly), p1 = tf(xs.back() + ext, ly);
                if (g.NearBox((std::min)(p0.x, p1.x), (std::min)(p0.y, p1.y), (std::max)(p0.x, p1.x), (std::max)(p0.y, p1.y))) {
                    scene.AddSegment(p0.x, p0.y, p1.x, p1.y, r.memoryID);
                }
            }
            for (double lx : xs) {
                for (double ly : ys) {
                    const auto p = tf(lx, ly);
                    if (g.NearBox(p.x, p.y, p.x, p.y)) g.Offer(p.x, p.y, SnapKind::GridObject, 13, r.memoryID);
                }
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Nurbs2D: {
            const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(entry.object);
            std::vector<Cad2DPoint2D> pts;
            FlattenNurbs2D(r.controlPoints.data(), r.controlPoints.count(), r.knots.data(), r.knots.count(),
                r.degree, r.isClosed != 0, pts);
            if (pts.size() >= 2) {
                if (!r.isClosed) {
                    g.Offer(pts.front().x, pts.front().y, SnapKind::End, 14, r.memoryID);
                    g.Offer(pts.back().x, pts.back().y, SnapKind::End, 14, r.memoryID);
                }
                const auto& mid = pts[pts.size() / 2];
                g.Offer(mid.x, mid.y, SnapKind::Mid, 12, r.memoryID);
                for (size_t i = 1; i < pts.size(); ++i) {
                    if (g.NearBox((std::min)(pts[i - 1].x, pts[i].x), (std::min)(pts[i - 1].y, pts[i].y),
                                  (std::max)(pts[i - 1].x, pts[i].x), (std::max)(pts[i - 1].y, pts[i].y))) {
                        scene.AddSegment(pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y, r.memoryID);
                    }
                }
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::RevCloud2D: {
            const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(entry.object);
            const Cad2DPoint2D* pts = r.points.data();
            for (uint32_t i = 0; i < r.points.count(); ++i) {
                if (g.NearBox(pts[i].x, pts[i].y, pts[i].x, pts[i].y)) g.Offer(pts[i].x, pts[i].y, SnapKind::End, 14, r.memoryID);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Paragraph2D: {
            const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(entry.object);
            if (g.NearBox(r.x, r.y, r.x, r.y)) g.Offer(r.x, r.y, SnapKind::Insertion, 13, r.memoryID);
            break;
        }
        case VishwakarmaStorage::ObjectType::Table2D: {
            const auto& r = *static_cast<const Cad2DTableRecordCPU*>(entry.object);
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
void AppendStretchPreview(DATASETTAB& tab, TabCad2DStorage& s, double xCU, double yCU, Cad2DPreviewGpu& out);

Cad2DDimensionKind InferDimensionKind(double p1x, double p1y, double p2x, double p2y,
    double cursorX, double cursorY, bool shiftDown) {
    if (shiftDown) return Cad2DDimensionKind::Aligned;
    const double minX = (std::min)(p1x, p2x), maxX = (std::max)(p1x, p2x);
    const double minY = (std::min)(p1y, p2y), maxY = (std::max)(p1y, p2y);
    const double dx = std::abs(p2x - p1x), dy = std::abs(p2y - p1y);
    const double outX = (cursorX < minX) ? (minX - cursorX) : (cursorX > maxX ? cursorX - maxX : 0.0);
    const double outY = (cursorY < minY) ? (minY - cursorY) : (cursorY > maxY ? cursorY - maxY : 0.0);
    if (outX > outY) return Cad2DDimensionKind::LinearVertical;
    if (outY > outX) return Cad2DDimensionKind::LinearHorizontal;
    if (dx >= dy) return Cad2DDimensionKind::LinearHorizontal;
    return Cad2DDimensionKind::LinearVertical;
}

uint64_t PickLine2DNearLocked(const DATASETTAB& tab, uint64_t container, double xCU, double yCU, double tolCU) {
    uint64_t bestId = 0;
    double bestDist = tolCU;
    for (const StoredObject2D& e : tab.storageObjects2D) {
        if (!e.object || e.object->isDeleted || e.object->memoryIDContainer != container) continue;
        if (e.objectType != VishwakarmaStorage::ObjectType::Line2D) continue;
        const auto& l = *static_cast<const Cad2DLineRecordCPU*>(e.object);
        if (IsObjectLayerHiddenLocked(tab, e.object, l.layerIndex) ||
            IsObjectLayerLockedLocked(tab, e.object, l.layerIndex)) {
            continue;
        }
        const double d = DistPointToSegment(xCU, yCU, l.x1, l.y1, l.x2, l.y2);
        if (d < bestDist) { bestDist = d; bestId = l.memoryID; }
    }
    return bestId;
}

bool PickCircleOrArcNearLocked(const DATASETTAB& tab, uint64_t container, double xCU, double yCU,
    double tolCU, double& outCX, double& outCY, double& outR) {
    bool found = false;
    double bestDist = tolCU;
    for (const StoredObject2D& e : tab.storageObjects2D) {
        if (!e.object || e.object->isDeleted || e.object->memoryIDContainer != container) continue;
        if (e.objectType == VishwakarmaStorage::ObjectType::Circle2D) {
            const auto& c = *static_cast<const Cad2DCircleRecordCPU*>(e.object);
            if (IsObjectLayerHiddenLocked(tab, e.object, c.layerIndex)) continue;
            const double d = DistPointToCircle(xCU, yCU, c.centerX, c.centerY, c.radius);
            if (d < bestDist) { bestDist = d; outCX = c.centerX; outCY = c.centerY; outR = c.radius; found = true; }
        } else if (e.objectType == VishwakarmaStorage::ObjectType::Arc2D) {
            const auto& a = *static_cast<const Cad2DArcRecordCPU*>(e.object);
            if (IsObjectLayerHiddenLocked(tab, e.object, a.layerIndex)) continue;
            const double d = DistPointToArc2D(xCU, yCU, a);
            if (d < bestDist) { bestDist = d; outCX = a.centerX; outCY = a.centerY; outR = a.radiusX; found = true; }
        }
    }
    return found;
}

void HandleDimensionCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    const uint32_t step = s.dimensionCreationStep.load(std::memory_order_acquire);
    if (step == 0) {
        s.dimensionP1XCU.store(xCU, std::memory_order_release);
        s.dimensionP1YCU.store(yCU, std::memory_order_release);
        s.dimensionCreationStep.store(1, std::memory_order_release);
    } else if (step == 1) {
        const double p1x = s.dimensionP1XCU.load(std::memory_order_acquire);
        const double p1y = s.dimensionP1YCU.load(std::memory_order_acquire);
        if (std::hypot(xCU - p1x, yCU - p1y) < 1.0e-6) return;
        s.dimensionP2XCU.store(xCU, std::memory_order_release);
        s.dimensionP2YCU.store(yCU, std::memory_order_release);
        s.dimensionCreationStep.store(2, std::memory_order_release);
    } else {
        const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
        if (container == 0) return;
        const double p1x = s.dimensionP1XCU.load(std::memory_order_acquire);
        const double p1y = s.dimensionP1YCU.load(std::memory_order_acquire);
        const double p2x = s.dimensionP2XCU.load(std::memory_order_acquire);
        const double p2y = s.dimensionP2YCU.load(std::memory_order_acquire);
        auto* dim = new (tab.tabNo, ArenaPageType::World2D) Cad2DDimensionRecordCPU();
        dim->memoryIDContainer = container;
        dim->kind = InferDimensionKind(p1x, p1y, p2x, p2y, xCU, yCU, tab.isShiftDown);
        dim->p1X = p1x; dim->p1Y = p1y;
        dim->p2X = p2x; dim->p2Y = p2y;
        dim->dimLineX = xCU; dim->dimLineY = yCU;
        dim->textHeightCU = 3.5f;
        dim->arrowSizeCU = 2.5f;
        dim->colorRGBA12 = kCad2DDefaultColorRGBA12;
        dim->printThickness = 0.25f;
        dim->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
        dim->lineType = Cad2DLineType::Solid;
        dim->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
        dim->propertyMode = kCad2DPropertyModeAllByLayer;
        dim->schemaVersion = VishwakarmaStorage::kGeometry2DDimensionSchemaVersion;
        Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Dimension2D, dim);
        TransactionBegin(tab, Commands::CREATE_DIMENSION, TransactionKind::UserEdit);
        RecordObjectChange(tab, dim->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Dimension2D);
        TransactionCommit(tab);
        Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Dimension2D, dim, false);
        s.dimensionCreationStep.store(0, std::memory_order_release);
    }
}

void HandleRadiusDimCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0 || !tab.storageObjectsMutex) return;
    if (!s.radiusDimHasCircle.load(std::memory_order_acquire)) {
        const Cad2DViewState& view = Cad2DInputView(tab);
        const double zoom = (std::max)((double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
            (double)kCad2DZoomMinPixelsPerCU);
        double cx = 0.0, cy = 0.0, r = 0.0;
        bool picked = false;
        {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            picked = PickCircleOrArcNearLocked(tab, container, xCU, yCU, 10.0 / zoom, cx, cy, r);
        }
        if (picked && r > 1.0e-6) {
            s.radiusDimCenterXCU.store(cx, std::memory_order_release);
            s.radiusDimCenterYCU.store(cy, std::memory_order_release);
            s.radiusDimRadiusCU.store(r, std::memory_order_release);
            s.radiusDimHasCircle.store(true, std::memory_order_release);
        } else {
            // Fallback: pick center manually, next click sets radius & commits.
            s.radiusDimCenterXCU.store(xCU, std::memory_order_release);
            s.radiusDimCenterYCU.store(yCU, std::memory_order_release);
            s.radiusDimRadiusCU.store(0.0, std::memory_order_release);
            s.radiusDimHasCircle.store(true, std::memory_order_release);
        }
    } else {
        const double cx = s.radiusDimCenterXCU.load(std::memory_order_acquire);
        const double cy = s.radiusDimCenterYCU.load(std::memory_order_acquire);
        double r = s.radiusDimRadiusCU.load(std::memory_order_acquire);
        const double dx = xCU - cx, dy = yCU - cy;
        const double dist = std::hypot(dx, dy);
        if (dist < 1.0e-6) return;
        if (r <= 1.0e-6) r = dist;
        const double p2x = cx + (dx / dist) * r;
        const double p2y = cy + (dy / dist) * r;
        auto* dim = new (tab.tabNo, ArenaPageType::World2D) Cad2DDimensionRecordCPU();
        dim->memoryIDContainer = container;
        dim->kind = Cad2DDimensionKind::Radius;
        dim->p1X = cx; dim->p1Y = cy;
        dim->p2X = p2x; dim->p2Y = p2y;
        dim->dimLineX = xCU; dim->dimLineY = yCU;
        dim->textHeightCU = 3.5f;
        dim->arrowSizeCU = 2.5f;
        dim->colorRGBA12 = kCad2DDefaultColorRGBA12;
        dim->printThickness = 0.25f;
        dim->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
        dim->lineType = Cad2DLineType::Solid;
        dim->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
        dim->propertyMode = kCad2DPropertyModeAllByLayer;
        dim->schemaVersion = VishwakarmaStorage::kGeometry2DDimensionSchemaVersion;
        Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Dimension2D, dim);
        TransactionBegin(tab, Commands::CREATE_RADIUS, TransactionKind::UserEdit);
        RecordObjectChange(tab, dim->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Dimension2D);
        TransactionCommit(tab);
        Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Dimension2D, dim, false);
        s.radiusDimHasCircle.store(false, std::memory_order_release);
    }
}

void CommitLeaderDraft(DATASETTAB& tab) {
    TabCad2DStorage& s = *tab.cad2d;
    std::vector<Cad2DPoint2D> pts;
    std::string txt;
    {
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        if (s.leaderCreationPoints.size() < 2) {
            s.leaderCreationPoints.clear();
            s.leaderCreationDraft.clear();
            s.leaderTextEntryMode.store(false, std::memory_order_release);
            return;
        }
        pts.reserve(s.leaderCreationPoints.size());
        for (const auto& p : s.leaderCreationPoints) pts.push_back({ p.x, p.y });
        txt = std::move(s.leaderCreationDraft);
        s.leaderCreationPoints.clear();
        s.leaderCreationDraft.clear();
    }
    s.leaderTextEntryMode.store(false, std::memory_order_release);
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    auto* ld = new (tab.tabNo, ArenaPageType::World2D) Cad2DLeaderRecordCPU();
    ld->memoryIDContainer = container;
    ld->setPoints(pts);
    ld->setText(txt);
    ld->textHeightCU = 3.5f;
    ld->arrowSizeCU = 2.5f;
    ld->colorRGBA12 = kCad2DDefaultColorRGBA12;
    ld->printThickness = 0.25f;
    ld->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    ld->lineType = Cad2DLineType::Solid;
    ld->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
    ld->propertyMode = kCad2DPropertyModeAllByLayer;
    ld->schemaVersion = VishwakarmaStorage::kGeometry2DLeaderSchemaVersion;
    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Leader2D, ld);
    TransactionBegin(tab, Commands::CREATE_LEADER, TransactionKind::UserEdit);
    RecordObjectChange(tab, ld->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Leader2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Leader2D, ld, false);
}

void HandleLeaderCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    if (s.leaderTextEntryMode.load(std::memory_order_acquire)) {
        CommitLeaderDraft(tab);
        return;
    }
    std::lock_guard<std::mutex> lock(s.toolDraftMutex);
    s.leaderCreationPoints.push_back({ xCU, yCU });
}

bool HandleLeaderCreationChar(DATASETTAB& tab, int ch) {
    TabCad2DStorage& s = *tab.cad2d;
    if (ch == VK_RETURN) {
        if (!s.leaderTextEntryMode.load(std::memory_order_acquire)) {
            bool canEnterText = false;
            {
                std::lock_guard<std::mutex> lock(s.toolDraftMutex);
                canEnterText = s.leaderCreationPoints.size() >= 2;
            }
            if (canEnterText) s.leaderTextEntryMode.store(true, std::memory_order_release);
        } else {
            CommitLeaderDraft(tab);
        }
        return true;
    }
    if (!s.leaderTextEntryMode.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(s.toolDraftMutex);
    if (ch == VK_BACK) {
        if (!s.leaderCreationDraft.empty()) s.leaderCreationDraft.pop_back();
    } else if (ch >= 0x20 && ch <= 0x7E) {
        s.leaderCreationDraft.push_back(static_cast<char>(ch));
    }
    return true;
}

void HandleFilletChamferClick(DATASETTAB& tab, double xCU, double yCU, bool isFillet) {
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0 || !tab.storageObjectsMutex) return;
    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)((double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
        (double)kCad2DZoomMinPixelsPerCU);
    const double tolCU = 10.0 / zoom;

    uint64_t hitId = 0;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        hitId = PickLine2DNearLocked(tab, container, xCU, yCU, tolCU);
    }
    if (hitId == 0) return;

    if (s.filletChamferFirstLineId == 0) {
        s.filletChamferFirstLineId = hitId;
        s.filletChamferFirstClickXCU = xCU;
        s.filletChamferFirstClickYCU = yCU;
        return;
    }
    if (hitId == s.filletChamferFirstLineId) return;

    const double p1 = isFillet ? s.filletRadiusCU.load(std::memory_order_acquire)
                               : s.chamferDist1CU.load(std::memory_order_acquire);
    const double p2 = isFillet ? 0.0
                               : s.chamferDist2CU.load(std::memory_order_acquire);

    FilletChamferResult fc{};
    Cad2DLineRecordCPU* l1Ptr = nullptr;
    Cad2DLineRecordCPU* l2Ptr = nullptr;
    Cad2DLineRecordCPU l1Copy{};
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        ResolvedObject r1 = FindGeometryObject2D(tab, s.filletChamferFirstLineId);
        ResolvedObject r2 = FindGeometryObject2D(tab, hitId);
        if (!r1 || r1.object->isDeleted || r1.objectType != VishwakarmaStorage::ObjectType::Line2D ||
            !r2 || r2.object->isDeleted || r2.objectType != VishwakarmaStorage::ObjectType::Line2D) {
            s.filletChamferFirstLineId = 0;
            return;
        }
        l1Ptr = static_cast<Cad2DLineRecordCPU*>(r1.object);
        l2Ptr = static_cast<Cad2DLineRecordCPU*>(r2.object);
        l1Copy = *l1Ptr;
        fc = ComputeFilletOrChamferGeometry(*l1Ptr, s.filletChamferFirstClickXCU, s.filletChamferFirstClickYCU,
            *l2Ptr, xCU, yCU, isFillet, p1, p2);
    }
    if (!fc.valid) {
        s.filletChamferFirstLineId = 0;
        return;
    }

    std::vector<CommandToCopyThread2D> gpuCmds;
    TransactionBegin(tab, isFillet ? Commands::EDIT_FILLET : Commands::EDIT_CHAMFER, TransactionKind::UserEdit);
    RecordObjectChange(tab, l1Ptr->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Line2D);
    RecordObjectChange(tab, l2Ptr->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Line2D);

    META_DATA* createdObj = nullptr;
    VishwakarmaStorage::ObjectType createdType = VishwakarmaStorage::ObjectType::Unknown;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        l1Ptr->x1 = fc.l1x1; l1Ptr->y1 = fc.l1y1; l1Ptr->x2 = fc.l1x2; l1Ptr->y2 = fc.l1y2;
        l1Ptr->dataVersion++;
        l2Ptr->x1 = fc.l2x1; l2Ptr->y1 = fc.l2y1; l2Ptr->x2 = fc.l2x2; l2Ptr->y2 = fc.l2y2;
        l2Ptr->dataVersion++;
        CommandToCopyThread2D c1{}, c2{};
        if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Line2D, l1Ptr, true, c1)) {
            gpuCmds.push_back(std::move(c1));
        }
        if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Line2D, l2Ptr, true, c2)) {
            gpuCmds.push_back(std::move(c2));
        }
    }

    if (fc.createEntity) {
        if (isFillet) {
            auto* arc = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
            arc->memoryIDContainer = container;
            arc->centerX = fc.arcCX; arc->centerY = fc.arcCY;
            arc->radiusX = fc.arcR;  arc->radiusY = fc.arcR;
            arc->rotationRadians = 0.0;
            arc->startX = fc.arcStartX; arc->startY = fc.arcStartY;
            arc->endX = fc.arcEndX;     arc->endY = fc.arcEndY;
            arc->colorRGBA12 = l1Copy.colorRGBA12;
            arc->printThickness = l1Copy.printThickness;
            arc->printThicknessMode = l1Copy.printThicknessMode;
            arc->lineType = l1Copy.lineType;
            arc->layerIndex = l1Copy.layerIndex;
            arc->propertyMode = l1Copy.propertyMode;
            arc->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
            Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Arc2D, arc);
            createdObj = arc;
            createdType = VishwakarmaStorage::ObjectType::Arc2D;
        } else {
            auto* ch = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
            ch->memoryIDContainer = container;
            ch->x1 = fc.chX1; ch->y1 = fc.chY1;
            ch->x2 = fc.chX2; ch->y2 = fc.chY2;
            ch->colorRGBA12 = l1Copy.colorRGBA12;
            ch->printThickness = l1Copy.printThickness;
            ch->printThicknessMode = l1Copy.printThicknessMode;
            ch->lineType = l1Copy.lineType;
            ch->layerIndex = l1Copy.layerIndex;
            ch->propertyMode = l1Copy.propertyMode;
            ch->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
            Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Line2D, ch);
            createdObj = ch;
            createdType = VishwakarmaStorage::ObjectType::Line2D;
        }
        RecordObjectChange(tab, createdObj->memoryID, TransactionOpType::Insert, createdType);
        CommandToCopyThread2D cNew{};
        {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            if (BuildGpuCommandFor2DObject(tab, createdType, createdObj, false, cNew)) {
                gpuCmds.push_back(std::move(cNew));
            }
        }
    }
    TransactionCommit(tab);
    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
    s.filletChamferFirstLineId = 0;
}

// ============================================================================
// Option A Interactive Creation & Parametric Array2D Tool Handlers
// ============================================================================

void CommitPendingNurbsDraft(DATASETTAB& tab, bool forceClosed = false) {
    if (!tab.cad2d) return;
    TabCad2DStorage& s = *tab.cad2d;
    std::vector<Cad2DDouble2> rawPts;
    {
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        rawPts = std::move(s.nurbsCreationPoints);
        s.nurbsCreationPoints.clear();
    }
    const bool closed = forceClosed && rawPts.size() >= 3;
    if (rawPts.size() < 2) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;

    const uint32_t method = s.nurbsMethod.load(std::memory_order_acquire);
    const uint32_t deg = std::clamp(s.nurbsDegree.load(std::memory_order_acquire), 1u, 5u);
    std::vector<Cad2DNurbsControlPoint> cps;
    std::vector<double> knots;
    if (method == 1) {
        FitNurbsFromPoints(rawPts, deg, closed, cps, knots);
    } else {
        cps.reserve(rawPts.size());
        for (const auto& p : rawPts) cps.push_back({ p.x, p.y, 1.0 });
        BuildCanonicalNurbsKnots(static_cast<uint32_t>(cps.size()), deg, closed, knots);
    }
    auto* n = new (tab.tabNo, ArenaPageType::World2D) Cad2DNurbsRecordCPU();
    n->memoryIDContainer = container;
    n->degree = static_cast<uint8_t>((std::min<uint32_t>)(deg, static_cast<uint32_t>(cps.size() - 1)));
    n->isClosed = closed ? 1u : 0u;
    n->setControlPoints(cps);
    n->setKnots(knots);
    n->printThickness = 0.25f;
    n->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    n->lineType = Cad2DLineType::Solid;
    n->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
    n->propertyMode = kCad2DPropertyModeAllByLayer;
    n->colorRGBA12 = kCad2DDefaultColorRGBA12;
    n->schemaVersion = VishwakarmaStorage::kGeometry2DNurbsSchemaVersion;
    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Nurbs2D, n);
    TransactionBegin(tab, Commands::CREATE_NURBS, TransactionKind::UserEdit);
    RecordObjectChange(tab, n->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Nurbs2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Nurbs2D, n, false);
}

void HandleNurbsCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    std::lock_guard<std::mutex> lock(s.toolDraftMutex);
    s.nurbsCreationPoints.push_back({ xCU, yCU });
}

void CommitRevCloudPoints(DATASETTAB& tab, const std::vector<Cad2DDouble2>& pts, bool isClosed) {
    if (!tab.cad2d || pts.size() < 2) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    TabCad2DStorage& s = *tab.cad2d;
    std::vector<Cad2DPoint2D> cpts;
    cpts.reserve(pts.size());
    for (const auto& p : pts) cpts.push_back({ p.x, p.y });
    auto* rc = new (tab.tabNo, ArenaPageType::World2D) Cad2DRevCloudRecordCPU();
    rc->memoryIDContainer = container;
    rc->setPoints(cpts);
    rc->arcLengthCU = static_cast<float>((std::max)(0.5, s.revCloudArcLengthCU.load(std::memory_order_acquire)));
    rc->bulgeRatio = 0.5f;
    rc->isClosed = (isClosed && cpts.size() >= 3) ? 1u : 0u;
    rc->invertBulge = s.revCloudInvertBulge.load(std::memory_order_acquire) ? 1u : 0u;
    rc->printThickness = 0.25f;
    rc->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    rc->lineType = Cad2DLineType::Solid;
    rc->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
    rc->propertyMode = kCad2DPropertyModeAllByLayer;
    rc->colorRGBA12 = kCad2DDefaultColorRGBA12;
    rc->schemaVersion = VishwakarmaStorage::kGeometry2DRevCloudSchemaVersion;
    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::RevCloud2D, rc);
    TransactionBegin(tab, Commands::CREATE_CLOUD, TransactionKind::UserEdit);
    RecordObjectChange(tab, rc->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::RevCloud2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::RevCloud2D, rc, false);
}

void HandleRevCloudCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    const uint32_t mode = s.revCloudInputMode.load(std::memory_order_acquire);
    if (mode == 0) { // Rectangular (2 clicks)
        if (!s.revCloudHasFirstCorner.load(std::memory_order_acquire)) {
            s.revCloudFirstXCU.store(xCU, std::memory_order_release);
            s.revCloudFirstYCU.store(yCU, std::memory_order_release);
            s.revCloudHasFirstCorner.store(true, std::memory_order_release);
            return;
        }
        const double x0 = s.revCloudFirstXCU.load(std::memory_order_acquire);
        const double y0 = s.revCloudFirstYCU.load(std::memory_order_acquire);
        s.revCloudHasFirstCorner.store(false, std::memory_order_release);
        if (std::abs(xCU - x0) <= 1.0e-3 || std::abs(yCU - y0) <= 1.0e-3) return;
        const double minX = (std::min)(x0, xCU), maxX = (std::max)(x0, xCU);
        const double minY = (std::min)(y0, yCU), maxY = (std::max)(y0, yCU);
        CommitRevCloudPoints(tab, { { minX, minY }, { maxX, minY }, { maxX, maxY }, { minX, maxY } }, true);
    } else if (mode == 1) { // Polygonal (multi-click)
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        s.revCloudPoints.push_back({ xCU, yCU });
    } else { // Freehand start
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        s.revCloudPoints.clear();
        s.revCloudPoints.push_back({ xCU, yCU });
        s.revCloudFreehandDragging = true;
    }
}

void HandleGrid2DCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    TabCad2DStorage& s = *tab.cad2d;
    std::string xsStr, ysStr, xlStr, ylStr;
    {
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        xsStr = s.grid2DXSpacingsDraft;
        ysStr = s.grid2DYSpacingsDraft;
        xlStr = s.grid2DXLabelsDraft;
        ylStr = s.grid2DYLabelsDraft;
    }
    auto parseSp = [](const std::string& str, std::vector<double>& out, const std::vector<double>& fallback) {
        out.clear();
        size_t pos = 0;
        while (pos < str.size()) {
            while (pos < str.size() && (str[pos] == ' ' || str[pos] == ',' || str[pos] == ';')) ++pos;
            if (pos >= str.size()) break;
            size_t end = pos;
            while (end < str.size() && str[end] != ',' && str[end] != ';') ++end;
            std::string tok = str.substr(pos, end - pos);
            pos = end;
            const size_t star = tok.find('*');
            if (star != std::string::npos) {
                int rep = std::clamp(std::atoi(tok.substr(0, star).c_str()), 1, 200);
                double val = std::strtod(tok.substr(star + 1).c_str(), nullptr);
                if (std::isfinite(val) && val > 1.0e-3) for (int k = 0; k < rep && out.size() < 200; ++k) out.push_back(val);
            } else {
                double val = std::strtod(tok.c_str(), nullptr);
                if (std::isfinite(val) && val > 1.0e-3 && out.size() < 200) out.push_back(val);
            }
        }
        if (out.empty()) out = fallback;
    };
    std::vector<double> xSp, ySp;
    parseSp(xsStr, xSp, { 5000.0, 5000.0, 6000.0 });
    parseSp(ysStr, ySp, { 5000.0, 5000.0 });

    auto* g = new (tab.tabNo, ArenaPageType::World2D) Cad2DGridRecordCPU();
    g->memoryIDContainer = container;
    g->originX = xCU; g->originY = yCU;
    g->rotationRadians = 0.0;
    g->setXSpacings(xSp); g->setYSpacings(ySp);
    g->setXLabels(xlStr); g->setYLabels(ylStr);
    g->bubbleRadiusCU = static_cast<float>((std::max)(1.0, s.grid2DBubbleRadiusCU.load(std::memory_order_acquire)));
    g->extensionCU = static_cast<float>((std::max)(0.0, s.grid2DExtensionCU.load(std::memory_order_acquire)));
    g->textHeightCU = static_cast<float>((std::max)(1.0, s.grid2DTextHeightCU.load(std::memory_order_acquire)));
    g->bubbleSides = static_cast<uint8_t>(s.grid2DBubbleSides.load(std::memory_order_acquire) & 0x0Fu);
    g->printThickness = 0.25f;
    g->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    g->lineType = Cad2DLineType::Center;
    g->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
    g->propertyMode = kCad2DPropertyModeAllByLayer;
    g->colorRGBA12 = kCad2DDefaultColorRGBA12;
    g->schemaVersion = VishwakarmaStorage::kGeometry2DGridSchemaVersion;
    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Grid2D, g);
    TransactionBegin(tab, Commands::CREATE_GRID2D, TransactionKind::UserEdit);
    RecordObjectChange(tab, g->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Grid2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Grid2D, g, false);
}

void HandleTableCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    TabCad2DStorage& s = *tab.cad2d;
    const uint16_t rows = static_cast<uint16_t>(std::clamp(s.tableRows.load(std::memory_order_acquire), 1u, 200u));
    const uint16_t cols = static_cast<uint16_t>(std::clamp(s.tableCols.load(std::memory_order_acquire), 1u, 64u));
    const float cw = static_cast<float>((std::max)(1.0, s.tableColWidthCU.load(std::memory_order_acquire)));
    const float rh = static_cast<float>((std::max)(1.0, s.tableRowHeightCU.load(std::memory_order_acquire)));
    const float th = static_cast<float>((std::max)(0.5, s.tableTextHeightCU.load(std::memory_order_acquire)));
    const uint8_t hdr = static_cast<uint8_t>((std::min<uint32_t>)(s.tableHeaderRows.load(std::memory_order_acquire), rows));

    auto* t = new (tab.tabNo, ArenaPageType::World2D) Cad2DTableRecordCPU();
    t->memoryIDContainer = container;
    t->x = xCU; t->y = yCU; t->rotationRadians = 0.0f;
    t->rowCount = rows; t->colCount = cols;
    t->defaultColWidthCU = cw; t->defaultRowHeightCU = rh;
    t->textHeightCU = th; t->cellPaddingCU = (std::min)(1.5f, cw * 0.1f);
    t->headerRowCount = hdr;
    t->printThickness = 0.25f;
    t->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    t->lineType = Cad2DLineType::Solid;
    t->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
    t->propertyMode = kCad2DPropertyModeAllByLayer;
    t->colorRGBA12 = kCad2DDefaultColorRGBA12;
    t->schemaVersion = VishwakarmaStorage::kGeometry2DTableSchemaVersion;
    t->setLayout(std::vector<float>(cols, cw), std::vector<float>(rows, rh), {});
    std::vector<std::string> cells(static_cast<size_t>(rows) * cols);
    if (hdr > 0) {
        for (uint16_t c = 0; c < cols; ++c) cells[c] = "Col " + std::to_string(c + 1);
    }
    t->setCells(cells);
    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Table2D, t);
    TransactionBegin(tab, Commands::CREATE_TABLE, TransactionKind::UserEdit);
    RecordObjectChange(tab, t->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Table2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Table2D, t, false);
}

void CommitPendingParagraphDraft(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    TabCad2DStorage& s = *tab.cad2d;
    uint64_t pid = 0;
    {
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        pid = s.paragraphCreationObjectId;
        s.paragraphCreationObjectId = 0;
        s.paragraphCreationDraft.clear();
    }
    s.paragraphCreationStep.store(0, std::memory_order_release);
    if (pid == 0) return;
    ResolvedObject res = FindGeometryObject2D(tab, pid);
    if (!res || !res.object || res.object->isDeleted ||
        res.objectType != VishwakarmaStorage::ObjectType::Paragraph2D) return;
    auto* p = static_cast<Cad2DParagraphRecordCPU*>(res.object);
    if (p->text.empty()) {
        uint64_t containerId = 0;
        {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            p->isDeleted = true;
            containerId = p->memoryIDContainer;
        }
        CommandToCopyThread2D hideCmd{};
        hideCmd.type = CommandToCopyThread2DType::HideObject;
        hideCmd.tabID = tab.tabID;
        hideCmd.id = pid;
        hideCmd.containerMemoryId = containerId;
        EnqueueCad2DGpuCommand(std::move(hideCmd));
        if (containerId != 0) Cad2DRebuildContainerTextForGpu(tab, containerId);
        return;
    }
    TransactionBegin(tab, Commands::CREATE_SPECIALTEXT, TransactionKind::UserEdit);
    RecordObjectChange(tab, pid, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Paragraph2D);
    TransactionCommit(tab);
}

void HandleParagraphCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    const uint32_t step = s.paragraphCreationStep.load(std::memory_order_acquire);
    if (step == 0) {
        s.paragraphAnchorXCU.store(xCU, std::memory_order_release);
        s.paragraphAnchorYCU.store(yCU, std::memory_order_release);
        s.paragraphCreationStep.store(1, std::memory_order_release);
    } else if (step == 1) {
        const double ax = s.paragraphAnchorXCU.load(std::memory_order_acquire);
        const double w = (std::max)(10.0, std::abs(xCU - ax));
        s.paragraphAnchorXCU.store((std::min)(ax, xCU), std::memory_order_release);
        s.paragraphBoxWidthCU.store(w, std::memory_order_release);
        s.paragraphCreationStep.store(2, std::memory_order_release);
    } else {
        CommitPendingParagraphDraft(tab);
    }
}

bool HandleParagraphCreationChar(DATASETTAB& tab, int ch, bool isCtrl) {
    TabCad2DStorage& s = *tab.cad2d;
    if (s.paragraphCreationStep.load(std::memory_order_acquire) != 2) return false;
    if (ch == '\r' || ch == '\n') {
        if (isCtrl || ch == '\n') {
            CommitPendingParagraphDraft(tab);
            return true;
        }
        ch = '\n'; // Plain Enter inserts a newline inside the paragraph.
    }
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return true;
    uint64_t existingId = 0;
    std::string draft;
    {
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        if (ch == '\b') {
            if (s.paragraphCreationDraft.empty()) return true;
            s.paragraphCreationDraft.pop_back();
        } else if (ch == '\n' || (ch >= 32 && ch <= 126)) {
            s.paragraphCreationDraft.push_back(static_cast<char>(ch));
        } else {
            return true;
        }
        existingId = s.paragraphCreationObjectId;
        draft = s.paragraphCreationDraft;
    }
    if (existingId == 0) {
        auto* p = new (tab.tabNo, ArenaPageType::World2D) Cad2DParagraphRecordCPU();
        p->memoryIDContainer = container;
        p->x = s.paragraphAnchorXCU.load(std::memory_order_acquire);
        p->y = s.paragraphAnchorYCU.load(std::memory_order_acquire);
        p->textHeightCU = static_cast<float>((std::max)(0.5, s.paragraphTextHeightCU.load(std::memory_order_acquire)));
        p->boxWidthCU = static_cast<float>((std::max)(5.0, s.paragraphBoxWidthCU.load(std::memory_order_acquire)));
        p->lineSpacingFactor = static_cast<float>((std::max)(0.8, s.paragraphLineSpacing.load(std::memory_order_acquire)));
        p->showBorder = s.paragraphShowBorder.load(std::memory_order_acquire) ? 1u : 0u;
        p->borderPaddingCU = 0.4f * p->textHeightCU;
        p->justification = Cad2DTextJustification::TopLeft;
        p->colorRGBA12 = kCad2DDefaultColorRGBA12;
        p->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
        p->propertyMode = kCad2DPropertyModeAllByLayer;
        p->setText(draft);
        p->schemaVersion = VishwakarmaStorage::kGeometry2DParagraphSchemaVersion;
        { std::lock_guard<std::mutex> lock(s.toolDraftMutex); s.paragraphCreationObjectId = p->memoryID; }
        Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Paragraph2D, p);
        Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Paragraph2D, p, false);
    } else {
        Cad2DParagraphRecordCPU* p = nullptr;
        {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            ResolvedObject res = FindGeometryObject2D(tab, existingId);
            if (res && res.objectType == VishwakarmaStorage::ObjectType::Paragraph2D) {
                p = static_cast<Cad2DParagraphRecordCPU*>(res.object);
                p->setText(draft);
                ++p->dataVersion;
            }
        }
        if (p) Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Paragraph2D, p, true);
    }
    return true;
}

uint64_t MakeHatchColorRGBA12(uint32_t pattern, double opacityPct) {
    uint32_t base = Cad2DColorToABGR8(kCad2DDefaultColorRGBA12) & 0x00FFFFFFu;
    const double pct = (pattern == 0u) ? std::clamp(opacityPct, 5.0, 100.0) : 100.0;
    const uint32_t a8 = static_cast<uint32_t>(std::lround(pct * 2.55));
    return Cad2DColorFromABGR8((a8 << 24) | base);
}

void CommitHatchLoops(DATASETTAB& tab, const std::vector<std::vector<Cad2DPoint2D>>& loops) {
    if (!tab.cad2d || loops.empty()) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    TabCad2DStorage& s = *tab.cad2d;
    double minX = DBL_MAX, minY = DBL_MAX;
    for (const auto& lp : loops) for (const auto& p : lp) {
        minX = (std::min)(minX, p.x); minY = (std::min)(minY, p.y);
    }
    const auto pat = static_cast<Cad2DHatchPattern>(std::clamp(s.hatchPattern.load(std::memory_order_acquire), 0u, 7u));
    auto* h = new (tab.tabNo, ArenaPageType::World2D) Cad2DHatchRecordCPU();
    h->memoryIDContainer = container;
    h->setLoops(loops);
    h->originX = (minX < DBL_MAX * 0.5) ? minX : 0.0;
    h->originY = (minY < DBL_MAX * 0.5) ? minY : 0.0;
    h->pattern = pat;
    h->patternScale = static_cast<float>((std::max)(0.05, s.hatchScale.load(std::memory_order_acquire)));
    h->patternAngleDeg = static_cast<float>(s.hatchAngleDeg.load(std::memory_order_acquire));
    h->printThickness = 0.25f;
    h->printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    h->layerIndex = Cad2DGetActiveLayerIndex(tab, container);
    h->propertyMode = (pat == Cad2DHatchPattern::Solid) ? 0u : kCad2DPropertyModeAllByLayer;
    h->colorRGBA12 = MakeHatchColorRGBA12(static_cast<uint32_t>(pat), s.hatchOpacityPct.load(std::memory_order_acquire));
    h->schemaVersion = VishwakarmaStorage::kGeometry2DHatchSchemaVersion;
    Cad2DAppendObjectToTab(tab, VishwakarmaStorage::ObjectType::Hatch2D, h);
    TransactionBegin(tab, Commands::CREATE_HATCH, TransactionKind::UserEdit);
    RecordObjectChange(tab, h->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Hatch2D);
    TransactionCommit(tab);
    Cad2DEnqueueObjectForGpu(tab, VishwakarmaStorage::ObjectType::Hatch2D, h, false);
}

void HandleHatchCreationClick(DATASETTAB& tab, double xCU, double yCU) {
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0 || !tab.storageObjectsMutex) return;
    if (s.hatchInputMode.load(std::memory_order_acquire) == 1u) {
        // Pick Internal Point (PSLG face extraction).
        std::vector<std::vector<Cad2DPoint2D>> loops;
        {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            ExtractFaceLoopsAtPointLocked(tab, container, xCU, yCU, loops);
        }
        if (!loops.empty()) CommitHatchLoops(tab, loops);
        return;
    }

    // Select Closed Entities mode: toggle nearest closed shape into hatchBoundaryIds.
    const Cad2DViewState& view = Cad2DInputView(tab);
    const double zoom = (std::max)(static_cast<double>(view.zoomPixelsPerCU.load(std::memory_order_acquire)),
        static_cast<double>(kCad2DZoomMinPixelsPerCU));
    const double tolCU = 8.0 / zoom;
    uint64_t hitId = 0;
    double bestDist = tolCU;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        std::vector<Cad2DPoint2D> lp;
        for (const StoredObject2D& e : tab.storageObjects2D) {
            if (!e.object || e.object->isDeleted || e.object->memoryIDContainer != container) continue;
            if (!ExtractClosedLoopFromEntity({ e.objectType, e.object }, lp)) continue;
            for (size_t i = 0; i < lp.size(); ++i) {
                const double d = DistPointToSegment(xCU, yCU, lp[i].x, lp[i].y, lp[(i + 1) % lp.size()].x, lp[(i + 1) % lp.size()].y);
                if (d < bestDist) { bestDist = d; hitId = e.memoryId; }
            }
        }
    }
    if (hitId == 0) return;
    std::lock_guard<std::mutex> lock(s.toolDraftMutex);
    auto it = std::find(s.hatchBoundaryIds.begin(), s.hatchBoundaryIds.end(), hitId);
    if (it != s.hatchBoundaryIds.end()) s.hatchBoundaryIds.erase(it);
    else s.hatchBoundaryIds.push_back(hitId);
    s.hatchPreviewDirty.store(true, std::memory_order_release);
}

// Forward declarations for Array2D helpers (defined below ApplyTransform2DToSelection).
struct Cad2DTransformParams;
void BuildArray2DTransforms(Cad2DArrayKind kind, uint32_t rows, uint32_t cols,
    double spacingX, double spacingY, double angleDeg,
    uint32_t polarCount, double polarCX, double polarCY,
    double polarTotalAngleDeg, double polarStepAngleDeg, bool useStepAngle, bool rotateItems,
    double centroidX, double centroidY,
    std::vector<Cad2DTransformParams>& outTransforms);
void AppendTransformedObjectPreview(const DATASETTAB& tab, uint64_t container,
    const ResolvedObject& res, const Cad2DTransformParams& tp, Cad2DPreviewGpu& out);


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
            const uint8_t cpType = s.rectangleCreationControlPointType.load(std::memory_order_acquire);
            if (cpType == 1) {
                const double w = std::abs(xCU - x0), h = std::abs(yCU - y0);
                if (w > 1.0e-6 && h > 1.0e-6) {
                    AppendRectangleLineRecords((x0 + xCU) * 0.5, (y0 + yCU) * 0.5, w, h, 0.0,
                        1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR, out->lines);
                }
            } else {
                const double w = 2.0 * std::abs(xCU - x0), h = 2.0 * std::abs(yCU - y0);
                if (w > 1.0e-6 && h > 1.0e-6) {
                    AppendRectangleLineRecords(x0, y0, w, h, 0.0,
                        1.0f, Cad2DLineWeightMode::ScreenPixel, kCad2DPreviewColorABGR, out->lines);
                }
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
    else if (s.dimensionCreationMode.load(std::memory_order_acquire)) {
        const uint32_t step = s.dimensionCreationStep.load(std::memory_order_acquire);
        if (step == 1) {
            out->lines.push_back(MakePreviewLineGpu(
                s.dimensionP1XCU.load(std::memory_order_acquire),
                s.dimensionP1YCU.load(std::memory_order_acquire), xCU, yCU));
        } else if (step == 2) {
            const double p1x = s.dimensionP1XCU.load(std::memory_order_acquire);
            const double p1y = s.dimensionP1YCU.load(std::memory_order_acquire);
            const double p2x = s.dimensionP2XCU.load(std::memory_order_acquire);
            const double p2y = s.dimensionP2YCU.load(std::memory_order_acquire);
            const Cad2DDimensionKind kind = InferDimensionKind(p1x, p1y, p2x, p2y, xCU, yCU, tab.isShiftDown);
            Dimension2DTextLayout lay{};
            BuildDimension2DGeometry(kind, p1x, p1y, p2x, p2y, xCU, yCU, 3.5f, 2.5f, {},
                1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, kCad2DPreviewColorABGR,
                &out->lines, &lay);
            if (!lay.text.empty()) {
                AppendTextGeometry(lay.x, lay.y, 3.5f, lay.rotationRadians, kCad2DPreviewColorABGR,
                    0, lay.justification, 0.0f, 0.0f, lay.text, out->textVertices, out->textIndices);
            }
        }
    }
    else if (s.radiusDimCreationMode.load(std::memory_order_acquire)) {
        if (s.radiusDimHasCircle.load(std::memory_order_acquire)) {
            const double cx = s.radiusDimCenterXCU.load(std::memory_order_acquire);
            const double cy = s.radiusDimCenterYCU.load(std::memory_order_acquire);
            double r = s.radiusDimRadiusCU.load(std::memory_order_acquire);
            const double dx = xCU - cx, dy = yCU - cy;
            const double dist = std::hypot(dx, dy);
            if (dist > 1.0e-6) {
                if (r <= 1.0e-6) r = dist;
                const double p2x = cx + (dx / dist) * r;
                const double p2y = cy + (dy / dist) * r;
                Dimension2DTextLayout lay{};
                BuildDimension2DGeometry(Cad2DDimensionKind::Radius, cx, cy, p2x, p2y, xCU, yCU, 3.5f, 2.5f, {},
                    1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, kCad2DPreviewColorABGR,
                    &out->lines, &lay);
                if (!lay.text.empty()) {
                    AppendTextGeometry(lay.x, lay.y, 3.5f, lay.rotationRadians, kCad2DPreviewColorABGR,
                        0, lay.justification, 0.0f, 0.0f, lay.text, out->textVertices, out->textIndices);
                }
            }
        }
    }
    else if (s.leaderCreationMode.load(std::memory_order_acquire)) {
        std::vector<Cad2DPoint2D> pts;
        std::string txt;
        const bool inText = s.leaderTextEntryMode.load(std::memory_order_acquire);
        {
            std::lock_guard<std::mutex> lock(s.toolDraftMutex);
            pts.reserve(s.leaderCreationPoints.size() + 1);
            for (const auto& p : s.leaderCreationPoints) pts.push_back({ p.x, p.y });
            txt = s.leaderCreationDraft;
        }
        if (!inText && !pts.empty()) pts.push_back({ xCU, yCU });
        if (pts.size() >= 2) {
            Dimension2DTextLayout lay{};
            BuildLeader2DGeometry(pts.data(), static_cast<uint32_t>(pts.size()), txt, 3.5f, 2.5f,
                1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, kCad2DPreviewColorABGR,
                &out->lines, &lay);
            if (!lay.text.empty()) {
                AppendTextGeometry(lay.x, lay.y, 3.5f, 0.0f, kCad2DPreviewColorABGR,
                    0, lay.justification, 0.0f, 0.0f, lay.text, out->textVertices, out->textIndices);
            }
        }
    }
    else if ((s.filletMode.load(std::memory_order_acquire) || s.chamferMode.load(std::memory_order_acquire)) &&
             s.filletChamferFirstLineId != 0 && tab.storageObjectsMutex) {
        const bool isFillet = s.filletMode.load(std::memory_order_acquire);
        const Cad2DViewState& view = Cad2DInputView(tab);
        const double zoom = (std::max)((double)view.zoomPixelsPerCU.load(std::memory_order_acquire),
            (double)kCad2DZoomMinPixelsPerCU);
        FilletChamferResult fc{};
        {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            const uint64_t hitId = PickLine2DNearLocked(tab, container, xCU, yCU, 10.0 / zoom);
            if (hitId != 0 && hitId != s.filletChamferFirstLineId) {
                ResolvedObject r1 = FindGeometryObject2D(tab, s.filletChamferFirstLineId);
                ResolvedObject r2 = FindGeometryObject2D(tab, hitId);
                if (r1 && !r1.object->isDeleted && r1.objectType == VishwakarmaStorage::ObjectType::Line2D &&
                    r2 && !r2.object->isDeleted && r2.objectType == VishwakarmaStorage::ObjectType::Line2D) {
                    const double p1 = isFillet ? s.filletRadiusCU.load(std::memory_order_acquire)
                                               : s.chamferDist1CU.load(std::memory_order_acquire);
                    const double p2 = isFillet ? 0.0 : s.chamferDist2CU.load(std::memory_order_acquire);
                    fc = ComputeFilletOrChamferGeometry(
                        *static_cast<const Cad2DLineRecordCPU*>(r1.object),
                        s.filletChamferFirstClickXCU, s.filletChamferFirstClickYCU,
                        *static_cast<const Cad2DLineRecordCPU*>(r2.object),
                        xCU, yCU, isFillet, p1, p2);
                }
            }
        }
        if (fc.valid) {
            out->lines.push_back(MakePreviewLineGpu(fc.l1x1, fc.l1y1, fc.l1x2, fc.l1y2));
            out->lines.push_back(MakePreviewLineGpu(fc.l2x1, fc.l2y1, fc.l2x2, fc.l2y2));
            if (fc.createEntity) {
                if (isFillet) {
                    out->curves.push_back(ToGpuArcRecord(fc.arcCX, fc.arcCY, fc.arcR, fc.arcR, 0.0,
                        fc.arcStartX, fc.arcStartY, fc.arcEndX, fc.arcEndY,
                        1.5f, Cad2DPrintThicknessMode::ScreenPixel, kCad2DPreviewColorABGR));
                } else {
                    out->lines.push_back(MakePreviewLineGpu(fc.chX1, fc.chY1, fc.chX2, fc.chY2));
                }
            }
        }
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
    else if (s.stretchMode.load(std::memory_order_acquire)) {
        AppendStretchPreview(tab, s, xCU, yCU, *out);
    }
    else if (s.nurbsCreationMode.load(std::memory_order_acquire)) {
        std::vector<Cad2DDouble2> pts;
        {
            std::lock_guard<std::mutex> lock(s.toolDraftMutex);
            pts = s.nurbsCreationPoints;
        }
        pts.push_back({ xCU, yCU });
        for (size_t i = 1; i < pts.size(); ++i) {
            out->lines.push_back(ToGpuLineRecord(pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y,
                1.0f, Cad2DPrintThicknessMode::ScreenPixel, kCad2DPreviewColorABGR, Cad2DLineType::Dashed));
        }
        if (pts.size() >= 2) {
            const uint32_t deg = std::clamp(s.nurbsDegree.load(std::memory_order_acquire), 1u,
                (std::min<uint32_t>)(5u, static_cast<uint32_t>(pts.size() - 1)));
            std::vector<Cad2DNurbsControlPoint> cps;
            std::vector<double> knots;
            bool ok = false;
            if (s.nurbsMethod.load(std::memory_order_acquire) == 1u && pts.size() >= deg + 1) {
                ok = FitNurbsFromPoints(pts, deg, false, cps, knots);
            }
            if (!ok) {
                cps.reserve(pts.size());
                for (const auto& p : pts) cps.push_back({ p.x, p.y, 1.0 });
                BuildCanonicalNurbsKnots(static_cast<uint32_t>(cps.size()), deg, false, knots);
            }
            AppendNurbsLineRecords(cps.data(), static_cast<uint32_t>(cps.size()),
                knots.data(), static_cast<uint32_t>(knots.size()), deg, false,
                1.5f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid,
                kCad2DPreviewColorABGR, out->lines);
        }
    }
    else if (s.hatchCreationMode.load(std::memory_order_acquire)) {
        if (s.hatchInputMode.load(std::memory_order_acquire) == 0u && tab.storageObjectsMutex) {
            std::vector<uint64_t> boundaryIds;
            {
                std::lock_guard<std::mutex> lock(s.toolDraftMutex);
                boundaryIds = s.hatchBoundaryIds;
            }
            if (!boundaryIds.empty()) {
                std::vector<std::vector<Cad2DPoint2D>> loops;
                {
                    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
                    for (uint64_t id : boundaryIds) {
                        ResolvedObject res = FindGeometryObject2D(tab, id);
                        if (!res || !res.object || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
                        std::vector<Cad2DPoint2D> lp;
                        if (ExtractClosedLoopFromEntity(res, lp) && lp.size() >= 3) {
                            loops.push_back(std::move(lp));
                        }
                    }
                }
                if (!loops.empty()) {
                    const uint32_t patRaw = std::clamp(s.hatchPattern.load(std::memory_order_acquire), 0u, 7u);
                    const auto pat = static_cast<Cad2DHatchPattern>(patRaw);
                    const uint32_t col = Cad2DColorToABGR8(MakeHatchColorRGBA12(patRaw,
                        s.hatchOpacityPct.load(std::memory_order_acquire)));
                    double minX = DBL_MAX, minY = DBL_MAX;
                    for (const auto& lp : loops) for (const auto& p : lp) {
                        minX = (std::min)(minX, p.x); minY = (std::min)(minY, p.y);
                    }
                    AppendHatchFillRecords(loops, pat,
                        static_cast<float>((std::max)(0.05, s.hatchScale.load(std::memory_order_acquire))),
                        static_cast<float>(s.hatchAngleDeg.load(std::memory_order_acquire)),
                        (minX < DBL_MAX * 0.5) ? minX : 0.0,
                        (minY < DBL_MAX * 0.5) ? minY : 0.0,
                        1.0f, Cad2DPrintThicknessMode::ScreenPixel, col, out->fills);
                }
            }
        }
    }
    else if (s.grid2DCreationMode.load(std::memory_order_acquire)) {
        std::string xsStr, ysStr, xlStr, ylStr;
        {
            std::lock_guard<std::mutex> lock(s.toolDraftMutex);
            xsStr = s.grid2DXSpacingsDraft;
            ysStr = s.grid2DYSpacingsDraft;
            xlStr = s.grid2DXLabelsDraft;
            ylStr = s.grid2DYLabelsDraft;
        }
        auto parseSp = [](const std::string& str, std::vector<double>& outSp, const std::vector<double>& fallback) {
            outSp.clear();
            size_t pos = 0;
            while (pos < str.size()) {
                while (pos < str.size() && (str[pos] == ' ' || str[pos] == ',' || str[pos] == ';')) ++pos;
                if (pos >= str.size()) break;
                size_t end = pos;
                while (end < str.size() && str[end] != ',' && str[end] != ';') ++end;
                std::string tok = str.substr(pos, end - pos);
                pos = end;
                const size_t star = tok.find('*');
                if (star != std::string::npos) {
                    int rep = std::clamp(std::atoi(tok.substr(0, star).c_str()), 1, 200);
                    double val = std::strtod(tok.substr(star + 1).c_str(), nullptr);
                    if (std::isfinite(val) && val > 1.0e-3) for (int k = 0; k < rep && outSp.size() < 200; ++k) outSp.push_back(val);
                } else {
                    double val = std::strtod(tok.c_str(), nullptr);
                    if (std::isfinite(val) && val > 1.0e-3 && outSp.size() < 200) outSp.push_back(val);
                }
            }
            if (outSp.empty()) outSp = fallback;
        };
        std::vector<double> xSp, ySp;
        parseSp(xsStr, xSp, { 5000.0, 5000.0, 6000.0 });
        parseSp(ysStr, ySp, { 5000.0, 5000.0 });
        const float th = static_cast<float>((std::max)(1.0, s.grid2DTextHeightCU.load(std::memory_order_acquire)));
        std::vector<Dimension2DTextLayout> labels;
        BuildGrid2DGeometry(xCU, yCU, 0.0,
            xSp.data(), static_cast<uint32_t>(xSp.size()),
            ySp.data(), static_cast<uint32_t>(ySp.size()),
            xlStr, ylStr,
            static_cast<float>((std::max)(1.0, s.grid2DBubbleRadiusCU.load(std::memory_order_acquire))),
            static_cast<float>((std::max)(0.0, s.grid2DExtensionCU.load(std::memory_order_acquire))),
            th,
            static_cast<uint8_t>(s.grid2DBubbleSides.load(std::memory_order_acquire) & 0x0Fu),
            1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Center,
            kCad2DPreviewColorABGR, &out->lines, &labels);
        for (const auto& lay : labels) {
            if (!lay.text.empty()) {
                AppendTextGeometry(lay.x, lay.y, th, lay.rotationRadians, kCad2DPreviewColorABGR,
                    0, lay.justification, 0.0f, 0.0f, lay.text, out->textVertices, out->textIndices);
            }
        }
    }
    else if (s.revCloudCreationMode.load(std::memory_order_acquire)) {
        const uint32_t mode = s.revCloudInputMode.load(std::memory_order_acquire);
        std::vector<Cad2DPoint2D> pts;
        bool isClosed = s.revCloudClosed.load(std::memory_order_acquire);
        if (mode == 0u) {
            if (s.revCloudHasFirstCorner.load(std::memory_order_acquire)) {
                const double x0 = s.revCloudFirstXCU.load(std::memory_order_acquire);
                const double y0 = s.revCloudFirstYCU.load(std::memory_order_acquire);
                if (std::abs(xCU - x0) > 1.0e-3 && std::abs(yCU - y0) > 1.0e-3) {
                    const double minX = (std::min)(x0, xCU), maxX = (std::max)(x0, xCU);
                    const double minY = (std::min)(y0, yCU), maxY = (std::max)(y0, yCU);
                    pts = { { minX, minY }, { maxX, minY }, { maxX, maxY }, { minX, maxY } };
                    isClosed = true;
                }
            }
        } else {
            std::lock_guard<std::mutex> lock(s.toolDraftMutex);
            pts.reserve(s.revCloudPoints.size() + 1);
            for (const auto& p : s.revCloudPoints) pts.push_back({ p.x, p.y });
            if (mode == 1u) pts.push_back({ xCU, yCU });
        }
        if (pts.size() >= 2) {
            BuildRevCloud2DArcs(pts.data(), static_cast<uint32_t>(pts.size()),
                static_cast<float>((std::max)(0.5, s.revCloudArcLengthCU.load(std::memory_order_acquire))),
                0.5f, isClosed && pts.size() >= 3,
                s.revCloudInvertBulge.load(std::memory_order_acquire),
                1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid,
                kCad2DPreviewColorABGR, out->curves);
        }
    }
    else if (s.paragraphCreationMode.load(std::memory_order_acquire)) {
        if (s.paragraphCreationStep.load(std::memory_order_acquire) == 1u) {
            const double ax = s.paragraphAnchorXCU.load(std::memory_order_acquire);
            const double ay = s.paragraphAnchorYCU.load(std::memory_order_acquire);
            const double x0 = (std::min)(ax, xCU);
            const double w = (std::max)(10.0, std::abs(xCU - ax));
            const double h = (std::max)(4.0, s.paragraphTextHeightCU.load(std::memory_order_acquire) * 2.5);
            out->lines.push_back(ToGpuLineRecord(x0, ay, x0 + w, ay, 1.0f, Cad2DPrintThicknessMode::ScreenPixel, kCad2DPreviewColorABGR, Cad2DLineType::Dashed));
            out->lines.push_back(ToGpuLineRecord(x0, ay - h, x0 + w, ay - h, 1.0f, Cad2DPrintThicknessMode::ScreenPixel, kCad2DPreviewColorABGR, Cad2DLineType::Dashed));
            out->lines.push_back(ToGpuLineRecord(x0, ay, x0, ay - h, 1.0f, Cad2DPrintThicknessMode::ScreenPixel, kCad2DPreviewColorABGR, Cad2DLineType::Dashed));
            out->lines.push_back(ToGpuLineRecord(x0 + w, ay, x0 + w, ay - h, 1.0f, Cad2DPrintThicknessMode::ScreenPixel, kCad2DPreviewColorABGR, Cad2DLineType::Dashed));
        }
    }
    else if (s.tableCreationMode.load(std::memory_order_acquire)) {
        const uint16_t rows = static_cast<uint16_t>(std::clamp(s.tableRows.load(std::memory_order_acquire), 1u, 200u));
        const uint16_t cols = static_cast<uint16_t>(std::clamp(s.tableCols.load(std::memory_order_acquire), 1u, 64u));
        const double cw = (std::max)(1.0, s.tableColWidthCU.load(std::memory_order_acquire));
        const double rh = (std::max)(1.0, s.tableRowHeightCU.load(std::memory_order_acquire));
        const uint32_t hdr = (std::min<uint32_t>)(s.tableHeaderRows.load(std::memory_order_acquire), rows);
        const double totalW = cw * cols;
        const double totalH = rh * rows;
        for (uint16_t c = 0; c <= cols; ++c) {
            const double gx = xCU + cw * c;
            out->lines.push_back(MakePreviewLineGpu(gx, yCU, gx, yCU - totalH));
        }
        for (uint16_t r = 0; r <= rows; ++r) {
            const double gy = yCU - rh * r;
            out->lines.push_back(MakePreviewLineGpu(xCU, gy, xCU + totalW, gy));
        }
        if (hdr > 0 && hdr < rows) {
            const double gy = yCU - rh * hdr + (std::min)(0.6, rh * 0.1);
            out->lines.push_back(MakePreviewLineGpu(xCU, gy, xCU + totalW, gy));
        }
    }
    else if (s.arrayMode.load(std::memory_order_acquire) && tab.storageObjectsMutex && !s.arraySourceIds.empty()) {
        const auto kind = static_cast<Cad2DArrayKind>(s.arrayKind.load(std::memory_order_acquire) == 1u ? 1 : 0);
        const double polarCX = s.arrayPolarHasCenter.load(std::memory_order_acquire)
            ? s.arrayPolarCenterXCU.load(std::memory_order_acquire) : xCU;
        const double polarCY = s.arrayPolarHasCenter.load(std::memory_order_acquire)
            ? s.arrayPolarCenterYCU.load(std::memory_order_acquire) : yCU;
        std::vector<Cad2DTransformParams> transforms;
        BuildArray2DTransforms(kind,
            s.arrayRows.load(std::memory_order_acquire),
            s.arrayCols.load(std::memory_order_acquire),
            s.arraySpacingXCU.load(std::memory_order_acquire),
            s.arraySpacingYCU.load(std::memory_order_acquire),
            s.arrayAngleDeg.load(std::memory_order_acquire),
            s.arrayPolarCount.load(std::memory_order_acquire),
            polarCX, polarCY,
            s.arrayPolarTotalAngleDeg.load(std::memory_order_acquire),
            s.arrayPolarStepAngleDeg.load(std::memory_order_acquire),
            s.arrayPolarUseStepAngle.load(std::memory_order_acquire),
            s.arrayPolarRotateItems.load(std::memory_order_acquire),
            s.arraySourceCentroidXCU, s.arraySourceCentroidYCU,
            transforms);
        if (transforms.size() > 1) {
            std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
            std::vector<ResolvedObject> sources;
            sources.reserve(s.arraySourceIds.size());
            for (uint64_t id : s.arraySourceIds) {
                ResolvedObject res = FindGeometryObject2D(tab, id);
                if (res && res.object && !res.object->isDeleted && res.object->memoryIDContainer == container) {
                    sources.push_back(res);
                }
            }
            for (size_t ti = 1; ti < transforms.size(); ++ti) {
                for (const ResolvedObject& res : sources) {
                    AppendTransformedObjectPreview(tab, container, res, transforms[ti], *out);
                }
            }
        }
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
            {
                const uint16_t li = LayerIndexOfObject(entry.objectType, entry.object);
                if (IsObjectLayerHiddenLocked(tab, entry.object, li) ||
                    IsObjectLayerLockedLocked(tab, entry.object, li)) {
                    continue;
                }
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
                if (r.isClosed && cnt >= 3) {
                    consider(DistPointToSegment(xCU, yCU, pts[cnt - 1].x, pts[cnt - 1].y,
                        pts[0].x, pts[0].y), r.memoryID, r.memoryIDGenerator);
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
                if (!r.IsValidGeometry()) break;
                Cad2DDouble2 corners[4]{};
                ComputeRectangle2DCorners(r, corners);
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
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(entry.object);
                std::vector<Cad2DLineGPURecord> segs;
                Dimension2DTextLayout lay{};
                BuildDimension2DGeometry(r.kind, r.p1X, r.p1Y, r.p2X, r.p2Y, r.dimLineX, r.dimLineY,
                    r.textHeightCU, r.arrowSizeCU, r.textOverride.view(),
                    r.printThickness, r.printThicknessMode, r.lineType, 0xFF000000u, &segs, &lay);
                for (const auto& sg : segs) {
                    consider(DistPointToSegment(xCU, yCU, sg.x1, sg.y1, sg.x2, sg.y2), r.memoryID, r.memoryIDGenerator);
                }
                if (!lay.text.empty()) {
                    const double hw = static_cast<double>(lay.text.size()) * r.textHeightCU * 0.3;
                    const double hh = static_cast<double>(r.textHeightCU) * 0.6;
                    if (std::abs(xCU - lay.x) <= hw + tolCU && std::abs(yCU - lay.y) <= hh + tolCU) {
                        consider(0.0, r.memoryID, r.memoryIDGenerator);
                    }
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(entry.object);
                std::vector<Cad2DLineGPURecord> segs;
                Dimension2DTextLayout lay{};
                BuildLeader2DGeometry(r.points.data(), r.points.count(), r.text.view(),
                    r.textHeightCU, r.arrowSizeCU,
                    r.printThickness, r.printThicknessMode, r.lineType, 0xFF000000u, &segs, &lay);
                for (const auto& sg : segs) {
                    consider(DistPointToSegment(xCU, yCU, sg.x1, sg.y1, sg.x2, sg.y2), r.memoryID, r.memoryIDGenerator);
                }
                if (!lay.text.empty()) {
                    const double hw = static_cast<double>(lay.text.size()) * r.textHeightCU * 0.3;
                    const double hh = static_cast<double>(r.textHeightCU) * 0.6;
                    if (std::abs(xCU - lay.x) <= hw + tolCU && std::abs(yCU - lay.y) <= hh + tolCU) {
                        consider(0.0, r.memoryID, r.memoryIDGenerator);
                    }
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Hatch2D: {
                const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(entry.object);
                std::vector<std::vector<Cad2DPoint2D>> loops;
                r.loops.unpack(loops);
                int inside = 0;
                for (const auto& lp : loops) {
                    if (PointInPolygon2D(xCU, yCU, lp)) ++inside;
                    for (size_t i = 0; i < lp.size(); ++i) {
                        consider(DistPointToSegment(xCU, yCU, lp[i].x, lp[i].y, lp[(i + 1) % lp.size()].x, lp[(i + 1) % lp.size()].y), r.memoryID, r.memoryIDGenerator);
                    }
                }
                // Interior hits lose to strokes/points/text right on top of the fill.
                if (inside & 1) consider(tolCU * 0.99, r.memoryID, r.memoryIDGenerator);
                break;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(entry.object);
                std::vector<Cad2DPoint2D> pts;
                FlattenNurbs2D(r.controlPoints.data(), r.controlPoints.count(), r.knots.data(), r.knots.count(),
                    r.degree, r.isClosed != 0, pts);
                for (size_t i = 1; i < pts.size(); ++i) {
                    consider(DistPointToSegment(xCU, yCU, pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y), r.memoryID, r.memoryIDGenerator);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Grid2D: {
                const auto& r = *static_cast<const Cad2DGridRecordCPU*>(entry.object);
                std::vector<Cad2DLineGPURecord> segs;
                BuildGrid2DGeometry(r.originX, r.originY, r.rotationRadians,
                    r.xSpacings.data(), r.xSpacings.count(), r.ySpacings.data(), r.ySpacings.count(),
                    r.xLabels.view(), r.yLabels.view(),
                    r.bubbleRadiusCU, r.extensionCU, r.textHeightCU, r.bubbleSides,
                    r.printThickness, r.printThicknessMode, r.lineType, 0xFF000000u, &segs, nullptr);
                for (const auto& sg : segs) consider(DistPointToSegment(xCU, yCU, sg.x1, sg.y1, sg.x2, sg.y2), r.memoryID, r.memoryIDGenerator);
                break;
            }
            case VishwakarmaStorage::ObjectType::RevCloud2D: {
                const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(entry.object);
                std::vector<Cad2DCurveGPURecord> arcs;
                BuildRevCloud2DArcs(r.points.data(), r.points.count(), r.arcLengthCU, r.bulgeRatio,
                    r.isClosed != 0, r.invertBulge != 0, r.printThickness, r.printThicknessMode, r.lineType, 0xFF000000u, arcs);
                for (const auto& ac : arcs) {
                    const double d = std::abs(std::hypot(xCU - ac.centerX, yCU - ac.centerY) - ac.radiusX);
                    if (d < tolCU) {
                        const double a0 = std::atan2(ac.startY - ac.centerY, ac.startX - ac.centerX);
                        const double a1 = std::atan2(ac.endY - ac.centerY, ac.endX - ac.centerX);
                        const double ap = std::atan2(yCU - ac.centerY, xCU - ac.centerX);
                        double sweep = a1 - a0; if (sweep <= 0.0) sweep += 2.0 * 3.14159265358979323846;
                        double rel = ap - a0; if (rel < 0.0) rel += 2.0 * 3.14159265358979323846;
                        if (rel <= sweep + 0.05) consider(d, r.memoryID, r.memoryIDGenerator);
                    }
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Table2D: {
                const auto& r = *static_cast<const Cad2DTableRecordCPU*>(entry.object);
                std::vector<Cad2DLineGPURecord> segs;
                BuildTable2DGeometry(r, r.printThickness, r.printThicknessMode, r.lineType, 0xFF000000u, &segs, nullptr);
                for (const auto& sg : segs) consider(DistPointToSegment(xCU, yCU, sg.x1, sg.y1, sg.x2, sg.y2), r.memoryID, r.memoryIDGenerator);
                break;
            }
            case VishwakarmaStorage::ObjectType::Paragraph2D: {
                const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(entry.object);
                MultilineTextBounds b = WrapMultilineText2D(r.text.view(), r.textHeightCU, r.boxWidthCU);
                const float ls = (std::max)(0.8f, r.lineSpacingFactor);
                const double lineStep = static_cast<double>(r.textHeightCU) * static_cast<double>(ls);
                const double bh = b.lines.empty() ? r.textHeightCU : (static_cast<double>(r.textHeightCU) + static_cast<double>(b.lines.size() - 1) * lineStep);
                const double c = std::cos(-r.rotationRadians), sn = std::sin(-r.rotationRadians);
                const double dx = xCU - r.x, dy = yCU - r.y;
                const double lx = dx * c - dy * sn, ly = dx * sn + dy * c;
                if (lx >= -tolCU && lx <= b.widthCU + tolCU && ly >= -bh - tolCU && ly <= tolCU) {
                    consider(0.0, r.memoryID, r.memoryIDGenerator);
                }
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
                if (r.isClosed && cnt >= 3 &&
                    SegmentIntersectsBox2D(pts[cnt - 1].x, pts[cnt - 1].y, pts[0].x, pts[0].y, box)) {
                    return true;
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
                if (!r.IsValidGeometry()) return false;
                Cad2DDouble2 corners[4]{};
                ComputeRectangle2DCorners(r, corners);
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
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(entry.object);
                std::vector<Cad2DLineGPURecord> segs;
                BuildDimension2DGeometry(r.kind, r.p1X, r.p1Y, r.p2X, r.p2Y, r.dimLineX, r.dimLineY,
                    r.textHeightCU, r.arrowSizeCU, r.textOverride.view(),
                    r.printThickness, r.printThicknessMode, r.lineType, 0xFF000000u, &segs, nullptr);
                if (segs.empty()) return false;
                bool allIn = true, anyHit = false;
                for (const auto& sg : segs) {
                    const bool p0In = sg.x1 >= box.minX && sg.x1 <= box.maxX && sg.y1 >= box.minY && sg.y1 <= box.maxY;
                    const bool p1In = sg.x2 >= box.minX && sg.x2 <= box.maxX && sg.y2 >= box.minY && sg.y2 <= box.maxY;
                    if (!p0In || !p1In) allIn = false;
                    if (p0In || p1In || DistPointToSegment((box.minX + box.maxX) * 0.5, (box.minY + box.maxY) * 0.5,
                        sg.x1, sg.y1, sg.x2, sg.y2) <= std::hypot(box.maxX - box.minX, box.maxY - box.minY) * 0.5) {
                        anyHit = true;
                    }
                }
                return isCrossing ? anyHit : allIn;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                const uint32_t cnt = r.points.count();
                if (cnt < 2) return false;
                bool allIn = true, anyHit = false;
                for (uint32_t i = 0; i < cnt; ++i) {
                    const bool in = pts[i].x >= box.minX && pts[i].x <= box.maxX && pts[i].y >= box.minY && pts[i].y <= box.maxY;
                    if (!in) allIn = false;
                    if (in) anyHit = true;
                }
                return isCrossing ? anyHit : allIn;
            }
            case VishwakarmaStorage::ObjectType::Hatch2D: {
                const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(entry.object);
                std::vector<std::vector<Cad2DPoint2D>> loops;
                r.loops.unpack(loops);
                if (loops.empty()) return false;
                bool allIn = true, anyHit = false;
                for (const auto& p : loops[0]) {
                    const bool in = p.x >= box.minX && p.x <= box.maxX && p.y >= box.minY && p.y <= box.maxY;
                    if (!in) allIn = false;
                    if (in) anyHit = true;
                }
                return isCrossing ? anyHit : allIn;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(entry.object);
                std::vector<Cad2DPoint2D> pts;
                FlattenNurbs2D(r.controlPoints.data(), r.controlPoints.count(), r.knots.data(), r.knots.count(),
                    r.degree, r.isClosed != 0, pts);
                if (pts.empty()) return false;
                bool allIn = true, anyHit = false;
                for (const auto& p : pts) {
                    const bool in = p.x >= box.minX && p.x <= box.maxX && p.y >= box.minY && p.y <= box.maxY;
                    if (!in) allIn = false;
                    if (in) anyHit = true;
                }
                return isCrossing ? anyHit : allIn;
            }
            case VishwakarmaStorage::ObjectType::RevCloud2D: {
                const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                if (!pts || r.points.count() < 2) return false;
                bool allIn = true, anyHit = false;
                for (uint32_t i = 0; i < r.points.count(); ++i) {
                    const bool in = pts[i].x >= box.minX && pts[i].x <= box.maxX && pts[i].y >= box.minY && pts[i].y <= box.maxY;
                    if (!in) allIn = false;
                    if (in) anyHit = true;
                }
                return isCrossing ? anyHit : allIn;
            }
            case VishwakarmaStorage::ObjectType::Grid2D: {
                const auto& r = *static_cast<const Cad2DGridRecordCPU*>(entry.object);
                const bool in = r.originX >= box.minX && r.originX <= box.maxX && r.originY >= box.minY && r.originY <= box.maxY;
                return isCrossing ? in : in;
            }
            case VishwakarmaStorage::ObjectType::Table2D: {
                const auto& r = *static_cast<const Cad2DTableRecordCPU*>(entry.object);
                const bool in = r.x >= box.minX && r.x <= box.maxX && r.y >= box.minY && r.y <= box.maxY;
                return in;
            }
            case VishwakarmaStorage::ObjectType::Paragraph2D: {
                const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(entry.object);
                const bool in = r.x >= box.minX && r.x <= box.maxX && r.y >= box.minY && r.y <= box.maxY;
                return in;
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
            {
                const uint16_t li = LayerIndexOfObject(entry.objectType, entry.object);
                if (IsObjectLayerHiddenLocked(tab, entry.object, li) ||
                    IsObjectLayerLockedLocked(tab, entry.object, li)) {
                    continue;
                }
            }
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
            if (r.isClosed && cnt >= 3) {
                out.segments.push_back({ pts[cnt - 1].x, pts[cnt - 1].y, pts[0].x, pts[0].y, r.memoryID });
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
            if (!r.IsValidGeometry()) break;
            Cad2DDouble2 c[4]{};
            ComputeRectangle2DCorners(r, c);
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
        case VishwakarmaStorage::ObjectType::Nurbs2D: {
            const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(entry.object);
            std::vector<Cad2DPoint2D> pts;
            FlattenNurbs2D(r.controlPoints.data(), r.controlPoints.count(), r.knots.data(), r.knots.count(),
                r.degree, r.isClosed != 0, pts);
            for (size_t i = 1; i < pts.size(); ++i) {
                out.segments.push_back({ pts[i - 1].x, pts[i - 1].y, pts[i].x, pts[i].y, r.memoryID });
            }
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
            if (forExtend && r.isClosed) break;
            const Cad2DPoint2D* pts = r.points.data();
            const uint32_t cnt = r.points.count();
            const uint32_t segCount = (r.isClosed && cnt >= 3) ? cnt : (cnt >= 2 ? cnt - 1 : 0);
            for (uint32_t i = 0; i < segCount; ++i) {
                const uint32_t j = (i + 1) % cnt;
                const double d = DistPointToSegment(xCU, yCU, pts[i].x, pts[i].y, pts[j].x, pts[j].y);
                if (d < bestDist) { bestDist = d; out = { entry.objectType, entry.object, i }; }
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
            if (!r.IsValidGeometry()) break;
            Cad2DDouble2 c[4]{};
            ComputeRectangle2DCorners(r, c);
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
        const uint32_t cnt = r.points.count();
        const uint32_t segCount = (r.isClosed && cnt >= 3) ? cnt : (cnt >= 2 ? cnt - 1 : 0);
        if (target.segIndex < segCount) {
            const uint32_t nextIdx = (target.segIndex + 1) % cnt;
            previewSeg({ pts[target.segIndex].x, pts[target.segIndex].y,
                         pts[nextIdx].x, pts[nextIdx].y, r.memoryID });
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
        ComputeRectangle2DCorners(r, c);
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
        if (r.isClosed) break;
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
            float lw, Cad2DLineWeightMode lwm, uint64_t col,
            Cad2DLineType lt, uint16_t li, uint32_t pm) {
            if (std::hypot(x2 - x1, y2 - y1) <= 1.0e-7) return;
            auto* l = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
            l->memoryIDContainer = container;
            l->x1 = x1; l->y1 = y1; l->x2 = x2; l->y2 = y2;
            l->printThickness = lw; l->printThicknessMode = lwm; l->colorRGBA12 = col;
            l->lineType = lt; l->layerIndex = li; l->propertyMode = pm;
            l->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
            tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Line2D, l->memoryID, l });
            tab.allIDsInThisTab.push_back(l->memoryID);
            RecordObjectChange(tab, l->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Line2D);
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Line2D, l, false, cmd)) {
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
            if (BuildGpuCommandFor2DObject(tab, target.type, target.obj, true, cmd)) {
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
            const float lw = r->printThickness; const Cad2DLineWeightMode lwm = r->printThicknessMode; const uint64_t col = r->colorRGBA12;
            const Cad2DLineType lt = r->lineType; const uint16_t li = r->layerIndex; const uint32_t pm = r->propertyMode;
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
                pushNewLine(x1 + tHi * dx, y1 + tHi * dy, x2, y2, lw, lwm, col, lt, li, pm);
            }
            TransactionCommit(tab);
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            auto* r = static_cast<Cad2DPolylineRecordCPU*>(target.obj);
            const uint32_t cnt = r->points.count();
            const bool wasClosed = r->isClosed != 0 && cnt >= 3;
            const uint32_t segCount = wasClosed ? cnt : (cnt >= 2 ? cnt - 1 : 0);
            if (target.segIndex >= segCount) return;
            std::vector<Cad2DPoint2D> pts(r->points.data(), r->points.data() + cnt);
            const uint32_t si = target.segIndex;
            const uint32_t sj = (si + 1) % cnt;
            const Cad2DSnapSegment seg{ pts[si].x, pts[si].y, pts[sj].x, pts[sj].y, r->memoryID };
            double tLo = 0.0, tHi = 1.0;
            if (!BracketSegmentTrim(seg, xCU, yCU, bounds, tLo, tHi)) return;
            const double dx = seg.bx - seg.ax, dy = seg.by - seg.ay;

            if (wasClosed) {
                std::vector<Cad2DPoint2D> openedPts;
                openedPts.reserve(cnt + 2);
                if (tHi < 1.0 - 1.0e-6) openedPts.push_back({ seg.ax + tHi * dx, seg.ay + tHi * dy });
                for (uint32_t k = 1; k <= cnt; ++k) {
                    openedPts.push_back(pts[(si + k) % cnt]);
                }
                if (tLo > 1.0e-6) openedPts.push_back({ seg.ax + tLo * dx, seg.ay + tLo * dy });

                TransactionBegin(tab, Commands::EDIT_TRIM, TransactionKind::UserEdit);
                if (openedPts.size() >= 2) {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                    r->isClosed = 0;
                    r->setPoints(openedPts);
                    updateTarget();
                } else {
                    hideTarget();
                }
                TransactionCommit(tab);
                break;
            }

            std::vector<Cad2DPoint2D> leftPts(pts.begin(), pts.begin() + si + 1);
            if (tLo > 1.0e-6) leftPts.push_back({ seg.ax + tLo * dx, seg.ay + tLo * dy });
            std::vector<Cad2DPoint2D> rightPts;
            if (tHi < 1.0 - 1.0e-6) rightPts.push_back({ seg.ax + tHi * dx, seg.ay + tHi * dy });
            rightPts.insert(rightPts.end(), pts.begin() + si + 1, pts.end());

            const float lw = r->printThickness; const Cad2DLineWeightMode lwm = r->printThicknessMode; const uint64_t col = r->colorRGBA12;
            const Cad2DLineType lt = r->lineType; const uint16_t li = r->layerIndex; const uint32_t pm = r->propertyMode;
            const uint16_t sv = r->schemaVersion;
            TransactionBegin(tab, Commands::EDIT_TRIM, TransactionKind::UserEdit);
            if (leftPts.size() >= 2 && rightPts.size() >= 2) {
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, target.type);
                r->setPoints(leftPts);
                updateTarget();
                auto* np = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
                np->memoryIDContainer = container;
                np->setPoints(rightPts);
                np->printThickness = lw; np->printThicknessMode = lwm; np->colorRGBA12 = col;
                np->lineType = lt; np->layerIndex = li; np->propertyMode = pm; np->schemaVersion = sv;
                tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Polyline2D, np->memoryID, np });
                tab.allIDsInThisTab.push_back(np->memoryID);
                RecordObjectChange(tab, np->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Polyline2D);
                CommandToCopyThread2D cmd{};
                if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Polyline2D, np, false, cmd)) {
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
            float lw = 1.0f; Cad2DLineWeightMode lwm = Cad2DLineWeightMode::ScreenPixel; uint64_t col = kCad2DDefaultColorRGBA12;
            Cad2DLineType lt = Cad2DLineType::Solid; uint16_t li = 0; uint32_t pm = 0;
            if (target.type == VishwakarmaStorage::ObjectType::Polygon2D) {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(target.obj);
                const uint32_t n = ClampedPolygonLineSegmentCount(r.lineSegmentCount);
                const double step = 360.0 / static_cast<double>(n);
                corners.resize(n);
                for (uint32_t i = 0; i < n; ++i) {
                    const double a = (r.rotationDegrees + step * i) * kDegreesToRadians;
                    corners[i] = { r.centerX + std::sin(a) * r.radius, r.centerY + std::cos(a) * r.radius };
                }
                lw = r.printThickness; lwm = r.printThicknessMode; col = r.colorRGBA12;
                lt = r.lineType; li = r.layerIndex; pm = r.propertyMode;
            } else {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(target.obj);
                corners.resize(4);
                ComputeRectangle2DCorners(r, corners.data());
                lw = r.printThickness; lwm = r.printThicknessMode; col = r.colorRGBA12;
                lt = r.lineType; li = r.layerIndex; pm = r.propertyMode;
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
                    if (tLo > 1.0e-6) pushNewLine(seg.ax, seg.ay, seg.ax + tLo * dx, seg.ay + tLo * dy, lw, lwm, col, lt, li, pm);
                    if (tHi < 1.0 - 1.0e-6) pushNewLine(seg.ax + tHi * dx, seg.ay + tHi * dy, seg.bx, seg.by, lw, lwm, col, lt, li, pm);
                } else {
                    const Cad2DDouble2& a = corners[i]; const Cad2DDouble2& b = corners[(i + 1) % n];
                    pushNewLine(a.x, a.y, b.x, b.y, lw, lwm, col, lt, li, pm);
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
            const float lw = r.printThickness; const Cad2DLineWeightMode lwm = r.printThicknessMode; const uint64_t col = r.colorRGBA12;
            const Cad2DLineType lt = r.lineType; const uint16_t li = r.layerIndex; const uint32_t pm = r.propertyMode;
            TransactionBegin(tab, Commands::EDIT_TRIM, TransactionKind::UserEdit);
            hideTarget();
            auto* arc = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
            arc->memoryIDContainer = container;
            arc->centerX = cx; arc->centerY = cy; arc->radiusX = rad; arc->radiusY = rad;
            arc->rotationRadians = 0.0;
            arc->startX = sx; arc->startY = sy; arc->endX = ex; arc->endY = ey;
            arc->printThickness = lw; arc->printThicknessMode = lwm; arc->colorRGBA12 = col;
            arc->lineType = lt; arc->layerIndex = li; arc->propertyMode = pm;
            arc->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
            tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Arc2D, arc->memoryID, arc });
            tab.allIDsInThisTab.push_back(arc->memoryID);
            RecordObjectChange(tab, arc->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Arc2D);
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Arc2D, arc, false, cmd)) {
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
            const float lw = r->printThickness; const Cad2DLineWeightMode lwm = r->printThicknessMode; const uint64_t col = r->colorRGBA12;
            const Cad2DLineType lt = r->lineType; const uint16_t li = r->layerIndex; const uint32_t pm = r->propertyMode;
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
                a2->printThickness = lw; a2->printThicknessMode = lwm; a2->colorRGBA12 = col;
                a2->lineType = lt; a2->layerIndex = li; a2->propertyMode = pm;
                a2->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
                tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Arc2D, a2->memoryID, a2 });
                tab.allIDsInThisTab.push_back(a2->memoryID);
                RecordObjectChange(tab, a2->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Arc2D);
                CommandToCopyThread2D cmd{};
                if (BuildGpuCommandFor2DObject(tab, VishwakarmaStorage::ObjectType::Arc2D, a2, false, cmd)) {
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
    bool needTextRebuild = false;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        Cad2DPickTarget target{};
        if (!FindNearestTrimTargetLocked(tab, container, xCU, yCU, tolCU, true, target)) return;
        Cad2DBoundarySet bounds;
        CollectTrimExtendBoundariesLocked(tab, s, container, target.obj->memoryID, bounds);

        auto updateTarget = [&]() {
            target.obj->dataVersion++;
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, target.type, target.obj, true, cmd)) {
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
            if (r->isClosed) return;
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
bool PolylineOffsetSideFromPick(const std::vector<Cad2DPoint2D>& points, bool isClosed,
    double px, double py, double& outSign) {
    const size_t n = points.size();
    if (n < 2) return false;
    const size_t segCount = (isClosed && n >= 3) ? n : (n - 1);
    double bestDist = 0.0;
    size_t bestSegment = segCount; // Sentinel: no segment found yet.
    for (size_t i = 0; i < segCount; ++i) {
        const size_t j = (i + 1) % n;
        const double d = DistPointToSegment(px, py, points[i].x, points[i].y,
            points[j].x, points[j].y);
        if (bestSegment == segCount || d < bestDist) { bestDist = d; bestSegment = i; }
    }
    if (bestSegment == segCount) return false;
    const Cad2DPoint2D& a = points[bestSegment];
    const Cad2DPoint2D& b = points[(bestSegment + 1) % n];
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

// Offsets an open or closed polyline to one side (sign: +1 left of travel, -1 right) with miter joins.
// Returns false when a segment is degenerate.
bool OffsetPolylinePoints(const std::vector<Cad2DPoint2D>& points, bool isClosed,
    double distance, double sign, std::vector<Cad2DPoint2D>& outPoints) {
    const size_t n = points.size();
    if (n < 2) return false;
    const bool closedLoop = isClosed && n >= 3;
    const size_t segmentCount = closedLoop ? n : (n - 1);
    std::vector<Cad2DPoint2D> dirs(segmentCount);   // Unit segment directions.
    std::vector<Cad2DPoint2D> starts(segmentCount); // Offset segment start points.
    for (size_t i = 0; i < segmentCount; ++i) {
        const size_t j = (i + 1) % n;
        const double dx = points[j].x - points[i].x, dy = points[j].y - points[i].y;
        const double len = std::hypot(dx, dy);
        if (len <= 1.0e-12) return false;
        dirs[i] = { dx / len, dy / len };
        starts[i] = { points[i].x - dirs[i].y * sign * distance,
                      points[i].y + dirs[i].x * sign * distance };
    }

    auto miterJoin = [&](size_t prevSeg, size_t nextSeg) -> Cad2DPoint2D {
        const Cad2DPoint2D& d0 = dirs[prevSeg];
        const Cad2DPoint2D& d1 = dirs[nextSeg];
        const double cross = d0.x * d1.y - d0.y * d1.x;
        if (std::abs(cross) <= 1.0e-9) { // Nearly collinear: plain perpendicular offset.
            return starts[nextSeg];
        }
        const double wx = starts[nextSeg].x - starts[prevSeg].x;
        const double wy = starts[nextSeg].y - starts[prevSeg].y;
        const double t = (wx * d1.y - wy * d1.x) / cross;
        return { starts[prevSeg].x + d0.x * t, starts[prevSeg].y + d0.y * t };
    };

    outPoints.resize(n);
    if (closedLoop) {
        for (size_t j = 0; j < n; ++j) {
            outPoints[j] = miterJoin((j + n - 1) % n, j);
        }
    } else {
        outPoints.front() = starts.front();
        outPoints.back() = { points.back().x - dirs.back().y * sign * distance,
                             points.back().y + dirs.back().x * sign * distance };
        for (size_t j = 1; j < segmentCount; ++j) {
            outPoints[j] = miterJoin(j - 1, j);
        }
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
        std::vector<Cad2DPoint2D> cleaned = CleanPolylinePoints(r.points.data(), r.points.count());
        const bool closed = r.isClosed != 0 && cleaned.size() >= 3;
        if (closed && std::hypot(cleaned.back().x - cleaned.front().x,
            cleaned.back().y - cleaned.front().y) <= 1.0e-12) {
            cleaned.pop_back();
        }
        double sign = 0.0;
        if (!PolylineOffsetSideFromPick(cleaned, closed, tp.p2x, tp.p2y, sign)) return false;
        return OffsetPolylinePoints(cleaned, closed, tp.offsetDistance, sign, outPoints);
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
    double cx = 0.0, cy = 0.0, w = 0.0, h = 0.0;
    r.GetCenterAndSize(cx, cy, w, h);
    ocx = cx; ocy = cy; ow = w; oh = h; orot = r.rotationRadians;
    if (tp.kind == Cad2DTransformKind::Offset) {
        const double dx = tp.p2x - cx, dy = tp.p2y - cy;
        const double cr = std::cos(r.rotationRadians), sr = std::sin(r.rotationRadians);
        const double lx = std::abs(dx * cr + dy * sr);
        const double ly = std::abs(-dx * sr + dy * cr);
        const double grow = (lx > w * 0.5 || ly > h * 0.5) ? 1.0 : -1.0;
        ow = w + grow * 2.0 * tp.offsetDistance;
        oh = h + grow * 2.0 * tp.offsetDistance;
        return ow > 1.0e-6 && oh > 1.0e-6;
    }
    const Cad2DPoint2D c = tp.map.Map(cx, cy);
    ocx = c.x; ocy = c.y;
    if (tp.kind == Cad2DTransformKind::Rotate) {
        orot = r.rotationRadians + tp.rotationDeltaRadians;
    } else if (tp.kind == Cad2DTransformKind::Mirror) {
        orot = 2.0 * tp.mirrorLineAngleRadians - r.rotationRadians;
    } else if (tp.kind == Cad2DTransformKind::Scale) {
        ow = w * tp.scaleFactor;
        oh = h * tp.scaleFactor;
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
void AppendTransformedObjectPreview(const DATASETTAB& /*tab*/, uint64_t /*container*/,
    const ResolvedObject& res, const Cad2DTransformParams& tp, Cad2DPreviewGpu& out) {
    std::vector<Cad2DPoint2D> polyPts;
    switch (res.objectType) {
    case VishwakarmaStorage::ObjectType::Line2D: {
        const auto& r = *static_cast<const Cad2DLineRecordCPU*>(res.object);
        double x1, y1, x2, y2;
        if (TransformLineGeometry(r, tp, x1, y1, x2, y2)) {
            out.lines.push_back(ToGpuLineRecord(x1, y1, x2, y2,
                r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR));
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Polyline2D: {
        const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(res.object);
        if (TransformPolylineGeometry(r, tp, polyPts)) {
            AppendPolylineLineRecords(polyPts.data(), (uint32_t)polyPts.size(),
                r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR, out.lines,
                Cad2DLineType::Solid, r.isClosed != 0);
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Polygon2D: {
        const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
        double cx, cy, rad, rotDeg;
        if (TransformPolygonGeometry(r, tp, cx, cy, rad, rotDeg)) {
            AppendPolygonLineRecords(cx, cy, rad, r.lineSegmentCount, rotDeg,
                r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR, out.lines);
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Rectangle2D: {
        const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
        double cx, cy, w, h, rot;
        if (TransformRectangleGeometry(r, tp, cx, cy, w, h, rot)) {
            AppendRectangleLineRecords(cx, cy, w, h, rot,
                r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR, out.lines);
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
                r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR));
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Ellipse2D: {
        const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(res.object);
        double cx, cy, rx, ry, rot;
        if (TransformEllipseGeometry(r, tp, cx, cy, rx, ry, rot)) {
            out.curves.push_back(ToGpuEllipseRecord(cx, cy, rx, ry, rot,
                r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR));
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Arc2D: {
        const auto& r = *static_cast<const Cad2DArcRecordCPU*>(res.object);
        double cx, cy, rx, ry, rot, sx, sy, ex, ey;
        if (TransformArcGeometry(r, tp, cx, cy, rx, ry, rot, sx, sy, ex, ey)) {
            out.curves.push_back(ToGpuArcRecord(cx, cy, rx, ry, rot, sx, sy, ex, ey,
                r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR));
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
    case VishwakarmaStorage::ObjectType::Dimension2D: {
        const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(res.object);
        const Cad2DPoint2D p1 = tp.map.Map(r.p1X, r.p1Y);
        const Cad2DPoint2D p2 = tp.map.Map(r.p2X, r.p2Y);
        const Cad2DPoint2D dl = tp.map.Map(r.dimLineX, r.dimLineY);
        const float hScale = tp.kind == Cad2DTransformKind::Scale ? static_cast<float>(tp.scaleFactor) : 1.0f;
        Cad2DDimensionKind dk = r.kind;
        if (tp.kind == Cad2DTransformKind::Rotate &&
            (dk == Cad2DDimensionKind::LinearHorizontal || dk == Cad2DDimensionKind::LinearVertical)) {
            dk = Cad2DDimensionKind::Aligned;
        }
        Dimension2DTextLayout lay{};
        BuildDimension2DGeometry(dk, p1.x, p1.y, p2.x, p2.y, dl.x, dl.y,
            r.textHeightCU * hScale, r.arrowSizeCU * hScale, r.textOverride.view(),
            1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, kCad2DPreviewColorABGR,
            &out.lines, &lay);
        if (!lay.text.empty()) {
            AppendTextGeometry(lay.x, lay.y, r.textHeightCU * hScale, lay.rotationRadians, kCad2DPreviewColorABGR,
                0, lay.justification, 0.0f, 0.0f, lay.text, out.textVertices, out.textIndices);
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Leader2D: {
        const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(res.object);
        const uint32_t cnt = r.points.count();
        if (cnt >= 2) {
            const Cad2DPoint2D* pts = r.points.data();
            polyPts.resize(cnt);
            for (uint32_t i = 0; i < cnt; ++i) polyPts[i] = tp.map.Map(pts[i].x, pts[i].y);
            const float hScale = tp.kind == Cad2DTransformKind::Scale ? static_cast<float>(tp.scaleFactor) : 1.0f;
            Dimension2DTextLayout lay{};
            BuildLeader2DGeometry(polyPts.data(), cnt, r.text.view(),
                r.textHeightCU * hScale, r.arrowSizeCU * hScale,
                1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, kCad2DPreviewColorABGR,
                &out.lines, &lay);
            if (!lay.text.empty()) {
                AppendTextGeometry(lay.x, lay.y, r.textHeightCU * hScale, 0.0f, kCad2DPreviewColorABGR,
                    0, lay.justification, 0.0f, 0.0f, lay.text, out.textVertices, out.textIndices);
            }
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Hatch2D: {
        const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(res.object);
        if (tp.kind == Cad2DTransformKind::Offset) break;
        std::vector<std::vector<Cad2DPoint2D>> loops;
        r.loops.unpack(loops);
        for (auto& lp : loops) for (auto& p : lp) p = tp.map.Map(p.x, p.y);
        const Cad2DPoint2D o = tp.map.Map(r.originX, r.originY);
        const float sc = tp.kind == Cad2DTransformKind::Scale ? r.patternScale * static_cast<float>(tp.scaleFactor) : r.patternScale;
        const float ang = tp.kind == Cad2DTransformKind::Rotate
            ? r.patternAngleDeg + static_cast<float>(tp.rotationDeltaRadians * 180.0 / kPi2D) : r.patternAngleDeg;
        if (!loops.empty()) {
            AppendHatchFillRecords(loops, r.pattern, sc, ang, o.x, o.y,
                1.0f, Cad2DPrintThicknessMode::ScreenPixel, kCad2DPreviewColorABGR, out.fills);
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Nurbs2D: {
        const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(res.object);
        if (tp.kind == Cad2DTransformKind::Offset) break;
        const uint32_t cnt = r.controlPoints.count();
        if (cnt < 2) break;
        std::vector<Cad2DNurbsControlPoint> cps(cnt);
        const Cad2DNurbsControlPoint* src = r.controlPoints.data();
        for (uint32_t i = 0; i < cnt; ++i) {
            const Cad2DPoint2D mp = tp.map.Map(src[i].x, src[i].y);
            cps[i] = { mp.x, mp.y, src[i].weight };
        }
        AppendNurbsLineRecords(cps.data(), cnt, r.knots.data(), r.knots.count(),
            r.degree, r.isClosed != 0, 1.0f, Cad2DPrintThicknessMode::ScreenPixel,
            Cad2DLineType::Solid, kCad2DPreviewColorABGR, out.lines);
        break;
    }
    case VishwakarmaStorage::ObjectType::Grid2D: {
        const auto& r = *static_cast<const Cad2DGridRecordCPU*>(res.object);
        if (tp.kind == Cad2DTransformKind::Offset) break;
        const Cad2DPoint2D o = tp.map.Map(r.originX, r.originY);
        const double sc = tp.kind == Cad2DTransformKind::Scale ? tp.scaleFactor : 1.0;
        const double rot = r.rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? tp.rotationDeltaRadians : 0.0);
        std::vector<double> xSp, ySp;
        if (r.xSpacings.data()) xSp.assign(r.xSpacings.data(), r.xSpacings.data() + r.xSpacings.count());
        if (r.ySpacings.data()) ySp.assign(r.ySpacings.data(), r.ySpacings.data() + r.ySpacings.count());
        for (double& v : xSp) v *= sc;
        for (double& v : ySp) v *= sc;
        std::vector<Dimension2DTextLayout> labels;
        BuildGrid2DGeometry(o.x, o.y, rot, xSp.data(), static_cast<uint32_t>(xSp.size()),
            ySp.data(), static_cast<uint32_t>(ySp.size()), r.xLabels.view(), r.yLabels.view(),
            r.bubbleRadiusCU * static_cast<float>(sc), r.extensionCU * static_cast<float>(sc),
            r.textHeightCU * static_cast<float>(sc), r.bubbleSides,
            1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Center,
            kCad2DPreviewColorABGR, &out.lines, &labels);
        for (const auto& lay : labels) {
            if (!lay.text.empty()) {
                AppendTextGeometry(lay.x, lay.y, r.textHeightCU * static_cast<float>(sc), lay.rotationRadians,
                    kCad2DPreviewColorABGR, 0, lay.justification, 0.0f, 0.0f, lay.text,
                    out.textVertices, out.textIndices);
            }
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::RevCloud2D: {
        const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(res.object);
        if (tp.kind == Cad2DTransformKind::Offset) break;
        const uint32_t cnt = r.points.count();
        if (cnt < 2) break;
        polyPts.resize(cnt);
        const Cad2DPoint2D* pts = r.points.data();
        for (uint32_t i = 0; i < cnt; ++i) polyPts[i] = tp.map.Map(pts[i].x, pts[i].y);
        const float arcLen = tp.kind == Cad2DTransformKind::Scale ? r.arcLengthCU * static_cast<float>(tp.scaleFactor) : r.arcLengthCU;
        BuildRevCloud2DArcs(polyPts.data(), cnt, arcLen, r.bulgeRatio,
            r.isClosed != 0, r.invertBulge != 0, 1.0f, Cad2DPrintThicknessMode::ScreenPixel,
            Cad2DLineType::Solid, kCad2DPreviewColorABGR, out.curves);
        break;
    }
    case VishwakarmaStorage::ObjectType::Table2D: {
        const auto& r = *static_cast<const Cad2DTableRecordCPU*>(res.object);
        if (tp.kind == Cad2DTransformKind::Offset) break;
        const Cad2DPoint2D o = tp.map.Map(r.x, r.y);
        const double sc = tp.kind == Cad2DTransformKind::Scale ? tp.scaleFactor : 1.0;
        const float rot = r.rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? static_cast<float>(tp.rotationDeltaRadians) : 0.0f);
        const uint16_t rows = (std::max<uint16_t>)(1, r.rowCount);
        const uint16_t cols = (std::max<uint16_t>)(1, r.colCount);
        std::vector<float> cw, rh;
        std::vector<Cad2DTableMerge> merges;
        r.layoutBlob.unpack(cw, rh, merges);
        if (cw.size() != cols) cw.assign(cols, (std::max)(1.0f, r.defaultColWidthCU));
        if (rh.size() != rows) rh.assign(rows, (std::max)(1.0f, r.defaultRowHeightCU));
        std::vector<double> colX(cols + 1, 0.0), rowY(rows + 1, 0.0);
        for (uint16_t c = 0; c < cols; ++c) colX[c + 1] = colX[c] + static_cast<double>(cw[c]) * sc;
        for (uint16_t rw = 0; rw < rows; ++rw) rowY[rw + 1] = rowY[rw] - static_cast<double>(rh[rw]) * sc;
        const double cs = std::cos(static_cast<double>(rot)), sn = std::sin(static_cast<double>(rot));
        auto tf = [&](double lx, double ly) -> Cad2DPoint2D { return { o.x + lx * cs - ly * sn, o.y + lx * sn + ly * cs }; };
        for (uint16_t c = 0; c <= cols; ++c) {
            const Cad2DPoint2D a = tf(colX[c], 0.0), b = tf(colX[c], rowY[rows]);
            out.lines.push_back(MakePreviewLineGpu(a.x, a.y, b.x, b.y));
        }
        for (uint16_t rw = 0; rw <= rows; ++rw) {
            const Cad2DPoint2D a = tf(0.0, rowY[rw]), b = tf(colX[cols], rowY[rw]);
            out.lines.push_back(MakePreviewLineGpu(a.x, a.y, b.x, b.y));
        }
        break;
    }
    case VishwakarmaStorage::ObjectType::Paragraph2D: {
        const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(res.object);
        if (tp.kind == Cad2DTransformKind::Offset) break;
        const Cad2DPoint2D o = tp.map.Map(r.x, r.y);
        const float sc = tp.kind == Cad2DTransformKind::Scale ? static_cast<float>(tp.scaleFactor) : 1.0f;
        const float rot = r.rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? static_cast<float>(tp.rotationDeltaRadians) : 0.0f);
        EmitMultilineTextGeometry(o.x, o.y, r.textHeightCU * sc, rot,
            r.boxWidthCU * sc, r.lineSpacingFactor, kCad2DPreviewColorABGR,
            r.font, r.justification, r.text.view(), &out.textVertices, &out.textIndices);
        break;
    }
    default: break;
    }
}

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
    for (uint64_t id : selectedIds) {
        ResolvedObject res = FindGeometryObject2D(tab, id);
        if (!res || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
        AppendTransformedObjectPreview(tab, container, res, tp, out);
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
            if (BuildGpuCommandFor2DObject(tab, type, obj, false, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        };

        auto emitModify = [&](VishwakarmaStorage::ObjectType type, META_DATA* obj) {
            obj->dataVersion++;
            if (type == VishwakarmaStorage::ObjectType::Text2D) {
                needTextRebuild = true;
                return;
            }
            if (type == VishwakarmaStorage::ObjectType::Dimension2D ||
                type == VishwakarmaStorage::ObjectType::Leader2D) {
                needTextRebuild = true;
            }
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, type, obj, true, cmd)) {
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
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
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
                    c->isClosed = (r->isClosed != 0 && polyPts.size() >= 3) ? 1u : 0u;
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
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
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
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
                    c->controlPointType = r->controlPointType;
                    if (c->controlPointType == 1) c->corners = r->corners;
                    c->SetFromCenterAndSize(cx, cy, w, h);
                    c->rotationRadians = rot;
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Rectangle2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Rectangle2D);
                    r->SetFromCenterAndSize(cx, cy, w, h);
                    r->rotationRadians = rot;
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
                    c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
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
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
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
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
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
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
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
                    c->rotationRadians = trot; c->colorRGBA12 = r->colorRGBA12;
                    c->font = r->font; c->justification = r->justification;
                    c->xOffsetCU = r->xOffsetCU; c->yOffsetCU = r->yOffsetCU;
                    c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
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
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                auto* r = static_cast<Cad2DDimensionRecordCPU*>(res.object);
                const Cad2DPoint2D p1 = tp.map.Map(r->p1X, r->p1Y);
                const Cad2DPoint2D p2 = tp.map.Map(r->p2X, r->p2Y);
                const Cad2DPoint2D dl = tp.map.Map(r->dimLineX, r->dimLineY);
                const float hScale = tp.kind == Cad2DTransformKind::Scale ? static_cast<float>(tp.scaleFactor) : 1.0f;
                Cad2DDimensionKind dk = r->kind;
                if (tp.kind == Cad2DTransformKind::Rotate &&
                    (dk == Cad2DDimensionKind::LinearHorizontal || dk == Cad2DDimensionKind::LinearVertical)) {
                    dk = Cad2DDimensionKind::Aligned;
                }
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DDimensionRecordCPU();
                    c->kind = dk; c->p1X = p1.x; c->p1Y = p1.y; c->p2X = p2.x; c->p2Y = p2.y;
                    c->dimLineX = dl.x; c->dimLineY = dl.y;
                    c->textHeightCU = r->textHeightCU * hScale; c->arrowSizeCU = r->arrowSizeCU * hScale;
                    c->setTextOverride(r->textOverride.view());
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    needTextRebuild = true;
                    appendCopy(VishwakarmaStorage::ObjectType::Dimension2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Dimension2D);
                    r->kind = dk; r->p1X = p1.x; r->p1Y = p1.y; r->p2X = p2.x; r->p2Y = p2.y;
                    r->dimLineX = dl.x; r->dimLineY = dl.y;
                    r->textHeightCU *= hScale; r->arrowSizeCU *= hScale;
                    emitModify(VishwakarmaStorage::ObjectType::Dimension2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                auto* r = static_cast<Cad2DLeaderRecordCPU*>(res.object);
                const uint32_t cnt = r->points.count();
                if (cnt < 2) break;
                const Cad2DPoint2D* pts = r->points.data();
                polyPts.resize(cnt);
                for (uint32_t i = 0; i < cnt; ++i) polyPts[i] = tp.map.Map(pts[i].x, pts[i].y);
                const float hScale = tp.kind == Cad2DTransformKind::Scale ? static_cast<float>(tp.scaleFactor) : 1.0f;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DLeaderRecordCPU();
                    c->setPoints(polyPts);
                    c->setText(r->text.view());
                    c->textHeightCU = r->textHeightCU * hScale; c->arrowSizeCU = r->arrowSizeCU * hScale;
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    needTextRebuild = true;
                    appendCopy(VishwakarmaStorage::ObjectType::Leader2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Leader2D);
                    r->setPoints(polyPts);
                    r->textHeightCU *= hScale; r->arrowSizeCU *= hScale;
                    emitModify(VishwakarmaStorage::ObjectType::Leader2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Hatch2D: {
                auto* r = static_cast<Cad2DHatchRecordCPU*>(res.object);
                if (tp.kind == Cad2DTransformKind::Offset) break;
                std::vector<std::vector<Cad2DPoint2D>> loops;
                r->loops.unpack(loops);
                for (auto& lp : loops) for (auto& p : lp) p = tp.map.Map(p.x, p.y);
                const Cad2DPoint2D o = tp.map.Map(r->originX, r->originY);
                const float sc = tp.kind == Cad2DTransformKind::Scale ? r->patternScale * static_cast<float>(tp.scaleFactor) : r->patternScale;
                const float ang = tp.kind == Cad2DTransformKind::Rotate
                    ? r->patternAngleDeg + static_cast<float>(tp.rotationDeltaRadians * 180.0 / kPi2D) : r->patternAngleDeg;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DHatchRecordCPU();
                    c->setLoops(loops); c->originX = o.x; c->originY = o.y;
                    c->pattern = r->pattern; c->patternScale = sc; c->patternAngleDeg = ang; c->flags = r->flags;
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Hatch2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Hatch2D);
                    r->setLoops(loops); r->originX = o.x; r->originY = o.y;
                    r->patternScale = sc; r->patternAngleDeg = ang;
                    emitModify(VishwakarmaStorage::ObjectType::Hatch2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                auto* r = static_cast<Cad2DNurbsRecordCPU*>(res.object);
                if (tp.kind == Cad2DTransformKind::Offset) break;
                const uint32_t cnt = r->controlPoints.count();
                if (cnt < 2) break;
                std::vector<Cad2DNurbsControlPoint> cps(cnt);
                const Cad2DNurbsControlPoint* src = r->controlPoints.data();
                for (uint32_t i = 0; i < cnt; ++i) {
                    const Cad2DPoint2D mp = tp.map.Map(src[i].x, src[i].y);
                    cps[i] = { mp.x, mp.y, src[i].weight };
                }
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DNurbsRecordCPU();
                    c->degree = r->degree; c->isClosed = r->isClosed;
                    c->setControlPoints(cps);
                    if (r->knots.data() && r->knots.count() > 0) {
                        c->setKnots(std::vector<double>(r->knots.data(), r->knots.data() + r->knots.count()));
                    }
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::Nurbs2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Nurbs2D);
                    r->setControlPoints(cps);
                    emitModify(VishwakarmaStorage::ObjectType::Nurbs2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Grid2D: {
                auto* r = static_cast<Cad2DGridRecordCPU*>(res.object);
                if (tp.kind == Cad2DTransformKind::Offset) break;
                const Cad2DPoint2D o = tp.map.Map(r->originX, r->originY);
                const double sc = tp.kind == Cad2DTransformKind::Scale ? tp.scaleFactor : 1.0;
                const double rot = r->rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? tp.rotationDeltaRadians : 0.0);
                std::vector<double> xSp, ySp;
                if (r->xSpacings.data()) xSp.assign(r->xSpacings.data(), r->xSpacings.data() + r->xSpacings.count());
                if (r->ySpacings.data()) ySp.assign(r->ySpacings.data(), r->ySpacings.data() + r->ySpacings.count());
                for (double& v : xSp) v *= sc;
                for (double& v : ySp) v *= sc;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DGridRecordCPU();
                    c->originX = o.x; c->originY = o.y; c->rotationRadians = rot;
                    c->setXSpacings(xSp); c->setYSpacings(ySp);
                    c->setXLabels(r->xLabels.view()); c->setYLabels(r->yLabels.view());
                    c->bubbleRadiusCU = r->bubbleRadiusCU * static_cast<float>(sc);
                    c->extensionCU = r->extensionCU * static_cast<float>(sc);
                    c->textHeightCU = r->textHeightCU * static_cast<float>(sc);
                    c->bubbleSides = r->bubbleSides;
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    needTextRebuild = true;
                    appendCopy(VishwakarmaStorage::ObjectType::Grid2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Grid2D);
                    r->originX = o.x; r->originY = o.y; r->rotationRadians = rot;
                    r->setXSpacings(xSp); r->setYSpacings(ySp);
                    r->bubbleRadiusCU *= static_cast<float>(sc);
                    r->extensionCU *= static_cast<float>(sc);
                    r->textHeightCU *= static_cast<float>(sc);
                    needTextRebuild = true;
                    emitModify(VishwakarmaStorage::ObjectType::Grid2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::RevCloud2D: {
                auto* r = static_cast<Cad2DRevCloudRecordCPU*>(res.object);
                if (tp.kind == Cad2DTransformKind::Offset) break;
                const uint32_t cnt = r->points.count();
                if (cnt < 2) break;
                polyPts.resize(cnt);
                const Cad2DPoint2D* pts = r->points.data();
                for (uint32_t i = 0; i < cnt; ++i) polyPts[i] = tp.map.Map(pts[i].x, pts[i].y);
                const float arcLen = tp.kind == Cad2DTransformKind::Scale ? r->arcLengthCU * static_cast<float>(tp.scaleFactor) : r->arcLengthCU;
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DRevCloudRecordCPU();
                    c->setPoints(polyPts); c->arcLengthCU = arcLen; c->bulgeRatio = r->bulgeRatio;
                    c->isClosed = r->isClosed; c->invertBulge = r->invertBulge;
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    appendCopy(VishwakarmaStorage::ObjectType::RevCloud2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::RevCloud2D);
                    r->setPoints(polyPts); r->arcLengthCU = arcLen;
                    emitModify(VishwakarmaStorage::ObjectType::RevCloud2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Table2D: {
                auto* r = static_cast<Cad2DTableRecordCPU*>(res.object);
                if (tp.kind == Cad2DTransformKind::Offset) break;
                const Cad2DPoint2D o = tp.map.Map(r->x, r->y);
                const float sc = tp.kind == Cad2DTransformKind::Scale ? static_cast<float>(tp.scaleFactor) : 1.0f;
                const float rot = r->rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? static_cast<float>(tp.rotationDeltaRadians) : 0.0f);
                std::vector<float> cw, rh;
                std::vector<Cad2DTableMerge> merges;
                r->layoutBlob.unpack(cw, rh, merges);
                for (float& v : cw) v *= sc;
                for (float& v : rh) v *= sc;
                std::vector<std::string> cells;
                r->cellsBlob.unpack(cells);
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DTableRecordCPU();
                    c->x = o.x; c->y = o.y; c->rotationRadians = rot;
                    c->rowCount = r->rowCount; c->colCount = r->colCount;
                    c->defaultColWidthCU = r->defaultColWidthCU * sc;
                    c->defaultRowHeightCU = r->defaultRowHeightCU * sc;
                    c->textHeightCU = r->textHeightCU * sc;
                    c->cellPaddingCU = r->cellPaddingCU * sc;
                    c->headerRowCount = r->headerRowCount; c->tableFlags = r->tableFlags;
                    c->setLayout(cw, rh, merges); c->setCells(cells);
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    needTextRebuild = true;
                    appendCopy(VishwakarmaStorage::ObjectType::Table2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Table2D);
                    r->x = o.x; r->y = o.y; r->rotationRadians = rot;
                    r->defaultColWidthCU *= sc; r->defaultRowHeightCU *= sc;
                    r->textHeightCU *= sc; r->cellPaddingCU *= sc;
                    r->setLayout(cw, rh, merges);
                    needTextRebuild = true;
                    emitModify(VishwakarmaStorage::ObjectType::Table2D, r);
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Paragraph2D: {
                auto* r = static_cast<Cad2DParagraphRecordCPU*>(res.object);
                if (tp.kind == Cad2DTransformKind::Offset) break;
                const Cad2DPoint2D o = tp.map.Map(r->x, r->y);
                const float sc = tp.kind == Cad2DTransformKind::Scale ? static_cast<float>(tp.scaleFactor) : 1.0f;
                const float rot = r->rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? static_cast<float>(tp.rotationDeltaRadians) : 0.0f);
                if (tp.makesCopy) {
                    auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DParagraphRecordCPU();
                    c->x = o.x; c->y = o.y; c->rotationRadians = rot;
                    c->textHeightCU = r->textHeightCU * sc;
                    c->boxWidthCU = r->boxWidthCU * sc;
                    c->lineSpacingFactor = r->lineSpacingFactor;
                    c->borderPaddingCU = r->borderPaddingCU * sc;
                    c->font = r->font; c->justification = r->justification; c->showBorder = r->showBorder;
                    c->setText(r->text.view());
                    c->printThickness = r->printThickness; c->printThicknessMode = r->printThicknessMode;
                    c->lineType = r->lineType; c->layerIndex = r->layerIndex; c->propertyMode = r->propertyMode;
                    c->colorRGBA12 = r->colorRGBA12; c->schemaVersion = r->schemaVersion;
                    needTextRebuild = true;
                    appendCopy(VishwakarmaStorage::ObjectType::Paragraph2D, c);
                } else {
                    RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Paragraph2D);
                    r->x = o.x; r->y = o.y; r->rotationRadians = rot;
                    r->textHeightCU *= sc; r->boxWidthCU *= sc; r->borderPaddingCU *= sc;
                    needTextRebuild = true;
                    emitModify(VishwakarmaStorage::ObjectType::Paragraph2D, r);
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

// ---- Page2D Parametric Associative Array (Option 1B, Commands::CREATE_ARRAY) ----

void BuildArray2DTransforms(Cad2DArrayKind kind, uint32_t rows, uint32_t cols,
    double spacingX, double spacingY, double angleDeg,
    uint32_t polarCount, double polarCX, double polarCY,
    double polarTotalAngleDeg, double polarStepAngleDeg, bool useStepAngle, bool rotateItems,
    double centroidX, double centroidY,
    std::vector<Cad2DTransformParams>& outTransforms) {
    outTransforms.clear();
    constexpr size_t kMaxInstances = 2500;
    if (kind == Cad2DArrayKind::Rectangular) {
        const uint32_t rCnt = std::clamp(rows, 1u, 200u);
        const uint32_t cCnt = std::clamp(cols, 1u, 200u);
        const double angRad = angleDeg * kDegreesToRadians;
        const double ux = std::cos(angRad), uy = std::sin(angRad);
        const double vx = -uy, vy = ux;
        outTransforms.reserve((std::min)(kMaxInstances, static_cast<size_t>(rCnt) * cCnt));
        for (uint32_t r = 0; r < rCnt; ++r) {
            for (uint32_t c = 0; c < cCnt; ++c) {
                if (outTransforms.size() >= kMaxInstances) return;
                Cad2DTransformParams tp{};
                tp.kind = Cad2DTransformKind::Copy;
                tp.makesCopy = true;
                tp.map.baseX = ux * (c * spacingX) + vx * (r * spacingY);
                tp.map.baseY = uy * (c * spacingX) + vy * (r * spacingY);
                outTransforms.push_back(tp);
            }
        }
        return;
    }

    const uint32_t cnt = std::clamp(polarCount, 1u, static_cast<uint32_t>(kMaxInstances));
    double stepDeg = polarStepAngleDeg;
    if (!useStepAngle) {
        if (std::abs(std::abs(polarTotalAngleDeg) - 360.0) < 1.0e-6) {
            stepDeg = polarTotalAngleDeg / static_cast<double>(cnt);
        } else {
            stepDeg = (cnt > 1) ? (polarTotalAngleDeg / static_cast<double>(cnt - 1)) : 0.0;
        }
    }
    const double relX = centroidX - polarCX;
    const double relY = centroidY - polarCY;
    outTransforms.reserve(cnt);
    for (uint32_t k = 0; k < cnt; ++k) {
        const double aRad = static_cast<double>(k) * stepDeg * kDegreesToRadians;
        const double cs = std::cos(aRad), sn = std::sin(aRad);
        Cad2DTransformParams tp{};
        tp.makesCopy = true;
        if (rotateItems) {
            tp.kind = Cad2DTransformKind::Rotate;
            tp.rotationDeltaRadians = aRad;
            tp.map.pivotX = polarCX; tp.map.pivotY = polarCY;
            tp.map.baseX = polarCX;  tp.map.baseY = polarCY;
            tp.map.m00 = cs; tp.map.m01 = -sn;
            tp.map.m10 = sn; tp.map.m11 = cs;
        } else {
            tp.kind = Cad2DTransformKind::Copy;
            const double rx = cs * relX - sn * relY;
            const double ry = sn * relX + cs * relY;
            tp.map.baseX = rx - relX;
            tp.map.baseY = ry - relY;
        }
        outTransforms.push_back(tp);
    }
}

void CloneAndTransform2DObjectLocked(DATASETTAB& tab, uint64_t container, uint64_t generatorId,
    const ResolvedObject& res, const Cad2DTransformParams& tp,
    std::vector<CommandToCopyThread2D>& gpuCmds, bool& needTextRebuild) {
    auto finishClone = [&](VishwakarmaStorage::ObjectType type, META_DATA* c) {
        c->memoryIDContainer = container;
        c->memoryIDGenerator = generatorId;
        tab.storageObjects2D.push_back({ type, c->memoryID, c });
        if (type == VishwakarmaStorage::ObjectType::Text2D) {
            tab.textObjects2D.push_back(static_cast<Cad2DTextRecordCPU*>(c));
            needTextRebuild = true;
        } else if (type == VishwakarmaStorage::ObjectType::Dimension2D ||
                   type == VishwakarmaStorage::ObjectType::Leader2D ||
                   type == VishwakarmaStorage::ObjectType::Grid2D ||
                   type == VishwakarmaStorage::ObjectType::Table2D ||
                   type == VishwakarmaStorage::ObjectType::Paragraph2D) {
            needTextRebuild = true;
        }
        tab.allIDsInThisTab.push_back(c->memoryID);
        RecordObjectChange(tab, c->memoryID, TransactionOpType::Insert, type);
        if (type != VishwakarmaStorage::ObjectType::Text2D) {
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, type, c, false, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        }
    };

    std::vector<Cad2DPoint2D> polyPts;
    switch (res.objectType) {
    case VishwakarmaStorage::ObjectType::Line2D: {
        const auto& r = *static_cast<const Cad2DLineRecordCPU*>(res.object);
        double x1, y1, x2, y2;
        if (!TransformLineGeometry(r, tp, x1, y1, x2, y2)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
        c->x1 = x1; c->y1 = y1; c->x2 = x2; c->y2 = y2;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Polyline2D: {
        const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(res.object);
        if (!TransformPolylineGeometry(r, tp, polyPts)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
        c->setPoints(polyPts); c->isClosed = (r.isClosed != 0 && polyPts.size() >= 3) ? 1u : 0u;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Polygon2D: {
        const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
        double cx, cy, rad, rotDeg;
        if (!TransformPolygonGeometry(r, tp, cx, cy, rad, rotDeg)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolygonRecordCPU();
        c->lineSegmentCount = r.lineSegmentCount;
        c->centerX = cx; c->centerY = cy; c->radius = rad; c->rotationDegrees = rotDeg;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Rectangle2D: {
        const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
        double cx, cy, w, h, rot;
        if (!TransformRectangleGeometry(r, tp, cx, cy, w, h, rot)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DRectangleRecordCPU();
        c->controlPointType = r.controlPointType;
        if (c->controlPointType == 1) c->corners = r.corners;
        c->SetFromCenterAndSize(cx, cy, w, h);
        c->rotationRadians = rot;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Point2D: {
        const auto& r = *static_cast<const Cad2DPointRecordCPU*>(res.object);
        double px, py;
        if (!TransformPointGeometry(r, tp, px, py)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
        c->x = px; c->y = py; c->sizePx = r.sizePx;
        c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Circle2D: {
        const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(res.object);
        double cx, cy, rad;
        if (!TransformCircleGeometry(r, tp, cx, cy, rad)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
        c->centerX = cx; c->centerY = cy; c->radius = rad;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Ellipse2D: {
        const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(res.object);
        double cx, cy, rx, ry, rot;
        if (!TransformEllipseGeometry(r, tp, cx, cy, rx, ry, rot)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DEllipseRecordCPU();
        c->centerX = cx; c->centerY = cy; c->radiusX = rx; c->radiusY = ry; c->rotationRadians = rot;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Arc2D: {
        const auto& r = *static_cast<const Cad2DArcRecordCPU*>(res.object);
        double cx, cy, rx, ry, rot, sx, sy, ex, ey;
        if (!TransformArcGeometry(r, tp, cx, cy, rx, ry, rot, sx, sy, ex, ey)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
        c->centerX = cx; c->centerY = cy; c->radiusX = rx; c->radiusY = ry; c->rotationRadians = rot;
        c->startX = sx; c->startY = sy; c->endX = ex; c->endY = ey;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Text2D: {
        const auto& r = *static_cast<const Cad2DTextRecordCPU*>(res.object);
        double tx, ty;
        float trot;
        if (!TransformTextGeometry(r, tp, tx, ty, trot)) break;
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
        c->x = tx; c->y = ty; c->textHeightCU = r.textHeightCU; c->rotationRadians = trot;
        c->colorRGBA12 = r.colorRGBA12; c->font = r.font; c->justification = r.justification;
        c->xOffsetCU = r.xOffsetCU; c->yOffsetCU = r.yOffsetCU;
        c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->setText(r.text.view()); c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Dimension2D: {
        const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(res.object);
        const Cad2DPoint2D p1 = tp.map.Map(r.p1X, r.p1Y);
        const Cad2DPoint2D p2 = tp.map.Map(r.p2X, r.p2Y);
        const Cad2DPoint2D dl = tp.map.Map(r.dimLineX, r.dimLineY);
        Cad2DDimensionKind dk = r.kind;
        if (tp.kind == Cad2DTransformKind::Rotate &&
            (dk == Cad2DDimensionKind::LinearHorizontal || dk == Cad2DDimensionKind::LinearVertical)) {
            dk = Cad2DDimensionKind::Aligned;
        }
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DDimensionRecordCPU();
        c->kind = dk; c->p1X = p1.x; c->p1Y = p1.y; c->p2X = p2.x; c->p2Y = p2.y;
        c->dimLineX = dl.x; c->dimLineY = dl.y;
        c->textHeightCU = r.textHeightCU; c->arrowSizeCU = r.arrowSizeCU;
        c->setTextOverride(r.textOverride.view());
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Leader2D: {
        const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(res.object);
        const uint32_t cnt = r.points.count();
        if (cnt < 2) break;
        polyPts.resize(cnt);
        const Cad2DPoint2D* pts = r.points.data();
        for (uint32_t i = 0; i < cnt; ++i) polyPts[i] = tp.map.Map(pts[i].x, pts[i].y);
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DLeaderRecordCPU();
        c->setPoints(polyPts); c->setText(r.text.view());
        c->textHeightCU = r.textHeightCU; c->arrowSizeCU = r.arrowSizeCU;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Hatch2D: {
        const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(res.object);
        std::vector<std::vector<Cad2DPoint2D>> loops;
        r.loops.unpack(loops);
        for (auto& lp : loops) for (auto& p : lp) p = tp.map.Map(p.x, p.y);
        const Cad2DPoint2D o = tp.map.Map(r.originX, r.originY);
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DHatchRecordCPU();
        c->setLoops(loops); c->originX = o.x; c->originY = o.y;
        c->pattern = r.pattern; c->patternScale = r.patternScale;
        c->patternAngleDeg = r.patternAngleDeg + (tp.kind == Cad2DTransformKind::Rotate ? static_cast<float>(tp.rotationDeltaRadians * 180.0 / kPi2D) : 0.0f);
        c->flags = r.flags; c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Nurbs2D: {
        const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(res.object);
        const uint32_t cnt = r.controlPoints.count();
        if (cnt < 2) break;
        std::vector<Cad2DNurbsControlPoint> cps(cnt);
        const Cad2DNurbsControlPoint* src = r.controlPoints.data();
        for (uint32_t i = 0; i < cnt; ++i) {
            const Cad2DPoint2D mp = tp.map.Map(src[i].x, src[i].y);
            cps[i] = { mp.x, mp.y, src[i].weight };
        }
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DNurbsRecordCPU();
        c->degree = r.degree; c->isClosed = r.isClosed; c->setControlPoints(cps);
        if (r.knots.data() && r.knots.count() > 0) {
            c->setKnots(std::vector<double>(r.knots.data(), r.knots.data() + r.knots.count()));
        }
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Grid2D: {
        const auto& r = *static_cast<const Cad2DGridRecordCPU*>(res.object);
        const Cad2DPoint2D o = tp.map.Map(r.originX, r.originY);
        const double rot = r.rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? tp.rotationDeltaRadians : 0.0);
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DGridRecordCPU();
        c->originX = o.x; c->originY = o.y; c->rotationRadians = rot;
        if (r.xSpacings.data()) c->setXSpacings(std::vector<double>(r.xSpacings.data(), r.xSpacings.data() + r.xSpacings.count()));
        if (r.ySpacings.data()) c->setYSpacings(std::vector<double>(r.ySpacings.data(), r.ySpacings.data() + r.ySpacings.count()));
        c->setXLabels(r.xLabels.view()); c->setYLabels(r.yLabels.view());
        c->bubbleRadiusCU = r.bubbleRadiusCU; c->extensionCU = r.extensionCU; c->textHeightCU = r.textHeightCU;
        c->bubbleSides = r.bubbleSides; c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::RevCloud2D: {
        const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(res.object);
        const uint32_t cnt = r.points.count();
        if (cnt < 2) break;
        polyPts.resize(cnt);
        const Cad2DPoint2D* pts = r.points.data();
        for (uint32_t i = 0; i < cnt; ++i) polyPts[i] = tp.map.Map(pts[i].x, pts[i].y);
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DRevCloudRecordCPU();
        c->setPoints(polyPts); c->arcLengthCU = r.arcLengthCU; c->bulgeRatio = r.bulgeRatio;
        c->isClosed = r.isClosed; c->invertBulge = r.invertBulge;
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Table2D: {
        const auto& r = *static_cast<const Cad2DTableRecordCPU*>(res.object);
        const Cad2DPoint2D o = tp.map.Map(r.x, r.y);
        const float rot = r.rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? static_cast<float>(tp.rotationDeltaRadians) : 0.0f);
        std::vector<float> cw, rh;
        std::vector<Cad2DTableMerge> merges;
        r.layoutBlob.unpack(cw, rh, merges);
        std::vector<std::string> cells;
        r.cellsBlob.unpack(cells);
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DTableRecordCPU();
        c->x = o.x; c->y = o.y; c->rotationRadians = rot;
        c->rowCount = r.rowCount; c->colCount = r.colCount;
        c->defaultColWidthCU = r.defaultColWidthCU; c->defaultRowHeightCU = r.defaultRowHeightCU;
        c->textHeightCU = r.textHeightCU; c->cellPaddingCU = r.cellPaddingCU;
        c->headerRowCount = r.headerRowCount; c->tableFlags = r.tableFlags;
        c->setLayout(cw, rh, merges); c->setCells(cells);
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    case VishwakarmaStorage::ObjectType::Paragraph2D: {
        const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(res.object);
        const Cad2DPoint2D o = tp.map.Map(r.x, r.y);
        const float rot = r.rotationRadians + (tp.kind == Cad2DTransformKind::Rotate ? static_cast<float>(tp.rotationDeltaRadians) : 0.0f);
        auto* c = new (tab.tabNo, ArenaPageType::World2D) Cad2DParagraphRecordCPU();
        c->x = o.x; c->y = o.y; c->rotationRadians = rot;
        c->textHeightCU = r.textHeightCU; c->boxWidthCU = r.boxWidthCU;
        c->lineSpacingFactor = r.lineSpacingFactor; c->borderPaddingCU = r.borderPaddingCU;
        c->font = r.font; c->justification = r.justification; c->showBorder = r.showBorder;
        c->setText(r.text.view());
        c->printThickness = r.printThickness; c->printThicknessMode = r.printThicknessMode;
        c->lineType = r.lineType; c->layerIndex = r.layerIndex; c->propertyMode = r.propertyMode;
        c->colorRGBA12 = r.colorRGBA12; c->schemaVersion = r.schemaVersion;
        finishClone(res.objectType, c);
        break;
    }
    default: break;
    }
}
} // namespace

void Cad2DBeginArray2D(DATASETTAB& tab) {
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

    std::vector<uint64_t> validIds;
    double minX = DBL_MAX, minY = DBL_MAX, maxX = -DBL_MAX, maxY = -DBL_MAX;
    auto include = [&](double x, double y) {
        minX = (std::min)(minX, x); minY = (std::min)(minY, y);
        maxX = (std::max)(maxX, x); maxY = (std::max)(maxY, y);
    };
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (uint64_t id : selectedIds) {
            ResolvedObject res = FindGeometryObject2D(tab, id);
            if (!res || !res.object || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
            if (!VishwakarmaStorage::IsGeometry2DObjectType(res.objectType)) continue;
            validIds.push_back(id);
            switch (res.objectType) {
            case VishwakarmaStorage::ObjectType::Line2D: {
                const auto& r = *static_cast<const Cad2DLineRecordCPU*>(res.object);
                include(r.x1, r.y1); include(r.x2, r.y2); break;
            }
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(res.object);
                const Cad2DPoint2D* pts = r.points.data();
                for (uint32_t i = 0; i < r.points.count(); ++i) include(pts[i].x, pts[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
                include(r.centerX - r.radius, r.centerY - r.radius);
                include(r.centerX + r.radius, r.centerY + r.radius);
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
                Cad2DDouble2 c[4]{};
                ComputeRectangle2DCorners(r, c);
                for (int i = 0; i < 4; ++i) include(c[i].x, c[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                const auto& r = *static_cast<const Cad2DPointRecordCPU*>(res.object);
                include(r.x, r.y); break;
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(res.object);
                include(r.centerX - r.radius, r.centerY - r.radius);
                include(r.centerX + r.radius, r.centerY + r.radius);
                break;
            }
            case VishwakarmaStorage::ObjectType::Ellipse2D: {
                const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(res.object);
                include(r.centerX - r.radiusX, r.centerY - r.radiusY);
                include(r.centerX + r.radiusX, r.centerY + r.radiusY);
                break;
            }
            case VishwakarmaStorage::ObjectType::Arc2D: {
                const auto& r = *static_cast<const Cad2DArcRecordCPU*>(res.object);
                const double rad = (std::max)(std::abs(r.radiusX), std::abs(r.radiusY));
                include(r.centerX - rad, r.centerY - rad);
                include(r.centerX + rad, r.centerY + rad);
                break;
            }
            case VishwakarmaStorage::ObjectType::Text2D: {
                const auto& r = *static_cast<const Cad2DTextRecordCPU*>(res.object);
                include(r.x, r.y); break;
            }
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(res.object);
                include(r.p1X, r.p1Y); include(r.p2X, r.p2Y); include(r.dimLineX, r.dimLineY);
                break;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(res.object);
                const Cad2DPoint2D* pts = r.points.data();
                for (uint32_t i = 0; i < r.points.count(); ++i) include(pts[i].x, pts[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Hatch2D: {
                const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(res.object);
                std::vector<std::vector<Cad2DPoint2D>> loops;
                r.loops.unpack(loops);
                for (const auto& lp : loops) for (const auto& p : lp) include(p.x, p.y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(res.object);
                const auto* cp = r.controlPoints.data();
                for (uint32_t i = 0; i < r.controlPoints.count(); ++i) include(cp[i].x, cp[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Grid2D: {
                const auto& r = *static_cast<const Cad2DGridRecordCPU*>(res.object);
                include(r.originX, r.originY); break;
            }
            case VishwakarmaStorage::ObjectType::RevCloud2D: {
                const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(res.object);
                const Cad2DPoint2D* pts = r.points.data();
                for (uint32_t i = 0; i < r.points.count(); ++i) include(pts[i].x, pts[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Table2D: {
                const auto& r = *static_cast<const Cad2DTableRecordCPU*>(res.object);
                include(r.x, r.y); break;
            }
            case VishwakarmaStorage::ObjectType::Paragraph2D: {
                const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(res.object);
                include(r.x, r.y); break;
            }
            default: break;
            }
        }
    }
    if (validIds.empty()) return;
    std::sort(validIds.begin(), validIds.end());

    ClearLineCreationState(tab);
    s.arraySourceIds = std::move(validIds);
    s.arraySourceCentroidXCU = (minX < maxX) ? 0.5 * (minX + maxX) : 0.0;
    s.arraySourceCentroidYCU = (minY < maxY) ? 0.5 * (minY + maxY) : 0.0;
    s.arrayPolarHasCenter.store(false, std::memory_order_release);
    s.arrayMode.store(true, std::memory_order_release);
    s.arrayPreviewDirty.store(true, std::memory_order_release);
}

void Cad2DCancelArray2D(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    ClearLineCreationState(tab);
}

void Cad2DRefreshArrayPreviewIfDirty(DATASETTAB& tab) {
    if (!tab.cad2d || !Cad2DIsActivePage2D(tab)) return;
    TabCad2DStorage& s = *tab.cad2d;
    const bool arrayDirty = s.arrayMode.load(std::memory_order_acquire) &&
                            s.arrayPreviewDirty.exchange(false, std::memory_order_acq_rel);
    const bool hatchDirty = s.hatchCreationMode.load(std::memory_order_acquire) &&
                            s.hatchPreviewDirty.exchange(false, std::memory_order_acq_rel);
    if (arrayDirty || hatchDirty) {
        const double px = s.lastHoverValid ? s.lastHoverXCU : s.arraySourceCentroidXCU;
        const double py = s.lastHoverValid ? s.lastHoverYCU : s.arraySourceCentroidYCU;
        PublishToolPreview(tab, px, py);
    }
}

void Cad2DCommitArray2D(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.storageObjectsMutex || !Cad2DIsActivePage2D(tab)) return;
    TabCad2DStorage& s = *tab.cad2d;
    if (!s.arrayMode.load(std::memory_order_acquire) || s.arraySourceIds.empty()) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;

    const auto kind = static_cast<Cad2DArrayKind>(s.arrayKind.load(std::memory_order_acquire) == 1u ? 1 : 0);
    const uint32_t rows = std::clamp(s.arrayRows.load(std::memory_order_acquire), 1u, 200u);
    const uint32_t cols = std::clamp(s.arrayCols.load(std::memory_order_acquire), 1u, 200u);
    const double spX = s.arraySpacingXCU.load(std::memory_order_acquire);
    const double spY = s.arraySpacingYCU.load(std::memory_order_acquire);
    const double angDeg = s.arrayAngleDeg.load(std::memory_order_acquire);
    const uint32_t pCount = std::clamp(s.arrayPolarCount.load(std::memory_order_acquire), 1u, 2500u);
    const double pCX = s.arrayPolarHasCenter.load(std::memory_order_acquire)
        ? s.arrayPolarCenterXCU.load(std::memory_order_acquire) : s.arraySourceCentroidXCU;
    const double pCY = s.arrayPolarHasCenter.load(std::memory_order_acquire)
        ? s.arrayPolarCenterYCU.load(std::memory_order_acquire) : s.arraySourceCentroidYCU;
    const double pTotal = s.arrayPolarTotalAngleDeg.load(std::memory_order_acquire);
    const double pStep = s.arrayPolarStepAngleDeg.load(std::memory_order_acquire);
    const bool pUseStep = s.arrayPolarUseStepAngle.load(std::memory_order_acquire);
    const bool pRotate = s.arrayPolarRotateItems.load(std::memory_order_acquire);

    std::vector<Cad2DTransformParams> transforms;
    BuildArray2DTransforms(kind, rows, cols, spX, spY, angDeg,
        pCount, pCX, pCY, pTotal, pStep, pUseStep, pRotate,
        s.arraySourceCentroidXCU, s.arraySourceCentroidYCU, transforms);
    if (transforms.empty()) { ClearLineCreationState(tab); return; }

    std::vector<CommandToCopyThread2D> gpuCmds;
    bool needTextRebuild = false;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        std::vector<ResolvedObject> prototypes;
        prototypes.reserve(s.arraySourceIds.size());
        for (uint64_t id : s.arraySourceIds) {
            ResolvedObject res = FindGeometryObject2D(tab, id);
            if (res && res.object && !res.object->isDeleted && res.object->memoryIDContainer == container) {
                prototypes.push_back(res);
            }
        }
        if (prototypes.empty()) { ClearLineCreationState(tab); return; }

        TransactionBegin(tab, Commands::CREATE_ARRAY, TransactionKind::UserEdit);

        auto* arr = new (tab.tabNo, ArenaPageType::World2D) Cad2DArrayRecordCPU();
        arr->memoryIDContainer = container;
        arr->arrayKind = kind;
        arr->rows = rows; arr->cols = cols;
        arr->spacingXCU = spX; arr->spacingYCU = spY; arr->angleDeg = angDeg;
        arr->polarCount = pCount;
        arr->polarCenterXCU = pCX; arr->polarCenterYCU = pCY;
        arr->polarTotalAngleDeg = pTotal; arr->polarStepAngleDeg = pStep;
        arr->polarUseStepAngle = pUseStep ? 1u : 0u;
        arr->polarRotateItems = pRotate ? 1u : 0u;
        arr->prototypeCount = static_cast<uint32_t>(prototypes.size());
        arr->prototypeCentroidXCU = s.arraySourceCentroidXCU;
        arr->prototypeCentroidYCU = s.arraySourceCentroidYCU;
        arr->schemaVersion = VishwakarmaStorage::kArray2DSchemaVersion;
        tab.storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Array2D, arr->memoryID, arr });
        tab.allIDsInThisTab.push_back(arr->memoryID);
        RecordObjectChange(tab, arr->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Array2D);

        for (const ResolvedObject& proto : prototypes) {
            RecordObjectChange(tab, proto.object->memoryID, TransactionOpType::Update, proto.objectType);
            proto.object->memoryIDGenerator = arr->memoryID;
            proto.object->dataVersion++;
        }
        for (size_t ti = 1; ti < transforms.size(); ++ti) {
            for (const ResolvedObject& proto : prototypes) {
                CloneAndTransform2DObjectLocked(tab, container, arr->memoryID, proto, transforms[ti],
                    gpuCmds, needTextRebuild);
            }
        }
        TransactionCommit(tab);
    }

    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
    if (needTextRebuild) Cad2DRebuildContainerTextForGpu(tab, container);
    ClearLineCreationState(tab);
}

void Cad2DRegenerateArray2D(DATASETTAB& tab, uint64_t arrayMemoryId) {
    if (!tab.cad2d || !tab.storageObjectsMutex || arrayMemoryId == 0) return;
    std::vector<CommandToCopyThread2D> gpuCmds;
    bool needTextRebuild = false;
    uint64_t container = 0;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        ResolvedObject arrRes = FindGeometryObject2D(tab, arrayMemoryId);
        if (!arrRes || !arrRes.object || arrRes.object->isDeleted ||
            arrRes.objectType != VishwakarmaStorage::ObjectType::Array2D) {
            return;
        }
        auto* arr = static_cast<Cad2DArrayRecordCPU*>(arrRes.object);
        container = arr->memoryIDContainer;
        if (container == 0) return;

        std::vector<ResolvedObject> members;
        for (const StoredObject2D& e : tab.storageObjects2D) {
            if (!e.object || e.object->isDeleted || e.object->memoryIDGenerator != arrayMemoryId) continue;
            if (e.object->memoryIDContainer != container) continue;
            members.push_back({ e.objectType, e.object });
        }
        if (members.empty()) return;
        std::sort(members.begin(), members.end(), [](const ResolvedObject& a, const ResolvedObject& b) {
            return a.object->memoryID < b.object->memoryID;
        });
        const size_t protoCount = (std::min)(static_cast<size_t>((std::max)(1u, arr->prototypeCount)), members.size());
        std::vector<ResolvedObject> prototypes(members.begin(), members.begin() + protoCount);

        std::vector<Cad2DTransformParams> transforms;
        BuildArray2DTransforms(arr->arrayKind, arr->rows, arr->cols,
            arr->spacingXCU, arr->spacingYCU, arr->angleDeg,
            arr->polarCount, arr->polarCenterXCU, arr->polarCenterYCU,
            arr->polarTotalAngleDeg, arr->polarStepAngleDeg,
            arr->polarUseStepAngle != 0, arr->polarRotateItems != 0,
            arr->prototypeCentroidXCU, arr->prototypeCentroidYCU, transforms);

        TransactionBegin(tab, Commands::CREATE_ARRAY, TransactionKind::UserEdit);
        for (size_t i = protoCount; i < members.size(); ++i) {
            META_DATA* obj = members[i].object;
            const VishwakarmaStorage::ObjectType otype = members[i].objectType;
            RecordObjectChange(tab, obj->memoryID, TransactionOpType::SoftDelete, otype);
            obj->isDeleted = true;
            obj->dataVersion++;
            if (otype == VishwakarmaStorage::ObjectType::Text2D ||
                otype == VishwakarmaStorage::ObjectType::Dimension2D ||
                otype == VishwakarmaStorage::ObjectType::Leader2D ||
                otype == VishwakarmaStorage::ObjectType::Grid2D ||
                otype == VishwakarmaStorage::ObjectType::Table2D ||
                otype == VishwakarmaStorage::ObjectType::Paragraph2D) {
                needTextRebuild = true;
            }
            if (otype != VishwakarmaStorage::ObjectType::Text2D) {
                CommandToCopyThread2D hide{};
                hide.type = CommandToCopyThread2DType::HideObject;
                hide.tabID = tab.tabID;
                hide.id = obj->memoryID;
                hide.containerMemoryId = container;
                gpuCmds.push_back(std::move(hide));
            }
        }
        for (size_t ti = 1; ti < transforms.size(); ++ti) {
            for (const ResolvedObject& proto : prototypes) {
                CloneAndTransform2DObjectLocked(tab, container, arrayMemoryId, proto, transforms[ti],
                    gpuCmds, needTextRebuild);
            }
        }
        TransactionCommit(tab);
    }
    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
    if (needTextRebuild && container != 0) Cad2DRebuildContainerTextForGpu(tab, container);
}

namespace {
// ---- Page2D Stretch (Commands::EDIT_STRETCH) ---------------------------------------------------
// Pure geometry helpers shared verbatim between live preview and commit so preview == commit.

bool MatchEntryEnclosedInBox2D(const StoredObject2D& entry, const Cad2DBox2D& box) {
    switch (entry.objectType) {
    case VishwakarmaStorage::ObjectType::Line2D: {
        const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
        return PointInBox2D(r.x1, r.y1, box) && PointInBox2D(r.x2, r.y2, box);
    }
    case VishwakarmaStorage::ObjectType::Polyline2D: {
        const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(entry.object);
        const Cad2DPoint2D* pts = r.points.data();
        const uint32_t cnt = r.points.count();
        if (cnt == 0) return false;
        for (uint32_t i = 0; i < cnt; ++i) {
            if (!PointInBox2D(pts[i].x, pts[i].y, box)) return false;
        }
        return true;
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
        return ConvexPolyMatchesBox2D(corners, n, box, false);
    }
    case VishwakarmaStorage::ObjectType::Rectangle2D: {
        const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(entry.object);
        if (!r.IsValidGeometry()) return false;
        Cad2DDouble2 corners[4]{};
        ComputeRectangle2DCorners(r, corners);
        return ConvexPolyMatchesBox2D(corners, 4, box, false);
    }
    case VishwakarmaStorage::ObjectType::Point2D: {
        const auto& r = *static_cast<const Cad2DPointRecordCPU*>(entry.object);
        return PointInBox2D(r.x, r.y, box);
    }
    case VishwakarmaStorage::ObjectType::Circle2D: {
        const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(entry.object);
        if (r.radius <= 0.0) return false;
        return (r.centerX - r.radius >= box.minX) &&
               (r.centerX + r.radius <= box.maxX) &&
               (r.centerY - r.radius >= box.minY) &&
               (r.centerY + r.radius <= box.maxY);
    }
    case VishwakarmaStorage::ObjectType::Ellipse2D: {
        const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(entry.object);
        if (r.radiusX <= 0.0 || r.radiusY <= 0.0) return false;
        return SampleConicMatchesBox2D(r.centerX, r.centerY, r.radiusX, r.radiusY,
            r.rotationRadians, false, 0.0, 0.0, 0.0, 0.0, box, false);
    }
    case VishwakarmaStorage::ObjectType::Arc2D: {
        const auto& r = *static_cast<const Cad2DArcRecordCPU*>(entry.object);
        if (r.radiusX <= 0.0 || r.radiusY <= 0.0) return false;
        return SampleConicMatchesBox2D(r.centerX, r.centerY, r.radiusX, r.radiusY,
            r.rotationRadians, true, r.startX, r.startY, r.endX, r.endY, box, false);
    }
    case VishwakarmaStorage::ObjectType::Text2D: {
        const auto& r = *static_cast<const Cad2DTextRecordCPU*>(entry.object);
        Cad2DDouble2 corners[4]{};
        ComputeText2DCorners(r, corners);
        return ConvexPolyMatchesBox2D(corners, 4, box, false);
    }
    case VishwakarmaStorage::ObjectType::Dimension2D: {
        const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(entry.object);
        std::vector<Cad2DLineGPURecord> segs;
        BuildDimension2DGeometry(r.kind, r.p1X, r.p1Y, r.p2X, r.p2Y, r.dimLineX, r.dimLineY,
            r.textHeightCU, r.arrowSizeCU, r.textOverride.view(),
            r.printThickness, r.printThicknessMode, r.lineType, 0xFF000000u, &segs, nullptr);
        if (segs.empty()) return false;
        for (const auto& sg : segs) {
            if (!PointInBox2D(sg.x1, sg.y1, box) || !PointInBox2D(sg.x2, sg.y2, box)) return false;
        }
        return true;
    }
    case VishwakarmaStorage::ObjectType::Leader2D: {
        const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(entry.object);
        const Cad2DPoint2D* pts = r.points.data();
        const uint32_t cnt = r.points.count();
        if (cnt < 2) return false;
        for (uint32_t i = 0; i < cnt; ++i) {
            if (!PointInBox2D(pts[i].x, pts[i].y, box)) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

bool StretchLineGeometry(const Cad2DLineRecordCPU& r, const Cad2DBox2D& box,
    double dx, double dy, bool translateOnly,
    double& ox1, double& oy1, double& ox2, double& oy2) {
    const bool in1 = translateOnly || PointInBox2D(r.x1, r.y1, box);
    const bool in2 = translateOnly || PointInBox2D(r.x2, r.y2, box);
    if (!in1 && !in2) return false;
    ox1 = in1 ? (r.x1 + dx) : r.x1;
    oy1 = in1 ? (r.y1 + dy) : r.y1;
    ox2 = in2 ? (r.x2 + dx) : r.x2;
    oy2 = in2 ? (r.y2 + dy) : r.y2;
    return std::hypot(ox2 - ox1, oy2 - oy1) > 1.0e-9;
}

bool StretchPolylineGeometry(const Cad2DPolylineRecordCPU& r, const Cad2DBox2D& box,
    double dx, double dy, bool translateOnly, std::vector<Cad2DPoint2D>& outPoints) {
    const uint32_t cnt = r.points.count();
    const Cad2DPoint2D* pts = r.points.data();
    if (cnt < 2 || !pts) return false;
    outPoints.resize(cnt);
    bool anyMoved = false;
    for (uint32_t i = 0; i < cnt; ++i) {
        if (translateOnly || PointInBox2D(pts[i].x, pts[i].y, box)) {
            outPoints[i] = { pts[i].x + dx, pts[i].y + dy };
            anyMoved = true;
        } else {
            outPoints[i] = pts[i];
        }
    }
    return anyMoved;
}

bool StretchRectangleGeometry(const Cad2DRectangleRecordCPU& r, const Cad2DBox2D& box,
    double dx, double dy, bool translateOnly,
    double& ocx, double& ocy, double& ow, double& oh, double& orot) {
    double rcx = 0.0, rcy = 0.0, rw = 0.0, rh = 0.0;
    r.GetCenterAndSize(rcx, rcy, rw, rh);
    if (rw <= 0.0 || rh <= 0.0) return false;
    ocx = rcx; ocy = rcy; ow = rw; oh = rh; orot = r.rotationRadians;
    if (translateOnly) {
        ocx = rcx + dx;
        ocy = rcy + dy;
        return true;
    }
    Cad2DDouble2 corners[4]{};
    ComputeRectangle2DCorners(rcx, rcy, rw, rh, r.rotationRadians, corners);
    uint32_t mask = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        if (PointInBox2D(corners[i].x, corners[i].y, box)) mask |= (1u << i);
    }
    if (mask == 0) return false;
    if (mask == 0xFu) {
        ocx = rcx + dx;
        ocy = rcy + dy;
        return true;
    }
    if (mask == 0x5u || mask == 0xAu) {
        // Two diagonally opposite corners: translate only if center is also inside.
        if (!PointInBox2D(rcx, rcy, box)) return false;
        ocx = rcx + dx;
        ocy = rcy + dy;
        return true;
    }

    const double c = std::cos(r.rotationRadians);
    const double s = std::sin(r.rotationRadians);
    const double dU = dx * c + dy * s;
    const double dV = -dx * s + dy * c;
    double uLo = -rw * 0.5;
    double uHi = rw * 0.5;
    double vLo = -rh * 0.5;
    double vHi = rh * 0.5;

    switch (mask) {
    // 2 adjacent corners (1 edge): move that edge along its normal local axis.
    case 0x3u: vLo += dV; break; // c0, c1 (-V edge)
    case 0x6u: uHi += dU; break; // c1, c2 (+U edge)
    case 0xCu: vHi += dV; break; // c2, c3 (+V edge)
    case 0x9u: uLo += dU; break; // c3, c0 (-U edge)
    // 1 corner captured: move its two incident bounds, keeping opposite corner fixed.
    case 0x1u: uLo += dU; vLo += dV; break; // c0 (-U, -V)
    case 0x2u: uHi += dU; vLo += dV; break; // c1 (+U, -V)
    case 0x4u: uHi += dU; vHi += dV; break; // c2 (+U, +V)
    case 0x8u: uLo += dU; vHi += dV; break; // c3 (-U, +V)
    // 3 corners captured: keep the 1 outside corner anchored, move opposite bounds.
    case 0xEu: uHi += dU; vHi += dV; break; // c0 anchored
    case 0xDu: uLo += dU; vHi += dV; break; // c1 anchored
    case 0xBu: uLo += dU; vLo += dV; break; // c2 anchored
    case 0x7u: uHi += dU; vLo += dV; break; // c3 anchored
    default: return false;
    }

    const double newW = std::abs(uHi - uLo);
    const double newH = std::abs(vHi - vLo);
    if (newW <= 1.0e-6 || newH <= 1.0e-6) return false;
    const double midU = 0.5 * (uLo + uHi);
    const double midV = 0.5 * (vLo + vHi);
    ocx = rcx + midU * c - midV * s;
    ocy = rcy + midU * s + midV * c;
    ow = newW;
    oh = newH;
    return true;
}

bool StretchPolygonGeometry(const Cad2DPolygonRecordCPU& r, const Cad2DBox2D& box,
    double dx, double dy, bool translateOnly, double& ocx, double& ocy) {
    if (r.radius <= 0.0) return false;
    bool move = translateOnly || PointInBox2D(r.centerX, r.centerY, box);
    if (!move) {
        const uint32_t n = std::clamp(r.lineSegmentCount, 3u, 16u);
        const double step = 360.0 / static_cast<double>(n);
        move = true;
        for (uint32_t i = 0; i < n; ++i) {
            const double a = (r.rotationDegrees + step * i) * kDegreesToRadians;
            if (!PointInBox2D(r.centerX + std::sin(a) * r.radius,
                              r.centerY + std::cos(a) * r.radius, box)) {
                move = false;
                break;
            }
        }
    }
    if (!move) return false;
    ocx = r.centerX + dx;
    ocy = r.centerY + dy;
    return true;
}

bool StretchArcGeometry(const Cad2DArcRecordCPU& r, const Cad2DBox2D& box,
    double dx, double dy, bool translateOnly,
    double& ocx, double& ocy, double& orx, double& ory, double& orot,
    double& osx, double& osy, double& oex, double& oey) {
    if (r.radiusX <= kMinCurveRadiusCU || r.radiusY <= kMinCurveRadiusCU) return false;
    ocx = r.centerX; ocy = r.centerY; orx = r.radiusX; ory = r.radiusY; orot = r.rotationRadians;
    osx = r.startX; osy = r.startY; oex = r.endX; oey = r.endY;

    const bool inCenter = PointInBox2D(r.centerX, r.centerY, box);
    const bool inStart = PointInBox2D(r.startX, r.startY, box);
    const bool inEnd = PointInBox2D(r.endX, r.endY, box);
    if (translateOnly || (inStart && inEnd) || (inCenter && !inStart && !inEnd)) {
        ocx = r.centerX + dx; ocy = r.centerY + dy;
        osx = r.startX + dx;  osy = r.startY + dy;
        oex = r.endX + dx;    oey = r.endY + dy;
        return true;
    }
    if (!inStart && !inEnd) return false;

    // Exactly one endpoint is inside: 3-point circumcircle refit in aspect-normalized local space
    // through (newStart, oldArcMidpoint, newEnd), preserving rotation and aspect ratio.
    const double c = std::cos(r.rotationRadians);
    const double s = std::sin(r.rotationRadians);
    const double aspect = r.radiusY / r.radiusX;
    auto toNorm = [&](double wx, double wy) -> Cad2DDouble2 {
        const double ex = wx - r.centerX;
        const double ey = wy - r.centerY;
        const double lx = ex * c + ey * s;
        const double ly = (-ex * s + ey * c) / aspect;
        return { lx, ly };
    };
    const Cad2DDouble2 oldStartN = toNorm(r.startX, r.startY);
    const Cad2DDouble2 oldEndN = toNorm(r.endX, r.endY);
    const double a0 = std::atan2(oldStartN.y, oldStartN.x);
    const double a1 = std::atan2(oldEndN.y, oldEndN.x);
    double sweep = a1 - a0;
    while (sweep <= 0.0) sweep += 2.0 * kPi2D;
    const double aMid = a0 + 0.5 * sweep;
    const Cad2DDouble2 p1{ r.radiusX * std::cos(aMid), r.radiusX * std::sin(aMid) };

    const double nsx = inStart ? (r.startX + dx) : r.startX;
    const double nsy = inStart ? (r.startY + dy) : r.startY;
    const double nex = inEnd ? (r.endX + dx) : r.endX;
    const double ney = inEnd ? (r.endY + dy) : r.endY;
    const Cad2DDouble2 p0 = toNorm(nsx, nsy);
    const Cad2DDouble2 p2 = toNorm(nex, ney);

    const double denom = 2.0 * (p0.x * (p1.y - p2.y) + p1.x * (p2.y - p0.y) + p2.x * (p0.y - p1.y));
    if (std::abs(denom) <= 1.0e-9) return false;
    const double p0Sq = p0.x * p0.x + p0.y * p0.y;
    const double p1Sq = p1.x * p1.x + p1.y * p1.y;
    const double p2Sq = p2.x * p2.x + p2.y * p2.y;
    const double ux = (p0Sq * (p1.y - p2.y) + p1Sq * (p2.y - p0.y) + p2Sq * (p0.y - p1.y)) / denom;
    const double uy = (p0Sq * (p2.x - p1.x) + p1Sq * (p0.x - p2.x) + p2Sq * (p1.x - p0.x)) / denom;
    const double newRx = std::hypot(p0.x - ux, p0.y - uy);
    const double newRy = newRx * aspect;
    if (!std::isfinite(newRx) || !std::isfinite(newRy) ||
        newRx <= kMinCurveRadiusCU || newRy <= kMinCurveRadiusCU ||
        newRx > 1.0e8 || newRy > 1.0e8) {
        return false;
    }

    const double localCx = ux;
    const double localCy = uy * aspect;
    ocx = r.centerX + localCx * c - localCy * s;
    ocy = r.centerY + localCx * s + localCy * c;
    orx = newRx;
    ory = newRy;

    auto wrap2Pi = [](double a) {
        double w = std::fmod(a, 2.0 * kPi2D);
        if (w < 0.0) w += 2.0 * kPi2D;
        return w;
    };
    const double t0 = std::atan2(p0.y - uy, p0.x - ux);
    const double t1 = std::atan2(p1.y - uy, p1.x - ux);
    const double t2 = std::atan2(p2.y - uy, p2.x - ux);
    if (wrap2Pi(t1 - t0) <= wrap2Pi(t2 - t0)) {
        osx = nsx; osy = nsy; oex = nex; oey = ney;
    } else {
        osx = nex; osy = ney; oex = nsx; oey = nsy;
    }
    return true;
}

bool StretchDimensionGeometry(const Cad2DDimensionRecordCPU& r, const Cad2DBox2D& box,
    double dx, double dy, bool translateOnly,
    double& op1x, double& op1y, double& op2x, double& op2y, double& odlx, double& odly) {
    const bool in1 = translateOnly || PointInBox2D(r.p1X, r.p1Y, box);
    const bool in2 = translateOnly || PointInBox2D(r.p2X, r.p2Y, box);
    const bool inDL = translateOnly || PointInBox2D(r.dimLineX, r.dimLineY, box);
    if (!in1 && !in2 && !inDL) return false;
    op1x = in1 ? (r.p1X + dx) : r.p1X;
    op1y = in1 ? (r.p1Y + dy) : r.p1Y;
    op2x = in2 ? (r.p2X + dx) : r.p2X;
    op2y = in2 ? (r.p2Y + dy) : r.p2Y;
    odlx = inDL ? (r.dimLineX + dx) : r.dimLineX;
    odly = inDL ? (r.dimLineY + dy) : r.dimLineY;
    return true;
}

bool StretchLeaderGeometry(const Cad2DLeaderRecordCPU& r, const Cad2DBox2D& box,
    double dx, double dy, bool translateOnly, std::vector<Cad2DPoint2D>& outPoints) {
    const uint32_t cnt = r.points.count();
    const Cad2DPoint2D* pts = r.points.data();
    if (cnt < 2 || !pts) return false;
    outPoints.resize(cnt);
    bool anyMoved = false;
    for (uint32_t i = 0; i < cnt; ++i) {
        if (translateOnly || PointInBox2D(pts[i].x, pts[i].y, box)) {
            outPoints[i] = { pts[i].x + dx, pts[i].y + dy };
            anyMoved = true;
        } else {
            outPoints[i] = pts[i];
        }
    }
    return anyMoved;
}

bool FinalizeStretch2DWindow(DATASETTAB& tab, double axCU, double ayCU, double bxCU, double byCU) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return false;
    TabCad2DStorage& s = *tab.cad2d;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return false;

    const Cad2DBox2D box{
        (std::min)(axCU, bxCU), (std::min)(ayCU, byCU),
        (std::max)(axCU, bxCU), (std::max)(ayCU, byCU)
    };
    if ((box.maxX - box.minX) <= 1.0e-9 && (box.maxY - box.minY) <= 1.0e-9) {
        s.stretchTargets.clear();
        s.stretchStep.store(0, std::memory_order_release);
        return false;
    }

    std::vector<TabCad2DStorage::Stretch2DTarget> targets;
    std::unordered_map<uint64_t, bool> insertAllEnclosed;
    std::unordered_map<uint64_t, std::vector<TabCad2DStorage::Stretch2DTarget>> insertMembers;

    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted || entry.object->memoryIDContainer != container) {
                continue;
            }
            if (!VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType)) continue;

            const uint16_t li = LayerIndexOfObject(entry.objectType, entry.object);
            const bool layerBlocked = IsObjectLayerHiddenLocked(tab, entry.object, li) ||
                                      IsObjectLayerLockedLocked(tab, entry.object, li);

            const uint64_t genId = entry.object->memoryIDGenerator;
            bool isAssetMember = false;
            if (genId != 0) {
                ResolvedObject parent = FindGeometryObject2D(tab, genId);
                isAssetMember = parent && !parent.object->isDeleted &&
                    parent.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert;
            }

            if (isAssetMember) {
                if (layerBlocked) {
                    insertAllEnclosed[genId] = false;
                    continue;
                }
                const bool enclosed = MatchEntryEnclosedInBox2D(entry, box);
                auto it = insertAllEnclosed.find(genId);
                if (it == insertAllEnclosed.end()) insertAllEnclosed[genId] = enclosed;
                else if (!enclosed) it->second = false;
                insertMembers[genId].push_back({ entry.memoryId, entry.objectType, true });
                continue;
            }

            if (layerBlocked) continue;

            switch (entry.objectType) {
            case VishwakarmaStorage::ObjectType::Line2D: {
                const auto& r = *static_cast<const Cad2DLineRecordCPU*>(entry.object);
                if (PointInBox2D(r.x1, r.y1, box) || PointInBox2D(r.x2, r.y2, box)) {
                    targets.push_back({ entry.memoryId, entry.objectType, false });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                const uint32_t cnt = r.points.count();
                for (uint32_t i = 0; i < cnt; ++i) {
                    if (PointInBox2D(pts[i].x, pts[i].y, box)) {
                        targets.push_back({ entry.memoryId, entry.objectType, false });
                        break;
                    }
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                const auto& r = *static_cast<const Cad2DPointRecordCPU*>(entry.object);
                if (PointInBox2D(r.x, r.y, box)) {
                    targets.push_back({ entry.memoryId, entry.objectType, true });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(entry.object);
                if (r.IsValidGeometry()) {
                    Cad2DDouble2 corners[4]{};
                    ComputeRectangle2DCorners(r, corners);
                    bool anyIn = false;
                    for (int i = 0; i < 4; ++i) {
                        if (PointInBox2D(corners[i].x, corners[i].y, box)) { anyIn = true; break; }
                    }
                    if (anyIn) targets.push_back({ entry.memoryId, entry.objectType, false });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(entry.object);
                double ocx = 0.0, ocy = 0.0;
                if (StretchPolygonGeometry(r, box, 0.0, 0.0, false, ocx, ocy)) {
                    targets.push_back({ entry.memoryId, entry.objectType, true });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(entry.object);
                if (r.radius > 0.0 && PointInBox2D(r.centerX, r.centerY, box)) {
                    targets.push_back({ entry.memoryId, entry.objectType, true });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Ellipse2D: {
                const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(entry.object);
                if (r.radiusX > 0.0 && r.radiusY > 0.0 && PointInBox2D(r.centerX, r.centerY, box)) {
                    targets.push_back({ entry.memoryId, entry.objectType, true });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Arc2D: {
                const auto& r = *static_cast<const Cad2DArcRecordCPU*>(entry.object);
                if (r.radiusX > kMinCurveRadiusCU && r.radiusY > kMinCurveRadiusCU &&
                    (PointInBox2D(r.centerX, r.centerY, box) ||
                     PointInBox2D(r.startX, r.startY, box) ||
                     PointInBox2D(r.endX, r.endY, box))) {
                    targets.push_back({ entry.memoryId, entry.objectType, false });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Text2D: {
                if (MatchEntryEnclosedInBox2D(entry, box)) {
                    targets.push_back({ entry.memoryId, entry.objectType, true });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(entry.object);
                if (PointInBox2D(r.p1X, r.p1Y, box) ||
                    PointInBox2D(r.p2X, r.p2Y, box) ||
                    PointInBox2D(r.dimLineX, r.dimLineY, box)) {
                    targets.push_back({ entry.memoryId, entry.objectType, false });
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                const uint32_t cnt = r.points.count();
                if (cnt >= 2 && pts) {
                    for (uint32_t i = 0; i < cnt; ++i) {
                        if (PointInBox2D(pts[i].x, pts[i].y, box)) {
                            targets.push_back({ entry.memoryId, entry.objectType, false });
                            break;
                        }
                    }
                }
                break;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(entry.object);
                const Cad2DNurbsControlPoint* cps = r.controlPoints.data();
                const uint32_t cnt = r.controlPoints.count();
                if (cnt >= 2 && cps) {
                    for (uint32_t i = 0; i < cnt; ++i) {
                        if (PointInBox2D(cps[i].x, cps[i].y, box)) {
                            targets.push_back({ entry.memoryId, entry.objectType, false });
                            break;
                        }
                    }
                }
                break;
            }
            default:
                break;
            }
        }

        // Asset2DInsert translates as a whole only when ALL live members are wholly enclosed.
        for (const auto& [genId, allEnclosed] : insertAllEnclosed) {
            if (!allEnclosed) continue;
            auto mit = insertMembers.find(genId);
            if (mit == insertMembers.end() || mit->second.empty()) continue;
            targets.push_back({ genId, VishwakarmaStorage::ObjectType::Asset2DInsert, true });
            for (const auto& m : mit->second) {
                targets.push_back(m);
            }
        }
    }

    if (targets.empty()) {
        s.stretchTargets.clear();
        s.stretchStep.store(0, std::memory_order_release);
        return false;
    }

    s.stretchBoxMinXCU = box.minX;
    s.stretchBoxMinYCU = box.minY;
    s.stretchBoxMaxXCU = box.maxX;
    s.stretchBoxMaxYCU = box.maxY;
    s.stretchTargets = std::move(targets);
    s.stretchStep.store(2, std::memory_order_release);
    return true;
}

void AppendStretchPreview(DATASETTAB& tab, TabCad2DStorage& s, double xCU, double yCU,
    Cad2DPreviewGpu& out) {
    if (!tab.storageObjectsMutex) return;
    const uint32_t step = s.stretchStep.load(std::memory_order_acquire);

    auto appendBox = [&](double x0, double y0, double x1, double y1) {
        const double w = std::abs(x1 - x0);
        const double h = std::abs(y1 - y0);
        if (w <= 1.0e-6 && h <= 1.0e-6) return;
        const uint32_t boxColor = 0xFF45A028u; // Green crossing-window hue (ABGR)
        out.lines.push_back(ToGpuLineRecord(x0, y0, x1, y0, 1.0f, Cad2DLineWeightMode::ScreenPixel, boxColor, Cad2DLineType::Dashed));
        out.lines.push_back(ToGpuLineRecord(x1, y0, x1, y1, 1.0f, Cad2DLineWeightMode::ScreenPixel, boxColor, Cad2DLineType::Dashed));
        out.lines.push_back(ToGpuLineRecord(x1, y1, x0, y1, 1.0f, Cad2DLineWeightMode::ScreenPixel, boxColor, Cad2DLineType::Dashed));
        out.lines.push_back(ToGpuLineRecord(x0, y1, x0, y0, 1.0f, Cad2DLineWeightMode::ScreenPixel, boxColor, Cad2DLineType::Dashed));
    };

    if (step == 1) {
        appendBox(s.stretchCorner1XCU, s.stretchCorner1YCU, xCU, yCU);
        return;
    }
    if (step == 2) {
        appendBox(s.stretchBoxMinXCU, s.stretchBoxMinYCU, s.stretchBoxMaxXCU, s.stretchBoxMaxYCU);
        return;
    }
    if (step != 3 || s.stretchTargets.empty()) return;

    const double p1x = s.stretchP1XCU.load(std::memory_order_acquire);
    const double p1y = s.stretchP1YCU.load(std::memory_order_acquire);
    const double dx = xCU - p1x;
    const double dy = yCU - p1y;
    if (std::hypot(dx, dy) <= 1.0e-9) {
        appendBox(s.stretchBoxMinXCU, s.stretchBoxMinYCU, s.stretchBoxMaxXCU, s.stretchBoxMaxYCU);
        return;
    }

    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;
    const Cad2DBox2D box{ s.stretchBoxMinXCU, s.stretchBoxMinYCU, s.stretchBoxMaxXCU, s.stretchBoxMaxYCU };

    out.lines.push_back(MakePreviewLineGpu(p1x, p1y, xCU, yCU));

    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
    std::vector<Cad2DPoint2D> polyPts;
    for (const auto& t : s.stretchTargets) {
        if (t.objectType == VishwakarmaStorage::ObjectType::Asset2DInsert) continue;
        ResolvedObject res = FindGeometryObject2D(tab, t.objectId);
        if (!res || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
        switch (res.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& r = *static_cast<const Cad2DLineRecordCPU*>(res.object);
            double x1, y1, x2, y2;
            if (StretchLineGeometry(r, box, dx, dy, t.translateOnly, x1, y1, x2, y2)) {
                out.lines.push_back(ToGpuLineRecord(x1, y1, x2, y2,
                    r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR));
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Polyline2D: {
            const auto& r = *static_cast<const Cad2DPolylineRecordCPU*>(res.object);
            if (StretchPolylineGeometry(r, box, dx, dy, t.translateOnly, polyPts)) {
                AppendPolylineLineRecords(polyPts.data(), static_cast<uint32_t>(polyPts.size()),
                    r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR, out.lines,
                    Cad2DLineType::Solid, r.isClosed != 0);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Polygon2D: {
            const auto& r = *static_cast<const Cad2DPolygonRecordCPU*>(res.object);
            double cx, cy;
            if (StretchPolygonGeometry(r, box, dx, dy, t.translateOnly, cx, cy)) {
                AppendPolygonLineRecords(cx, cy, r.radius, r.lineSegmentCount, r.rotationDegrees,
                    r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR, out.lines);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Rectangle2D: {
            const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(res.object);
            double cx, cy, w, h, rot;
            if (StretchRectangleGeometry(r, box, dx, dy, t.translateOnly, cx, cy, w, h, rot)) {
                AppendRectangleLineRecords(cx, cy, w, h, rot,
                    r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR, out.lines);
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Point2D: {
            const auto& r = *static_cast<const Cad2DPointRecordCPU*>(res.object);
            AppendPointLineRecords(r.x + dx, r.y + dy, r.sizePx, kCad2DPreviewColorABGR, out.lines);
            break;
        }
        case VishwakarmaStorage::ObjectType::Circle2D: {
            const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(res.object);
            out.curves.push_back(ToGpuCircleRecord(r.centerX + dx, r.centerY + dy, r.radius,
                r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR));
            break;
        }
        case VishwakarmaStorage::ObjectType::Ellipse2D: {
            const auto& r = *static_cast<const Cad2DEllipseRecordCPU*>(res.object);
            out.curves.push_back(ToGpuEllipseRecord(r.centerX + dx, r.centerY + dy, r.radiusX, r.radiusY,
                r.rotationRadians, r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR));
            break;
        }
        case VishwakarmaStorage::ObjectType::Arc2D: {
            const auto& r = *static_cast<const Cad2DArcRecordCPU*>(res.object);
            double cx, cy, rx, ry, rot, sx, sy, ex, ey;
            if (StretchArcGeometry(r, box, dx, dy, t.translateOnly, cx, cy, rx, ry, rot, sx, sy, ex, ey)) {
                out.curves.push_back(ToGpuArcRecord(cx, cy, rx, ry, rot, sx, sy, ex, ey,
                    r.printThickness, r.printThicknessMode, kCad2DPreviewColorABGR));
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Text2D: {
            const auto& r = *static_cast<const Cad2DTextRecordCPU*>(res.object);
            AppendTextGeometry(r.x + dx, r.y + dy, r.textHeightCU, r.rotationRadians, kCad2DPreviewColorABGR,
                r.font, r.justification, r.xOffsetCU, r.yOffsetCU, r.text.view(),
                out.textVertices, out.textIndices);
            break;
        }
        case VishwakarmaStorage::ObjectType::Dimension2D: {
            const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(res.object);
            double p1x2, p1y2, p2x2, p2y2, dlx2, dly2;
            if (StretchDimensionGeometry(r, box, dx, dy, t.translateOnly, p1x2, p1y2, p2x2, p2y2, dlx2, dly2)) {
                Dimension2DTextLayout lay{};
                BuildDimension2DGeometry(r.kind, p1x2, p1y2, p2x2, p2y2, dlx2, dly2,
                    r.textHeightCU, r.arrowSizeCU, r.textOverride.view(),
                    1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, kCad2DPreviewColorABGR,
                    &out.lines, &lay);
                if (!lay.text.empty()) {
                    AppendTextGeometry(lay.x, lay.y, r.textHeightCU, lay.rotationRadians, kCad2DPreviewColorABGR,
                        0, lay.justification, 0.0f, 0.0f, lay.text, out.textVertices, out.textIndices);
                }
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Leader2D: {
            const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(res.object);
            if (StretchLeaderGeometry(r, box, dx, dy, t.translateOnly, polyPts)) {
                Dimension2DTextLayout lay{};
                BuildLeader2DGeometry(polyPts.data(), static_cast<uint32_t>(polyPts.size()), r.text.view(),
                    r.textHeightCU, r.arrowSizeCU,
                    1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, kCad2DPreviewColorABGR,
                    &out.lines, &lay);
                if (!lay.text.empty()) {
                    AppendTextGeometry(lay.x, lay.y, r.textHeightCU, 0.0f, kCad2DPreviewColorABGR,
                        0, lay.justification, 0.0f, 0.0f, lay.text, out.textVertices, out.textIndices);
                }
            }
            break;
        }
        case VishwakarmaStorage::ObjectType::Nurbs2D: {
            const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(res.object);
            const uint32_t cnt = r.controlPoints.count();
            const Cad2DNurbsControlPoint* src = r.controlPoints.data();
            if (cnt >= 2 && src) {
                std::vector<Cad2DNurbsControlPoint> cps(src, src + cnt);
                for (uint32_t i = 0; i < cnt; ++i) {
                    if (t.translateOnly || PointInBox2D(cps[i].x, cps[i].y, box)) {
                        cps[i].x += dx; cps[i].y += dy;
                    }
                }
                AppendNurbsLineRecords(cps.data(), cnt, r.knots.data(), r.knots.count(),
                    r.degree, r.isClosed != 0, r.printThickness, r.printThicknessMode,
                    Cad2DLineType::Solid, kCad2DPreviewColorABGR, out.lines);
            }
            break;
        }
        default:
            break;
        }
    }
}

void ApplyStretch2D(DATASETTAB& tab, double dx, double dy) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return;
    if (std::hypot(dx, dy) <= 1.0e-9) return;
    TabCad2DStorage& s = *tab.cad2d;
    if (s.stretchTargets.empty()) return;
    const uint64_t container = Cad2DFindTargetPage2DMemoryId(tab);
    if (container == 0) return;

    const Cad2DBox2D box{ s.stretchBoxMinXCU, s.stretchBoxMinYCU, s.stretchBoxMaxXCU, s.stretchBoxMaxYCU };
    std::vector<CommandToCopyThread2D> gpuCmds;
    bool needTextRebuild = false;
    bool anyChanged = false;

    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        TransactionBegin(tab, Commands::EDIT_STRETCH, TransactionKind::UserEdit);

        auto emitModify = [&](VishwakarmaStorage::ObjectType type, META_DATA* obj) {
            obj->dataVersion++;
            anyChanged = true;
            if (type == VishwakarmaStorage::ObjectType::Text2D) {
                needTextRebuild = true;
                return;
            }
            if (type == VishwakarmaStorage::ObjectType::Dimension2D ||
                type == VishwakarmaStorage::ObjectType::Leader2D) {
                needTextRebuild = true;
            }
            CommandToCopyThread2D cmd{};
            if (BuildGpuCommandFor2DObject(tab, type, obj, true, cmd)) {
                gpuCmds.push_back(std::move(cmd));
            }
        };

        std::vector<Cad2DPoint2D> polyPts;
        for (const auto& t : s.stretchTargets) {
            ResolvedObject res = FindGeometryObject2D(tab, t.objectId);
            if (!res || res.object->isDeleted || res.object->memoryIDContainer != container) continue;
            switch (res.objectType) {
            case VishwakarmaStorage::ObjectType::Asset2DInsert: {
                auto* ins = static_cast<Cad2DAssetInsertRecordCPU*>(res.object);
                RecordObjectChange(tab, ins->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Asset2DInsert);
                ins->x += dx;
                ins->y += dy;
                ins->dataVersion++;
                anyChanged = true;
                break;
            }
            case VishwakarmaStorage::ObjectType::Line2D: {
                auto* r = static_cast<Cad2DLineRecordCPU*>(res.object);
                double x1, y1, x2, y2;
                if (!StretchLineGeometry(*r, box, dx, dy, t.translateOnly, x1, y1, x2, y2)) break;
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Line2D);
                r->x1 = x1; r->y1 = y1; r->x2 = x2; r->y2 = y2;
                emitModify(VishwakarmaStorage::ObjectType::Line2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Polyline2D: {
                auto* r = static_cast<Cad2DPolylineRecordCPU*>(res.object);
                if (!StretchPolylineGeometry(*r, box, dx, dy, t.translateOnly, polyPts)) break;
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Polyline2D);
                r->setPoints(polyPts);
                emitModify(VishwakarmaStorage::ObjectType::Polyline2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Polygon2D: {
                auto* r = static_cast<Cad2DPolygonRecordCPU*>(res.object);
                double cx, cy;
                if (!StretchPolygonGeometry(*r, box, dx, dy, t.translateOnly, cx, cy)) break;
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Polygon2D);
                r->centerX = cx; r->centerY = cy;
                emitModify(VishwakarmaStorage::ObjectType::Polygon2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                auto* r = static_cast<Cad2DRectangleRecordCPU*>(res.object);
                double cx, cy, w, h, rot;
                if (!StretchRectangleGeometry(*r, box, dx, dy, t.translateOnly, cx, cy, w, h, rot)) break;
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Rectangle2D);
                r->SetFromCenterAndSize(cx, cy, w, h);
                r->rotationRadians = rot;
                emitModify(VishwakarmaStorage::ObjectType::Rectangle2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                auto* r = static_cast<Cad2DPointRecordCPU*>(res.object);
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Point2D);
                r->x += dx; r->y += dy;
                emitModify(VishwakarmaStorage::ObjectType::Point2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                auto* r = static_cast<Cad2DCircleRecordCPU*>(res.object);
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Circle2D);
                r->centerX += dx; r->centerY += dy;
                emitModify(VishwakarmaStorage::ObjectType::Circle2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Ellipse2D: {
                auto* r = static_cast<Cad2DEllipseRecordCPU*>(res.object);
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Ellipse2D);
                r->centerX += dx; r->centerY += dy;
                emitModify(VishwakarmaStorage::ObjectType::Ellipse2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Arc2D: {
                auto* r = static_cast<Cad2DArcRecordCPU*>(res.object);
                double cx, cy, rx, ry, rot, sx, sy, ex, ey;
                if (!StretchArcGeometry(*r, box, dx, dy, t.translateOnly, cx, cy, rx, ry, rot, sx, sy, ex, ey)) break;
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Arc2D);
                r->centerX = cx; r->centerY = cy; r->radiusX = rx; r->radiusY = ry; r->rotationRadians = rot;
                r->startX = sx; r->startY = sy; r->endX = ex; r->endY = ey;
                emitModify(VishwakarmaStorage::ObjectType::Arc2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Text2D: {
                auto* r = static_cast<Cad2DTextRecordCPU*>(res.object);
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Text2D);
                r->x += dx; r->y += dy;
                emitModify(VishwakarmaStorage::ObjectType::Text2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                auto* r = static_cast<Cad2DDimensionRecordCPU*>(res.object);
                double p1x, p1y, p2x, p2y, dlx, dly;
                if (!StretchDimensionGeometry(*r, box, dx, dy, t.translateOnly, p1x, p1y, p2x, p2y, dlx, dly)) break;
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Dimension2D);
                r->p1X = p1x; r->p1Y = p1y; r->p2X = p2x; r->p2Y = p2y; r->dimLineX = dlx; r->dimLineY = dly;
                emitModify(VishwakarmaStorage::ObjectType::Dimension2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                auto* r = static_cast<Cad2DLeaderRecordCPU*>(res.object);
                if (!StretchLeaderGeometry(*r, box, dx, dy, t.translateOnly, polyPts)) break;
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Leader2D);
                r->setPoints(polyPts);
                emitModify(VishwakarmaStorage::ObjectType::Leader2D, r);
                break;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                auto* r = static_cast<Cad2DNurbsRecordCPU*>(res.object);
                const uint32_t cnt = r->controlPoints.count();
                const Cad2DNurbsControlPoint* src = r->controlPoints.data();
                if (cnt < 2 || !src) break;
                std::vector<Cad2DNurbsControlPoint> cps(src, src + cnt);
                for (uint32_t i = 0; i < cnt; ++i) {
                    if (t.translateOnly || PointInBox2D(cps[i].x, cps[i].y, box)) {
                        cps[i].x += dx; cps[i].y += dy;
                    }
                }
                RecordObjectChange(tab, r->memoryID, TransactionOpType::Update, VishwakarmaStorage::ObjectType::Nurbs2D);
                r->setControlPoints(cps);
                emitModify(VishwakarmaStorage::ObjectType::Nurbs2D, r);
                break;
            }
            default:
                break;
            }
        }

        if (anyChanged) TransactionCommit(tab);
        else TransactionAbort(tab);
    }

    if (!gpuCmds.empty()) EnqueueCad2DGpuCommandBatch(gpuCmds);
    if (needTextRebuild) Cad2DRebuildContainerTextForGpu(tab, container);
}

void HandleStretch2DDisplacementClick(DATASETTAB& tab, double xCU, double yCU) {
    if (!tab.cad2d) return;
    TabCad2DStorage& s = *tab.cad2d;
    if (!s.stretchMode.load(std::memory_order_acquire)) return;
    const uint32_t step = s.stretchStep.load(std::memory_order_acquire);
    if (step == 2) {
        s.stretchP1XCU.store(xCU, std::memory_order_release);
        s.stretchP1YCU.store(yCU, std::memory_order_release);
        s.stretchStep.store(3, std::memory_order_release);
        return;
    }
    if (step == 3) {
        const double p1x = s.stretchP1XCU.load(std::memory_order_acquire);
        const double p1y = s.stretchP1YCU.load(std::memory_order_acquire);
        const double dx = xCU - p1x;
        const double dy = yCU - p1y;
        if (std::hypot(dx, dy) <= 1.0e-9) return;
        ApplyStretch2D(tab, dx, dy);
        ClearLineCreationState(tab); // One-shot; re-arm from the ribbon.
    }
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

// ---- Direct Numerical Input (2D) ---------------------------------------------------------------
// Engineering-thread private state + lock-free overlay publication. Keystrokes NEVER mutate
// Cad2DPageGPU or arena objects; only the mapped preview buffer and DirectNumericInputChannel
// are updated until Enter commits the resolved point via the existing Handle*Click handlers.

enum class Cad2DNumericTool : uint8_t {
    None = 0,
    Line, Polyline, Polygon, Rectangle, Point,
    Circle, Ellipse, Arc, Text,
    Dimension, RadiusDim, Leader, AssetInsert,
    Move, Copy, Offset, Mirror, Rotate, Scale, Stretch,
    ArrayPolarCenter, Nurbs, Grid2D, RevCloud, Paragraph, Table
};

struct Cad2DNumericContext {
    Cad2DNumericTool tool = Cad2DNumericTool::None;
    uint32_t step = 0;
    bool hasAnchor = false;
    double anchorX = 0.0;
    double anchorY = 0.0;
};

constexpr double kNumPi = 3.14159265358979323846;

Cad2DNumericContext Cad2DActiveToolNumericContext(TabCad2DStorage& s) {
    Cad2DNumericContext ctx{};
    if (s.lineCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Line;
        if (s.lineCreationHasPreviousPoint.load(std::memory_order_acquire)) {
            ctx.step = 1; ctx.hasAnchor = true;
            ctx.anchorX = s.lineCreationPreviousXCU.load(std::memory_order_acquire);
            ctx.anchorY = s.lineCreationPreviousYCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.polylineCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Polyline;
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        if (!s.polylineCreationPoints.empty()) {
            ctx.step = 1; ctx.hasAnchor = true;
            ctx.anchorX = s.polylineCreationPoints.back().x;
            ctx.anchorY = s.polylineCreationPoints.back().y;
        }
        return ctx;
    }
    if (s.polygonCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Polygon;
        if (s.polygonCreationHasCenter.load(std::memory_order_acquire)) {
            ctx.step = 1; ctx.hasAnchor = true;
            ctx.anchorX = s.polygonCreationCenterXCU.load(std::memory_order_acquire);
            ctx.anchorY = s.polygonCreationCenterYCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.rectangleCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Rectangle;
        if (s.rectangleCreationHasFirstCorner.load(std::memory_order_acquire)) {
            ctx.step = 1; ctx.hasAnchor = true;
            ctx.anchorX = s.rectangleCreationFirstXCU.load(std::memory_order_acquire);
            ctx.anchorY = s.rectangleCreationFirstYCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.pointCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Point;
        return ctx;
    }
    if (s.circleCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Circle;
        if (s.circleCreationHasCenter.load(std::memory_order_acquire)) {
            ctx.step = 1; ctx.hasAnchor = true;
            ctx.anchorX = s.circleCreationCenterXCU.load(std::memory_order_acquire);
            ctx.anchorY = s.circleCreationCenterYCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.ellipseCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Ellipse;
        ctx.step = s.ellipseCreationStep.load(std::memory_order_acquire);
        if (ctx.step > 0) {
            ctx.hasAnchor = true;
            ctx.anchorX = s.ellipseCreationCenterXCU.load(std::memory_order_acquire);
            ctx.anchorY = s.ellipseCreationCenterYCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.arcCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Arc;
        ctx.step = s.arcCreationStep.load(std::memory_order_acquire);
        if (ctx.step > 0) {
            ctx.hasAnchor = true;
            ctx.anchorX = s.arcCreationCenterXCU.load(std::memory_order_acquire);
            ctx.anchorY = s.arcCreationCenterYCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.textCreationMode.load(std::memory_order_acquire)) {
        // Excluded while literal text entry is active after anchor click.
        if (!s.textCreationHasAnchor.load(std::memory_order_acquire)) {
            ctx.tool = Cad2DNumericTool::Text;
        }
        return ctx;
    }
    if (s.dimensionCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Dimension;
        ctx.step = s.dimensionCreationStep.load(std::memory_order_acquire);
        if (ctx.step == 1) {
            ctx.hasAnchor = true;
            ctx.anchorX = s.dimensionP1XCU.load(std::memory_order_acquire);
            ctx.anchorY = s.dimensionP1YCU.load(std::memory_order_acquire);
        } else if (ctx.step >= 2) {
            ctx.hasAnchor = true;
            ctx.anchorX = s.dimensionP2XCU.load(std::memory_order_acquire);
            ctx.anchorY = s.dimensionP2YCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.radiusDimCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::RadiusDim;
        if (s.radiusDimHasCircle.load(std::memory_order_acquire)) {
            ctx.step = 1; ctx.hasAnchor = true;
            ctx.anchorX = s.radiusDimCenterXCU.load(std::memory_order_acquire);
            ctx.anchorY = s.radiusDimCenterYCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.leaderCreationMode.load(std::memory_order_acquire)) {
        if (!s.leaderTextEntryMode.load(std::memory_order_acquire)) {
            ctx.tool = Cad2DNumericTool::Leader;
            std::lock_guard<std::mutex> lock(s.toolDraftMutex);
            if (!s.leaderCreationPoints.empty()) {
                ctx.step = 1; ctx.hasAnchor = true;
                ctx.anchorX = s.leaderCreationPoints.back().x;
                ctx.anchorY = s.leaderCreationPoints.back().y;
            }
        }
        return ctx;
    }
    if (s.assetInsertMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::AssetInsert;
        return ctx;
    }
    const auto tk = static_cast<Cad2DTransformKind>(s.transform2DKind.load(std::memory_order_acquire));
    if (tk != Cad2DTransformKind::None) {
        switch (tk) {
        case Cad2DTransformKind::Move:   ctx.tool = Cad2DNumericTool::Move; break;
        case Cad2DTransformKind::Copy:   ctx.tool = Cad2DNumericTool::Copy; break;
        case Cad2DTransformKind::Offset: ctx.tool = Cad2DNumericTool::Offset; break;
        case Cad2DTransformKind::Mirror: ctx.tool = Cad2DNumericTool::Mirror; break;
        case Cad2DTransformKind::Rotate: ctx.tool = Cad2DNumericTool::Rotate; break;
        case Cad2DTransformKind::Scale:  ctx.tool = Cad2DNumericTool::Scale; break;
        default: return ctx;
        }
        ctx.step = s.transform2DStep.load(std::memory_order_acquire);
        if (ctx.step == 1) {
            ctx.hasAnchor = true;
            ctx.anchorX = s.transform2DP1XCU.load(std::memory_order_acquire);
            ctx.anchorY = s.transform2DP1YCU.load(std::memory_order_acquire);
        } else if (ctx.step >= 2) {
            ctx.hasAnchor = true;
            ctx.anchorX = s.transform2DP2XCU.load(std::memory_order_acquire);
            ctx.anchorY = s.transform2DP2YCU.load(std::memory_order_acquire);
        }
        return ctx;
    }
    if (s.stretchMode.load(std::memory_order_acquire)) {
        const uint32_t step = s.stretchStep.load(std::memory_order_acquire);
        if (step >= 2) {
            ctx.tool = Cad2DNumericTool::Stretch;
            ctx.step = step;
            if (step >= 3) {
                ctx.hasAnchor = true;
                ctx.anchorX = s.stretchP1XCU.load(std::memory_order_acquire);
                ctx.anchorY = s.stretchP1YCU.load(std::memory_order_acquire);
            }
        }
        return ctx;
    }
    if (s.arrayMode.load(std::memory_order_acquire)) {
        if (s.arrayKind.load(std::memory_order_acquire) == 1u &&
            !s.arrayPolarHasCenter.load(std::memory_order_acquire)) {
            ctx.tool = Cad2DNumericTool::ArrayPolarCenter;
        }
        return ctx;
    }
    if (s.nurbsCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Nurbs;
        std::lock_guard<std::mutex> lock(s.toolDraftMutex);
        if (!s.nurbsCreationPoints.empty()) {
            ctx.step = 1; ctx.hasAnchor = true;
            ctx.anchorX = s.nurbsCreationPoints.back().x;
            ctx.anchorY = s.nurbsCreationPoints.back().y;
        }
        return ctx;
    }
    if (s.grid2DCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Grid2D;
        return ctx;
    }
    if (s.revCloudCreationMode.load(std::memory_order_acquire)) {
        const uint32_t mode = s.revCloudInputMode.load(std::memory_order_acquire);
        if (mode != 2u) {
            ctx.tool = Cad2DNumericTool::RevCloud;
            if (mode == 0u && s.revCloudHasFirstCorner.load(std::memory_order_acquire)) {
                ctx.step = 1; ctx.hasAnchor = true;
                ctx.anchorX = s.revCloudFirstXCU.load(std::memory_order_acquire);
                ctx.anchorY = s.revCloudFirstYCU.load(std::memory_order_acquire);
            } else if (mode == 1u) {
                std::lock_guard<std::mutex> lock(s.toolDraftMutex);
                if (!s.revCloudPoints.empty()) {
                    ctx.step = 1; ctx.hasAnchor = true;
                    ctx.anchorX = s.revCloudPoints.back().x;
                    ctx.anchorY = s.revCloudPoints.back().y;
                }
            }
        }
        return ctx;
    }
    if (s.paragraphCreationMode.load(std::memory_order_acquire)) {
        const uint32_t step = s.paragraphCreationStep.load(std::memory_order_acquire);
        if (step < 2u) {
            ctx.tool = Cad2DNumericTool::Paragraph;
            ctx.step = step;
            if (step == 1u) {
                ctx.hasAnchor = true;
                ctx.anchorX = s.paragraphAnchorXCU.load(std::memory_order_acquire);
                ctx.anchorY = s.paragraphAnchorYCU.load(std::memory_order_acquire);
            }
        }
        return ctx;
    }
    if (s.tableCreationMode.load(std::memory_order_acquire)) {
        ctx.tool = Cad2DNumericTool::Table;
        return ctx;
    }
    // Trim, Extend, Fillet, Chamfer, Hatch, and idle Select are intentionally excluded.
    return ctx;
}

bool ParseNumericDouble(const std::string& text, double& outVal) {
    const char* start = text.c_str();
    while (*start == ' ' || *start == '\t') ++start;
    if (*start == '\0') return false;
    char* end = nullptr;
    const double val = std::strtod(start, &end);
    if (end == start) return false;
    while (*end == ' ' || *end == '\t') ++end;
    if (*end != '\0' || !std::isfinite(val)) return false;
    outVal = val;
    return true;
}

void FormatCoordTrimmed(double v, char* buf, size_t n) {
    if (std::abs(v) < 0.005) v = 0.0;
    std::snprintf(buf, n, "%.2f", v);
}

void ResetNumericInput2D(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    TabCad2DStorage& s = *tab.cad2d;
    s.numericActive = false;
    s.numericPolarMode = false;
    s.numericForceAbsolute = false;
    s.numericForceRelative = false;
    s.numericActiveSlot = 0;
    s.numericSlotLocked[0] = false;
    s.numericSlotLocked[1] = false;
    s.numericSlotText[0].clear();
    s.numericSlotText[1].clear();
}

struct ResolvedNumeric2D {
    bool valid = false;
    bool slotValid[2] = { true, true };
    bool relativeMode = false;
    bool directTransformCommit = false; // Rotate / Scale step 1 single-value direct commit
    double directValue = 0.0;
    double xCU = 0.0;
    double yCU = 0.0;
    double live0 = 0.0;
    double live1 = 0.0;
    const char* label0 = "X:";
    const char* label1 = "Y:";
};

ResolvedNumeric2D ResolveNumericPoint2D(const DATASETTAB& tab, const Cad2DNumericContext& ctx) {
    ResolvedNumeric2D res{};
    const TabCad2DStorage& s = *tab.cad2d;
    const double hoverX = s.lastHoverValid ? s.lastHoverXCU : (ctx.hasAnchor ? ctx.anchorX : 0.0);
    const double hoverY = s.lastHoverValid ? s.lastHoverYCU : (ctx.hasAnchor ? ctx.anchorY : 0.0);

    const bool useRelative = s.numericForceAbsolute ? false :
                             (s.numericForceRelative ? true : ctx.hasAnchor);
    res.relativeMode = useRelative;
    const double ox = (useRelative && ctx.hasAnchor) ? ctx.anchorX : 0.0;
    const double oy = (useRelative && ctx.hasAnchor) ? ctx.anchorY : 0.0;

    const bool hasText0 = !s.numericSlotText[0].empty();
    const bool hasText1 = !s.numericSlotText[1].empty();
    double v0 = 0.0, v1 = 0.0;
    if (hasText0) res.slotValid[0] = ParseNumericDouble(s.numericSlotText[0], v0);
    if (hasText1) res.slotValid[1] = ParseNumericDouble(s.numericSlotText[1], v1);

    if (s.numericPolarMode) {
        res.label0 = "Len:";
        res.label1 = "Ang:";
        const double dx = hoverX - ox;
        const double dy = hoverY - oy;
        res.live0 = std::hypot(dx, dy);
        res.live1 = (res.live0 > 1.0e-9) ? (std::atan2(dy, dx) * 180.0 / kNumPi) : 0.0;
        if (!res.slotValid[0] || !res.slotValid[1]) return res;
        const double len = hasText0 ? v0 : res.live0;
        const double angDeg = hasText1 ? v1 : res.live1;
        const double rad = angDeg * kNumPi / 180.0;
        res.xCU = ox + len * std::cos(rad);
        res.yCU = oy + len * std::sin(rad);
        res.valid = true;
        return res;
    }

    res.label0 = useRelative ? "dX:" : "X:";
    res.label1 = useRelative ? "dY:" : "Y:";
    res.live0 = hoverX - ox;
    res.live1 = hoverY - oy;

    // Single-value shortcuts when slot 0 is entered and slot 1 is empty & unlocked.
    const bool isSingleValue = hasText0 && !hasText1 && !s.numericSlotLocked[1] && ctx.hasAnchor;
    if (isSingleValue) {
        double dx = hoverX - ctx.anchorX;
        double dy = hoverY - ctx.anchorY;
        if (tab.snapOrtho2D.load(std::memory_order_acquire)) {
            if (std::abs(dx) >= std::abs(dy)) dy = 0.0;
            else dx = 0.0;
        }
        const double rayLen = std::hypot(dx, dy);
        const double ux = (rayLen > 1.0e-9) ? (dx / rayLen) : 1.0;
        const double uy = (rayLen > 1.0e-9) ? (dy / rayLen) : 0.0;

        switch (ctx.tool) {
        case Cad2DNumericTool::Circle:
        case Cad2DNumericTool::Polygon:
            res.label0 = "R:";
            if (!res.slotValid[0] || v0 <= kMinCurveRadiusCU) { res.slotValid[0] = false; return res; }
            res.xCU = ctx.anchorX + ux * v0;
            res.yCU = ctx.anchorY + uy * v0;
            res.valid = true;
            return res;
        case Cad2DNumericTool::Arc:
            if (ctx.step == 1) {
                res.label0 = "R:";
                if (!res.slotValid[0] || v0 <= kMinCurveRadiusCU) { res.slotValid[0] = false; return res; }
                res.xCU = ctx.anchorX + ux * v0;
                res.yCU = ctx.anchorY + uy * v0;
                res.valid = true;
                return res;
            }
            if (ctx.step >= 2) {
                res.label0 = "Ang:";
                if (!res.slotValid[0]) return res;
                const double sx = s.arcCreationStartXCU.load(std::memory_order_acquire);
                const double sy = s.arcCreationStartYCU.load(std::memory_order_acquire);
                const double r = std::hypot(sx - ctx.anchorX, sy - ctx.anchorY);
                const double rad = v0 * kNumPi / 180.0;
                res.xCU = ctx.anchorX + r * std::cos(rad);
                res.yCU = ctx.anchorY + r * std::sin(rad);
                res.valid = true;
                return res;
            }
            break;
        case Cad2DNumericTool::Ellipse:
            if (ctx.step == 1) {
                res.label0 = "Rx:";
                if (!res.slotValid[0] || v0 <= kMinCurveRadiusCU) { res.slotValid[0] = false; return res; }
                res.xCU = ctx.anchorX + v0;
                res.yCU = ctx.anchorY;
                res.valid = true;
                return res;
            }
            if (ctx.step >= 2) {
                res.label0 = "Ry:";
                if (!res.slotValid[0] || v0 <= kMinCurveRadiusCU) { res.slotValid[0] = false; return res; }
                res.xCU = ctx.anchorX;
                res.yCU = ctx.anchorY + v0;
                res.valid = true;
                return res;
            }
            break;
        case Cad2DNumericTool::Rectangle:
            res.label0 = "W:";
            if (!res.slotValid[0] || std::abs(v0) <= 1.0e-6) { res.slotValid[0] = false; return res; }
            {
                const uint8_t cpType = s.rectangleCreationControlPointType.load(std::memory_order_acquire);
                const double span = (cpType == 1) ? v0 : (v0 * 0.5);
                const double signedSpan = (span > 0.0 && hoverX < ctx.anchorX) ? -span : span;
                res.xCU = ctx.anchorX + signedSpan;
                res.yCU = (std::abs(hoverY - ctx.anchorY) > 1.0e-6) ? hoverY : (ctx.anchorY + std::abs(span));
            }
            res.valid = true;
            return res;
        case Cad2DNumericTool::Rotate:
            if (ctx.step == 1) {
                res.label0 = "Ang:";
                if (!res.slotValid[0]) return res;
                const double rad = v0 * kNumPi / 180.0;
                res.xCU = ctx.anchorX + std::cos(rad) * (rayLen > 1.0e-6 ? rayLen : 10.0);
                res.yCU = ctx.anchorY + std::sin(rad) * (rayLen > 1.0e-6 ? rayLen : 10.0);
                res.directTransformCommit = true;
                res.directValue = v0;
                res.valid = true;
                return res;
            }
            break;
        case Cad2DNumericTool::Scale:
            if (ctx.step == 1) {
                res.label0 = "Scale:";
                if (!res.slotValid[0] || v0 <= 1.0e-6) { res.slotValid[0] = false; return res; }
                res.xCU = ctx.anchorX + ux * v0;
                res.yCU = ctx.anchorY + uy * v0;
                res.directTransformCommit = true;
                res.directValue = v0;
                res.valid = true;
                return res;
            }
            break;
        case Cad2DNumericTool::Line:
        case Cad2DNumericTool::Polyline:
        case Cad2DNumericTool::Dimension:
        case Cad2DNumericTool::RadiusDim:
        case Cad2DNumericTool::Leader:
        case Cad2DNumericTool::Move:
        case Cad2DNumericTool::Copy:
        case Cad2DNumericTool::Offset:
        case Cad2DNumericTool::Stretch:
            res.label0 = "Dist:";
            if (!res.slotValid[0] || std::abs(v0) <= 1.0e-9) { res.slotValid[0] = false; return res; }
            res.xCU = ctx.anchorX + ux * v0;
            res.yCU = ctx.anchorY + uy * v0;
            res.valid = true;
            return res;
        default:
            break;
        }
    }

    if (!res.slotValid[0] || !res.slotValid[1]) return res;
    const double final0 = hasText0 ? v0 : res.live0;
    const double final1 = hasText1 ? v1 : res.live1;
    res.xCU = ox + final0;
    res.yCU = oy + final1;
    res.valid = true;
    return res;
}

void PublishNumericOverlay2D(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    TabCad2DStorage& s = *tab.cad2d;
    DirectNumericOverlaySnapshot snap{};
    snap.is3D = false;
    snap.slotCount = 2;
    snap.subTabSlot = InputViewSlot(tab);
    snap.hasHoverCoord = s.lastHoverValid;
    snap.hoverX = s.lastHoverXCU;
    snap.hoverY = s.lastHoverYCU;
    snap.hoverZ = 0.0;

    if (s.numericActive) {
        const Cad2DNumericContext ctx = Cad2DActiveToolNumericContext(s);
        if (ctx.tool == Cad2DNumericTool::None) {
            ResetNumericInput2D(tab);
        } else {
            const ResolvedNumeric2D r = ResolveNumericPoint2D(tab, ctx);
            snap.active = true;
            snap.polarMode = s.numericPolarMode;
            snap.relativeMode = r.relativeMode;
            snap.valid = r.valid;
            snap.activeSlot = s.numericActiveSlot;

            auto fillSlot = [&](int idx, const char* label, double liveVal) {
                DirectNumericSlotSnapshot& ds = snap.slots[idx];
                std::snprintf(ds.label, sizeof(ds.label), "%s", label);
                ds.locked = s.numericSlotLocked[idx];
                ds.valid = r.slotValid[idx];
                if (!s.numericSlotText[idx].empty()) {
                    std::snprintf(ds.text, sizeof(ds.text), "%s", s.numericSlotText[idx].c_str());
                } else {
                    FormatCoordTrimmed(liveVal, ds.text, sizeof(ds.text));
                }
            };
            fillSlot(0, r.label0, r.live0);
            fillSlot(1, r.label1, r.live1);
        }
    }
    tab.directNumericOverlay.Publish(snap);
}

void RefreshPreviewForNumeric2D(DATASETTAB& tab) {
    if (!tab.cad2d) return;
    TabCad2DStorage& s = *tab.cad2d;
    if (s.numericActive) {
        const Cad2DNumericContext ctx = Cad2DActiveToolNumericContext(s);
        if (ctx.tool != Cad2DNumericTool::None) {
            const ResolvedNumeric2D r = ResolveNumericPoint2D(tab, ctx);
            if (r.valid) PublishToolPreview(tab, r.xCU, r.yCU);
        }
    } else if (s.lastHoverValid) {
        PublishToolPreview(tab, s.lastHoverXCU, s.lastHoverYCU);
    }
    PublishNumericOverlay2D(tab);
}

bool CommitNumericInput2D(DATASETTAB& tab) {
    if (!tab.cad2d || !tab.cad2d->numericActive) return false;
    TabCad2DStorage& s = *tab.cad2d;
    const Cad2DNumericContext ctx = Cad2DActiveToolNumericContext(s);
    if (ctx.tool == Cad2DNumericTool::None) {
        ResetNumericInput2D(tab);
        PublishNumericOverlay2D(tab);
        return false;
    }

    const ResolvedNumeric2D r = ResolveNumericPoint2D(tab, ctx);
    if (!r.valid) {
        // Keep pill open with red border so user can correct invalid value.
        PublishNumericOverlay2D(tab);
        return true;
    }

    if (r.directTransformCommit && ctx.tool == Cad2DNumericTool::Rotate) {
        const double rad = r.directValue * kNumPi / 180.0;
        ApplyTransform2DToSelection(tab, Cad2DTransformKind::Rotate,
            ctx.anchorX, ctx.anchorY,
            ctx.anchorX + 1.0, ctx.anchorY,
            ctx.anchorX + std::cos(rad), ctx.anchorY + std::sin(rad));
        s.transform2DKind.store(0, std::memory_order_release);
        s.transform2DStep.store(0, std::memory_order_release);
    } else if (r.directTransformCommit && ctx.tool == Cad2DNumericTool::Scale) {
        ApplyTransform2DToSelection(tab, Cad2DTransformKind::Scale,
            ctx.anchorX, ctx.anchorY,
            ctx.anchorX + 1.0, ctx.anchorY,
            ctx.anchorX + r.directValue, ctx.anchorY);
        s.transform2DKind.store(0, std::memory_order_release);
        s.transform2DStep.store(0, std::memory_order_release);
    } else {
        switch (ctx.tool) {
        case Cad2DNumericTool::Line:        HandleLineCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Polyline:    HandlePolylineCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Polygon:     HandlePolygonCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Rectangle:   HandleRectangleCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Point:       HandlePointCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Circle:      HandleCircleCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Ellipse:     HandleEllipseCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Arc:         HandleArcCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Text:        HandleTextCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Dimension:   HandleDimensionCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::RadiusDim:   HandleRadiusDimCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Leader:      HandleLeaderCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::AssetInsert: HandleAssetInsertClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Move:
        case Cad2DNumericTool::Copy:
        case Cad2DNumericTool::Offset:
        case Cad2DNumericTool::Mirror:
        case Cad2DNumericTool::Rotate:
        case Cad2DNumericTool::Scale:       HandleTransform2DClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Stretch:     HandleStretch2DDisplacementClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::ArrayPolarCenter:
            s.arrayPolarCenterXCU.store(r.xCU, std::memory_order_release);
            s.arrayPolarCenterYCU.store(r.yCU, std::memory_order_release);
            s.arrayPolarHasCenter.store(true, std::memory_order_release);
            s.arrayPreviewDirty.store(true, std::memory_order_release);
            break;
        case Cad2DNumericTool::Nurbs:       HandleNurbsCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Grid2D:      HandleGrid2DCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::RevCloud:    HandleRevCloudCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Paragraph:   HandleParagraphCreationClick(tab, r.xCU, r.yCU); break;
        case Cad2DNumericTool::Table:       HandleTableCreationClick(tab, r.xCU, r.yCU); break;
        default: break;
        }
    }

    ResetNumericInput2D(tab);
    RefreshPreviewForNumeric2D(tab);
    return true;
}

bool HandleNumericInputChar2D(DATASETTAB& tab, int ch) {
    if (!tab.cad2d) return false;
    TabCad2DStorage& s = *tab.cad2d;
    const Cad2DNumericContext ctx = Cad2DActiveToolNumericContext(s);
    if (ctx.tool == Cad2DNumericTool::None) return false;

    const bool isDigitOrSign = (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '+';
    const bool isControl = (ch == ',' || ch == '<' || ch == '#' || ch == '@');
    const bool isBackspace = (ch == '\b' || ch == VK_BACK);

    if (!s.numericActive) {
        if (!isDigitOrSign && !isControl) return false;
        s.numericActive = true;
        s.numericPolarMode = false;
        s.numericForceAbsolute = false;
        s.numericForceRelative = false;
        s.numericActiveSlot = 0;
        s.numericSlotLocked[0] = false;
        s.numericSlotLocked[1] = false;
        s.numericSlotText[0].clear();
        s.numericSlotText[1].clear();
    } else if (!isDigitOrSign && !isControl && !isBackspace) {
        return false;
    }

    if (isBackspace) {
        std::string& cur = s.numericSlotText[s.numericActiveSlot];
        if (!cur.empty()) {
            cur.pop_back();
            if (cur.empty()) s.numericSlotLocked[s.numericActiveSlot] = false;
        } else if (s.numericActiveSlot == 1) {
            s.numericSlotLocked[1] = false;
            s.numericSlotLocked[0] = false;
            s.numericActiveSlot = 0;
        } else if (s.numericPolarMode) {
            s.numericPolarMode = false;
        } else if (s.numericForceAbsolute || s.numericForceRelative) {
            s.numericForceAbsolute = false;
            s.numericForceRelative = false;
        } else {
            ResetNumericInput2D(tab);
        }
        if (s.numericActive &&
            s.numericSlotText[0].empty() && s.numericSlotText[1].empty() &&
            !s.numericSlotLocked[0] && !s.numericSlotLocked[1] &&
            !s.numericPolarMode && !s.numericForceAbsolute && !s.numericForceRelative) {
            ResetNumericInput2D(tab);
        }
        RefreshPreviewForNumeric2D(tab);
        return true;
    }

    if (ch == '#') {
        s.numericForceAbsolute = true;
        s.numericForceRelative = false;
        RefreshPreviewForNumeric2D(tab);
        return true;
    }
    if (ch == '@') {
        s.numericForceRelative = true;
        s.numericForceAbsolute = false;
        RefreshPreviewForNumeric2D(tab);
        return true;
    }
    if (ch == ',') {
        const uint8_t curIdx = s.numericActiveSlot;
        const ResolvedNumeric2D r = ResolveNumericPoint2D(tab, ctx);
        if (s.numericSlotText[curIdx].empty()) {
            char buf[32]{};
            FormatCoordTrimmed(curIdx == 0 ? r.live0 : r.live1, buf, sizeof(buf));
            s.numericSlotText[curIdx] = buf;
        }
        s.numericSlotLocked[curIdx] = true;
        if (curIdx == 0) s.numericActiveSlot = 1;
        RefreshPreviewForNumeric2D(tab);
        return true;
    }
    if (ch == '<') {
        s.numericPolarMode = true;
        if (s.numericActiveSlot == 0 && !s.numericSlotText[0].empty()) {
            s.numericSlotLocked[0] = true;
            s.numericActiveSlot = 1;
        } else if (s.numericActiveSlot == 0 && s.numericSlotText[0].empty()) {
            s.numericActiveSlot = 1;
        }
        RefreshPreviewForNumeric2D(tab);
        return true;
    }

    // Digit, decimal point, or sign: append to active slot (capped to fit fixed snapshot buffer).
    std::string& cur = s.numericSlotText[s.numericActiveSlot];
    if (cur.size() < 24) {
        cur.push_back(static_cast<char>(ch));
    }
    RefreshPreviewForNumeric2D(tab);
    return true;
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
        tab.cad2d->lastHoverValid = false;
        PublishNumericOverlay2D(tab);
        return;
    }

    double xCU = 0.0, yCU = 0.0;
    SnapResult result{};
    const bool isStretchWindowStep = tab.cad2d->stretchMode.load(std::memory_order_acquire) &&
        tab.cad2d->stretchStep.load(std::memory_order_acquire) < 2;
    const bool isTrimOrExtend = tab.cad2d->trimMode.load(std::memory_order_acquire) ||
        tab.cad2d->extendMode.load(std::memory_order_acquire) ||
        tab.cad2d->filletMode.load(std::memory_order_acquire) ||
        tab.cad2d->chamferMode.load(std::memory_order_acquire) ||
        isStretchWindowStep;
    if (isTrimOrExtend) {
        if (!Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
            tab.snapHover.Clear();
            Cad2DClearPreview(*tab.cad2d);
            tab.cad2d->lastHoverValid = false;
            PublishNumericOverlay2D(tab);
            return;
        }
        tab.cad2d->lastHoverXCU = xCU;
        tab.cad2d->lastHoverYCU = yCU;
        tab.cad2d->lastHoverValid = true;
        tab.snapHover.Clear();
        PublishToolPreview(tab, xCU, yCU);
        PublishNumericOverlay2D(tab);
        return;
    }
    if (!Cad2DResolveSnap(tab, input, xCU, yCU, result)) {
        tab.snapHover.Clear();
        Cad2DClearPreview(*tab.cad2d);
        tab.cad2d->lastHoverValid = false;
        PublishNumericOverlay2D(tab);
        return;
    }

    tab.cad2d->lastHoverXCU = xCU;
    tab.cad2d->lastHoverYCU = yCU;
    tab.cad2d->lastHoverValid = true;

    /* The preview follows the resolved point whether or not a snap CANDIDATE won it: with nothing
    in reach the point is the ambient-grid one, and that is still exactly where a click would land.
    When direct numerical input is active, keep the preview pinned to the resolved numeric point
    so mouse movement never overwrites the user's typed constraint. Only the MARKER needs a hit -
    without one there is no glyph to draw. */
    if (tab.cad2d->numericActive) {
        const Cad2DNumericContext ctx = Cad2DActiveToolNumericContext(*tab.cad2d);
        if (ctx.tool != Cad2DNumericTool::None) {
            const ResolvedNumeric2D r = ResolveNumericPoint2D(tab, ctx);
            if (r.valid) PublishToolPreview(tab, r.xCU, r.yCU);
        } else {
            ResetNumericInput2D(tab);
            PublishToolPreview(tab, xCU, yCU);
        }
    } else {
        PublishToolPreview(tab, xCU, yCU);
    }
    PublishNumericOverlay2D(tab);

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

static bool Cad2DInstantiateAssetLocked(DATASETTAB& tab, uint64_t containerMemoryId,
    const Cad2DAssetDefinitionRecordCPU& def, const std::vector<StoredObject2D>& masters,
    double xCU, double yCU, double scaleX, double scaleY, double rotationDegrees,
    std::vector<CommandToCopyThread2D>& gpuCmds, bool& needTextRebuild) {
    if (!std::isfinite(scaleX) || !std::isfinite(scaleY) || !std::isfinite(rotationDegrees) ||
        std::abs(scaleX) < 1.0e-9 || std::abs(scaleY) < 1.0e-9) {
        return false;
    }

    const uint64_t definitionObjectId = def.memoryID;
    const double baseX = def.baseX;
    const double baseY = def.baseY;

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

    for (const StoredObject2D& src : masters) {
        META_DATA* member = nullptr;
        switch (src.objectType) {
        case VishwakarmaStorage::ObjectType::Line2D: {
            const auto& r = *static_cast<const Cad2DLineRecordCPU*>(src.object);
            auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
            const Cad2DPoint2D a = mapPoint(r.x1, r.y1);
            const Cad2DPoint2D b = mapPoint(r.x2, r.y2);
            m->x1 = a.x; m->y1 = a.y; m->x2 = b.x; m->y2 = b.y;
            m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
            m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
            m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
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
                m->isClosed = r.isClosed;
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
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
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Rectangle2D: {
                const auto& r = *static_cast<const Cad2DRectangleRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DRectangleRecordCPU();
                double rcx = 0.0, rcy = 0.0, rw = 0.0, rh = 0.0;
                r.GetCenterAndSize(rcx, rcy, rw, rh);
                const Cad2DPoint2D c = mapPoint(rcx, rcy);
                m->controlPointType = r.controlPointType;
                if (m->controlPointType == 1) m->corners = r.corners;
                m->SetFromCenterAndSize(c.x, c.y, rw * absX, rh * absY);
                m->rotationRadians = mapRotationRadians(r.rotationRadians);
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Point2D: {
                const auto& r = *static_cast<const Cad2DPointRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
                const Cad2DPoint2D p = mapPoint(r.x, r.y);
                m->x = p.x; m->y = p.y; m->sizePx = r.sizePx;
                m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Circle2D: {
                const auto& r = *static_cast<const Cad2DCircleRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
                const Cad2DPoint2D c = mapPoint(r.centerX, r.centerY);
                m->centerX = c.x; m->centerY = c.y; m->radius = r.radius * radiusScale;
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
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
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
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
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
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
                m->colorRGBA12 = r.colorRGBA12; m->font = r.font; m->justification = r.justification;
                m->xOffsetCU = r.xOffsetCU; m->yOffsetCU = r.yOffsetCU;
                m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->schemaVersion = r.schemaVersion;
                m->setText(r.text.view());
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DLeaderRecordCPU();
                const Cad2DPoint2D* pts = r.points.data();
                const uint32_t cnt = r.points.count();
                std::vector<Cad2DPoint2D> mapped(cnt);
                for (uint32_t i = 0; i < cnt; ++i) mapped[i] = mapPoint(pts[i].x, pts[i].y);
                m->setPoints(mapped);
                if (!r.text.empty()) {
                    m->setText(r.text.view());
                    needTextRebuild = true;
                }
                m->textHeightCU = (float)((double)r.textHeightCU * absY);
                m->arrowSizeCU = (float)((double)r.arrowSizeCU * radiusScale);
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DDimensionRecordCPU();
                double lp1x = r.p1X, lp1y = r.p1Y;
                double lp2x = r.p2X, lp2y = r.p2Y;
                Cad2DDimensionKind outKind = r.kind;
                if (r.kind == Cad2DDimensionKind::LinearHorizontal ||
                    r.kind == Cad2DDimensionKind::LinearVertical) {
                    const double rotMod = std::fmod(std::abs(rotationDegrees), 180.0);
                    const bool near0 = (rotMod < 0.01 || std::abs(rotMod - 180.0) < 0.01);
                    const bool near90 = (std::abs(rotMod - 90.0) < 0.01);
                    if (near90) {
                        outKind = (r.kind == Cad2DDimensionKind::LinearHorizontal)
                            ? Cad2DDimensionKind::LinearVertical
                            : Cad2DDimensionKind::LinearHorizontal;
                    } else if (!near0) {
                        if (r.kind == Cad2DDimensionKind::LinearHorizontal) lp2y = lp1y;
                        else lp2x = lp1x;
                        outKind = Cad2DDimensionKind::Aligned;
                    }
                }
                const Cad2DPoint2D p1 = mapPoint(lp1x, lp1y);
                const Cad2DPoint2D p2 = mapPoint(lp2x, lp2y);
                const Cad2DPoint2D dl = mapPoint(r.dimLineX, r.dimLineY);
                m->p1X = p1.x; m->p1Y = p1.y;
                m->p2X = p2.x; m->p2Y = p2.y;
                m->dimLineX = dl.x; m->dimLineY = dl.y;
                m->kind = outKind;
                m->textHeightCU = (float)((double)r.textHeightCU * absY);
                m->arrowSizeCU = (float)((double)r.arrowSizeCU * radiusScale);
                if (!r.textOverride.empty()) m->setTextOverride(r.textOverride.view());
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
                needTextRebuild = true;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Hatch2D: {
                const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DHatchRecordCPU();
                std::vector<std::vector<Cad2DPoint2D>> loops;
                r.loops.unpack(loops);
                for (auto& lp : loops) {
                    for (auto& pt : lp) pt = mapPoint(pt.x, pt.y);
                }
                m->setLoops(loops);
                const Cad2DPoint2D orig = mapPoint(r.originX, r.originY);
                m->originX = orig.x; m->originY = orig.y;
                m->pattern = r.pattern;
                m->patternScale = (float)((double)r.patternScale * radiusScale);
                m->patternAngleDeg = (float)(mapRotationRadians((double)r.patternAngleDeg * kPi2D / 180.0) * 180.0 / kPi2D);
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->flags = r.flags; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
                member = m;
                break;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(src.object);
                auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DNurbsRecordCPU();
                const Cad2DNurbsControlPoint* cps = r.controlPoints.data();
                const uint32_t cpCnt = r.controlPoints.count();
                std::vector<Cad2DNurbsControlPoint> mapped(cpCnt);
                for (uint32_t i = 0; i < cpCnt; ++i) {
                    const Cad2DPoint2D p = mapPoint(cps[i].x, cps[i].y);
                    mapped[i] = { p.x, p.y, cps[i].weight };
                }
                m->setControlPoints(mapped);
                if (r.knots.count() > 0 && r.knots.data()) {
                    std::vector<double> ks(r.knots.data(), r.knots.data() + r.knots.count());
                    m->setKnots(ks);
                }
                m->degree = r.degree; m->isClosed = r.isClosed;
                m->printThickness = r.printThickness; m->printThicknessMode = r.printThicknessMode;
                m->lineType = r.lineType; m->layerIndex = r.layerIndex; m->propertyMode = r.propertyMode;
                m->colorRGBA12 = r.colorRGBA12; m->schemaVersion = r.schemaVersion;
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
        if (BuildGpuCommandFor2DObject(tab, src.objectType, member, false, cmd)) {
            gpuCmds.push_back(std::move(cmd));
        }
    }
    return true;
}

bool Cad2DInstantiateAsset(DATASETTAB& tab, uint64_t containerMemoryId, uint64_t definitionObjectId,
    double xCU, double yCU, double scaleX, double scaleY, double rotationDegrees) {
    if (!tab.cad2d || !tab.storageObjectsMutex || containerMemoryId == 0 || definitionObjectId == 0) return false;
    if (!std::isfinite(scaleX) || !std::isfinite(scaleY) || !std::isfinite(rotationDegrees) ||
        std::abs(scaleX) < 1.0e-9 || std::abs(scaleY) < 1.0e-9) {
        return false;
    }

    std::vector<CommandToCopyThread2D> gpuCmds;
    bool needTextRebuild = false;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
        ResolvedObject defRes = FindGeometryObject2D(tab, definitionObjectId);
        if (!defRes || defRes.object->isDeleted ||
            defRes.objectType != VishwakarmaStorage::ObjectType::Asset2DDefinition) {
            return false;
        }
        const auto& def = *static_cast<const Cad2DAssetDefinitionRecordCPU*>(defRes.object);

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
        gpuCmds.reserve(masters.size());
        Cad2DInstantiateAssetLocked(tab, containerMemoryId, def, masters,
            xCU, yCU, scaleX, scaleY, rotationDegrees, gpuCmds, needTextRebuild);
        if (ownsTx) {
            TransactionCommit(tab);
        }
    }

    EnqueueCad2DGpuCommandBatch(gpuCmds);
    if (needTextRebuild) {
        Cad2DRebuildContainerTextForGpu(tab, containerMemoryId);
    }
    return true;
}

size_t Cad2DInstantiateAssetsBatch(DATASETTAB& tab, uint64_t containerMemoryId,
    const std::vector<Cad2DAssetInstanceRequest>& requests) {
    if (!tab.cad2d || !tab.storageObjectsMutex || containerMemoryId == 0 || requests.empty()) return 0;

    std::vector<CommandToCopyThread2D> gpuCmds;
    bool needTextRebuild = false;
    size_t placed = 0;
    {
        std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);

        // Single linear pass over storageObjects2D to index all requested definitions + masters.
        std::unordered_map<uint64_t, const Cad2DAssetDefinitionRecordCPU*> defById;
        std::unordered_map<uint64_t, std::vector<StoredObject2D>> mastersByDef;
        defById.reserve(requests.size());
        mastersByDef.reserve(requests.size());
        for (const auto& req : requests) {
            if (req.definitionObjectId != 0) mastersByDef.try_emplace(req.definitionObjectId);
        }
        for (const StoredObject2D& entry : tab.storageObjects2D) {
            if (!entry.object || entry.object->isDeleted) continue;
            if (entry.objectType == VishwakarmaStorage::ObjectType::Asset2DDefinition) {
                if (mastersByDef.find(entry.memoryId) != mastersByDef.end()) {
                    defById[entry.memoryId] = static_cast<const Cad2DAssetDefinitionRecordCPU*>(entry.object);
                }
            } else if (VishwakarmaStorage::IsGeometry2DObjectType(entry.objectType)) {
                auto it = mastersByDef.find(entry.object->memoryIDGenerator);
                if (it != mastersByDef.end()) it->second.push_back(entry);
            }
        }

        size_t totalMembers = 0;
        for (const auto& req : requests) {
            auto dit = defById.find(req.definitionObjectId);
            if (dit == defById.end()) continue;
            auto mit = mastersByDef.find(req.definitionObjectId);
            if (mit != mastersByDef.end()) totalMembers += mit->second.size() + 1;
        }
        if (totalMembers > 0) {
            cpu.PrecommitPages(tab.tabNo, ArenaPageType::World2D,
                totalMembers * sizeof(Cad2DLineRecordCPU));
            tab.storageObjects2D.reserve(tab.storageObjects2D.size() + totalMembers);
            tab.allIDsInThisTab.reserve(tab.allIDsInThisTab.size() + totalMembers);
            gpuCmds.reserve(totalMembers);
        }

        for (const auto& req : requests) {
            auto dit = defById.find(req.definitionObjectId);
            if (dit == defById.end() || !dit->second) continue;
            const auto& masters = mastersByDef[req.definitionObjectId];
            if (Cad2DInstantiateAssetLocked(tab, containerMemoryId, *dit->second, masters,
                    req.xCU, req.yCU, req.scaleX, req.scaleY, req.rotationDegrees,
                    gpuCmds, needTextRebuild)) {
                ++placed;
            }
        }
    }

    if (!gpuCmds.empty()) {
        EnqueueCad2DGpuCommandBatch(gpuCmds);
    }
    if (needTextRebuild) {
        Cad2DRebuildContainerTextForGpu(tab, containerMemoryId);
    }
    return placed;
}

uint64_t Cad2DCreateAssetDefinitionFromImported(DATASETTAB& tab,
    const ExtensionCommunications::ImportedAsset2DDefinition& src,
    const std::unordered_map<uint32_t, uint16_t>& layerKeyToIndex) {
    if (!tab.cad2d || !tab.storageObjectsMutex) return 0;
    if (src.lines.empty() && src.texts.empty() && src.polygons.empty() && src.polylines.empty() &&
        src.circles.empty() && src.arcs.empty() && src.ellipses.empty() && src.points.empty() &&
        src.leaders.empty() && src.hatches.empty() && src.nurbs.empty() && src.dimensions.empty()) {
        return 0;
    }

    auto resolveLayerIndex = [&](uint32_t layerKey) -> uint16_t {
        if (layerKey == 0) return 0;
        auto it = layerKeyToIndex.find(layerKey);
        return (it != layerKeyToIndex.end()) ? it->second : 0;
    };

    auto applyStrokeStyle = [&](auto* rec, const ExtensionCommunications::ImportedPage2DStyle& st) {
        if (!st.hasStyle) {
            rec->printThickness = 1.0f;
            rec->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
            rec->colorRGBA12 = kCad2DDefaultColorRGBA12;
            rec->layerIndex = 0;
            rec->propertyMode = 0;
            return;
        }
        rec->colorRGBA12 = st.hasColor ? Cad2DColorFromABGR8(st.colorABGR) : kCad2DDefaultColorRGBA12;
        rec->layerIndex = resolveLayerIndex(st.layerKey);
        rec->propertyMode = st.propertyMode;
        rec->printThickness = st.printThickness;
        rec->printThicknessMode = static_cast<Cad2DPrintThicknessMode>(st.printThicknessMode);
        if constexpr (requires { rec->lineType; }) {
            rec->lineType = static_cast<Cad2DLineType>(st.lineType);
        }
    };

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
        applyStrokeStyle(m, line.style);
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
        m->colorRGBA12 = (text.style.hasStyle && text.style.hasColor)
            ? Cad2DColorFromABGR8(text.style.colorABGR) : kCad2DDefaultColorRGBA12;
        m->layerIndex = text.style.hasStyle ? resolveLayerIndex(text.style.layerKey) : 0;
        m->propertyMode = text.style.hasStyle ? text.style.propertyMode : 0;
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
        applyStrokeStyle(m, poly.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DPolygonSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Polygon2D, m);
    }
    for (const auto& pline : src.polylines) {
        if (pline.points.size() < 2) continue;
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        std::vector<Cad2DPoint2D> pts;
        pts.reserve(pline.points.size());
        for (const auto& pt : pline.points) pts.push_back({ pt.x, pt.y });
        m->setPoints(pts);
        m->isClosed = (pline.isClosed && pts.size() >= 3) ? 1u : 0u;
        applyStrokeStyle(m, pline.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DPolylineSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Polyline2D, m);
    }
    for (const auto& circle : src.circles) {
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        m->centerX = circle.centerX; m->centerY = circle.centerY; m->radius = circle.radius;
        applyStrokeStyle(m, circle.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DCircleSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Circle2D, m);
    }
    for (const auto& arc : src.arcs) {
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        m->centerX = arc.centerX; m->centerY = arc.centerY;
        m->radiusX = arc.radiusX; m->radiusY = arc.radiusY;
        m->rotationRadians = arc.rotationRadians;
        m->startX = arc.startX; m->startY = arc.startY;
        m->endX = arc.endX; m->endY = arc.endY;
        applyStrokeStyle(m, arc.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Arc2D, m);
    }
    for (const auto& ellipse : src.ellipses) {
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DEllipseRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        m->centerX = ellipse.centerX; m->centerY = ellipse.centerY;
        m->radiusX = ellipse.radiusX; m->radiusY = ellipse.radiusY;
        m->rotationRadians = ellipse.rotationRadians;
        applyStrokeStyle(m, ellipse.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DEllipseSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Ellipse2D, m);
    }
    for (const auto& pt : src.points) {
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        m->x = pt.x; m->y = pt.y; m->sizePx = pt.sizePx;
        m->colorRGBA12 = (pt.style.hasStyle && pt.style.hasColor)
            ? Cad2DColorFromABGR8(pt.style.colorABGR) : kCad2DDefaultColorRGBA12;
        m->layerIndex = pt.style.hasStyle ? resolveLayerIndex(pt.style.layerKey) : 0;
        m->propertyMode = pt.style.hasStyle ? pt.style.propertyMode : 0;
        m->schemaVersion = VishwakarmaStorage::kGeometry2DPointSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Point2D, m);
    }
    for (const auto& leader : src.leaders) {
        if (leader.points.size() < 2) continue;
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DLeaderRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        std::vector<Cad2DPoint2D> pts;
        pts.reserve(leader.points.size());
        for (const auto& p : leader.points) pts.push_back({ p.x, p.y });
        m->setPoints(pts);
        if (!leader.textUtf8.empty()) m->setText(leader.textUtf8);
        m->textHeightCU = leader.textHeightCU;
        m->arrowSizeCU = leader.arrowSizeCU;
        applyStrokeStyle(m, leader.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DLeaderSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Leader2D, m);
    }
    for (const auto& hatch : src.hatches) {
        if (hatch.loops.empty()) continue;
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DHatchRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        std::vector<std::vector<Cad2DPoint2D>> loops;
        loops.reserve(hatch.loops.size());
        for (const auto& lp : hatch.loops) {
            std::vector<Cad2DPoint2D> pts;
            pts.reserve(lp.size());
            for (const auto& p : lp) pts.push_back({ p.x, p.y });
            loops.push_back(std::move(pts));
        }
        m->setLoops(loops);
        m->originX = hatch.originX; m->originY = hatch.originY;
        m->pattern = static_cast<Cad2DHatchPattern>(hatch.pattern <= 7u ? hatch.pattern : 1u);
        m->patternScale = hatch.patternScale;
        m->patternAngleDeg = hatch.patternAngleDeg;
        applyStrokeStyle(m, hatch.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DHatchSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Hatch2D, m);
    }
    for (const auto& nurbs : src.nurbs) {
        if (nurbs.controlPoints.size() < 2) continue;
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DNurbsRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        std::vector<Cad2DNurbsControlPoint> cps;
        cps.reserve(nurbs.controlPoints.size());
        for (const auto& cp : nurbs.controlPoints) cps.push_back({ cp.x, cp.y, cp.weight });
        m->setControlPoints(cps);
        if (!nurbs.knots.empty()) m->setKnots(nurbs.knots);
        m->degree = nurbs.degree;
        m->isClosed = nurbs.isClosed ? 1u : 0u;
        applyStrokeStyle(m, nurbs.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DNurbsSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Nurbs2D, m);
    }
    for (const auto& dim : src.dimensions) {
        auto* m = new (tab.tabNo, ArenaPageType::World2D) Cad2DDimensionRecordCPU();
        m->memoryIDGenerator = def->memoryID;
        m->memoryIDContainer = 0;
        m->p1X = dim.p1X; m->p1Y = dim.p1Y;
        m->p2X = dim.p2X; m->p2Y = dim.p2Y;
        m->dimLineX = dim.dimLineX; m->dimLineY = dim.dimLineY;
        m->textHeightCU = dim.textHeightCU;
        m->arrowSizeCU = dim.arrowSizeCU;
        m->kind = static_cast<Cad2DDimensionKind>(dim.kind <= 3u ? dim.kind : 2u);
        if (!dim.textOverrideUtf8.empty()) m->setTextOverride(dim.textOverrideUtf8);
        applyStrokeStyle(m, dim.style);
        m->schemaVersion = VishwakarmaStorage::kGeometry2DDimensionSchemaVersion;
        appendLocked(VishwakarmaStorage::ObjectType::Dimension2D, m);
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
            tab.cad2d->dimensionCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->radiusDimCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->leaderCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->filletMode.load(std::memory_order_acquire) ||
            tab.cad2d->chamferMode.load(std::memory_order_acquire) ||
            tab.cad2d->circleCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->ellipseCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->arcCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->textCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->assetInsertMode.load(std::memory_order_acquire) ||
            tab.cad2d->transform2DKind.load(std::memory_order_acquire) != 0 ||
            tab.cad2d->stretchMode.load(std::memory_order_acquire) ||
            tab.cad2d->arrayMode.load(std::memory_order_acquire) ||
            tab.cad2d->hatchCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->nurbsCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->grid2DCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->revCloudCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->paragraphCreationMode.load(std::memory_order_acquire) ||
            tab.cad2d->tableCreationMode.load(std::memory_order_acquire);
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
        if (input.x == VK_ESCAPE) {
            if (tab.cad2d->numericActive) {
                ResetNumericInput2D(tab);
                RefreshPreviewForNumeric2D(tab);
                return true;
            }
            if (tab.cad2d->lineCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->polylineCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->polygonCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->rectangleCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->pointCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->trimMode.load(std::memory_order_acquire) ||
                tab.cad2d->extendMode.load(std::memory_order_acquire) ||
                tab.cad2d->dimensionCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->radiusDimCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->leaderCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->filletMode.load(std::memory_order_acquire) ||
                tab.cad2d->chamferMode.load(std::memory_order_acquire) ||
                tab.cad2d->circleCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->ellipseCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->arcCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->textCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->assetInsertMode.load(std::memory_order_acquire) ||
                tab.cad2d->transform2DKind.load(std::memory_order_acquire) != 0 ||
                tab.cad2d->stretchMode.load(std::memory_order_acquire) ||
                tab.cad2d->arrayMode.load(std::memory_order_acquire) ||
                tab.cad2d->hatchCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->nurbsCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->grid2DCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->revCloudCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->paragraphCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->tableCreationMode.load(std::memory_order_acquire) ||
                tab.cad2d->marqueeActive.load(std::memory_order_acquire) ||
                tab.cad2d->marqueePending) {
                ClearLineCreationState(tab);
                return true;
            }
        }
        if (input.x == VK_TAB && tab.cad2d->numericActive) {
            tab.cad2d->numericActiveSlot ^= 1u;
            PublishNumericOverlay2D(tab);
            return true;
        }
        if (input.x == VK_RETURN && tab.cad2d->numericActive) {
            return CommitNumericInput2D(tab);
        }
        if (input.x == VK_RETURN && tab.cad2d->polylineCreationMode.load(std::memory_order_acquire)) {
            FinishOpenPendingPolylineDraft(tab);
            return true;
        }
        if (input.x == VK_RETURN && tab.cad2d->arrayMode.load(std::memory_order_acquire)) {
            Cad2DCommitArray2D(tab);
            return true;
        }
        if (input.x == VK_RETURN && tab.cad2d->hatchCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->hatchInputMode.load(std::memory_order_acquire) == 0u) {
            Cad2DCommitHatchDraft(tab);
            return true;
        }
        if (input.x == VK_RETURN && tab.cad2d->nurbsCreationMode.load(std::memory_order_acquire)) {
            CommitPendingNurbsDraft(tab, false);
            return true;
        }
        if (input.x == VK_RETURN && tab.cad2d->revCloudCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->revCloudInputMode.load(std::memory_order_acquire) == 1u) {
            std::vector<Cad2DDouble2> pts;
            {
                std::lock_guard<std::mutex> lock(tab.cad2d->toolDraftMutex);
                pts = std::move(tab.cad2d->revCloudPoints);
                tab.cad2d->revCloudPoints.clear();
            }
            if (pts.size() >= 2) CommitRevCloudPoints(tab, pts, tab.cad2d->revCloudClosed.load(std::memory_order_acquire));
            return true;
        }
        if (tab.cad2d->paragraphCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->paragraphCreationStep.load(std::memory_order_acquire) == 2u) {
            if (input.x == VK_RETURN && tab.isCtrlDown) {
                CommitPendingParagraphDraft(tab);
            }
            return true;
        }
        if (tab.cad2d->textCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->textCreationHasAnchor.load(std::memory_order_acquire)) {
            return true;
        }
        if (tab.cad2d->leaderCreationMode.load(std::memory_order_acquire)) {
            if (input.x == VK_RETURN) {
                return HandleLeaderCreationChar(tab, VK_RETURN);
            }
            if (tab.cad2d->leaderTextEntryMode.load(std::memory_order_acquire)) {
                return true;
            }
        }
        if (tab.isCtrlDown && input.x == 'A') {
            Cad2DSelectAll(tab);
            return true;
        }
        break;
    case ACTION_TYPE::KEYUP:
        if (tab.cad2d->textCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->textCreationHasAnchor.load(std::memory_order_acquire)) {
            return true;
        }
        if (tab.cad2d->leaderCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->leaderTextEntryMode.load(std::memory_order_acquire)) {
            return true;
        }
        if (tab.cad2d->paragraphCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->paragraphCreationStep.load(std::memory_order_acquire) == 2u) {
            return true;
        }
        break;
    case ACTION_TYPE::CHAR:
        if (tab.cad2d->textCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->textCreationHasAnchor.load(std::memory_order_acquire)) {
            return HandleTextCreationChar(tab, input.x);
        }
        if (tab.cad2d->paragraphCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->paragraphCreationStep.load(std::memory_order_acquire) == 2u) {
            return HandleParagraphCreationChar(tab, input.x, tab.isCtrlDown);
        }
        if (tab.cad2d->leaderCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->leaderTextEntryMode.load(std::memory_order_acquire)) {
            return HandleLeaderCreationChar(tab, input.x);
        }
        if (tab.cad2d->nurbsCreationMode.load(std::memory_order_acquire) &&
            !tab.cad2d->numericActive && !tab.isCtrlDown &&
            (input.x == 'c' || input.x == 'C')) {
            size_t cnt = 0;
            {
                std::lock_guard<std::mutex> lock(tab.cad2d->toolDraftMutex);
                cnt = tab.cad2d->nurbsCreationPoints.size();
            }
            if (cnt >= 3) {
                CommitPendingNurbsDraft(tab, true);
                return true;
            }
        }
        if (tab.cad2d->polylineCreationMode.load(std::memory_order_acquire) &&
            !tab.cad2d->numericActive && !tab.isCtrlDown &&
            (input.x == 'c' || input.x == 'C')) {
            if (CloseAndCommitPendingPolylineDraft(tab)) {
                return true;
            }
        }
        if (HandleNumericInputChar2D(tab, input.x)) {
            return true;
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
        if (tab.cad2d->stretchWindowDragging && tab.mouseLeftDown) {
            tab.cad2d->marqueeCurXPx.store(input.x, std::memory_order_release);
            tab.cad2d->marqueeCurYPx.store(input.y, std::memory_order_release);
            const int32_t sdx = std::abs(input.x - tab.cad2d->stretchDownXPx);
            const int32_t sdy = std::abs(input.y - tab.cad2d->stretchDownYPx);
            if (sdx > 4 || sdy > 4) {
                tab.cad2d->marqueeActive.store(true, std::memory_order_release);
            }
        }
        if (tab.cad2d->revCloudCreationMode.load(std::memory_order_acquire) &&
            tab.cad2d->revCloudFreehandDragging && tab.mouseLeftDown) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                const double minStep = (std::max)(1.0, tab.cad2d->revCloudArcLengthCU.load(std::memory_order_acquire) * 0.5);
                std::lock_guard<std::mutex> lock(tab.cad2d->toolDraftMutex);
                if (tab.cad2d->revCloudPoints.empty() ||
                    std::hypot(xCU - tab.cad2d->revCloudPoints.back().x,
                               yCU - tab.cad2d->revCloudPoints.back().y) >= minStep) {
                    tab.cad2d->revCloudPoints.push_back({ xCU, yCU });
                }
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
        else if (tab.cad2d->dimensionCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleDimensionCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->radiusDimCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleRadiusDimCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->leaderCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleLeaderCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->filletMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                HandleFilletChamferClick(tab, xCU, yCU, true);
            }
        }
        else if (tab.cad2d->chamferMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                HandleFilletChamferClick(tab, xCU, yCU, false);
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
        else if (tab.cad2d->arrayMode.load(std::memory_order_acquire)) {
            if (tab.cad2d->arrayKind.load(std::memory_order_acquire) == 1u) {
                double xCU = 0.0, yCU = 0.0;
                if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                    tab.cad2d->arrayPolarCenterXCU.store(xCU, std::memory_order_release);
                    tab.cad2d->arrayPolarCenterYCU.store(yCU, std::memory_order_release);
                    tab.cad2d->arrayPolarHasCenter.store(true, std::memory_order_release);
                    tab.cad2d->arrayPreviewDirty.store(true, std::memory_order_release);
                }
            }
        }
        else if (tab.cad2d->hatchCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                HandleHatchCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->nurbsCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleNurbsCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->grid2DCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleGrid2DCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->revCloudCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            const bool isFreehand = (tab.cad2d->revCloudInputMode.load(std::memory_order_acquire) == 2u);
            const bool got = isFreehand ? Page2DCoordinateFromInput(tab, input, xCU, yCU)
                                        : Page2DSnappedPointFromInput(tab, input, xCU, yCU);
            if (got) HandleRevCloudCreationClick(tab, xCU, yCU);
        }
        else if (tab.cad2d->paragraphCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleParagraphCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->tableCreationMode.load(std::memory_order_acquire)) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleTableCreationClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->transform2DKind.load(std::memory_order_acquire) != 0) {
            double xCU = 0.0, yCU = 0.0;
            if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                HandleTransform2DClick(tab, xCU, yCU);
            }
        }
        else if (tab.cad2d->stretchMode.load(std::memory_order_acquire)) {
            const uint32_t sStep = tab.cad2d->stretchStep.load(std::memory_order_acquire);
            if (sStep == 0) {
                double xCU = 0.0, yCU = 0.0;
                if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                    tab.cad2d->stretchWindowDragging = true;
                    tab.cad2d->stretchDownXPx = input.x;
                    tab.cad2d->stretchDownYPx = input.y;
                    tab.cad2d->stretchCorner1XCU = xCU;
                    tab.cad2d->stretchCorner1YCU = yCU;
                    tab.cad2d->marqueeSubTabSlot.store(InputViewSlot(tab), std::memory_order_release);
                    tab.cad2d->marqueeStartXPx.store(input.x, std::memory_order_release);
                    tab.cad2d->marqueeStartYPx.store(input.y, std::memory_order_release);
                    tab.cad2d->marqueeCurXPx.store(input.x, std::memory_order_release);
                    tab.cad2d->marqueeCurYPx.store(input.y, std::memory_order_release);
                    tab.cad2d->marqueeActive.store(false, std::memory_order_release);
                }
            } else if (sStep == 1) {
                double xCU = 0.0, yCU = 0.0;
                if (Page2DCoordinateFromInput(tab, input, xCU, yCU)) {
                    FinalizeStretch2DWindow(tab, tab.cad2d->stretchCorner1XCU, tab.cad2d->stretchCorner1YCU, xCU, yCU);
                }
            } else {
                double xCU = 0.0, yCU = 0.0;
                if (Page2DSnappedPointFromInput(tab, input, xCU, yCU)) {
                    HandleStretch2DDisplacementClick(tab, xCU, yCU);
                }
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
        band from before the click would stay on screen until the mouse next moved. Also clear any
        half-typed numeric input so stale constraints do not carry into the next step. */
        ResetNumericInput2D(tab);
        tab.snapHoverPending = true;
        tab.snapHoverInput = input;
        return true;
    case ACTION_TYPE::LBUTTONUP:
        tab.mouseLeftDown = false;
        if (tab.cad2d->revCloudFreehandDragging) {
            tab.cad2d->revCloudFreehandDragging = false;
            std::vector<Cad2DDouble2> pts;
            {
                std::lock_guard<std::mutex> lock(tab.cad2d->toolDraftMutex);
                pts = std::move(tab.cad2d->revCloudPoints);
                tab.cad2d->revCloudPoints.clear();
            }
            if (pts.size() >= 2) {
                CommitRevCloudPoints(tab, pts, tab.cad2d->revCloudClosed.load(std::memory_order_acquire));
            }
            tab.snapHoverPending = true;
            tab.snapHoverInput = input;
        }
        if (tab.cad2d->stretchWindowDragging) {
            tab.cad2d->stretchWindowDragging = false;
            const bool wasDragging = tab.cad2d->marqueeActive.exchange(false, std::memory_order_acq_rel);
            if (wasDragging) {
                double endXCU = tab.cad2d->stretchCorner1XCU;
                double endYCU = tab.cad2d->stretchCorner1YCU;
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
                FinalizeStretch2DWindow(tab, tab.cad2d->stretchCorner1XCU, tab.cad2d->stretchCorner1YCU, endXCU, endYCU);
            } else {
                tab.cad2d->stretchStep.store(1, std::memory_order_release);
            }
            tab.snapHoverPending = true;
            tab.snapHoverInput = input;
        }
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
        if (tab.cad2d->polylineCreationMode.load(std::memory_order_acquire)) {
            FinishOpenPendingPolylineDraft(tab);
        } else if (tab.cad2d->leaderCreationMode.load(std::memory_order_acquire)) {
            if (!tab.cad2d->leaderTextEntryMode.load(std::memory_order_acquire)) {
                bool canEnterText = false;
                {
                    std::lock_guard<std::mutex> lock(tab.cad2d->toolDraftMutex);
                    canEnterText = tab.cad2d->leaderCreationPoints.size() >= 2;
                }
                if (canEnterText) tab.cad2d->leaderTextEntryMode.store(true, std::memory_order_release);
            } else {
                CommitLeaderDraft(tab);
            }
        } else if (tab.cad2d->nurbsCreationMode.load(std::memory_order_acquire)) {
            CommitPendingNurbsDraft(tab, false);
        } else if (tab.cad2d->hatchCreationMode.load(std::memory_order_acquire) &&
                   tab.cad2d->hatchInputMode.load(std::memory_order_acquire) == 0u) {
            Cad2DCommitHatchDraft(tab);
        } else if (tab.cad2d->revCloudCreationMode.load(std::memory_order_acquire) &&
                   tab.cad2d->revCloudInputMode.load(std::memory_order_acquire) == 1u) {
            std::vector<Cad2DDouble2> pts;
            {
                std::lock_guard<std::mutex> lock(tab.cad2d->toolDraftMutex);
                pts = std::move(tab.cad2d->revCloudPoints);
                tab.cad2d->revCloudPoints.clear();
            }
            if (pts.size() >= 2) CommitRevCloudPoints(tab, pts, tab.cad2d->revCloudClosed.load(std::memory_order_acquire));
        }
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
        tab.cad2d->stretchWindowDragging = false;
        // Lost capture means the cursor is no longer ours to reason about; a marker or a rubber
        // band left behind would sit on the drawing claiming a point that is not being offered.
        tab.snapHover.Clear();
        Cad2DClearPreview(*tab.cad2d);
        ResetNumericInput2D(tab);
        tab.cad2d->lastHoverValid = false;
        PublishNumericOverlay2D(tab);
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
        text->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    line->printThickness = 1.0f;
    line->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
    line->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
            line->printThickness = 1.0f;
            line->printThicknessMode = Cad2DLineWeightMode::ScreenPixel;
            line->colorRGBA12 = kCad2DDefaultColorRGBA12;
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
    bool needTextRebuild = false;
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
                ComputeRectangle2DCorners(r, corners);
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
            case VishwakarmaStorage::ObjectType::Dimension2D: {
                const auto& r = *static_cast<const Cad2DDimensionRecordCPU*>(entry.object);
                include(r.p1X, r.p1Y); include(r.p2X, r.p2Y); include(r.dimLineX, r.dimLineY);
                break;
            }
            case VishwakarmaStorage::ObjectType::Leader2D: {
                const auto& r = *static_cast<const Cad2DLeaderRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                for (uint32_t i = 0; i < r.points.count(); ++i) include(pts[i].x, pts[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Hatch2D: {
                const auto& r = *static_cast<const Cad2DHatchRecordCPU*>(entry.object);
                std::vector<std::vector<Cad2DPoint2D>> loops;
                r.loops.unpack(loops);
                for (const auto& lp : loops) for (const auto& p : lp) include(p.x, p.y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Nurbs2D: {
                const auto& r = *static_cast<const Cad2DNurbsRecordCPU*>(entry.object);
                const auto* cp = r.controlPoints.data();
                for (uint32_t i = 0; i < r.controlPoints.count(); ++i) include(cp[i].x, cp[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Grid2D: {
                const auto& r = *static_cast<const Cad2DGridRecordCPU*>(entry.object);
                std::vector<Cad2DLineGPURecord> segs;
                BuildGrid2DGeometry(r.originX, r.originY, r.rotationRadians,
                    r.xSpacings.data(), r.xSpacings.count(), r.ySpacings.data(), r.ySpacings.count(),
                    r.xLabels.view(), r.yLabels.view(),
                    r.bubbleRadiusCU, r.extensionCU, r.textHeightCU, r.bubbleSides,
                    1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, 0xFF000000u, &segs, nullptr);
                for (const auto& sg : segs) { include(sg.x1, sg.y1); include(sg.x2, sg.y2); }
                break;
            }
            case VishwakarmaStorage::ObjectType::RevCloud2D: {
                const auto& r = *static_cast<const Cad2DRevCloudRecordCPU*>(entry.object);
                const Cad2DPoint2D* pts = r.points.data();
                for (uint32_t i = 0; i < r.points.count(); ++i) include(pts[i].x, pts[i].y);
                break;
            }
            case VishwakarmaStorage::ObjectType::Table2D: {
                const auto& r = *static_cast<const Cad2DTableRecordCPU*>(entry.object);
                std::vector<Cad2DLineGPURecord> segs;
                BuildTable2DGeometry(r, 1.0f, Cad2DPrintThicknessMode::ScreenPixel, Cad2DLineType::Solid, 0xFF000000u, &segs, nullptr);
                for (const auto& sg : segs) { include(sg.x1, sg.y1); include(sg.x2, sg.y2); }
                break;
            }
            case VishwakarmaStorage::ObjectType::Paragraph2D: {
                const auto& r = *static_cast<const Cad2DParagraphRecordCPU*>(entry.object);
                include(r.x, r.y);
                include(r.x + (std::max)(r.boxWidthCU, r.textHeightCU), r.y - r.textHeightCU);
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
