// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// Platform-agnostic half of the UI overlay module: atlas bitmap building, ribbon layout
// precompute, quad/text tessellation (UIDrawContext) and the widget/hit-test logic that fills
// the per-frame UI geometry and emits UIActions. No graphics-API calls in this file - the
// platform half (UserInterface-<Platform>.cpp) uploads the atlases, owns the PSOs / buffers
// and issues the actual draw calls.

// windows.h arrives via विश्वकर्मा.h; keep its min/max macros off std::min/std::max (same as
// the NOMINMAX in UserInterface-DirectX12.h, which shielded this code before the split).
#define NOMINMAX

#include "UserInterface.h"
#include <algorithm>
#include "ApplicationTab.h"
#include "FontManager.h"
#include "..\build\NotoSansMSDF_Compiled.h"
#include "विश्वकर्मा.h"
#include "डेटा-सामान्य-2D.h"
#include "DataTreeView.h"
#include "UserInterfaceTranslationCompiled.h"
#include "SVGIconRenderer.h"
#include "ImprovementData.h"
#include "PropertyPane.h"
#include "SoftwareUpdate.h"
#include "CrockfordBase32.h"
#include "colors.h"
#include "fast_float/fast_float.h"
#include <array>
#include <bit>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <unordered_set>
#include <utility>
std::atomic<uint32_t> actionWriteIndex;
// ASCII Character set.
std::string charset = " !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~";
constexpr uint32_t UI_FONT_BOLD_FLAG = 0x80000000u;

struct UIAtlasRegion {
    float uvMinX = 0.0f;
    float uvMinY = 0.0f;
    float uvMaxX = 0.0f;
    float uvMaxY = 0.0f;
};

struct UIRoundedRectangleNineSlice {
    std::array<std::array<UIAtlasRegion, 3>, 3> regions{};
};

struct UIIconAtlasMetadata {
    UIRoundedRectangleNineSlice roundedRectangle{};
    std::array<char32_t, 4> dummyIconCodepoints{ U'\uE100', U'\uE101', U'\uE102', U'\uE103' };
    std::vector<char32_t> mixedIconCodepoints{};
};

// Per-monitor icon CPU bundle. UVs depend on the monitor's icon cell size (DPI-dependent), so this is
// stored one-per-monitor instead of as a single global. BuildIconAtlas fills one; BuildUIOverlay points
// the frame's UIDrawContext at the right one via ctx.iconData.
struct IconAtlasCPU {
    std::unordered_map<char32_t, Glyph> iconGlyphLookup; // private-use codepoints -> atlas UVs
    UIIconAtlasMetadata metadata;
};

static IconAtlasCPU gMonitorIconAtlas[MV_MAX_MONITORS];

IconAtlasCPU& MonitorIconAtlasCPU(int monitorId) { return gMonitorIconAtlas[monitorId]; }

// Reference cell size the procedural dummy icons were authored against; real cells scale from it.
constexpr int kIconReferenceCellSize = 24;
constexpr int kIconCellGap = 4;
constexpr int kIconStartY = 48;
constexpr int kIconAtlasMinDimension = 256;
constexpr int kIconAtlasMaxDimension = 4096;

static const char* LogicalObjectName(VishwakarmaStorage::ObjectType objectType, const META_DATA* object) {
    if (!object) return "";

    switch (objectType) {
    case VishwakarmaStorage::ObjectType::Folder:
        return static_cast<const FOLDER*>(object)->name;
    case VishwakarmaStorage::ObjectType::Page2D:
        return static_cast<const PAGE2D*>(object)->name;
    case VishwakarmaStorage::ObjectType::Scene3D:
        return static_cast<const SCENE3D*>(object)->name;
    default:
        return "";
    }
}

static std::u32string BuildTreeNodeLabel(VishwakarmaStorage::ObjectType objectType,
    const META_DATA* object, uint64_t memoryId) {
    if (VishwakarmaStorage::IsLogicalObjectType(objectType)) {
        const char* name = LogicalObjectName(objectType, object);
        if (name && name[0] != '\0') return DataTreeView::AsciiToDisplayText(name);
        return DataTreeView::AsciiToDisplayText(VishwakarmaStorage::ObjectTypeDisplayName(objectType));
    }

    std::u32string label = DataTreeView::AsciiToDisplayText(
        VishwakarmaStorage::ObjectTypeDisplayName(objectType));
    label.push_back(U' ');
    std::u32string idText = DataTreeView::UInt64ToDecimalText(memoryId);
    label.append(idText);
    return label;
}

static VishwakarmaStorage::ObjectType ActiveInternalSubTabType(
    const DATASETTAB& tab, uint64_t activeInternalSubTabMemoryId) {
    const int slot = FindPublishedSubTabSlot(tab, activeInternalSubTabMemoryId);
    if (slot < 0) return VishwakarmaStorage::ObjectType::Unknown;
    return tab.subTabs[slot].containerType;
}

static UIAtlasRegion MakeAtlasRegion(int x, int y, int w, int h, int atlasW, int atlasH) {
    UIAtlasRegion region{};
    region.uvMinX = (float)x / (float)atlasW;
    region.uvMinY = (float)y / (float)atlasH;
    region.uvMaxX = (float)(x + w) / (float)atlasW;
    region.uvMaxY = (float)(y + h) / (float)atlasH;
    return region;
}

UIColors uiLightDefaultColors, uiActiveColors; // Initialized to default light theme colors.

static void SetAtlasPixelRGBA(AtlasBitmap& atlas, int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (x < 0 || y < 0 || x >= atlas.width || y >= atlas.height) return;

    if (atlas.bytesPerPixel == 4) {
        const size_t offset = (static_cast<size_t>(y) * atlas.width + x) * 4u;
        atlas.pixels[offset + 0] = r;
        atlas.pixels[offset + 1] = g;
        atlas.pixels[offset + 2] = b;
        atlas.pixels[offset + 3] = a;
    }
    else {
        atlas.pixels[static_cast<size_t>(y) * atlas.width + x] = a;
    }
}

static void SetAtlasCoverage(AtlasBitmap& atlas, int x, int y, uint8_t coverage) {
    SetAtlasPixelRGBA(atlas, x, y, 255, 255, 255, coverage);
}

static void GenerateRoundedRectangleNineSlice(AtlasBitmap& atlas, int originX, int originY,
    int sourceSizePx, int sourceRadiusPx, UIRoundedRectangleNineSlice& outSlice) {
    const int atlasW = atlas.width;
    const int atlasH = atlas.height;

    for (int y = 0; y < sourceSizePx; ++y) {
        for (int x = 0; x < sourceSizePx; ++x) {
            const float px = (float)x + 0.5f;
            const float py = (float)y + 0.5f;
            const float nearestX = std::clamp(px, (float)sourceRadiusPx,
                (float)(sourceSizePx - sourceRadiusPx));
            const float nearestY = std::clamp(py, (float)sourceRadiusPx,
                (float)(sourceSizePx - sourceRadiusPx));
            const float dx = px - nearestX;
            const float dy = py - nearestY;
            const float distance = std::sqrt(dx * dx + dy * dy);
            const float coverage = std::clamp((float)sourceRadiusPx + 0.5f - distance, 0.0f, 1.0f);

            SetAtlasCoverage(atlas, originX + x, originY + y, (uint8_t)std::round(coverage * 255.0f));
        }
    }

    const int middle = sourceSizePx - 2 * sourceRadiusPx;
    const int widths[3] = { sourceRadiusPx, middle, sourceRadiusPx };
    const int heights[3] = { sourceRadiusPx, middle, sourceRadiusPx };
    int yCursor = originY;
    for (int row = 0; row < 3; ++row) {
        int xCursor = originX;
        for (int col = 0; col < 3; ++col) {
            outSlice.regions[row][col] =
                MakeAtlasRegion(xCursor, yCursor, widths[col], heights[row], atlasW, atlasH);
            xCursor += widths[col];
        }
        yCursor += heights[row];
    }
}

static void FillRect(AtlasBitmap& atlas, int x, int y, int w, int h, uint8_t coverage) {
    for (int yy = y; yy < y + h; ++yy) {
        for (int xx = x; xx < x + w; ++xx) {
            SetAtlasCoverage(atlas, xx, yy, coverage);
        }
    }
}

// Blits the rasterised icon centred inside the reserved atlas region (one square cell for every
// icon but the wide word-mark, which gets a horizontal run of cells).
static void CopyRenderedSVGIconToAtlas(AtlasBitmap& atlas, const SVGIconRenderer::RenderedSVGIcon& icon,
    int originX, int originY, int regionW, int regionH) {
    if (icon.rgba.empty() || icon.width <= 0 || icon.height <= 0) return;

    const int copyW = std::min(icon.width, regionW);
    const int copyH = std::min(icon.height, regionH);
    const int dstX = originX + std::max(0, (regionW - copyW) / 2);
    const int dstY = originY + std::max(0, (regionH - copyH) / 2);

    for (int y = 0; y < copyH; ++y) {
        for (int x = 0; x < copyW; ++x) {
            const size_t srcOffset = (static_cast<size_t>(y) * icon.width + x) * 4u;
            SetAtlasPixelRGBA(atlas, dstX + x, dstY + y,
                icon.rgba[srcOffset + 0],
                icon.rgba[srcOffset + 1],
                icon.rgba[srcOffset + 2],
                icon.rgba[srcOffset + 3]);
        }
    }
}

// Number of cells one rasterised icon needs side by side: 1 for every square icon, more for a
// wide one. The renderer keeps each icon's aspect ratio, so width alone decides this.
static int IconCellsWide(int iconWidthPx, int cellSize) {
    return std::max(1, (iconWidthPx + cellSize - 1) / cellSize);
}

// Pixel width of a run of `cellsWide` cells, gaps included: the run belongs to one icon, so the
// gaps between its cells are usable image area.
static int IconCellRunWidth(int cellsWide, int cellSize) {
    return cellsWide * cellSize + (cellsWide - 1) * kIconCellGap;
}

// Reserves a horizontal run of `cellsWide` cells starting at `iconIndex`, advancing iconIndex to
// the next row when the run would not fit in the current one (a run is never split across rows).
static bool TryReserveIconCellRun(int& iconIndex, int atlasW, int atlasH, int cellSize, int cellsWide,
    int& outX, int& outY) {
    const int cellsPerRow = (atlasW + kIconCellGap) / (cellSize + kIconCellGap);
    if (cellsPerRow <= 0 || cellsWide > cellsPerRow) return false;

    const int column = iconIndex % cellsPerRow;
    if (column + cellsWide > cellsPerRow) iconIndex += cellsPerRow - column;

    outX = (iconIndex % cellsPerRow) * (cellSize + kIconCellGap);
    outY = kIconStartY + (iconIndex / cellsPerRow) * (cellSize + kIconCellGap);
    return outX + IconCellRunWidth(cellsWide, cellSize) <= atlasW && outY + cellSize <= atlasH;
}

static void StoreIconCellGlyph(IconAtlasCPU& out, char32_t codepoint, int x, int y, int atlasW, int atlasH,
    int cellW, int cellH, bool includeInFallbackPool = true) {
    Glyph glyph{};
    glyph.uvMinX = (float)x / atlasW;
    glyph.uvMinY = (float)y / atlasH;
    glyph.uvMaxX = (float)(x + cellW) / atlasW;
    glyph.uvMaxY = (float)(y + cellH) / atlasH;
    glyph.width = cellW;
    glyph.height = cellH;
    glyph.advanceX = cellW;
    out.iconGlyphLookup[codepoint] = glyph;
    if (includeInFallbackPool) {
        out.metadata.mixedIconCodepoints.push_back(codepoint);
    }
}

static int ComputeIconAtlasDimension(size_t iconCount, int cellSize) {
    const size_t iconsToPlace = std::max<size_t>(iconCount, 1u);
    int dimension = kIconAtlasMinDimension;

    while (dimension < kIconAtlasMaxDimension) {
        const int cellsPerRow = (dimension + kIconCellGap) / (cellSize + kIconCellGap);
        if (cellsPerRow > 0) {
            const size_t rows =
                (iconsToPlace + static_cast<size_t>(cellsPerRow) - 1u) / static_cast<size_t>(cellsPerRow);
            const size_t requiredHeight = static_cast<size_t>(kIconStartY) +
                (rows - 1u) * static_cast<size_t>(cellSize + kIconCellGap) +
                static_cast<size_t>(cellSize);
            if (requiredHeight <= static_cast<size_t>(dimension)) return dimension;
        }

        dimension *= 2;
    }

    return kIconAtlasMaxDimension;
}

// Builds an icon atlas whose cells are `iconCellSizePx` px (the monitor's on-screen icon size) and fills
// `out` with the matching UVs + metadata. Called per monitor by the platform BuildMonitorIconAtlas.
AtlasBitmap BuildIconAtlas(int iconCellSizePx, IconAtlasCPU& out) {
    const int cellSize = std::max(1, iconCellSizePx);
    // Procedural dummy icons were authored in a 24 px reference cell; scale their coordinates to fit.
    auto S = [cellSize](int v) { return (int)std::lround((double)v * cellSize / (double)kIconReferenceCellSize); };

    const std::vector<SVGIconRenderer::RenderedSVGIcon> svgIcons =
        SVGIconRenderer::RenderEmbeddedSVGIcons(cellSize);
    // 4 dummy icons + one run per SVG icon. A wide icon costs `cellsWide` cells, plus as many
    // again for the worst case where its run does not fit the current row and skips to the next.
    size_t cellsNeeded = 4u;
    for (const SVGIconRenderer::RenderedSVGIcon& svgIcon : svgIcons) {
        const int cellsWide = IconCellsWide(svgIcon.width, cellSize);
        cellsNeeded += static_cast<size_t>(2 * cellsWide - 1);
    }
    const int atlasDimension = ComputeIconAtlasDimension(cellsNeeded, cellSize);
    const int atlasW = atlasDimension;
    const int atlasH = atlasDimension;

    AtlasBitmap atlas{};
    atlas.width = atlasW;
    atlas.height = atlasH;
    atlas.bytesPerPixel = 4;
    atlas.pixels.resize(static_cast<size_t>(atlasW) * atlasH * atlas.bytesPerPixel, 0);

    // The source rounded rectangle is split into 9 texture regions at draw time.
    // Destination corners are resized to ~2 mm in screen space by PushRoundedRectangle.
    GenerateRoundedRectangleNineSlice(atlas, 0, 0, 32, 8, out.metadata.roundedRectangle);

    out.iconGlyphLookup.clear();
    out.metadata.mixedIconCodepoints.clear();

    std::array<int, 4> iconXs{};
    std::array<int, 4> iconYs{};
    int nextIconIndex = 0;
    for (int i = 0; i < 4; ++i) {
        if (!TryReserveIconCellRun(nextIconIndex, atlasW, atlasH, cellSize, 1, iconXs[i], iconYs[i])) continue;
        StoreIconCellGlyph(out, out.metadata.dummyIconCodepoints[i], iconXs[i], iconYs[i], atlasW, atlasH,
            cellSize, cellSize);
        ++nextIconIndex;
    }

    // Dummy icon 0: plus
    FillRect(atlas, iconXs[0] + S(10), iconYs[0] + S(4), S(4), S(16), 255);
    FillRect(atlas, iconXs[0] + S(4), iconYs[0] + S(10), S(16), S(4), 255);

    // Dummy icon 1: folder-like block
    FillRect(atlas, iconXs[1] + S(4), iconYs[1] + S(8), S(16), S(11), 255);
    FillRect(atlas, iconXs[1] + S(6), iconYs[1] + S(5), S(7), S(4), 255);

    // Dummy icon 2: ring (drawn to fill the cell, radii scaled from the 24 px reference)
    const float ringCenter = cellSize * 0.5f;
    const float ringInner = 5.0f * cellSize / (float)kIconReferenceCellSize;
    const float ringOuter = 8.0f * cellSize / (float)kIconReferenceCellSize;
    for (int y = 0; y < cellSize; ++y) {
        for (int x = 0; x < cellSize; ++x) {
            const float dx = (float)x + 0.5f - ringCenter;
            const float dy = (float)y + 0.5f - ringCenter;
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d >= ringInner && d <= ringOuter) {
                SetAtlasCoverage(atlas, iconXs[2] + x, iconYs[2] + y, 255);
            }
        }
    }

    // Dummy icon 3: 2x2 grid
    FillRect(atlas, iconXs[3] + S(4), iconYs[3] + S(4), S(7), S(7), 255);
    FillRect(atlas, iconXs[3] + S(13), iconYs[3] + S(4), S(7), S(7), 255);
    FillRect(atlas, iconXs[3] + S(4), iconYs[3] + S(13), S(7), S(7), 255);
    FillRect(atlas, iconXs[3] + S(13), iconYs[3] + S(13), S(7), S(7), 255);

    for (const SVGIconRenderer::RenderedSVGIcon& svgIcon : svgIcons) {
        const int cellsWide = IconCellsWide(svgIcon.width, cellSize);
        const int runWidth = IconCellRunWidth(cellsWide, cellSize);
        int cellX = 0;
        int cellY = 0;
        if (!TryReserveIconCellRun(nextIconIndex, atlasW, atlasH, cellSize, cellsWide, cellX, cellY)) break;

        CopyRenderedSVGIconToAtlas(atlas, svgIcon, cellX, cellY, runWidth, cellSize);
        // The glyph spans the whole run, so its width:height ratio is what callers should size the
        // quad by - PushIcon maps these UVs onto whatever rectangle it is given.
        StoreIconCellGlyph(out, SVGIconRenderer::IconForID(svgIcon.id), cellX, cellY, atlasW, atlasH,
            runWidth, cellSize, false);
        nextIconIndex += cellsWide;
    }

    return atlas;
}

AtlasBitmap BuildMSDFFontAtlas() { // Called by the platform InitUIResources; declared in UserInterface.h.
    AtlasBitmap atlas{};
    atlas.width = NotoSansMSDF_Width;
    atlas.height = NotoSansMSDF_Height;
    atlas.bytesPerPixel = 4;
    atlas.pixels.assign(NotoSansMSDF_Pixels,
        NotoSansMSDF_Pixels + (size_t)atlas.width * (size_t)atlas.height * (size_t)atlas.bytesPerPixel);

    glyphLookup.clear();
    for (const auto& entry : NotoSansMSDF_Glyphs) {
        const char32_t codepoint = entry.first;
        const MSDFGlyph& msdf = entry.second;

        Glyph glyph{};
        glyph.uvMinX = msdf.atlasLeft / (float)atlas.width;
        glyph.uvMaxX = msdf.atlasRight / (float)atlas.width;
        glyph.uvMinY = ((float)atlas.height - msdf.atlasTop) / (float)atlas.height;
        glyph.uvMaxY = ((float)atlas.height - msdf.atlasBottom) / (float)atlas.height;

        glyph.width = std::max(0, (int)std::ceil((msdf.planeRight - msdf.planeLeft) * NotoSansMSDF_Size));
        glyph.height = std::max(0, (int)std::ceil((msdf.planeTop - msdf.planeBottom) * NotoSansMSDF_Size));
        glyph.bearingX = (int)std::floor(msdf.planeLeft * NotoSansMSDF_Size);
        glyph.bearingY = (int)std::ceil(msdf.planeTop * NotoSansMSDF_Size);
        glyph.advanceX = std::max(0, (int)std::round(msdf.advance * NotoSansMSDF_Size));

        glyphLookup[codepoint] = glyph;
    }

    return atlas;
}

static uint32_t StableRandomUIColour(uint32_t seed) {
    seed ^= seed >> 16;
    seed *= 0x7FEB352Du;
    seed ^= seed >> 15;
    seed *= 0x846CA68Bu;
    seed ^= seed >> 16;

    uint32_t r = 80u + ((seed >> 0) & 0x7Fu);
    uint32_t g = 80u + ((seed >> 8) & 0x7Fu);
    uint32_t b = 80u + ((seed >> 16) & 0x7Fu);
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

static float TextScaleForHeight(float targetHeight) {
    auto glyphIt = glyphLookup.find(U'M');
    if (glyphIt == glyphLookup.end() || glyphIt->second.height <= 0) return 1.0f;

    return targetHeight / (float)glyphIt->second.height;
}

static float MeasureUIStringWidth(const char32_t* text, float scale) {
    if (!text) return 0.0f;

    float cursorX = 0.0f;
    float maxRight = 0.0f;

    for (const char32_t* p = text; *p; ++p) {
        auto glyphIt = glyphLookup.find(*p);
        if (glyphIt == glyphLookup.end()) continue;

        const Glyph& g = glyphIt->second;
        float glyphLeft = cursorX + (float)g.bearingX * scale;
        float glyphRight = glyphLeft + (float)g.width * scale;
        if (glyphRight > maxRight) maxRight = glyphRight;
        cursorX += (float)g.advanceX * scale;
    }

    return std::max(cursorX, maxRight);
}

static const char32_t* LocalizedUIString(UITextID stringID) {
    const char32_t* text = GetUILocalizedString(stringID, UILanguage::English);
    return text ? text : U"";
}

static const char32_t* LocalizedControlLabel(const UIControlDefinition& ctrl) {
    const char32_t* label = LocalizedUIString(ctrl.nameStringID);
    if (*label != U'\0') return label;

    if (ctrl.action == Commands::INVALID || ctrl.type == 0 || ctrl.type == 3) {
        return LocalizedUIString(ctrl.nameStringID);
    }

    return U"";
}

static void ClampTopRibbonScroll(UITopRibbonLayout& layout, float viewportWidth) {
    const float maxScroll = std::max(0.0f, layout.totalContentWidthPx - viewportWidth);
    layout.scrollOffsetPx = std::clamp(layout.scrollOffsetPx, 0.0f, maxScroll);
}

void PrecomputeTopRibbonLayout(UITopRibbonLayout& layout, float monitorDPIX, float monitorDPIY) {
    // Floor the layout DPI so coarse monitors scale the whole ribbon up instead of minifying it.
    monitorDPIX = std::max(monitorDPIX, UI_MIN_LAYOUT_DPI);
    monitorDPIY = std::max(monitorDPIY, UI_MIN_LAYOUT_DPI);

    const float previousScroll = layout.scrollOffsetPx;
    layout = UITopRibbonLayout{};

    layout.dpiX = monitorDPIX;
    layout.dpiY = monitorDPIY;

    const float pixelsPerMMx = monitorDPIX / 25.4f;
    const float pixelsPerMMy = monitorDPIY / 25.4f;
    layout.buttonWidthPx = std::round(UI_BUTTON_WIDTH_MM * pixelsPerMMx);
    layout.iconSizePx = std::round(UI_ICON_SIZE_MM * pixelsPerMMy);
    layout.textHeightPx = std::round(UI_TEXT_HEIGHT_MM * pixelsPerMMy);
    layout.buttonHeightPx = std::max(std::round(UI_BUTTON_HEIGHT_MM * pixelsPerMMy),
        std::max(layout.iconSizePx, layout.textHeightPx) + 4.0f);
    layout.iconReservedWidthPx = layout.iconSizePx + 4.0f;
    layout.textStartOffsetPx = layout.iconReservedWidthPx + 4.0f;
    layout.textEndInsetPx = 6.0f;
    layout.dropdownZoneWidthPx = std::max(14.0f, std::round(layout.iconSizePx * 0.72f));
    layout.buttonGapPx = UI_BUTTON_GAP_MM * pixelsPerMMx;
    layout.tabBarHeightPx = std::round(UI_TAB_BAR_HEIGHT_MM * pixelsPerMMy);
    layout.roundedCornerRadiusPx = std::max(1.0f, std::round(UI_BUTTON_CORNER_RADIUS_MM * pixelsPerMMy));
    layout.uiTextScale = TextScaleForHeight(layout.textHeightPx);
    layout.actionGroupLabelY = (UI_TAB_BAR_HEIGHT_MM + UI_DIVIDER_GAP_PX) * pixelsPerMMy;
    layout.actionGroupLabelHeightPx = UI_ACTION_GROUP_LABEL_HEIGHT_MM * pixelsPerMMy;
    layout.topActionGroupY = (UI_TAB_BAR_HEIGHT_MM + UI_DIVIDER_GAP_PX +
        UI_ACTION_GROUP_LABEL_HEIGHT_MM) * pixelsPerMMy + 5.0f;
    layout.actionSubGroupLabelY = (UI_TAB_BAR_HEIGHT_MM + UI_DIVIDER_GAP_PX +
        UI_ACTION_GROUP_LABEL_HEIGHT_MM + UI_DIVIDER_GAP_PX +
        UI_ACTION_GROUP_HEIGHT_MM + UI_DIVIDER_GAP_PX) * pixelsPerMMy + 5.0f;
    layout.internalTabBarY = std::round((UI_TAB_BAR_HEIGHT_MM + UI_DIVIDER_GAP_PX +
        UI_ACTION_GROUP_LABEL_HEIGHT_MM + UI_DIVIDER_GAP_PX +
        UI_ACTION_GROUP_HEIGHT_MM + UI_DIVIDER_GAP_PX +
        UI_ACTION_GROUP_LABEL_HEIGHT_MM + UI_DIVIDER_GAP_PX) * pixelsPerMMy) + 7.0f;
    layout.internalTabBarHeightPx = std::round(UI_INTERNAL_TAB_BAR_HEIGHT_MM * pixelsPerMMy);
    layout.topUITotalHeightPx = layout.internalTabBarY + layout.internalTabBarHeightPx;


    const float groupNavPaddingPx = 8.0f;
    const float groupNavGapPx = 2.0f * pixelsPerMMx;
    float groupNavX = 0.0f;
    for (size_t i = 0; i < TotalTopUIActionGroups; ++i) {
        const char32_t* label = LocalizedUIString(topUIActionGroupNames[i].labelStringID);
        layout.actionGroups[i].navX = groupNavX;
        layout.actionGroups[i].navWidth = std::ceil(MeasureUIStringWidth(label, layout.uiTextScale) +
            2.0f * groupNavPaddingPx);
        groupNavX += layout.actionGroups[i].navWidth + groupNavGapPx;
    }
    layout.actionGroupNavTotalWidthPx = groupNavX > 0.0f ? groupNavX - groupNavGapPx : 0.0f;

    std::array<bool, TotalTopUIActionGroups> groupSeen{};
    float currentX = 5.0f;
    float verticalSlotMaxSize = 0.0f;
    float contentRight = currentX;
    int activeSubGroupIndex = -1;
    size_t activeSubGroupRun = 0;
    uint8_t nextDropdownSlot = 0;
    constexpr float kDropdownPopupPadX = 6.0f;

    for (size_t i = 0; i < TotalUIControls; ++i) {
        const UIControlDefinition& ctrl = AllUIControls[i];
        const size_t groupIndex = ctrl.actionGroupIndex;
        const size_t subGroupIndex = ctrl.actionSubGroupIndex;

        if (groupIndex < TotalTopUIActionGroups && !groupSeen[groupIndex]) {
            layout.actionGroups[groupIndex].contentStartX = currentX;
            layout.actionGroups[groupIndex].contentEndX = currentX;
            groupSeen[groupIndex] = true;
        }

        if (subGroupIndex < TotalTopUIActionSubGroups &&
            !layout.actionSubGroups[subGroupIndex].hasControls) {
            layout.actionSubGroups[subGroupIndex].contentStartX = currentX;
            layout.actionSubGroups[subGroupIndex].contentEndX = currentX;
            layout.actionSubGroups[subGroupIndex].hasControls = true;
        }

        if (activeSubGroupIndex != (int)subGroupIndex &&
            layout.actionSubGroupRunCount < layout.actionSubGroupRuns.size()) {
            activeSubGroupIndex = (int)subGroupIndex;
            activeSubGroupRun = layout.actionSubGroupRunCount++;
            layout.actionSubGroupRuns[activeSubGroupRun].subGroupIndex = ctrl.actionSubGroupIndex;
            layout.actionSubGroupRuns[activeSubGroupRun].contentStartX = currentX;
            layout.actionSubGroupRuns[activeSubGroupRun].contentEndX = currentX;
        }

        float btnWidth = layout.buttonWidthPx;
        float btnY = layout.topActionGroupY;
        const char32_t* label = LocalizedControlLabel(ctrl);
        if (ctrl.showText && *label != U'\0') {
            float contentWidth = layout.textStartOffsetPx +
                MeasureUIStringWidth(label, layout.uiTextScale) + layout.textEndInsetPx;
            btnWidth = std::max(btnWidth, contentWidth);
        }
        int16_t dropItemStart = -1;
        uint8_t dropItemCount = 0;
        uint8_t dropSlotIndex = 0;
        float dropPopupWidthPx = 0.0f;
        if (ctrl.type == 2 && ctrl.zIndex == 1) {
            for (size_t d = 0; d < TotalUIDropdownItems; ++d) {
                if (AllUIDropdownItems[d].parentAction == ctrl.action) {
                    if (dropItemStart < 0) {
                        dropItemStart = static_cast<int16_t>(d);
                    }
                    ++dropItemCount;
                } else if (dropItemStart >= 0) {
#ifdef _DEBUG
                    for (size_t rest = d + 1; rest < TotalUIDropdownItems; ++rest) {
                        if (AllUIDropdownItems[rest].parentAction == ctrl.action) {
                            std::cout << "[ui][warn] AllUIDropdownItems entries for action "
                                      << static_cast<uint32_t>(ctrl.action)
                                      << " must be contiguous.\n";
                            break;
                        }
                    }
#endif
                    break;
                }
            }
            if (dropItemCount > 0) {
                btnWidth += layout.dropdownZoneWidthPx;
                if (nextDropdownSlot < SingleUIWindow::kMaxRibbonDropdownSelections) {
                    dropSlotIndex = nextDropdownSlot++;
                } else {
#ifdef _DEBUG
                    std::cout << "[ui][warn] Ribbon dropdown slot capacity ("
                              << SingleUIWindow::kMaxRibbonDropdownSelections << ") exceeded.\n";
#endif
                    dropItemStart = -1;
                    dropItemCount = 0;
                }
                if (dropItemCount > 0) {
                    dropPopupWidthPx = btnWidth;
                    for (uint8_t k = 0; k < dropItemCount; ++k) {
                        const char32_t* itemLabel =
                            LocalizedUIString(AllUIDropdownItems[dropItemStart + k].nameStringID);
                        const float w = kDropdownPopupPadX + layout.iconReservedWidthPx + 4.0f +
                            MeasureUIStringWidth(itemLabel, layout.uiTextScale) + kDropdownPopupPadX + 10.0f;
                        dropPopupWidthPx = std::max(dropPopupWidthPx, w);
                    }
                }
            }
        }
        if (ctrl.noOfVerticalSlots > 1) {
            btnY += ctrl.verticalSlotNo * (layout.buttonHeightPx + 1.0f);
        }

        layout.controls[i] = {
            currentX, btnY, btnWidth, layout.buttonHeightPx,
            dropPopupWidthPx, dropItemStart, dropItemCount, dropSlotIndex
        };
        verticalSlotMaxSize = std::max(verticalSlotMaxSize, btnWidth);

        const bool endOfColumn = (i + 1 == TotalUIControls) || (AllUIControls[i + 1].verticalSlotNo == 0);
        if (endOfColumn) {
            const float columnRight = currentX + verticalSlotMaxSize;
            if (groupIndex < TotalTopUIActionGroups) {
                layout.actionGroups[groupIndex].contentEndX =
                    std::max(layout.actionGroups[groupIndex].contentEndX, columnRight);
            }
            if (subGroupIndex < TotalTopUIActionSubGroups) {
                layout.actionSubGroups[subGroupIndex].contentEndX =
                    std::max(layout.actionSubGroups[subGroupIndex].contentEndX, columnRight);
            }
            if (layout.actionSubGroupRunCount > 0) {
                layout.actionSubGroupRuns[activeSubGroupRun].contentEndX =
                    std::max(layout.actionSubGroupRuns[activeSubGroupRun].contentEndX, columnRight);
            }
            contentRight = std::max(contentRight, columnRight);

            if (i + 1 < TotalUIControls) {
                currentX = columnRight + layout.buttonGapPx;
            }
            verticalSlotMaxSize = 0.0f;
        }
    }

    for (size_t gIdx = 0; gIdx < TotalTopUIActionGroups; ++gIdx) {
        layout.actionGroups[gIdx].contentWidth = std::max(0.0f, layout.actionGroups[gIdx].contentEndX - layout.actionGroups[gIdx].contentStartX);
    }

    layout.totalContentWidthPx = contentRight + 30.0f;
    layout.scrollOffsetPx = previousScroll;
    layout.isValid = true;
}

static float MapRibbonToNav(float x, const UITopRibbonLayout& layout) {
    if (TotalTopUIActionGroups == 0) return 0.0f;

    const auto& firstGroup = layout.actionGroups[0];
    if (x <= firstGroup.contentStartX) {
        return firstGroup.navX;
    }
    const auto& lastGroup = layout.actionGroups[TotalTopUIActionGroups - 1];
    if (x >= lastGroup.contentEndX) {
        return lastGroup.navX + lastGroup.navWidth;
    }

    for (size_t i = 0; i < TotalTopUIActionGroups; ++i) {
        const auto& grp = layout.actionGroups[i];
        if (x >= grp.contentStartX && x <= grp.contentEndX) {
            float width = grp.contentWidth;
            if (width <= 0.0f) return grp.navX;
            float t = (x - grp.contentStartX) / width;
            return grp.navX + t * grp.navWidth;
        }
        if (i + 1 < TotalTopUIActionGroups) {
            const auto& nextGrp = layout.actionGroups[i + 1];
            if (x > grp.contentEndX && x < nextGrp.contentStartX) {
                float gapWidth = nextGrp.contentStartX - grp.contentEndX;
                if (gapWidth <= 0.0f) return nextGrp.navX;
                float t = (x - grp.contentEndX) / gapWidth;
                float startNav = grp.navX + grp.navWidth;
                float endNav = nextGrp.navX;
                return startNav + t * (endNav - startNav);
            }
        }
    }

    return 0.0f;
}

// PushRect
void PushRect( UIDrawContext& ctx, float x, float y, float w, float h,
    uint32_t color, DX12ResourcesUI& uiRes) {
    if (ctx.vertexCount + 4 > uiRes.maxVertices) return;
    if (ctx.indexCount + 6 > uiRes.maxIndices) return;

    uint16_t base = ctx.vertexCount;

    ctx.vertexPtr[0] = { x,y,0,0,color, UI_ENGLISH_ATLAS_SLOT };
    ctx.vertexPtr[1] = { x + w,y,0,0,color, UI_ENGLISH_ATLAS_SLOT };
    ctx.vertexPtr[2] = { x + w,y + h,0,0,color, UI_ENGLISH_ATLAS_SLOT };
    ctx.vertexPtr[3] = { x,y + h,0,0,color, UI_ENGLISH_ATLAS_SLOT };

    ctx.indexPtr[0] = base + 0;
    ctx.indexPtr[1] = base + 1;
    ctx.indexPtr[2] = base + 2;
    ctx.indexPtr[3] = base + 0;
    ctx.indexPtr[4] = base + 2;
    ctx.indexPtr[5] = base + 3;
}

static void PushTexturedQuad(UIDrawContext& ctx, float x, float y, float w, float h,
    const UIAtlasRegion& region, uint32_t atlasIndex, uint32_t color, DX12ResourcesUI& uiRes) {
    if (ctx.vertexCount + 4 > uiRes.maxVertices) return;
    if (ctx.indexCount + 6 > uiRes.maxIndices) return;

    uint16_t base = ctx.vertexCount;
    ctx.vertexPtr[0] = { x,     y,     region.uvMinX, region.uvMinY, color, atlasIndex };
    ctx.vertexPtr[1] = { x + w, y,     region.uvMaxX, region.uvMinY, color, atlasIndex };
    ctx.vertexPtr[2] = { x + w, y + h, region.uvMaxX, region.uvMaxY, color, atlasIndex };
    ctx.vertexPtr[3] = { x,     y + h, region.uvMinX, region.uvMaxY, color, atlasIndex };

    ctx.indexPtr[0] = base + 0;
    ctx.indexPtr[1] = base + 1;
    ctx.indexPtr[2] = base + 2;
    ctx.indexPtr[3] = base + 0;
    ctx.indexPtr[4] = base + 2;
    ctx.indexPtr[5] = base + 3;

    ctx.vertexPtr += 4;
    ctx.indexPtr += 6;
    ctx.vertexCount += 4;
    ctx.indexCount += 6;
}

void PushRoundedRectangle(UIDrawContext& ctx, float x, float y, float w, float h, float radiusPx,
    uint32_t color, DX12ResourcesUI& uiRes) {
    if (w <= 0.0f || h <= 0.0f) return;
    if (!ctx.iconData) return; // nine-slice regions live in the per-monitor icon metadata
    if (ctx.vertexCount + 36 > uiRes.maxVertices) return;
    if (ctx.indexCount + 54 > uiRes.maxIndices) return;

    const float clampedRadius = std::max(1.0f, std::min(radiusPx, 0.5f * std::min(w, h)));
    const float xCuts[4] = { x, x + clampedRadius, x + w - clampedRadius, x + w };
    const float yCuts[4] = { y, y + clampedRadius, y + h - clampedRadius, y + h };

    /*
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            PushTexturedQuad(ctx, xCuts[col], yCuts[row],
                xCuts[col + 1] - xCuts[col], yCuts[row + 1] - yCuts[row],
                ctx.iconData->metadata.roundedRectangle.regions[row][col],
                UI_ICON_ATLAS_SLOT, color, uiRes);
        }
    }*/
	// Unrolled the above loops for better performance (fewer function calls, better instruction-level parallelism)
    PushTexturedQuad(ctx, xCuts[0], yCuts[0], xCuts[1] - xCuts[0], yCuts[1] - yCuts[0],
        ctx.iconData->metadata.roundedRectangle.regions[0][0], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[1], yCuts[0], xCuts[2] - xCuts[1], yCuts[1] - yCuts[0],
        ctx.iconData->metadata.roundedRectangle.regions[0][1], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[2], yCuts[0], xCuts[3] - xCuts[2], yCuts[1] - yCuts[0],
        ctx.iconData->metadata.roundedRectangle.regions[0][2], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[0], yCuts[1], xCuts[1] - xCuts[0], yCuts[2] - yCuts[1],
        ctx.iconData->metadata.roundedRectangle.regions[1][0], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[1], yCuts[1], xCuts[2] - xCuts[1], yCuts[2] - yCuts[1],
        ctx.iconData->metadata.roundedRectangle.regions[1][1], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[2], yCuts[1], xCuts[3] - xCuts[2], yCuts[2] - yCuts[1],
        ctx.iconData->metadata.roundedRectangle.regions[1][2], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[0], yCuts[2], xCuts[1] - xCuts[0], yCuts[3] - yCuts[2],
        ctx.iconData->metadata.roundedRectangle.regions[2][0], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[1], yCuts[2], xCuts[2] - xCuts[1], yCuts[3] - yCuts[2],
        ctx.iconData->metadata.roundedRectangle.regions[2][1], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[2], yCuts[2], xCuts[3] - xCuts[2], yCuts[3] - yCuts[2],
        ctx.iconData->metadata.roundedRectangle.regions[2][2], UI_ICON_ATLAS_SLOT, color, uiRes);
}

void PushTopRoundedRectangle(UIDrawContext& ctx, float x, float y, float w, float h, float radiusPx,
    uint32_t color, DX12ResourcesUI& uiRes) {
    if (w <= 0.0f || h <= 0.0f) return;
    if (!ctx.iconData) return; // nine-slice regions live in the per-monitor icon metadata
    if (ctx.vertexCount + 24 > uiRes.maxVertices) return;
    if (ctx.indexCount + 36 > uiRes.maxIndices) return;

    const float clampedRadius = std::max(1.0f, std::min(radiusPx, 0.5f * std::min(w, h)));
    const float xCuts[4] = { x, x + clampedRadius, x + w - clampedRadius, x + w };
    const float yCuts[3] = { y, y + clampedRadius, y + h };

    // Row 0 (Top part with rounded corners)
    PushTexturedQuad(ctx, xCuts[0], yCuts[0], xCuts[1] - xCuts[0], yCuts[1] - yCuts[0],
        ctx.iconData->metadata.roundedRectangle.regions[0][0], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[1], yCuts[0], xCuts[2] - xCuts[1], yCuts[1] - yCuts[0],
        ctx.iconData->metadata.roundedRectangle.regions[0][1], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[2], yCuts[0], xCuts[3] - xCuts[2], yCuts[1] - yCuts[0],
        ctx.iconData->metadata.roundedRectangle.regions[0][2], UI_ICON_ATLAS_SLOT, color, uiRes);

    // Row 1 (Bottom part with sharp corners utilizing the flat middle row)
    PushTexturedQuad(ctx, xCuts[0], yCuts[1], xCuts[1] - xCuts[0], yCuts[2] - yCuts[1],
        ctx.iconData->metadata.roundedRectangle.regions[1][0], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[1], yCuts[1], xCuts[2] - xCuts[1], yCuts[2] - yCuts[1],
        ctx.iconData->metadata.roundedRectangle.regions[1][1], UI_ICON_ATLAS_SLOT, color, uiRes);
    PushTexturedQuad(ctx, xCuts[2], yCuts[1], xCuts[3] - xCuts[2], yCuts[2] - yCuts[1],
        ctx.iconData->metadata.roundedRectangle.regions[1][2], UI_ICON_ATLAS_SLOT, color, uiRes);
}

// Chrome/Edge-style active top tab: top-rounded body plus outward concave bottom fillets that
// fuse smoothly into the ribbon strip below. Reuses the nine-slice bottom corners as masks over
// solid fill squares — zero extra atlas entries.
static void PushChromeActiveTabBackground(UIDrawContext& ctx, float x, float y, float w, float h,
    float topRadiusPx, float bottomFilletPx, uint32_t tabColor, uint32_t barBgColor,
    DX12ResourcesUI& uiRes) {
    PushTopRoundedRectangle(ctx, x, y, w, h, topRadiusPx, tabColor, uiRes);
    if (!ctx.iconData || bottomFilletPx <= 0.5f) return;
    const float r = std::min(bottomFilletPx, std::min(h * 0.5f, w * 0.5f));
    const float filletY = y + h - r;
    if (ctx.vertexCount + 16 > uiRes.maxVertices || ctx.indexCount + 24 > uiRes.maxIndices) return;
    const UIAtlasRegion& solidRegion = ctx.iconData->metadata.roundedRectangle.regions[1][1];
    if (x >= r) {
        PushTexturedQuad(ctx, x - r, filletY, r, r, solidRegion, UI_ICON_ATLAS_SLOT, tabColor, uiRes);
        PushTexturedQuad(ctx, x - r, filletY, r, r,
            ctx.iconData->metadata.roundedRectangle.regions[2][2], UI_ICON_ATLAS_SLOT, barBgColor, uiRes);
    }
    PushTexturedQuad(ctx, x + w, filletY, r, r, solidRegion, UI_ICON_ATLAS_SLOT, tabColor, uiRes);
    PushTexturedQuad(ctx, x + w, filletY, r, r,
        ctx.iconData->metadata.roundedRectangle.regions[2][0], UI_ICON_ATLAS_SLOT, barBgColor, uiRes);
}

static void PushIcon(UIDrawContext& ctx, float x, float y, float w, float h, char32_t iconCodepoint,
    uint32_t color, DX12ResourcesUI& uiRes) {
    if (!ctx.iconData) return;
    auto iconIt = ctx.iconData->iconGlyphLookup.find(iconCodepoint);
    if (iconIt == ctx.iconData->iconGlyphLookup.end()) return;
    const Glyph& glyph = iconIt->second;
    UIAtlasRegion icon{ glyph.uvMinX, glyph.uvMinY, glyph.uvMaxX, glyph.uvMaxY };
    // Snap to whole pixels: the icon atlas is rasterised 1:1 to the on-screen size, so any fractional
    // origin/size would resample and smear an otherwise pixel-exact glyph.
    PushTexturedQuad(ctx, std::round(x), std::round(y), std::round(w), std::round(h),
        icon, UI_ICON_ATLAS_SLOT, color, uiRes);
}

// Returns true if clicked this frame
bool PushInteractiveRect(UIDrawContext& ctx, float x, float y, float w, float h, uint32_t baseColor,
    uint32_t id, const UIInput& input, DX12ResourcesUI& uiRes, bool enabled = true) {
    uint32_t color = baseColor;

    bool hovered = enabled && (input.mouseX >= x && input.mouseX < x + w &&
        input.mouseY >= y && input.mouseY < y + h);

    if (hovered) color = 0xFF555555; // hover tint (TODO: theme-aware)
    if (hovered && input.leftButtonDown) color = 0xFF333333; // pressed tint
    if (!enabled) color = 0xFF1E1E1E; // If disabled, force a darker/grayer base color
    
    PushRect(ctx, x, y, w, h, color, uiRes);

    if (!enabled) return false;// Disabled controls do NOT respond to clicks
    if (hovered && input.leftButtonPressedThisFrame) {
        return true;
    }
    return false;
}

void PushText(UIDrawContext& ctx, float x, float y, const char* text, uint32_t color, DX12ResourcesUI& uiRes)
{
    float cursorX = x;
    uint32_t glyphCount = 0;

    for (const char* p = text; *p; ++p)
    {
        // Bounds Checking (Crucial for text strings)
        if (ctx.vertexCount + (glyphCount + 1) * 4 > uiRes.maxVertices) return;
        if (ctx.indexCount + (glyphCount + 1) * 6 > uiRes.maxIndices) return;

        char c = *p;
        if (glyphLookup.find(c) == glyphLookup.end()) continue;

        const Glyph& g = glyphLookup[c];
        if (g.width <= 0 || g.height <= 0) {
            cursorX += g.advanceX;
            continue;
        }

        float xpos = cursorX + g.bearingX;
        float ypos = y - g.bearingY;
        float w = (float)g.width;
        float h = (float)g.height;
        uint32_t vertexOffset = glyphCount * 4;
        uint32_t indexOffset = glyphCount * 6;
        
        // Add 4 vertices. Write relative to the current pointer (0, 1, 2, 3)
        uint32_t vidx = ctx.vertexCount + vertexOffset;
        ctx.vertexPtr[vertexOffset + 0] = { xpos,     ypos,     g.uvMinX, g.uvMinY, color, UI_ENGLISH_ATLAS_SLOT };
        ctx.vertexPtr[vertexOffset + 1] = { xpos + w, ypos,     g.uvMaxX, g.uvMinY, color, UI_ENGLISH_ATLAS_SLOT };
        ctx.vertexPtr[vertexOffset + 2] = { xpos + w, ypos + h, g.uvMaxX, g.uvMaxY, color, UI_ENGLISH_ATLAS_SLOT };
        ctx.vertexPtr[vertexOffset + 3] = { xpos,     ypos + h, g.uvMinX, g.uvMaxY, color, UI_ENGLISH_ATLAS_SLOT };

        // Add 6 indices. Write indices relative to the current index pointer
        ctx.indexPtr[indexOffset + 0] = vidx + 0;
        ctx.indexPtr[indexOffset + 1] = vidx + 1;
        ctx.indexPtr[indexOffset + 2] = vidx + 2;
        ctx.indexPtr[indexOffset + 3] = vidx + 0;
        ctx.indexPtr[indexOffset + 4] = vidx + 2;
        ctx.indexPtr[indexOffset + 5] = vidx + 3;

        glyphCount++;
        cursorX += g.advanceX;
    }

    ctx.vertexPtr += glyphCount * 4;
    ctx.indexPtr += glyphCount * 6;
    ctx.vertexCount += glyphCount * 4;
    ctx.indexCount += glyphCount * 6;
}

// Reusable widget primitives (declared in UserInterface.h, also used by ApplicationTab.cpp).
// Unlike raw PushRect, they advance the vertex/index counters themselves, mirroring
// BuildUIOverlay's local pushRect/pushTextClipped.
void PushWidgetRect(UIDrawContext& ctx, DX12ResourcesUI& uiRes, float x, float y, float w, float h,
    uint32_t color) {
    if (ctx.vertexCount + 4 > uiRes.maxVertices || ctx.indexCount + 6 > uiRes.maxIndices) return;
    PushRect(ctx, x, y, w, h, color, uiRes);
    ctx.vertexPtr += 4;
    ctx.indexPtr += 6;
    ctx.vertexCount += 4;
    ctx.indexCount += 6;
}

void PushWidgetText(UIDrawContext& ctx, DX12ResourcesUI& uiRes, float x, float baselineY,
    const char* text, float maxWidth, uint32_t color, float textScale) {
    if (!text || maxWidth <= 0.0f) return;
    float cursorX = x;
    const float textRight = x + maxWidth;
    for (const char* p = text; *p; ++p) {
        auto glyphIt = glyphLookup.find(static_cast<char32_t>(static_cast<unsigned char>(*p)));
        if (glyphIt == glyphLookup.end()) continue;
        const Glyph& g = glyphIt->second;
        if (g.width <= 0 || g.height <= 0) {
            cursorX += (float)g.advanceX * textScale;
            continue;
        }
        const float xpos = std::floor(cursorX + (float)g.bearingX * textScale + 0.5f);
        const float ypos = std::floor(baselineY - (float)g.bearingY * textScale + 0.5f);
        const float glyphWidth = (float)g.width * textScale;
        const float glyphHeight = (float)g.height * textScale;
        // Unsnapped clip edge, matching BuildUIOverlay's pushTextClipped — see the note there.
        if (cursorX + (float)g.bearingX * textScale + glyphWidth > textRight + 0.5f) break;
        if (ctx.vertexCount + 4 > uiRes.maxVertices || ctx.indexCount + 6 > uiRes.maxIndices) return;

        uint16_t base = ctx.vertexCount;
        ctx.vertexPtr[0] = { xpos,              ypos,               g.uvMinX, g.uvMinY, color, UI_ENGLISH_ATLAS_SLOT };
        ctx.vertexPtr[1] = { xpos + glyphWidth, ypos,               g.uvMaxX, g.uvMinY, color, UI_ENGLISH_ATLAS_SLOT };
        ctx.vertexPtr[2] = { xpos + glyphWidth, ypos + glyphHeight, g.uvMaxX, g.uvMaxY, color, UI_ENGLISH_ATLAS_SLOT };
        ctx.vertexPtr[3] = { xpos,              ypos + glyphHeight, g.uvMinX, g.uvMaxY, color, UI_ENGLISH_ATLAS_SLOT };
        ctx.indexPtr[0] = base + 0;
        ctx.indexPtr[1] = base + 1;
        ctx.indexPtr[2] = base + 2;
        ctx.indexPtr[3] = base + 0;
        ctx.indexPtr[4] = base + 2;
        ctx.indexPtr[5] = base + 3;
        ctx.vertexPtr += 4;
        ctx.indexPtr += 6;
        ctx.vertexCount += 4;
        ctx.indexCount += 6;
        cursorX += (float)g.advanceX * textScale;
    }
}

float WidgetTextBaselineY(float y, float h, float textScale) {
    auto glyphIt = glyphLookup.find(U'M');
    if (glyphIt == glyphLookup.end()) return y + h * 0.7f;
    const Glyph& g = glyphIt->second;
    return y + h * 0.5f + (float)g.bearingY * textScale - (float)g.height * textScale * 0.5f;
}

// Crisp 2-arm vector chevron (no font glyph dependency; strictly CW in screen space).
static void PushChevron(UIDrawContext& ctx, DX12ResourcesUI& uiRes, float cx, float cy,
    float halfW, float halfH, bool pointingUp, uint32_t color) {
    auto pushStroke = [&](float x0, float y0, float x1, float y1, float halfThick) {
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 0.001f) return;
        if (ctx.vertexCount + 4 > uiRes.maxVertices || ctx.indexCount + 6 > uiRes.maxIndices) return;
        const float nx = -(dy / len) * halfThick;
        const float ny =  (dx / len) * halfThick;
        const uint16_t base = static_cast<uint16_t>(ctx.vertexCount);
        ctx.vertexPtr[0] = { x0 - nx, y0 - ny, 0.0f, 0.0f, color, 0 };
        ctx.vertexPtr[1] = { x1 - nx, y1 - ny, 0.0f, 0.0f, color, 0 };
        ctx.vertexPtr[2] = { x1 + nx, y1 + ny, 0.0f, 0.0f, color, 0 };
        ctx.vertexPtr[3] = { x0 + nx, y0 + ny, 0.0f, 0.0f, color, 0 };
        ctx.indexPtr[0] = base + 0;
        ctx.indexPtr[1] = base + 1;
        ctx.indexPtr[2] = base + 2;
        ctx.indexPtr[3] = base + 0;
        ctx.indexPtr[4] = base + 2;
        ctx.indexPtr[5] = base + 3;
        ctx.vertexPtr += 4;
        ctx.indexPtr += 6;
        ctx.vertexCount += 4;
        ctx.indexCount += 6;
    };
    const float yBase = pointingUp ? (cy + halfH) : (cy - halfH);
    const float yTip  = pointingUp ? (cy - halfH) : (cy + halfH);
    const float ht = 0.75f;
    pushStroke(cx - halfW, yBase, cx, yTip, ht);
    pushStroke(cx, yTip, cx + halfW, yBase, ht);
}

// Crisp 2-arm horizontal vector chevron ('<' or '>', strictly CW in screen space).
static void PushHorizontalChevron(UIDrawContext& ctx, DX12ResourcesUI& uiRes, float cx, float cy,
    float halfW, float halfH, bool pointingRight, uint32_t color) {
    auto pushStroke = [&](float x0, float y0, float x1, float y1, float halfThick) {
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 0.001f) return;
        if (ctx.vertexCount + 4 > uiRes.maxVertices || ctx.indexCount + 6 > uiRes.maxIndices) return;
        const float nx = -(dy / len) * halfThick;
        const float ny =  (dx / len) * halfThick;
        const uint16_t base = static_cast<uint16_t>(ctx.vertexCount);
        ctx.vertexPtr[0] = { x0 - nx, y0 - ny, 0.0f, 0.0f, color, 0 };
        ctx.vertexPtr[1] = { x1 - nx, y1 - ny, 0.0f, 0.0f, color, 0 };
        ctx.vertexPtr[2] = { x1 + nx, y1 + ny, 0.0f, 0.0f, color, 0 };
        ctx.vertexPtr[3] = { x0 + nx, y0 + ny, 0.0f, 0.0f, color, 0 };
        ctx.indexPtr[0] = base + 0;
        ctx.indexPtr[1] = base + 1;
        ctx.indexPtr[2] = base + 2;
        ctx.indexPtr[3] = base + 0;
        ctx.indexPtr[4] = base + 2;
        ctx.indexPtr[5] = base + 3;
        ctx.vertexPtr += 4;
        ctx.indexPtr += 6;
        ctx.vertexCount += 4;
        ctx.indexCount += 6;
    };
    const float xBase = pointingRight ? (cx - halfW) : (cx + halfW);
    const float xTip  = pointingRight ? (cx + halfW) : (cx - halfW);
    const float ht = 0.85f;
    pushStroke(xBase, cy - halfH, xTip, cy, ht);
    pushStroke(xTip, cy, xBase, cy + halfH, ht);
}

int BuildUIDropdown(UIDrawContext& ctx, DX12ResourcesUI& uiRes, const UIInput& input,
    UIDropdownState& state, float x, float y, float width, float rowHeightPx, float textScale,
    const char* const* items, int itemCount, int selectedIndex) {
    if (itemCount <= 0) {
        state.isOpen = false;
        return -1;
    }
    int selected = std::clamp(selectedIndex, 0, itemCount - 1);

    // Hit-test first (immediate mode: reacts to last frame's layout, draws this frame's state).
    if (input.leftButtonPressedThisFrame) {
        const bool fieldHit = input.mouseX >= x && input.mouseX < x + width &&
            input.mouseY >= y && input.mouseY < y + rowHeightPx;
        if (fieldHit) {
            state.isOpen = !state.isOpen;
        } else if (state.isOpen) {
            for (int i = 0; i < itemCount; ++i) {
                const float itemY = y + rowHeightPx * (float)(i + 1);
                if (input.mouseX >= x && input.mouseX < x + width &&
                    input.mouseY >= itemY && input.mouseY < itemY + rowHeightPx) {
                    selected = i;
                    break;
                }
            }
            state.isOpen = false; // Any click outside the field closes (selecting or not).
        }
    }

    const float textPad = std::max(1.0f, rowHeightPx * 0.2f);
    const float markerWidth = rowHeightPx; // Square slot for the open/close marker.
    const uint32_t fieldBg = 0xFFF7F7F7u;
    const uint32_t fieldBorder = 0xFFDCDCDCu;
    const uint32_t textColor = 0xFF000000u;

    // Closed field: bordered input plus crisp vector chevron at the right edge.
    PushWidgetRect(ctx, uiRes, x, y, width, rowHeightPx, fieldBorder);
    if (width > 2.0f && rowHeightPx > 2.0f) {
        PushWidgetRect(ctx, uiRes, x + 1.0f, y + 1.0f, width - 2.0f, rowHeightPx - 2.0f, fieldBg);
    }
    PushWidgetText(ctx, uiRes, x + textPad, WidgetTextBaselineY(y, rowHeightPx, textScale),
        items[selected], width - markerWidth - 2.0f * textPad, textColor, textScale);
    PushChevron(ctx, uiRes, x + width - markerWidth * 0.5f, y + rowHeightPx * 0.5f,
        std::max(3.0f, rowHeightPx * 0.18f), std::max(1.8f, rowHeightPx * 0.10f),
        state.isOpen, 0xFF555555u);

    if (state.isOpen) {
        const float listY = y + rowHeightPx;
        PushWidgetRect(ctx, uiRes, x, listY, width, rowHeightPx * (float)itemCount, 0xFFCCCCCCu); // Border frame.
        for (int i = 0; i < itemCount; ++i) {
            const float itemY = listY + rowHeightPx * (float)i;
            const bool hovered = input.mouseX >= x && input.mouseX < x + width &&
                input.mouseY >= itemY && input.mouseY < itemY + rowHeightPx;
            const uint32_t rowBg = hovered ? 0xFFC4D5CDu : (i == selected ? 0xFFE8F2EDu : 0xFFFFFFFFu);
            PushWidgetRect(ctx, uiRes, x + 1.0f, itemY + 1.0f, width - 2.0f, rowHeightPx - 2.0f, rowBg);
            PushWidgetText(ctx, uiRes, x + textPad, WidgetTextBaselineY(itemY, rowHeightPx, textScale),
                items[i], width - 2.0f * textPad, textColor, textScale);
        }
    }
    return selected;
}

// Launch splash (drawn at the very end of BuildUIOverlay below). Its own colour constant so it can
// be tuned without touching ribbon hover. This is #ffeaa7 written ABGR (0xAABBGGRR), the packing
// ShaderUIPixel.hlsl decodes; a literal 0xFFFFEAA7 here would come out pale blue instead.
constexpr uint32_t kSplashBackgroundColor = 0xFFA7EAFFu;
constexpr uint32_t kSplashTextColor = 0xFF000000u; // Black: symmetric, so channel-order agnostic.
constexpr uint64_t kSplashDurationMs = 5000ULL;
// icon_1_logo.svg, embedded via SVGIconManifest.h and rasterised into every monitor's icon atlas.
// Drawn with a white vertex colour so the atlas keeps the logo's own tricolour (shader multiplies).
constexpr char32_t kSplashLogoCodepoint = SVGIconRenderer::IconForID(1u);
// Tab 0's button carries the application identity instead of a file name: the logo, then the
// जंतर word-mark beside it (tabs.md "Devanagari tab title"). The word-mark is a wide SVG
// whose glyph spans a run of atlas cells, so its quad is sized from the glyph's own aspect ratio.
constexpr char32_t kApplicationTabIconCodepoint = SVGIconRenderer::IconForID(1u);
constexpr char32_t kApplicationTabWordMarkCodepoint = SVGIconRenderer::IconForID(3950482947u);
// Chrome-style window controls drawn at the right of the tab band (tabs.md frameless window). Authored
// as white line-art SVGs so the shader (atlas.rgb * vertex colour) tints them: grey at rest, white on
// hover, over a red pill on the close button's hover.
constexpr char32_t kWindowMinimizeCodepoint = SVGIconRenderer::IconForID(10u);
constexpr char32_t kWindowMaximizeCodepoint = SVGIconRenderer::IconForID(11u);
constexpr char32_t kWindowRestoreCodepoint = SVGIconRenderer::IconForID(12u);
constexpr char32_t kWindowCloseCodepoint = SVGIconRenderer::IconForID(13u);
constexpr char32_t kRibbonDropdownIconCodepoint = SVGIconRenderer::IconForID(kIconRibbonDropdown);

std::atomic<uint64_t> g_splashOverlayStartTick{ 0 };

/* True when this ribbon control is a snap setting that is currently ON, so the ribbon can draw it
latched (snapping.md section 13). kSnapCommandBindings says what each button means; this only reads
the state it names, which is why a click and its highlight cannot disagree.

The work-plane buttons are a RADIO, so the latched one is the axis currently selected rather than a
bit that happens to be set - and with no view resolved, Z is latched because Z is the default. */
static bool SnapControlLatched(const DATASETTAB& tab, Commands command) {
    const SnapCommandBinding* binding = SnapBindingForCommand(static_cast<uint32_t>(command));
    if (!binding) return false;

    switch (binding->kind) {
    case SnapBindingKind::MasterSwitch:
        return (binding->threeD ? tab.snapObjectEnabled3D : tab.snapObjectEnabled2D)
            .load(std::memory_order_acquire);
    case SnapBindingKind::Ortho:
        return (binding->threeD ? tab.snapOrtho3D : tab.snapOrtho2D)
            .load(std::memory_order_acquire);
    case SnapBindingKind::GridSwitch:
        return !binding->threeD && tab.snapGridEnabled2D.load(std::memory_order_acquire);
    case SnapBindingKind::MaskBit: {
        const uint32_t mask = (binding->threeD ? tab.snapMask3D : tab.snapMask2D)
            .load(std::memory_order_acquire);
        return SnapMaskHas(mask, static_cast<SnapKind>(binding->parameter));
    }
    case SnapBindingKind::WorkPlaneAxis: {
        const int slot = InputViewSlot(tab);
        if (slot < 0 || slot >= MV_MAX_SUBTABS) return binding->parameter == kWorkPlaneAxisZ;
        return tab.viewports[slot].workPlane.axis == binding->parameter;
    }
    }
    return false;
}

// Event: fired on a tab-host window whenever the user switches to a Page2D or Scene3D view.
// Moves the top ribbon to "2D Basic" for Page2D and "3D Basic" for Scene3D.
static void OnActiveViewSwitched(UITopRibbonLayout& layout,
    VishwakarmaStorage::ObjectType newViewType, float viewportWidthPx, float leftClearancePx) {
    int targetGroupIndex = -1;
    if (newViewType == VishwakarmaStorage::ObjectType::Page2D) {
        targetGroupIndex = kActionGroup2DBasic;
    } else if (newViewType == VishwakarmaStorage::ObjectType::Scene3D) {
        targetGroupIndex = kActionGroup3DBasic;
    }
    if (targetGroupIndex < 0 || static_cast<size_t>(targetGroupIndex) >= TotalTopUIActionGroups) return;

    const auto& groupLayout = layout.actionGroups[targetGroupIndex];
    layout.activeActionGroupIndex = targetGroupIndex;
    const float clearance = (groupLayout.contentStartX > 0.5f) ? leftClearancePx : 0.0f;
    layout.scrollOffsetPx = groupLayout.contentStartX - clearance;
    ClampTopRibbonScroll(layout, viewportWidthPx);
}

// Stateful ribbon toggle feedback: Snap settings + Auto Random + Folder Visibility.
static bool RibbonControlLatched(const DATASETTAB& tab, Commands command) {
    if (ApplicationTab::IsApplicationTab(tab.tabID)) return false;
    if (command == Commands::TOGGLE_AUTO_RANDOM) {
        return tab.autoGenerateRandomGeometry.load(std::memory_order_acquire);
    }
    if (command == Commands::FOLDER_VISIBILITY) {
        return tab.dataTreeView.isVisible.load(std::memory_order_acquire);
    }
    return SnapControlLatched(tab, command);
}

// Properties whose values represent linear coordinates/dimensions displayed in millimetres (mm).
static bool PropertyHasLinearUnitMM(PropertyID id) {
    switch (id) {
    case PropertyID::CenterX: case PropertyID::CenterY: case PropertyID::CenterZ:
    case PropertyID::Point1X: case PropertyID::Point1Y: case PropertyID::Point1Z:
    case PropertyID::Point2X: case PropertyID::Point2Y: case PropertyID::Point2Z:
    case PropertyID::StartX: case PropertyID::StartY:
    case PropertyID::EndX: case PropertyID::EndY:
    case PropertyID::ApexX: case PropertyID::ApexY: case PropertyID::ApexZ:
    case PropertyID::BaseCenterX: case PropertyID::BaseCenterY: case PropertyID::BaseCenterZ:
    case PropertyID::BottomCenterX: case PropertyID::BottomCenterY: case PropertyID::BottomCenterZ:
    case PropertyID::TopCenterX: case PropertyID::TopCenterY: case PropertyID::TopCenterZ:
    case PropertyID::Radius: case PropertyID::RadiusX: case PropertyID::RadiusY: case PropertyID::RadiusZ:
    case PropertyID::MajorRadius: case PropertyID::MinorRadius:
    case PropertyID::BottomRadius: case PropertyID::TopRadius:
    case PropertyID::SizeX: case PropertyID::SizeY: case PropertyID::SizeZ:
    case PropertyID::WidthMM: case PropertyID::HeightMM:
    case PropertyID::TextHeight: case PropertyID::TextOffsetX: case PropertyID::TextOffsetY:
    case PropertyID::OutsideDiameter: case PropertyID::InsideDiameter: case PropertyID::BendRadius:
    case PropertyID::MainOutsideDiameter: case PropertyID::MainInsideDiameter:
    case PropertyID::BranchLength: case PropertyID::BranchOutsideDiameter: case PropertyID::BranchInsideDiameter:
    case PropertyID::FlangeOuterDiameter: case PropertyID::BoreDiameter:
    case PropertyID::RaisedFaceDiameter: case PropertyID::RaisedFaceProjection:
    case PropertyID::SectionParameter1: case PropertyID::SectionParameter2:
        return true;
    default:
        return false;
    }
}

// Single-selection Properties Pane category grouping: General -> Geometry -> Appearance (Metadata appended at bottom).
static uint8_t PropertyCategoryGroup(PropertyID id) {
    switch (id) {
    case PropertyID::Name:
    case PropertyID::ShortCode:
        return 0; // GENERAL
    case PropertyID::Layer:
    case PropertyID::Color:
    case PropertyID::LineWeight:
    case PropertyID::LineWeightMode:
    case PropertyID::LineType:
    case PropertyID::DrawOrder:
    case PropertyID::Opacity:
    case PropertyID::ColorBase:
    case PropertyID::ColorTop:
    case PropertyID::ColorIncline:
    case PropertyID::ColorOuter:
    case PropertyID::ColorInner:
    case PropertyID::ColorCap:
    case PropertyID::ColorFace:
    case PropertyID::ColorRim:
    case PropertyID::ColorBore:
    case PropertyID::ColorMain:
        return 2; // APPEARANCE
    default:
        return 1; // GEOMETRY
    }
}

// Runtime enablement hook for ribbon buttons whose state changes during a session (undo-redo.md §1.7).
// Read lock-free from per-tab atomics; disables Undo/Redo at history bounds and on non-editable tabs.
static bool ControlRuntimeEnabled(const DATASETTAB* tab, Commands command) {
    if (command == Commands::EDIT_UNDO) {
        if (!tab || ApplicationTab::IsApplicationTab(tab->tabID)) return false;
        return tab->sessionEditable.load(std::memory_order_acquire) &&
               tab->canUndo.load(std::memory_order_acquire);
    }
    if (command == Commands::EDIT_REDO) {
        if (!tab || ApplicationTab::IsApplicationTab(tab->tabID)) return false;
        return tab->sessionEditable.load(std::memory_order_acquire) &&
               tab->canRedo.load(std::memory_order_acquire);
    }
    if (command == Commands::EDIT_DELETE) {
        if (!tab || ApplicationTab::IsApplicationTab(tab->tabID)) return false;
        return tab->sessionEditable.load(std::memory_order_acquire);
    }
    return true;
}

/* The snap hover marker (snapping.md section 13): the per-kind glyph at the snapped screen point,
plus its name once the point has held still for kSnapHoverLabelDelayMs.

This is not polish. Without it the user cannot tell WHICH snap fired, and a snap they cannot
identify is one they will not trust. The glyph is the same artwork as the kind's ribbon button, so
what is highlighted in the ribbon is what appears under the cursor. */
static uint32_t SnapMarkerIconForKind(SnapKind kind) {
    switch (kind) {
    case SnapKind::End:           return kIconSnapEnd;
    case SnapKind::Mid:           return kIconSnapMid;
    case SnapKind::Center:        return kIconSnapCenter;
    case SnapKind::Quadrant:      return kIconSnapQuadrant;
    case SnapKind::Nearest:       return kIconSnapNearest;
    case SnapKind::Intersection:  return kIconSnapIntersection;
    case SnapKind::Insertion:     return kIconSnapInsertion;
    case SnapKind::Perpendicular: return kIconSnapPerpendicular;
    case SnapKind::Tangent:       return kIconSnapTangent;
    case SnapKind::Ortho:         return kIconSnapOrtho;
    case SnapKind::MemberEnd:     return kIconSnapMemberEnd;
    case SnapKind::MemberMid:     return kIconSnapMemberMid;
    case SnapKind::EdgeMid:       return kIconSnapEdgeMid;
    case SnapKind::FaceCenter:    return kIconSnapFaceCenter;
    case SnapKind::ObjectDefined: return kIconSnapObjectDefined;
    case SnapKind::GridObject:    return kIconSnapGridObject;
    default:                      return kIconSnapAmbientGrid;   // Includes the always-on grid.
    }
}

// The kind's own name, reusing the 2D ribbon button labels: they already say Endpoint, Midpoint,
// Quadrant and so on in all 46 languages, and inventing a second wording would be worse than
// reusing them even where the point came from a 3D object.
static UITextID SnapMarkerLabelForKind(SnapKind kind) {
    switch (kind) {
    case SnapKind::End:           return UITextID::SNAP2D_END;
    case SnapKind::Mid:           return UITextID::SNAP2D_MID;
    case SnapKind::Center:        return UITextID::SNAP2D_CENTER;
    case SnapKind::Quadrant:      return UITextID::SNAP2D_QUADRANT;
    case SnapKind::Nearest:       return UITextID::SNAP2D_NEAREST;
    case SnapKind::Intersection:  return UITextID::SNAP2D_INTERSECTION;
    case SnapKind::Insertion:     return UITextID::SNAP2D_INSERTION;
    case SnapKind::Perpendicular: return UITextID::SNAP2D_PERPENDICULAR;
    case SnapKind::Tangent:       return UITextID::SNAP2D_TANGENT;
    case SnapKind::Ortho:         return UITextID::SNAP2D_ORTHO;
    case SnapKind::MemberEnd:     return UITextID::SNAP3D_MEMBER_END;
    case SnapKind::MemberMid:     return UITextID::SNAP3D_MEMBER_MID;
    case SnapKind::EdgeMid:       return UITextID::SNAP3D_EDGE_MID;
    case SnapKind::FaceCenter:    return UITextID::SNAP3D_FACE_CENTER;
    case SnapKind::ObjectDefined: return UITextID::SNAP3D_OBJECT_DEFINED;
    case SnapKind::GridObject:    return UITextID::SNAP2D_GRID_OBJECT;
    // The ambient grid has no ribbon button - it cannot be switched off - so it carries its own
    // label rather than borrowing one that would name the wrong thing.
    default:                      return UITextID::SnapAmbientGrid;
    }
}

struct RibbonDropdownPopupMetrics {
    const UIDropdownItemDefinition* items = nullptr;
    uint8_t itemCount = 0;
    uint8_t slotIndex = 0;
    float dropX = 0.0f;
    float dropY = 0.0f;
    float popupW = 0.0f;
    float popupH = 0.0f;
    float itemH = 0.0f;
    float padX = 6.0f;
    float padY = 4.0f;
};

static RibbonDropdownPopupMetrics ComputeRibbonDropdownPopup(
    const SingleUIWindow& window, const UITopRibbonLayout& layout, float viewportW, float viewportH) {
    RibbonDropdownPopupMetrics m{};
    if (window.activeDropdownAction == Commands::INVALID) return m;
    const int16_t ctrlIdx = window.activeDropdownControlIndex;
    if (ctrlIdx < 0 || static_cast<size_t>(ctrlIdx) >= TotalUIControls) return m;
    const UITopRibbonControlLayout& ctrlLayout = layout.controls[ctrlIdx];
    if (ctrlLayout.dropdownItemCount == 0 || ctrlLayout.dropdownItemStart < 0) return m;

    m.items = &AllUIDropdownItems[ctrlLayout.dropdownItemStart];
    m.itemCount = ctrlLayout.dropdownItemCount;
    m.slotIndex = ctrlLayout.dropdownSlotIndex;
    m.itemH = std::max(layout.buttonHeightPx + 4.0f, layout.iconSizePx + 8.0f);
    m.popupW = std::min(ctrlLayout.dropdownPopupWidthPx, std::max(40.0f, viewportW - 4.0f));
    m.popupH = static_cast<float>(m.itemCount) * m.itemH + 2.0f * m.padY;
    m.dropX = std::clamp(window.activeDropdownAnchorX, 2.0f, std::max(2.0f, viewportW - m.popupW - 2.0f));
    m.dropY = std::clamp(window.activeDropdownAnchorY + 2.0f, 2.0f, std::max(2.0f, viewportH - m.popupH - 2.0f));
    return m;
}

// Portable half of RenderUIOverlay (UserInterface-<Platform>.cpp): lays out and hit-tests every
// widget (tab bands, ribbon, data tree, property pane, cursor icons), fills ctx with the frame's
// UI geometry and emits UIActions. The caller binds the pipeline and draws ctx afterwards.
void BuildUIOverlay(SingleUIWindow& window, UIDrawContext& ctx, DX12ResourcesUI& uiRes,
    UITopRibbonLayout& topRibbonLayout, float monitorDPIX, float monitorDPIY, const UIInput& rawInput,
    uint64_t activeInternalSubTabMemoryId, int monitorId) {
    // Floor the layout DPI identically to PrecomputeTopRibbonLayout so the dirty-check below compares
    // clamped-vs-clamped and every pixelsPerMM conversion in this function stays consistent.
    monitorDPIX = std::max(monitorDPIX, UI_MIN_LAYOUT_DPI);
    monitorDPIY = std::max(monitorDPIY, UI_MIN_LAYOUT_DPI);

    // Point this frame's draw context at the icon lookup/metadata built for this monitor (its UVs match
    // the monitor's icon cell size). PushIcon / PushRoundedRectangle read ctx.iconData.
    if (monitorId >= 0 && monitorId < MV_MAX_MONITORS) {
        ctx.iconData = &gMonitorIconAtlas[monitorId];
    }

    // Any click inside this window makes its active tab the routing context for ribbon commands
    // (ProcessPendingUIActions reads it). Needed once tabs live in more than one window.
    const int windowSlot = static_cast<int>(&window - allWindows);
    if (rawInput.leftButtonPressedThisFrame && window.activeTabIndex >= 0) {
        g_uiActionSourceTabIndex.store(window.activeTabIndex, std::memory_order_release);
    }

    float W = (float)window.dx.WindowWidth;
    float H = (float)window.dx.WindowHeight;
    if (!topRibbonLayout.isValid || topRibbonLayout.dpiX != monitorDPIX || topRibbonLayout.dpiY != monitorDPIY) {
        PrecomputeTopRibbonLayout(topRibbonLayout, monitorDPIX, monitorDPIY);
    }

    // Mutable input copy for underlying widgets: an open top-ribbon dropdown (z-index 2) gets first
    // crack at clicks and masks hover/clicks over the ribbon rows and panels underneath it.
    UIInput input = rawInput;
    if (window.activeDropdownAction != Commands::INVALID) {
        const RibbonDropdownPopupMetrics pm = ComputeRibbonDropdownPopup(window, topRibbonLayout, W, H);
        if (pm.itemCount == 0) {
            window.activeDropdownAction = Commands::INVALID;
            window.activeDropdownControlIndex = -1;
        } else {
            const bool overPopup =
                rawInput.mouseX >= pm.dropX && rawInput.mouseX < pm.dropX + pm.popupW &&
                rawInput.mouseY >= pm.dropY && rawInput.mouseY < pm.dropY + pm.popupH;
            if (overPopup) {
                input.mouseX = -10000.0f;
                input.mouseY = -10000.0f;
            }
            if (rawInput.rightButtonPressedThisFrame) {
                window.activeDropdownAction = Commands::INVALID;
                window.activeDropdownControlIndex = -1;
                input.rightButtonPressedThisFrame = false;
            } else if (rawInput.leftButtonPressedThisFrame) {
                for (uint8_t k = 0; k < pm.itemCount; ++k) {
                    const float itemY = pm.dropY + pm.padY + static_cast<float>(k) * pm.itemH;
                    if (rawInput.mouseX >= pm.dropX + 1.0f && rawInput.mouseX < pm.dropX + pm.popupW - 1.0f &&
                        rawInput.mouseY >= itemY && rawInput.mouseY < itemY + pm.itemH) {
                        window.ribbonDropdownSelectedOffset[pm.slotIndex] = k;
                        ImprovementData::RecordRibbonAction((uint32_t)pm.items[k].action);
                        PushUIAction((uint32_t)pm.items[k].action);
                        break;
                    }
                }
                window.activeDropdownAction = Commands::INVALID;
                window.activeDropdownControlIndex = -1;
                input.leftButtonPressedThisFrame = false;
                input.leftButtonDoubleClickedThisFrame = false;
            }
        }
    }

    if (input.mouseWheelDelta != 0 && input.mouseY >= 0.0f && input.mouseY < topRibbonLayout.topUITotalHeightPx) {
        const float wheelSteps = input.mouseWheelDelta / (float)WHEEL_DELTA;
        const float scrollStepPx = std::max(topRibbonLayout.buttonWidthPx * 2.0f, 120.0f);
        topRibbonLayout.scrollOffsetPx -= wheelSteps * scrollStepPx;
    }
    ClampTopRibbonScroll(topRibbonLayout, W);

    float pixelsPerMMx = monitorDPIX / 25.4f;
    float pixelsPerMMy = monitorDPIY / 25.4f;
    float iconSizePx = topRibbonLayout.iconSizePx;
    float buttonHeightPx = topRibbonLayout.buttonHeightPx;
	float iconReservedWidthPx = topRibbonLayout.iconReservedWidthPx;
    float textStartOffsetPx = topRibbonLayout.textStartOffsetPx;
    float textEndInsetPx = topRibbonLayout.textEndInsetPx;
    float tabBarHeightPx = topRibbonLayout.tabBarHeightPx;
    float topUITotalHeightPx = topRibbonLayout.topUITotalHeightPx;
    float roundedCornerRadiusPx = topRibbonLayout.roundedCornerRadiusPx;
    const VishwakarmaStorage::ObjectType activeInternalSubTabType =
        (window.activeTabIndex >= 0 && window.activeTabIndex < MV_MAX_TABS)
        ? ActiveInternalSubTabType(allTabs[window.activeTabIndex], activeInternalSubTabMemoryId)
        : VishwakarmaStorage::ObjectType::Unknown;
    const bool useDarkDataTreeText =
        activeInternalSubTabMemoryId == 0 ||
        activeInternalSubTabType == VishwakarmaStorage::ObjectType::Page2D ||
        activeInternalSubTabType == VishwakarmaStorage::ObjectType::Scene3D;
    const uint32_t dataTreeTextColor = useDarkDataTreeText ? 0xFF000000 : 0xFFFFFFFF;
    const uint32_t dataTreeActiveColor = 0xFF3399FF;
    const uint32_t dataTreeHoverColor = 0xFFFF9933;

    auto canPushRect = [&]() {
        return ctx.vertexCount + 4 <= uiRes.maxVertices &&
            ctx.indexCount + 6 <= uiRes.maxIndices;
    };

    auto incrementVertexIndexCounters = [&]() {
        ctx.vertexPtr += 4;
        ctx.indexPtr += 6;
        ctx.vertexCount += 4;
        ctx.indexCount += 6;
    };

    auto pushRect = [&](float x, float y, float w, float h, uint32_t color) {
        bool pushed = canPushRect();
        PushRect(ctx, x, y, w, h, color, uiRes);
        if (pushed) incrementVertexIndexCounters();
    };

    const float uiTextScale = topRibbonLayout.uiTextScale;

    auto pushTextClipped = [&](float x, float y, const char32_t* text, float maxWidth, uint32_t color,
        float scale, bool bold = false) {
        if (!text || maxWidth <= 0.0f) return;

        float cursorX = x;
        float textRight = x + maxWidth;

        for (const char32_t* p = text; *p; ++p) {
            if (*p > 0x7F) continue;

            auto glyphIt = glyphLookup.find(*p);
            if (glyphIt == glyphLookup.end()) continue;

            const Glyph& g = glyphIt->second;
            if (g.width <= 0 || g.height <= 0) {
                cursorX += (float)g.advanceX * scale;
                continue;
            }

            // It is always better to be aligned to pixels for better text clarity.
            float xpos = std::floor(cursorX + (float)g.bearingX * scale + 0.5f);
            float ypos = std::floor(y - (float)g.bearingY * scale + 0.5f);
            float glyphWidth = (float)g.width * scale;
            float glyphHeight = (float)g.height * scale;
            // Clip on the unsnapped ink edge, the way MeasureUIStringWidth() measured it. Testing the
            // snapped xpos instead loses the last glyph of any label drawn into a box sized from that
            // measurement: the rounding above can nudge it half a pixel past the edge. Half a pixel of
            // tolerance covers glyphs whose ink overhangs their own advance.
            float glyphRight = cursorX + (float)g.bearingX * scale + glyphWidth;

            if (glyphRight > textRight + 0.5f) break;
            if (ctx.vertexCount + 4 > uiRes.maxVertices) return;
            if (ctx.indexCount + 6 > uiRes.maxIndices) return;

            uint16_t base = ctx.vertexCount;
            const uint32_t atlasIndex = UI_ENGLISH_ATLAS_SLOT | (bold ? UI_FONT_BOLD_FLAG : 0u);
            ctx.vertexPtr[0] = { xpos,                  ypos,                   g.uvMinX, g.uvMinY, color, atlasIndex };
            ctx.vertexPtr[1] = { xpos + glyphWidth,     ypos,                   g.uvMaxX, g.uvMinY, color, atlasIndex };
            ctx.vertexPtr[2] = { xpos + glyphWidth,     ypos + glyphHeight,     g.uvMaxX, g.uvMaxY, color, atlasIndex };
            ctx.vertexPtr[3] = { xpos,                  ypos + glyphHeight,     g.uvMinX, g.uvMaxY, color, atlasIndex };

            ctx.indexPtr[0] = base + 0;
            ctx.indexPtr[1] = base + 1;
            ctx.indexPtr[2] = base + 2;
            ctx.indexPtr[3] = base + 0;
            ctx.indexPtr[4] = base + 2;
            ctx.indexPtr[5] = base + 3;

            ctx.vertexPtr += 4;
            ctx.indexPtr += 6;
            ctx.vertexCount += 4;
            ctx.indexCount += 6;
            cursorX += (float)g.advanceX * scale;
        }
    };

    auto textBaselineY = [&](float y, float h, float scale) {
        auto glyphIt = glyphLookup.find(U'M');
        if (glyphIt == glyphLookup.end()) return y + h * 0.7f;

        const Glyph& g = glyphIt->second;
        return y + h * 0.5f + (float)g.bearingY * scale - (float)g.height * scale * 0.5f;
    };

    // ENGINEERING / PROJECT TABs
    // Action ids for engineering thread control (UI -> engineering)
    constexpr uint32_t ACTION_ENGINEERING_CLOSE = 0xE0000001u;
    constexpr uint32_t ACTION_ENGINEERING_CREATE = 0xE0000002u;

    float currentX = 0.0f;

    uint16_t tabCount = publishedTabCount.load(std::memory_order_acquire);
    uint16_t* tabList = publishedTabIndexes.load(std::memory_order_acquire);

    // Only tabs hosted by this window appear in its tab band. Extraction / drag-drop merge simply
    // retarget DATASETTAB::hostWindowSlot.
    uint16_t hostedTabs[MV_MAX_TABS];
    uint16_t hostedCount = 0;
    for (uint16_t i = 0; i < tabCount; ++i) {
        if (allTabs[tabList[i]].hostWindowSlot.load(std::memory_order_acquire) == windowSlot) {
            hostedTabs[hostedCount++] = tabList[i];
        }
    }
    tabCount = hostedCount;
    tabList = hostedTabs;

    if (canPushRect()) {
        PushRect(ctx, 0.0f, 0.0f, 5000.0f, topUITotalHeightPx, uiActiveColors.actionGroupBackground, uiRes);//
        incrementVertexIndexCounters();
    }

    if (canPushRect()) {
        PushRect(ctx, 0.0f, 0.0f, 5000.0f, tabBarHeightPx, uiActiveColors.tabBackground, uiRes);//
        incrementVertexIndexCounters();
    }
    // We will allow tabs to shrink progressively when too many tabs exist.
    // Compute sizing constraints
    const float defaultTabWidth = 160.0f; // legacy fixed width in pixels
    const float plusButtonWidth = buttonHeightPx; // reserve square area for '+'
    const float minTabWidth = std::max(4.0f * pixelsPerMMx, 8.0f); // 4mm minimum as requested, but at least 8px

    // Chrome-style window controls (min / max-restore / close) occupy the far right of the tab bar on
    // tab-host windows (tabs.md frameless window). Reserve their width so tabs never slide underneath.
    const bool drawWindowControls = (window.windowKind == WINDOW_KIND_TABHOST);
    const bool windowMaximized = window.isMaximized.load(std::memory_order_acquire);
    const float windowControlHeightPx = tabBarHeightPx;
    const float windowControlWidthPx = std::round(windowControlHeightPx * 1.5f);
    const float windowControlsWidthPx = drawWindowControls ? windowControlWidthPx * 3.0f : 0.0f;

    // Industrial-design top strip above tabs: clears the HTTOP resize edge when restored and gives
    // figure-ground breathing room when maximized. Maximized hit-testing still reaches y = 0 (Fitts's Law).
    const float tabTopInsetPx = std::round(
        (windowMaximized ? UI_TAB_BAR_TOP_INSET_MAXIMIZED_MM : UI_TAB_BAR_TOP_INSET_RESTORED_MM) * pixelsPerMMy);
    const float tabBodyHeightPx = std::max(8.0f, tabBarHeightPx - tabTopInsetPx);
    const float tabHitTopY = windowMaximized ? 0.0f : tabTopInsetPx;
    const float tabTopRadiusPx = std::max(2.0f, std::min(roundedCornerRadiusPx, std::floor(tabBodyHeightPx * 0.34f)));
    const float gapPx = std::max(2.0f, std::round(0.6f * pixelsPerMMx));
    const float tabBottomFilletPx = std::min(tabTopRadiusPx, 2.0f * gapPx);
    const float tabStripLeftPadPx = tabBottomFilletPx;

    // Determine how many slots we need to fit: tabs + one slot for '+' button
    uint16_t slotsNeeded = tabCount + 1;
    float availableForTabs = std::max(0.0f, W - tabStripLeftPadPx - plusButtonWidth - windowControlsWidthPx);

    float tentativeWidth = availableForTabs / (float)slotsNeeded;
    float tabWidthPx = defaultTabWidth;
    uint16_t visibleTabs = tabCount;

    if (tentativeWidth >= defaultTabWidth) {
        tabWidthPx = defaultTabWidth;
    } else if (tentativeWidth >= minTabWidth) {
        tabWidthPx = tentativeWidth;
    } else {
        // If tentative width is below minimum, we must hide some tabs.
        visibleTabs = (uint16_t)std::floor(availableForTabs / minTabWidth);
        if (visibleTabs > tabCount) visibleTabs = tabCount;
        tabWidthPx = minTabWidth;
    }

    // O(1) hovered tab index so vertical separators adjacent to hovered tabs can be suppressed cleanly.
    int hoveredTopTabIdx = -1;
    if (input.mouseY >= tabHitTopY && input.mouseY < tabBarHeightPx &&
        input.mouseX >= tabStripLeftPadPx && tabWidthPx > 0.0f) {
        const int candidate = static_cast<int>(std::floor((input.mouseX - tabStripLeftPadPx) / tabWidthPx));
        if (candidate >= 0 && candidate < static_cast<int>(visibleTabs)) {
            hoveredTopTabIdx = candidate;
        }
    }

    // Render visible tabs only; hidden tabs are not drawn (will be handled by horizontal scroll in future)
    currentX = tabStripLeftPadPx;
    for (uint16_t i = 0; i < visibleTabs; i++) {
        uint16_t tabID = tabList[i];
        bool isActive = (window.activeTabIndex == tabID);
        // The Application Tab shows the word-mark icon, has no close button and cannot be
        // dragged out into its own window (tabs.md Decision 8).
        const bool isApplicationTab = ApplicationTab::IsApplicationTab(tabID);

        // area for this tab (slot)
        float tabX = currentX;
        float tabW = tabWidthPx;

        // content area inset by gaps on either side
        float contentX = tabX + gapPx;
        float contentW = std::max(0.0f, tabW - 2.0f * gapPx);

        const bool tabHovered = (static_cast<int>(i) == hoveredTopTabIdx);

        // Close ('×') button sizing — centered vertically inside the inset tab body;
        // always visible on the active tab, revealed on hover for inactive tabs.
        const float xBtnSize = std::round(std::min(tabBodyHeightPx - 4.0f,
            std::min(tabW * 0.45f, std::max(14.0f, UI_ICON_SIZE_MM * pixelsPerMMy * 0.80f))));
        const float xBtnX = contentX + contentW - xBtnSize - 4.0f;
        const float xBtnY = tabTopInsetPx + std::floor((tabBodyHeightPx - xBtnSize) * 0.5f);
        const bool showCloseBtn = !isApplicationTab && (isActive || tabHovered);

        // Tab background: active tab rises from ribbon with concave bottom fillets;
        // inactive tab gets a soft rounded hover pill; resting inactive tab shares the bar fill.
        if (isActive) {
            PushChromeActiveTabBackground(ctx, contentX, tabTopInsetPx, contentW, tabBodyHeightPx,
                tabTopRadiusPx, tabBottomFilletPx,
                uiActiveColors.actionGroupBackground, uiActiveColors.tabBackground, uiRes);
        } else if (tabHovered) {
            PushRoundedRectangle(ctx, contentX, tabTopInsetPx + 1.0f, contentW,
                std::max(4.0f, tabBodyHeightPx - 3.0f),
                std::min(tabTopRadiusPx, 6.0f), uiActiveColors.tabBackgroundHover, uiRes);
        }

        // Check clicks on the close button first (strictly inside its square so slamming to y=0 never closes)
        const bool xHovered = showCloseBtn &&
            input.mouseX >= xBtnX && input.mouseX < xBtnX + xBtnSize &&
            input.mouseY >= xBtnY && input.mouseY < xBtnY + xBtnSize;
        if (xHovered && input.leftButtonPressedThisFrame) {
            // Signal close intent to engineering thread. Pass tabID in parameter p1.
            PushUIAction(ACTION_ENGINEERING_CLOSE, (uint32_t)tabID, 0);
        }

        // If user clicked on non-close area of tab, activate it
        if (!xHovered && tabHovered && input.leftButtonPressedThisFrame) {
            const int previousTabId = window.activeTabIndex;
            window.activeTabIndex = tabID; // Render thread will draw this tab's geometry on the next frame.
            NotifyTabFocusChange(previousTabId, tabID);
            // Candidate for drag-out extraction while the button stays down.
            if (!isApplicationTab) window.pressedTabId = tabID;
        }

        if (!isApplicationTab) {
            if (showCloseBtn) {
                if (xHovered) {
                    const uint32_t closePillColor = isActive ? uiActiveColors.tabBackgroundHover : 0xFFB2C3BBu;
                    PushRoundedRectangle(ctx, xBtnX, xBtnY, xBtnSize, xBtnSize,
                        std::max(2.0f, xBtnSize * 0.5f), closePillColor, uiRes);
                }
                const float closeGlyphPx = std::max(6.0f, std::round(xBtnSize * 0.56f));
                const uint32_t closeGlyphColor = xHovered ? uiActiveColors.tabActiveText : uiActiveColors.tabBackgroundText;
                PushIcon(ctx, xBtnX + (xBtnSize - closeGlyphPx) * 0.5f,
                    xBtnY + (xBtnSize - closeGlyphPx) * 0.5f,
                    closeGlyphPx, closeGlyphPx, kWindowCloseCodepoint, closeGlyphColor, uiRes);
            }

            // Draw label clipped to remaining area (stable width avoids jitter when '×' appears on hover)
            std::u32string tabLabel;
            tabLabel.reserve(allTabs[tabID].fileName.size());
            for (wchar_t ch : allTabs[tabID].fileName) {
                if (ch <= 0x7F) tabLabel.push_back(static_cast<char32_t>(ch));
            }

            const float labelMaxWidth = std::max(0.0f, contentW - (8.0f + xBtnSize + 8.0f));
            const uint32_t labelColor = isActive ? uiActiveColors.tabActiveText : uiActiveColors.tabBackgroundText;
            pushTextClipped(contentX + 8.0f, textBaselineY(tabTopInsetPx, tabBodyHeightPx, uiTextScale),
                tabLabel.c_str(), labelMaxWidth, labelColor, uiTextScale);
        } else {
            // [logo][word-mark], centred as one group in the inset tab body.
            const float appLogoSize = std::min(iconSizePx, std::max(8.0f, tabBodyHeightPx - 4.0f));
            const float wordMarkHeight = std::round(appLogoSize * 0.78f);
            float wordMarkWidth = 0.0f;
            if (ctx.iconData) {
                auto wordMarkIt = ctx.iconData->iconGlyphLookup.find(kApplicationTabWordMarkCodepoint);
                if (wordMarkIt != ctx.iconData->iconGlyphLookup.end() && wordMarkIt->second.height > 0) {
                    wordMarkWidth = std::round(wordMarkHeight *
                        (float)wordMarkIt->second.width / (float)wordMarkIt->second.height);
                }
            }
            const float markGapPx = wordMarkWidth > 0.0f ? 4.0f : 0.0f;
            const float groupWidth = appLogoSize + markGapPx + wordMarkWidth;
            const float logoX = contentX + std::max(0.0f, (contentW - groupWidth) * 0.5f);
            // White vertex colour so the atlas keeps the icon's own colours (the shader multiplies).
            PushIcon(ctx, logoX, tabTopInsetPx + (tabBodyHeightPx - appLogoSize) * 0.5f,
                appLogoSize, appLogoSize, kApplicationTabIconCodepoint, 0xFFFFFFFFu, uiRes);
            if (wordMarkWidth > 0.0f) {
                PushIcon(ctx, logoX + appLogoSize + markGapPx,
                    tabTopInsetPx + (tabBodyHeightPx - wordMarkHeight) * 0.5f,
                    wordMarkWidth, wordMarkHeight, kApplicationTabWordMarkCodepoint,
                    isActive ? uiActiveColors.tabActiveText : uiActiveColors.tabBackgroundText, uiRes);
            }
        }

        currentX += tabW;

        // Draw 1px vertical separator between adjacent resting inactive tabs only
        // (suppressed next to active or hovered tabs, matching Chrome/Edge).
        if (i + 1 < visibleTabs) {
            const bool nextIsActive = (tabList[i + 1] == window.activeTabIndex);
            const bool suppressSep = isActive || nextIsActive ||
                (static_cast<int>(i) == hoveredTopTabIdx) || (static_cast<int>(i + 1) == hoveredTopTabIdx);
            if (!suppressSep) {
                const float sepXi = std::floor(tabX + tabW + 0.5f);
                const float sepPadY = std::round(tabBodyHeightPx * 0.22f);
                pushRect(sepXi, tabTopInsetPx + sepPadY, 1.0f,
                    std::max(4.0f, tabBodyHeightPx - 2.0f * sepPadY),
                    uiActiveColors.actionGroupSeperator);
            }
        }
    }

    // If some tabs are hidden, we may draw a subtle indicator (ellipsis) — skip for now

    // Dragging a tab button downward out of the band extracts the tab into its own window
    // (with the full ribbon). The last hosted tab of a window is not extractable.
    if (input.leftButtonReleasedThisFrame || !input.leftButtonDown) {
        window.pressedTabId = -1;
    } else if (window.pressedTabId >= 0 && input.mouseY > tabBarHeightPx * 2.5f) {
        if (tabCount > 1) {
            PushUIAction(kExtractTabUIAction, static_cast<uint32_t>(window.pressedTabId), 0);
        }
        window.pressedTabId = -1;
    }

    // Render '+' create new tab button at the end of tab bar (centered in inset tab body)
    const float plusX = currentX + 6.0f;
    const float plusSize = std::round(std::min(tabBodyHeightPx - 2.0f,
        std::max(16.0f, UI_ICON_SIZE_MM * pixelsPerMMy)));
    const float plusY = tabTopInsetPx + std::floor((tabBodyHeightPx - plusSize) * 0.5f);
    const float plusIconPx = std::min(iconSizePx, std::max(8.0f, plusSize - 4.0f));
    const bool plusHovered = input.mouseX >= plusX && input.mouseX < plusX + plusSize &&
        input.mouseY >= (windowMaximized ? 0.0f : plusY) && input.mouseY < plusY + plusSize;
    if (plusHovered) {
        PushRoundedRectangle(ctx, plusX, plusY, plusSize, plusSize,
            std::min(tabTopRadiusPx, 5.0f), uiActiveColors.tabBackgroundHover, uiRes);
    }
    if (ctx.iconData && !ctx.iconData->metadata.mixedIconCodepoints.empty()) {
        PushIcon(ctx, plusX + (plusSize - plusIconPx) * 0.5f, plusY + (plusSize - plusIconPx) * 0.5f,
            plusIconPx, plusIconPx, ctx.iconData->metadata.mixedIconCodepoints[0],
            plusHovered ? uiActiveColors.tabActiveText : uiActiveColors.tabBackgroundText, uiRes);
    }
    if (plusHovered && input.leftButtonPressedThisFrame) {
        // p1 = window slot, so the new tab is hosted by the window whose '+' was clicked.
        PushUIAction(ACTION_ENGINEERING_CREATE, static_cast<uint64_t>(windowSlot), 0);
    }

    // WINDOW CONTROLS (minimise / maximise-restore / close) — Chrome-style frameless window (tabs.md).
    // Span full tabBarHeightPx from y=0 so caption buttons feel native Windows 11.
    if (drawWindowControls) {
        const float ctlH = windowControlHeightPx;
        const float ctlW = windowControlWidthPx;
        const float controlsLeft = std::round(W - windowControlsWidthPx);
        const float iconExtent = std::round(ctlH * 0.44f);
        const uint32_t closeHoverColor = 0xFF1C2BC4u; // Windows close red (#C42B1C) in ABGR.

        const char32_t controlGlyphs[3] = {
            kWindowMinimizeCodepoint,
            windowMaximized ? kWindowRestoreCodepoint : kWindowMaximizeCodepoint,
            kWindowCloseCodepoint,
        };
        for (int c = 0; c < 3; ++c) {
            const float bx = controlsLeft + (float)c * ctlW;
            const bool hovered = input.mouseX >= bx && input.mouseX < bx + ctlW &&
                input.mouseY >= 0.0f && input.mouseY < ctlH;
            if (hovered) {
                pushRect(bx, 0.0f, ctlW, ctlH,
                    (c == 2) ? closeHoverColor : uiActiveColors.tabBackgroundHover);
            }
            const uint32_t iconColor = (hovered && c == 2)
                ? 0xFFFFFFFFu
                : (hovered ? uiActiveColors.tabActiveText : uiActiveColors.tabBackgroundText);
            PushIcon(ctx, bx + (ctlW - iconExtent) * 0.5f, (ctlH - iconExtent) * 0.5f,
                iconExtent, iconExtent, controlGlyphs[c], iconColor, uiRes);
        }

        // Publish the caption geometry WndProc hit-tests against (release; WndProc acquires).
        window.frameTabBarBottomPx.store((int32_t)std::round(ctlH), std::memory_order_release);
        window.frameControlsLeftPx.store((int32_t)controlsLeft, std::memory_order_release);
        window.frameCaptionDragLeftPx.store((int32_t)std::round(plusX + plusSize + 6.0f),
            std::memory_order_release);
    }

    // TOP BUTTONS (ACTION GROUP BAR)
    const float buttonGap = topRibbonLayout.buttonGapPx;
    const float actionGroupLabelY = topRibbonLayout.actionGroupLabelY;
    const float groupLabelHeight = topRibbonLayout.actionGroupLabelHeightPx;
    const float topActionGroupY = topRibbonLayout.topActionGroupY;
    const float actionSubGroupLabelY = topRibbonLayout.actionSubGroupLabelY;
    const float maxRibbonScroll = std::max(0.0f, topRibbonLayout.totalContentWidthPx - W);
    const float ribbonBandTop = topActionGroupY - 1.0f;
    const float ribbonBandBottom = actionSubGroupLabelY + groupLabelHeight;
    const float ribbonBandH = std::max(0.0f, ribbonBandBottom - ribbonBandTop);

    // Sync active nav group when the user wheels horizontally over the ribbon.
    auto syncActiveGroupFromScroll = [&]() {
        const float probeX = topRibbonLayout.scrollOffsetPx + 20.0f;
        for (size_t g = 0; g < TotalTopUIActionGroups; ++g) {
            const auto& gl = topRibbonLayout.actionGroups[g];
            if (gl.contentWidth > 0.0f && probeX >= gl.contentStartX && probeX < gl.contentEndX) {
                topRibbonLayout.activeActionGroupIndex = static_cast<int>(g);
                return;
            }
        }
    };
    if (input.mouseWheelDelta != 0 && input.mouseY >= 0.0f && input.mouseY < topUITotalHeightPx) {
        syncActiveGroupFromScroll();
        window.activeDropdownAction = Commands::INVALID;
        window.activeDropdownControlIndex = -1;
    }

    // Pre-compute horizontal overflow scroll chevron buttons ('<' / '>') so clicks on them
    // consume input cleanly and never click through to clipped ribbon controls underneath.
    const float scrollBtnW = std::round(std::max(20.0f, 4.4f * pixelsPerMMx));
    const float scrollBtnH = std::round(std::min(std::max(20.0f, ribbonBandH - 16.0f),
        std::max(28.0f, 8.0f * pixelsPerMMy)));
    const float scrollBtnY = ribbonBandTop + std::floor((ribbonBandH - scrollBtnH) * 0.5f);
    const float scrollBtnInsetX = 3.0f;
    const float leftScrollBtnX = scrollBtnInsetX;
    const float rightScrollBtnX = W - scrollBtnW - scrollBtnInsetX;

    // View-switch event: whenever this window transitions to a different Page2D or Scene3D view,
    // move the top ribbon to "2D Basic" or "3D Basic" automatically. Initial startup view seeds
    // tracking without jumping away from Common.
    if (window.activeTabIndex >= 0 && activeInternalSubTabMemoryId != 0) {
        const bool viewChanged = (window.activeTabIndex != window.lastActiveViewTabIndex) ||
            (activeInternalSubTabMemoryId != window.lastActiveViewSubTabId);
        if (viewChanged) {
            const bool hadPriorView = (window.lastActiveViewTabIndex >= 0);
            window.lastActiveViewTabIndex = window.activeTabIndex;
            window.lastActiveViewSubTabId = activeInternalSubTabMemoryId;
            if (hadPriorView) {
                OnActiveViewSwitched(topRibbonLayout, activeInternalSubTabType, W,
                    scrollBtnW + scrollBtnInsetX + 10.0f);
            }
        }
    }

    const bool canScrollLeft = topRibbonLayout.scrollOffsetPx > 0.5f;
    const bool canScrollRight = topRibbonLayout.scrollOffsetPx < maxRibbonScroll - 0.5f;
    const bool leftScrollHovered = canScrollLeft &&
        input.mouseX >= leftScrollBtnX && input.mouseX < leftScrollBtnX + scrollBtnW &&
        input.mouseY >= scrollBtnY && input.mouseY < scrollBtnY + scrollBtnH;
    const bool rightScrollHovered = canScrollRight &&
        input.mouseX >= rightScrollBtnX && input.mouseX < rightScrollBtnX + scrollBtnW &&
        input.mouseY >= scrollBtnY && input.mouseY < scrollBtnY + scrollBtnH;
    const float scrollStepPx = std::max(180.0f, W * 0.35f);
    if (leftScrollHovered && input.leftButtonPressedThisFrame) {
        topRibbonLayout.scrollOffsetPx -= scrollStepPx;
        ClampTopRibbonScroll(topRibbonLayout, W);
        syncActiveGroupFromScroll();
        window.activeDropdownAction = Commands::INVALID;
        window.activeDropdownControlIndex = -1;
    } else if (rightScrollHovered && input.leftButtonPressedThisFrame) {
        topRibbonLayout.scrollOffsetPx += scrollStepPx;
        ClampTopRibbonScroll(topRibbonLayout, W);
        syncActiveGroupFromScroll();
        window.activeDropdownAction = Commands::INVALID;
        window.activeDropdownControlIndex = -1;
    }
    const bool overRibbonScrollChevron = leftScrollHovered || rightScrollHovered;

    // Nav bar group pills (Option A): active group gets a warm soft pill, rest stay quiet.
    for (size_t groupIndex = 0; groupIndex < TotalTopUIActionGroups; ++groupIndex) {
        const UIActionGroupNames& group = topUIActionGroupNames[groupIndex];
        const UITopRibbonActionGroupLayout& groupLayout = topRibbonLayout.actionGroups[groupIndex];
        const char32_t* label = LocalizedUIString(group.labelStringID);
        const bool isActiveGroup = (static_cast<int>(groupIndex) == topRibbonLayout.activeActionGroupIndex);
        const bool hovered = group.isEnabled &&
            input.mouseX >= groupLayout.navX && input.mouseX < groupLayout.navX + groupLayout.navWidth &&
            input.mouseY >= actionGroupLabelY && input.mouseY < actionGroupLabelY + groupLabelHeight;

        if (hovered && input.leftButtonPressedThisFrame) {
            topRibbonLayout.activeActionGroupIndex = static_cast<int>(groupIndex);
            const float leftClearancePx = (groupLayout.contentStartX > 0.5f)
                ? (scrollBtnW + scrollBtnInsetX + 10.0f) : 0.0f;
            topRibbonLayout.scrollOffsetPx = groupLayout.contentStartX - leftClearancePx;
            ClampTopRibbonScroll(topRibbonLayout, W);
            window.activeDropdownAction = Commands::INVALID;
            window.activeDropdownControlIndex = -1;
        }

        const float pillX = groupLayout.navX + 1.0f;
        const float pillY = actionGroupLabelY + 1.0f;
        const float pillW = std::max(4.0f, groupLayout.navWidth - 2.0f);
        const float pillH = std::max(4.0f, groupLabelHeight - 2.0f);
        const float pillR = 3.0f;
        if (isActiveGroup) {
            // Soft warm pill (#FFF3E6 fill + 1 px #F97316 border, ABGR).
            PushRoundedRectangle(ctx, pillX, pillY, pillW, pillH, pillR, 0xFF1673F9u, uiRes);
            if (pillW > 2.0f && pillH > 2.0f) {
                PushRoundedRectangle(ctx, pillX + 1.0f, pillY + 1.0f, pillW - 2.0f, pillH - 2.0f,
                    std::max(0.0f, pillR - 1.0f), 0xFFE6F3FFu, uiRes);
            }
        } else if (hovered) {
            PushRoundedRectangle(ctx, pillX, pillY, pillW, pillH, pillR,
                uiActiveColors.internalTabHover, uiRes);
        }

        const uint32_t navTextColor = isActiveGroup ? 0xFF0C41C2u : uiActiveColors.actionText; // #C2410C when active.
        pushTextClipped(groupLayout.navX + 4.0f, textBaselineY(actionGroupLabelY, groupLabelHeight, uiTextScale),
            label, groupLayout.navWidth - 8.0f, navTextColor, uiTextScale, isActiveGroup);
    }

    // Quiet viewport-span rail in the 5 px band below Action Group labels (Option A):
    // thin muted track across the nav bar + slate thumb marking the visible ribbon span.
    const float ribbonScrollX = topRibbonLayout.scrollOffsetPx;
    {
        const float railY = topActionGroupY - 3.5f;
        const float navStartX = TotalTopUIActionGroups > 0 ? topRibbonLayout.actionGroups[0].navX : 0.0f;
        const float navSpanW = std::max(1.0f, std::min(W - navStartX, topRibbonLayout.actionGroupNavTotalWidthPx - navStartX));
        pushRect(navStartX, railY, navSpanW, 2.0f, 0xFFEBE7E5u); // #E5E7EB quiet rail

        const float extentX = MapRibbonToNav(ribbonScrollX, topRibbonLayout);
        const float extentRight = MapRibbonToNav(ribbonScrollX + W, topRibbonLayout);
        const float extentW = std::max(6.0f, extentRight - extentX);
        pushRect(extentX, railY - 0.5f, extentW, 3.0f, 0xFFB8A394u); // #94A3B8 slate viewport thumb
    }

    for (size_t runIndex = 0; runIndex < topRibbonLayout.actionSubGroupRunCount; ++runIndex) {
        const UITopRibbonSubGroupRunLayout& run = topRibbonLayout.actionSubGroupRuns[runIndex];
        if (run.subGroupIndex >= TotalTopUIActionSubGroups) continue;

        const UIActionGroupNames& subGroup = topUIActionSubGroupNames[run.subGroupIndex];
        const char32_t* label = LocalizedUIString(subGroup.labelStringID);
        const float runX = run.contentStartX - ribbonScrollX;
        const float runWidth = std::max(0.0f, run.contentEndX - run.contentStartX);
        const float labelWidth = MeasureUIStringWidth(label, uiTextScale);
        const float labelX = runX + std::max(4.0f, (runWidth - labelWidth) * 0.5f);

        pushTextClipped(labelX, textBaselineY(actionSubGroupLabelY, groupLabelHeight, uiTextScale),
            label, std::max(0.0f, runWidth - 8.0f), uiActiveColors.actionText, uiTextScale);

        if (runIndex + 1 < topRibbonLayout.actionSubGroupRunCount) {
            const float lineX = std::floor(run.contentEndX + buttonGap * 0.5f - ribbonScrollX);
            const float lineHeight = 3.0f * topRibbonLayout.buttonHeightPx + 2.0f;
            if (lineX >= -1.0f && lineX <= W + 1.0f) {
                pushRect(lineX, topActionGroupY, 1.0f, lineHeight, 0xFF555555);
            }
        }
    }

    /* The tab whose snap settings the latched toggles below reflect. Read lock-free like every
    other per-tab atomic this overlay touches; one frame stale is the standing contract. */
    const DATASETTAB* ribbonTab =
        (window.activeTabIndex >= 0 && window.activeTabIndex < MV_MAX_TABS)
        ? &allTabs[window.activeTabIndex] : nullptr;

    for (size_t i = 0; i < TotalUIControls; ++i) {
        const auto& ctrl = AllUIControls[i];
        const UITopRibbonControlLayout& ctrlLayout = topRibbonLayout.controls[i];
        const float btnX = ctrlLayout.x - ribbonScrollX;
        const float btnY = ctrlLayout.y;
        const float btnWidth = ctrlLayout.width;
        const float btnHeight = ctrlLayout.height;
        const char32_t* label = LocalizedControlLabel(ctrl);
        uint32_t baseColor = StableRandomUIColour((uint32_t)ctrl.action ^ ((uint32_t)i * 0x9E3779B9u));// Render
        uint32_t iconColor = StableRandomUIColour(((uint32_t)ctrl.action << 1) ^ 0xA511E9B3u ^ (uint32_t)i);

        const bool isSplitDropdown = (ctrlLayout.dropdownItemCount > 0);
        Commands activeSubAction = ctrl.action;
        char32_t resolvedIconChar = ctrl.iconChar;
        if (isSplitDropdown) {
            uint8_t selOffset = window.ribbonDropdownSelectedOffset[ctrlLayout.dropdownSlotIndex];
            if (selOffset >= ctrlLayout.dropdownItemCount) selOffset = 0;
            const UIDropdownItemDefinition& activeItem =
                AllUIDropdownItems[ctrlLayout.dropdownItemStart + selOffset];
            activeSubAction = activeItem.action;
            if (activeItem.iconChar != SVGIconRenderer::NoIcon) {
                resolvedIconChar = activeItem.iconChar;
            }
        }
        const uint32_t actionIconID = static_cast<uint32_t>(activeSubAction);
        if (resolvedIconChar == SVGIconRenderer::NoIcon && SVGIconRenderer::HasEmbeddedSVGIcon(actionIconID)) {
            resolvedIconChar = SVGIconRenderer::IconForID(actionIconID);
        }

        const uint32_t iconID = static_cast<uint32_t>(resolvedIconChar);
        const bool hasDedicatedSVGIcon =
            resolvedIconChar != SVGIconRenderer::NoIcon &&
            SVGIconRenderer::HasEmbeddedSVGIcon(iconID) &&
            ctx.iconData &&
            ctx.iconData->iconGlyphLookup.find(resolvedIconChar) != ctx.iconData->iconGlyphLookup.end();
        const bool controlVisible = btnX + btnWidth >= 0.0f && btnX <= W;
        bool hovered = false;
        bool mainHovered = false;
        bool dropHovered = false;
        const float dropZoneW = isSplitDropdown
            ? std::min(topRibbonLayout.dropdownZoneWidthPx, btnWidth * 0.5f) : 0.0f;
        const float mainWidth = std::max(1.0f, btnWidth - dropZoneW);
        const float dropZoneX = btnX + mainWidth;
        const bool dropOpen = isSplitDropdown && (window.activeDropdownAction == ctrl.action);

        // Stateful toggles (Snap kinds, Auto Random, Folder Visibility) stay visibly latched while ON.
        const bool latched = ribbonTab && RibbonControlLatched(*ribbonTab, ctrl.action);
        const bool controlEnabled = ctrl.isEnabled && ControlRuntimeEnabled(ribbonTab, ctrl.action);

        if (ctrl.type == 1 || ctrl.type == 2) {                     // Button or Dropdown trigger
            hovered = !overRibbonScrollChevron && controlVisible && controlEnabled &&
                (input.mouseX >= btnX && input.mouseX < btnX + btnWidth &&
                 input.mouseY >= btnY && input.mouseY < btnY + btnHeight);
            if (isSplitDropdown) {
                mainHovered = hovered && input.mouseX < dropZoneX;
                dropHovered = hovered && input.mouseX >= dropZoneX;
            } else {
                mainHovered = hovered;
            }

            uint32_t drawColor = hovered && input.leftButtonDown ? 0xFF333333 : baseColor;
            if (hovered && !input.leftButtonDown) drawColor = 0xFF555555;
            const bool showDropdownSide = isSplitDropdown && (hovered || dropOpen);
            if (controlVisible) {
                if (isSplitDropdown) {
                    if (dropOpen) {
                        PushRoundedRectangle(ctx, btnX, btnY, btnWidth, btnHeight, roundedCornerRadiusPx,
                            uiActiveColors.actionLatchedPillBorder, uiRes);
                        if (btnWidth > 2.0f && btnHeight > 2.0f) {
                            PushRoundedRectangle(ctx, btnX + 1.0f, btnY + 1.0f, btnWidth - 2.0f, btnHeight - 2.0f,
                                std::max(0.0f, roundedCornerRadiusPx - 1.0f),
                                uiActiveColors.actionLatchedPillBackground, uiRes);
                        }
                    } else if (hovered) {
                        // Reveal the split control frame only while hovered so idle ribbon buttons stay uncluttered.
                        PushRoundedRectangle(ctx, btnX, btnY, btnWidth, btnHeight, roundedCornerRadiusPx,
                            0xFFCCCCCCu, uiRes);
                        if (btnWidth > 2.0f && btnHeight > 2.0f) {
                            PushRoundedRectangle(ctx, btnX + 1.0f, btnY + 1.0f, btnWidth - 2.0f, btnHeight - 2.0f,
                                std::max(0.0f, roundedCornerRadiusPx - 1.0f),
                                0xFFF4F6F4u, uiRes);
                        }
                    }
                    if (mainHovered) {
                        PushRoundedRectangle(ctx, btnX, btnY, mainWidth, btnHeight, roundedCornerRadiusPx,
                            drawColor, uiRes);
                    } else if (dropHovered) {
                        PushRoundedRectangle(ctx, dropZoneX, btnY, dropZoneW, btnHeight, roundedCornerRadiusPx,
                            drawColor, uiRes);
                    } else if (!dropOpen && !hasDedicatedSVGIcon) {
                        float highlightWidth = ctrl.showText ? iconReservedWidthPx : mainWidth;
                        PushRoundedRectangle(ctx, btnX, btnY, highlightWidth, btnHeight, roundedCornerRadiusPx,
                            baseColor, uiRes);
                    }
                    if (showDropdownSide) {
                        const float divH = std::max(2.0f, btnHeight - 6.0f);
                        pushRect(std::floor(dropZoneX), btnY + 3.0f, 1.0f, divH, 0xFF999999u);
                    }
                } else if (hovered) {
                    PushRoundedRectangle(ctx, btnX, btnY, btnWidth, btnHeight, roundedCornerRadiusPx,
                        drawColor, uiRes);
                } else if (latched) {
                    PushRoundedRectangle(ctx, btnX, btnY, btnWidth, btnHeight, roundedCornerRadiusPx,
                        uiActiveColors.actionLatchedPillBorder, uiRes);
                    if (btnWidth > 2.0f && btnHeight > 2.0f) {
                        PushRoundedRectangle(ctx, btnX + 1.0f, btnY + 1.0f, btnWidth - 2.0f, btnHeight - 2.0f,
                            std::max(0.0f, roundedCornerRadiusPx - 1.0f),
                            uiActiveColors.actionLatchedPillBackground, uiRes);
                    }
                } else if (!hasDedicatedSVGIcon) {
                    float highlightWidth = ctrl.showText ? iconReservedWidthPx : btnWidth;
                    PushRoundedRectangle(ctx, btnX, btnY, highlightWidth, btnHeight, roundedCornerRadiusPx,
                        baseColor, uiRes);
                }
            }

            bool clicked = hovered && input.leftButtonPressedThisFrame;

            if (clicked && controlEnabled) {
                if (isSplitDropdown && dropHovered) {
                    if (window.activeDropdownAction == ctrl.action) {
                        window.activeDropdownAction = Commands::INVALID;
                        window.activeDropdownControlIndex = -1;
                    } else {
                        window.activeDropdownAction = ctrl.action;
                        window.activeDropdownControlIndex = static_cast<int16_t>(i);
                        window.activeDropdownAnchorX = btnX;
                        window.activeDropdownAnchorY = btnY + btnHeight;
                    }
                } else {
                    window.activeDropdownAction = Commands::INVALID;
                    window.activeDropdownControlIndex = -1;
                    ImprovementData::RecordRibbonAction((uint32_t)activeSubAction); // Usage statistics.
                    PushUIAction((uint32_t)activeSubAction);
                    if (ctrl.action == Commands::INSERT_ASSET2D) {
                        // Companion right-side pane for picking the asset; the engineering thread
                        // arms asset-insert mode through the pushed action above.
                        window.assetInsertPaneOpen = true;
                        window.rightPaneOpen = false; // The panes share the right-side slot.
                        window.toolSettingsPaneOpen = false;
                    }
                }
            }

        }
        else if (ctrl.type == 3) {
            // Future textbox
            if (controlVisible) {
                PushRoundedRectangle(ctx, btnX, btnY, btnWidth, btnHeight, roundedCornerRadiusPx,
                    0xFF1E1E1E, uiRes);
            }
        }
        else {
            // Plain label
            if (controlVisible) {
                PushRoundedRectangle(ctx, btnX, btnY, btnWidth, btnHeight, roundedCornerRadiusPx,
                    0xFF2D2D30, uiRes);
            }
        }

        if (!controlVisible) continue;

        float iconX = btnX + (iconReservedWidthPx - iconSizePx) * 0.5f;
        float iconY = btnY + (btnHeight - iconSizePx) * 0.5f;
        if (hasDedicatedSVGIcon) {
            const uint32_t dedicatedIconColor = controlEnabled ? 0xFFFFFFFF : uiActiveColors.actionIconDisabled;
            PushIcon(ctx, iconX, iconY, iconSizePx, iconSizePx, resolvedIconChar, dedicatedIconColor, uiRes);
        }
        else if (ctx.iconData && !ctx.iconData->metadata.mixedIconCodepoints.empty()) {
            const uint32_t randomIconIndex =
                ((uint32_t)ctrl.action ^ (uint32_t)i) % (uint32_t)ctx.iconData->metadata.mixedIconCodepoints.size();
            PushIcon(ctx, iconX, iconY, iconSizePx, iconSizePx,
                ctx.iconData->metadata.mixedIconCodepoints[randomIconIndex], iconColor, uiRes);
        }

        if (ctrl.showText) {
            float textX = btnX + textStartOffsetPx;
            float textWidth = mainWidth - textStartOffsetPx - textEndInsetPx;
            uint32_t textColor = 0xFFFFFFFF; // Hovered buttons draw dark fill -> white text.
            if (!mainHovered) {              // Latched/open pills draw soft tint -> dark text + dark icon.
                textColor = controlEnabled ? uiActiveColors.actionText : kUIDisabledTextGray;
            }
            pushTextClipped(textX, textBaselineY(btnY, btnHeight, uiTextScale),
                label, textWidth, textColor, uiTextScale);
        }

        if (isSplitDropdown && (hovered || dropOpen)) {
            const float dropIconSize = std::max(10.0f, std::round(iconSizePx * 0.60f));
            const float dropIconX = dropZoneX + (dropZoneW - dropIconSize) * 0.5f;
            const float dropIconY = btnY + (btnHeight - dropIconSize) * 0.5f;
            const uint32_t dropIconColor = dropHovered
                ? 0xFFFFFFFFu
                : (controlEnabled ? uiActiveColors.actionText : kUIDisabledTextGray);
            PushIcon(ctx, dropIconX, dropIconY, dropIconSize, dropIconSize,
                kRibbonDropdownIconCodepoint, dropIconColor, uiRes);
        }
    }

    // Horizontal ribbon overflow indicators (Option A): soft multi-slice edge fades + '<' / '>' scroll buttons.
    // Drawn after ribbon controls so clipped controls fade smoothly underneath the scroll affordance.
    if (ribbonBandH > 4.0f && (canScrollLeft || canScrollRight)) {
        const uint32_t bgRgb = uiActiveColors.actionGroupBackground & 0x00FFFFFFu;
        // 6-slice alpha ramp from opaque at outer edge to transparent inward (no shader change needed).
        static constexpr uint32_t kFadeAlphas[6] = { 0xFFu, 0xF0u, 0xC8u, 0x8Cu, 0x48u, 0x1Au };
        const float solidEdgeW = scrollBtnW + scrollBtnInsetX + 4.0f;
        const float rampSliceW = 5.0f;

        if (canScrollLeft) {
            pushRect(0.0f, ribbonBandTop, solidEdgeW, ribbonBandH, 0xFF000000u | bgRgb);
            for (int s = 0; s < 6; ++s) {
                const uint32_t sliceCol = (kFadeAlphas[s] << 24) | bgRgb;
                pushRect(solidEdgeW + (float)s * rampSliceW, ribbonBandTop, rampSliceW, ribbonBandH, sliceCol);
            }
            const uint32_t btnBorder = leftScrollHovered ? uiActiveColors.actionLatchedPillBorder : 0xFFDBD5D1u;
            const uint32_t btnFill = leftScrollHovered ? uiActiveColors.actionLatchedPillBackground : 0xFFF6F4F3u;
            PushRoundedRectangle(ctx, leftScrollBtnX, scrollBtnY, scrollBtnW, scrollBtnH, 4.0f, btnBorder, uiRes);
            if (scrollBtnW > 2.0f && scrollBtnH > 2.0f) {
                PushRoundedRectangle(ctx, leftScrollBtnX + 1.0f, scrollBtnY + 1.0f,
                    scrollBtnW - 2.0f, scrollBtnH - 2.0f, 3.0f, btnFill, uiRes);
            }
            PushHorizontalChevron(ctx, uiRes,
                leftScrollBtnX + scrollBtnW * 0.5f, scrollBtnY + scrollBtnH * 0.5f,
                3.2f, 5.2f, false, leftScrollHovered ? 0xFF222222u : 0xFF514137u);
        }

        if (canScrollRight) {
            const float solidX = W - solidEdgeW;
            pushRect(solidX, ribbonBandTop, solidEdgeW, ribbonBandH, 0xFF000000u | bgRgb);
            for (int s = 0; s < 6; ++s) {
                const uint32_t sliceCol = (kFadeAlphas[s] << 24) | bgRgb;
                pushRect(solidX - (float)(s + 1) * rampSliceW, ribbonBandTop, rampSliceW, ribbonBandH, sliceCol);
            }
            const uint32_t btnBorder = rightScrollHovered ? uiActiveColors.actionLatchedPillBorder : 0xFFDBD5D1u;
            const uint32_t btnFill = rightScrollHovered ? uiActiveColors.actionLatchedPillBackground : 0xFFF6F4F3u;
            PushRoundedRectangle(ctx, rightScrollBtnX, scrollBtnY, scrollBtnW, scrollBtnH, 4.0f, btnBorder, uiRes);
            if (scrollBtnW > 2.0f && scrollBtnH > 2.0f) {
                PushRoundedRectangle(ctx, rightScrollBtnX + 1.0f, scrollBtnY + 1.0f,
                    scrollBtnW - 2.0f, scrollBtnH - 2.0f, 3.0f, btnFill, uiRes);
            }
            PushHorizontalChevron(ctx, uiRes,
                rightScrollBtnX + scrollBtnW * 0.5f, scrollBtnY + scrollBtnH * 0.5f,
                3.2f, 5.2f, true, rightScrollHovered ? 0xFF222222u : 0xFF514137u);
        }
    }

    const int activeTabIndex = window.activeTabIndex;

    // INTERNAL HIGH-LEVEL CONTAINER TABS (Scene3D, Page2D, and future container types).
    // Option A: light flat strip + 1px hairlines + blue accent underline on active tab,
    // fixed-width slots (zero per-tab text-measurement overhead), quiet dividers between resting
    // tabs, reused Create Scene3D/Page2D icons, and hover-only close button on inactive tabs.
    const float internalBarY = topRibbonLayout.internalTabBarY;
    const float internalBarHeight = topRibbonLayout.internalTabBarHeightPx;
    if (internalBarHeight > 0.0f) {
        pushRect(0.0f, internalBarY, W, internalBarHeight, uiActiveColors.internalTabBackground);
        // 1px top hairline separating the ribbon from Layer-2, and 1px bottom hairline above canvas.
        pushRect(0.0f, internalBarY, W, 1.0f, uiActiveColors.internalTabBorder);
        pushRect(0.0f, internalBarY + internalBarHeight - 1.0f, W, 1.0f, uiActiveColors.internalTabBorder);

        uint16_t* subTabList = nullptr;
        uint16_t subTabListCount = 0;
        DATASETTAB* activeTabData = nullptr;
        if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS) {
            activeTabData = &allTabs[activeTabIndex];
            subTabList = activeTabData->publishedSubTabIndexes.load(std::memory_order_acquire);
            subTabListCount = activeTabData->publishedSubTabCount.load(std::memory_order_acquire);
        }
        // The Application Tab's 9 views are un-closable and (for now) un-extractable, so they get
        // no close icon and never become a drag-out candidate (tabs.md Decision 9).
        const bool isApplicationTabViews = activeTabIndex >= 0 &&
            ApplicationTab::IsApplicationTab(static_cast<uint64_t>(activeTabIndex));

        const size_t internalTabCount = subTabList ? subTabListCount : 0;
        if (internalTabCount > 0) {
            const float defaultInternalTabWidth = isApplicationTabViews ? 136.0f : 160.0f;
            const float minimumInternalTabWidth = std::max(4.0f * pixelsPerMMx, 8.0f);
            const float availableWidth = std::max(0.0f, W);
            float internalTabWidth = std::min(defaultInternalTabWidth,
                availableWidth / static_cast<float>(internalTabCount));
            internalTabWidth = std::max(minimumInternalTabWidth, internalTabWidth);
            const size_t visibleInternalTabs = std::min(internalTabCount,
                static_cast<size_t>(std::floor(availableWidth / internalTabWidth)));

            // O(1) hovered internal tab index so adjacent vertical dividers can be suppressed cleanly.
            int hoveredInternalIdx = -1;
            if (input.mouseY >= internalBarY && input.mouseY < internalBarY + internalBarHeight &&
                input.mouseX >= 0.0f && internalTabWidth > 0.0f) {
                const int candidate = static_cast<int>(std::floor(input.mouseX / internalTabWidth));
                if (candidate >= 0 && candidate < static_cast<int>(visibleInternalTabs)) {
                    hoveredInternalIdx = candidate;
                }
            }

            const float accentHeightPx = std::max(2.0f, std::round(0.55f * pixelsPerMMy));
            const float closeSize = std::round(std::min(internalBarHeight - 8.0f,
                std::max(14.0f, internalBarHeight * 0.64f)));
            const float closeGlyphPx = std::max(6.0f, std::round(closeSize * 0.54f));
            const float subIconSize = std::min(iconSizePx, std::max(10.0f, std::round(internalBarHeight - 9.0f)));
            const float sepPadY = std::round(internalBarHeight * 0.24f);
            const float sepHeight = std::max(4.0f, internalBarHeight - 2.0f * sepPadY);

            float internalX = 0.0f;
            for (size_t i = 0; i < visibleInternalTabs; ++i) {
                const uint16_t subTabSlot = subTabList[i];
                const InternalSubTab& subTab = activeTabData->subTabs[subTabSlot];
                const bool isExtracted =
                    activeTabData->subTabHostWindowSlots[subTabSlot].load(std::memory_order_acquire) >= 0;
                const bool isActive = subTab.containerMemoryId == activeInternalSubTabMemoryId;
                const bool tabHovered = (static_cast<int>(i) == hoveredInternalIdx);

                const float tabX = internalX;
                const float closeX = tabX + internalTabWidth - closeSize - 6.0f;
                const float closeY = internalBarY + std::floor((internalBarHeight - closeSize) * 0.5f);
                const bool showClose = !isApplicationTabViews && (isActive || tabHovered);
                const bool closeHovered = showClose &&
                    input.mouseX >= closeX && input.mouseX < closeX + closeSize &&
                    input.mouseY >= closeY && input.mouseY < closeY + closeSize;

                if (isActive) {
                    pushRect(tabX, internalBarY + 1.0f, internalTabWidth,
                        std::max(1.0f, internalBarHeight - 2.0f),
                        uiActiveColors.actionGroupBackground);
                    // Blue accent underline (#0984E3) flush along the bottom edge of the active tab.
                    pushRect(tabX, internalBarY + internalBarHeight - accentHeightPx,
                        internalTabWidth, accentHeightPx,
                        uiActiveColors.actionLatchedBackground);
                } else if (tabHovered) {
                    pushRect(tabX, internalBarY + 1.0f, internalTabWidth,
                        std::max(1.0f, internalBarHeight - 2.0f),
                        uiActiveColors.internalTabHover);
                }

                if (input.leftButtonPressedThisFrame) {
                    if (closeHovered) {
                        PushUIAction(InternalSubTabs::kCloseUIAction,
                            static_cast<uint32_t>(activeTabIndex), subTab.containerMemoryId);
                    } else if (tabHovered) {
                        PushUIAction(InternalSubTabs::kActivateUIAction,
                            static_cast<uint32_t>(activeTabIndex), subTab.containerMemoryId);
                        // Drag-out extraction candidate.
                        if (!isApplicationTabViews) window.pressedSubTabSlot = subTabSlot;
                    }
                }

                // Reused Create Scene3D / Create Page2D icon for project sub-tabs (zero extra atlas entries).
                float textStartX = tabX + 10.0f;
                if (!isApplicationTabViews) {
                    char32_t typeIcon = 0;
                    if (subTab.containerType == VishwakarmaStorage::ObjectType::Scene3D) {
                        typeIcon = UIIconForCommand(Commands::CREATE_SCENE3D);
                    } else if (subTab.containerType == VishwakarmaStorage::ObjectType::Page2D) {
                        typeIcon = UIIconForCommand(Commands::CREATE_PAGE2D);
                    }
                    if (typeIcon != 0) {
                        PushIcon(ctx, tabX + 8.0f,
                            internalBarY + (internalBarHeight - subIconSize) * 0.5f,
                            subIconSize, subIconSize, typeIcon, 0xFFFFFFFFu, uiRes);
                        textStartX = tabX + 8.0f + subIconSize + 5.0f;
                    }
                }

                std::u32string title = DataTreeView::AsciiToDisplayText(subTab.title.c_str());
                // Extracted views keep their tab in the band, drawn in the accent color; clicking
                // an extracted Page2D focuses its dedicated window instead of activating inline.
                const uint32_t textColor = isExtracted ? dataTreeActiveColor
                    : (isActive ? uiActiveColors.tabActiveText : uiActiveColors.tabBackgroundText);
                const float titleMaxWidth = isApplicationTabViews
                    ? std::max(0.0f, tabX + internalTabWidth - textStartX - 8.0f)
                    : std::max(0.0f, closeX - textStartX - 6.0f);
                pushTextClipped(textStartX,
                    textBaselineY(internalBarY, internalBarHeight, uiTextScale),
                    title.c_str(), titleMaxWidth, textColor, uiTextScale, isActive);

                if (showClose) {
                    if (closeHovered) {
                        PushRoundedRectangle(ctx, closeX, closeY, closeSize, closeSize,
                            std::max(2.0f, std::min(4.0f, closeSize * 0.25f)),
                            uiActiveColors.internalTabBorder, uiRes);
                    }
                    const uint32_t closeColor = closeHovered
                        ? uiActiveColors.tabActiveText
                        : uiActiveColors.tabBackgroundText;
                    PushIcon(ctx, closeX + (closeSize - closeGlyphPx) * 0.5f,
                        closeY + (closeSize - closeGlyphPx) * 0.5f,
                        closeGlyphPx, closeGlyphPx, kWindowCloseCodepoint, closeColor, uiRes);
                }

                // Quiet 1px vertical divider between adjacent resting inactive tabs only.
                if (i + 1 < visibleInternalTabs) {
                    const uint16_t nextSlot = subTabList[i + 1];
                    const bool nextIsActive =
                        activeTabData->subTabs[nextSlot].containerMemoryId == activeInternalSubTabMemoryId;
                    const bool suppressSep = isActive || nextIsActive ||
                        tabHovered || (static_cast<int>(i + 1) == hoveredInternalIdx);
                    if (!suppressSep) {
                        const float sepXi = std::floor(tabX + internalTabWidth + 0.5f);
                        pushRect(sepXi, internalBarY + sepPadY, 1.0f, sepHeight,
                            uiActiveColors.internalTabBorder);
                    }
                }

                internalX += internalTabWidth;
            }
        }

        // Dragging a sub-tab button downward out of the band extracts that view into its own
        // content-only window (or focuses the existing one when already extracted).
        if (input.leftButtonReleasedThisFrame || !input.leftButtonDown) {
            window.pressedSubTabSlot = -1;
        } else if (window.pressedSubTabSlot >= 0 && activeTabData &&
            input.mouseY > internalBarY + internalBarHeight * 2.5f) {
            const uint16_t slot = static_cast<uint16_t>(window.pressedSubTabSlot);
            if (slot < MV_MAX_SUBTABS &&
                activeTabData->subTabStates[slot].load(std::memory_order_acquire) == SUBTAB_OPEN) {
                PushUIAction(InternalSubTabs::kExtractUIAction,
                    static_cast<uint32_t>(activeTabIndex), activeTabData->subTabs[slot].containerMemoryId);
            }
            window.pressedSubTabSlot = -1;
        }
    }

    const float statusBarHeightPx = std::round(UI_STATUS_BAR_HEIGHT_MM * pixelsPerMMy);
    const float contentBottomPx = std::max(topUITotalHeightPx, H - statusBarHeightPx);

    // The Application Tab owns its whole content area: one opaque panel plus the active view.
    // Drawn here, after the bands and before the right-side overlay, so the icon bar and panes
    // still land on top of it (tabs.md "Rendering the application views").
    if (activeTabIndex >= 0 && ApplicationTab::IsApplicationTab(static_cast<uint64_t>(activeTabIndex))) {
        ApplicationTab::BuildApplicationTabOverlay(ctx, uiRes, input, activeInternalSubTabMemoryId,
            windowSlot, topUITotalHeightPx, W, contentBottomPx, buttonHeightPx, uiTextScale);
    }

    if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS) {
        DATASETTAB& tab = allTabs[activeTabIndex];
        DataTreeView::StateSnapshot dataTreeState = DataTreeView::Snapshot(tab.dataTreeView);

        if (dataTreeState.isVisible) {
            DataTreeView::BuildRequest treeRequest;
            treeRequest.tabName = tab.fileName;
            treeRequest.activeBranchObjectId = 0;
            treeRequest.viewportTopPx = topUITotalHeightPx;
            treeRequest.viewportHeightPx = std::max(0.0f, contentBottomPx - topUITotalHeightPx);
            treeRequest.pixelsPerMMX = pixelsPerMMx;
            treeRequest.pixelsPerMMY = pixelsPerMMy;

            const DataTreeView::LayoutMetrics treeLayout = DataTreeView::CalculateLayout(treeRequest);
            const bool treeHovered =
                DataTreeView::ContainsPoint(treeLayout, input.mouseX, input.mouseY);
            if (treeHovered && input.mouseWheelDelta != 0) {
                const float wheelSteps = input.mouseWheelDelta / static_cast<float>(WHEEL_DELTA);
                int64_t rowDelta = static_cast<int64_t>(std::llround(-wheelSteps * 3.0f));
                if (rowDelta == 0) rowDelta = input.mouseWheelDelta > 0 ? -1 : 1;
                DataTreeView::ScrollRows(tab.dataTreeView, rowDelta);
                dataTreeState = DataTreeView::Snapshot(tab.dataTreeView);
            }

            std::vector<DataTreeView::Node> treeNodes;
            std::vector<uint64_t> expandedNodeIds;
            uint64_t activeBranchObjectId = 0;
            if (tab.storageObjectsMutex) {
                std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
                treeNodes.reserve(tab.storageLogicalObjects.size() + tab.storageObjects3D.size());
                expandedNodeIds = tab.expandedDataTreeNodeIds;
                if (activeInternalSubTabType == VishwakarmaStorage::ObjectType::Page2D) {
                    activeBranchObjectId = activeInternalSubTabMemoryId;
                } else {
                    activeBranchObjectId = tab.activeScene3DMemoryId;
                    if (activeBranchObjectId == 0 &&
                        activeInternalSubTabType == VishwakarmaStorage::ObjectType::Scene3D) {
                        activeBranchObjectId = activeInternalSubTabMemoryId;
                    }
                }

                std::unordered_set<uint64_t> expandedSet(expandedNodeIds.begin(), expandedNodeIds.end());
                std::vector<uint64_t> page2DIds;

                for (const StoredLogicalObject& object : tab.storageLogicalObjects) {
                    if (!object.object || object.object->isDeleted) continue;
                    DataTreeView::Node node;
                    node.objectId = object.object->memoryID;
                    node.parentObjectId = object.object->memoryIDContainer;
                    node.label = BuildTreeNodeLabel(object.objectType, object.object, object.memoryId);
                    node.canBecomeActiveBranch =
                        object.objectType == VishwakarmaStorage::ObjectType::Scene3D ||
                        object.objectType == VishwakarmaStorage::ObjectType::Page2D;
                    treeNodes.push_back(std::move(node));
                    if (object.objectType == VishwakarmaStorage::ObjectType::Page2D) {
                        page2DIds.push_back(object.object->memoryID);
                    }
                }

                // Virtual organizing folders under each Page2D: Layers, Lines, Polylines, ...
                // Child item nodes are only materialized when their category folder is expanded
                // so a 100k-element drawing stays O(categories) while collapsed.
                if (!page2DIds.empty() && !tab.storageObjects2D.empty()) {
                    using DataTreeView::Page2DCategoryTag;
                    auto tagForType = [](VishwakarmaStorage::ObjectType t) -> int {
                        switch (t) {
                        case VishwakarmaStorage::ObjectType::Layer2D:       return static_cast<int>(Page2DCategoryTag::Layers);
                        case VishwakarmaStorage::ObjectType::Line2D:        return static_cast<int>(Page2DCategoryTag::Lines);
                        case VishwakarmaStorage::ObjectType::Polyline2D:    return static_cast<int>(Page2DCategoryTag::Polylines);
                        case VishwakarmaStorage::ObjectType::Polygon2D:     return static_cast<int>(Page2DCategoryTag::Polygons);
                        case VishwakarmaStorage::ObjectType::Rectangle2D:   return static_cast<int>(Page2DCategoryTag::Rectangles);
                        case VishwakarmaStorage::ObjectType::Point2D:       return static_cast<int>(Page2DCategoryTag::Points);
                        case VishwakarmaStorage::ObjectType::Circle2D:      return static_cast<int>(Page2DCategoryTag::Circles);
                        case VishwakarmaStorage::ObjectType::Ellipse2D:     return static_cast<int>(Page2DCategoryTag::Ellipses);
                        case VishwakarmaStorage::ObjectType::Arc2D:         return static_cast<int>(Page2DCategoryTag::Arcs);
                        case VishwakarmaStorage::ObjectType::Text2D:        return static_cast<int>(Page2DCategoryTag::Texts);
                        case VishwakarmaStorage::ObjectType::Dimension2D:   return static_cast<int>(Page2DCategoryTag::Dimensions);
                        case VishwakarmaStorage::ObjectType::Leader2D:      return static_cast<int>(Page2DCategoryTag::Leaders);
                        case VishwakarmaStorage::ObjectType::Asset2DInsert: return static_cast<int>(Page2DCategoryTag::Assets);
                        case VishwakarmaStorage::ObjectType::Hatch2D:       return static_cast<int>(Page2DCategoryTag::Hatches);
                        case VishwakarmaStorage::ObjectType::Nurbs2D:       return static_cast<int>(Page2DCategoryTag::Nurbs);
                        case VishwakarmaStorage::ObjectType::Grid2D:        return static_cast<int>(Page2DCategoryTag::Grids);
                        case VishwakarmaStorage::ObjectType::RevCloud2D:    return static_cast<int>(Page2DCategoryTag::RevClouds);
                        case VishwakarmaStorage::ObjectType::Paragraph2D:   return static_cast<int>(Page2DCategoryTag::Paragraphs);
                        case VishwakarmaStorage::ObjectType::Table2D:       return static_cast<int>(Page2DCategoryTag::Tables);
                        case VishwakarmaStorage::ObjectType::Array2D:       return static_cast<int>(Page2DCategoryTag::Arrays);
                        default:                                            return 0;
                        }
                    };
                    static constexpr int kCatCount = static_cast<int>(Page2DCategoryTag::Count);
                    static constexpr const char* kCatNames[kCatCount] = {
                        "", "Layers", "Lines", "Polylines", "Polygons", "Rectangles", "Points",
                        "Circles", "Ellipses", "Arcs", "Texts", "Dimensions", "Leaders", "Assets",
                        "Hatches", "Nurbs", "Grids", "RevClouds", "Paragraphs", "Tables", "Arrays"
                    };

                    for (uint64_t pageId : page2DIds) {
                        uint16_t pageActiveLayerIdx = 0;
                        {
                            ResolvedObject pageRes = FindLogicalObject(tab, pageId);
                            if (pageRes && pageRes.object && !pageRes.object->isDeleted &&
                                pageRes.objectType == VishwakarmaStorage::ObjectType::Page2D) {
                                const uint16_t rawIdx = static_cast<const PAGE2D*>(pageRes.object)->activeLayerIndex;
                                for (const Cad2DLayerRecordCPU* l : tab.layers2D) {
                                    if (l && !l->isDeleted && l->memoryIDContainer == pageId && l->layerIndex == rawIdx) {
                                        pageActiveLayerIdx = rawIdx;
                                        break;
                                    }
                                }
                            }
                        }
                        size_t counts[kCatCount] = {};
                        for (const StoredObject2D& e : tab.storageObjects2D) {
                            if (!e.object || e.object->isDeleted) continue;
                            if (e.object->memoryIDContainer != pageId) continue;
                            if (e.objectType != VishwakarmaStorage::ObjectType::Layer2D &&
                                e.objectType != VishwakarmaStorage::ObjectType::Asset2DInsert &&
                                e.objectType != VishwakarmaStorage::ObjectType::Array2D &&
                                e.object->memoryIDGenerator != 0) {
                                continue; // Asset/Array members live under their generator.
                            }
                            const int tag = tagForType(e.objectType);
                            if (tag > 0 && tag < kCatCount) counts[tag]++;
                        }

                        bool anyExpanded = false;
                        for (int tag = 1; tag < kCatCount; ++tag) {
                            if (counts[tag] == 0) continue;
                            const uint64_t catId = DataTreeView::MakePage2DCategoryNodeId(
                                pageId, static_cast<Page2DCategoryTag>(tag));
                            DataTreeView::Node catNode;
                            catNode.objectId = catId;
                            catNode.parentObjectId = pageId;
                            std::string lbl = std::string(kCatNames[tag]) + " (" + std::to_string(counts[tag]) + ")";
                            catNode.label = DataTreeView::AsciiToDisplayText(lbl.c_str());
                            catNode.canBecomeActiveBranch = true;
                            treeNodes.push_back(std::move(catNode));
                            if (expandedSet.count(catId) != 0) anyExpanded = true;
                        }

                        if (!anyExpanded) continue;
                        for (const StoredObject2D& e : tab.storageObjects2D) {
                            if (!e.object || e.object->isDeleted) continue;
                            if (e.object->memoryIDContainer != pageId) continue;
                            if (e.objectType != VishwakarmaStorage::ObjectType::Layer2D &&
                                e.objectType != VishwakarmaStorage::ObjectType::Asset2DInsert &&
                                e.objectType != VishwakarmaStorage::ObjectType::Array2D &&
                                e.object->memoryIDGenerator != 0) {
                                continue;
                            }
                            const int tag = tagForType(e.objectType);
                            if (tag <= 0 || tag >= kCatCount) continue;
                            const uint64_t catId = DataTreeView::MakePage2DCategoryNodeId(
                                pageId, static_cast<Page2DCategoryTag>(tag));
                            if (expandedSet.count(catId) == 0) continue;

                            DataTreeView::Node item;
                            item.objectId = e.memoryId;
                            item.parentObjectId = catId;
                            item.canBecomeActiveBranch = true;
                            if (e.objectType == VishwakarmaStorage::ObjectType::Layer2D) {
                                const auto* layer = static_cast<const Cad2DLayerRecordCPU*>(e.object);
                                std::string lbl = layer->name[0] ? layer->name : "Layer";
                                const bool isActiveLayer = (layer->layerIndex == pageActiveLayerIdx);
                                if (isActiveLayer) {
                                    lbl += " [Active]";
                                    item.isHighlighted = true;
                                }
                                if (!layer->isVisible) lbl += " [Hidden]";
                                if (layer->isLocked) lbl += " [Locked]";
                                item.label = DataTreeView::AsciiToDisplayText(lbl.c_str());
                            } else {
                                item.label = BuildTreeNodeLabel(e.objectType, e.object, e.memoryId);
                            }
                            treeNodes.push_back(std::move(item));
                        }
                    }
                }

                for (const StoredGeometryObject3D& object : tab.storageObjects3D) {
                    if (!object.object || object.object->isDeleted) continue;
                    DataTreeView::Node node;
                    node.objectId = object.object->memoryID;
                    node.parentObjectId = object.object->memoryIDContainer;
                    node.label = BuildTreeNodeLabel(object.objectType, object.object, object.memoryId);
                    treeNodes.push_back(std::move(node));
                }
            }

            treeRequest.nodes = &treeNodes;
            treeRequest.expandedNodeIds = &expandedNodeIds;
            treeRequest.activeBranchObjectId = activeBranchObjectId;

            DataTreeView::BuildResult treeResult =
                DataTreeView::BuildRows(treeRequest, dataTreeState);
            if (treeResult.firstVisibleRow != dataTreeState.firstVisibleRow) {
                DataTreeView::SetFirstVisibleRow(
                    tab.dataTreeView, static_cast<uint64_t>(treeResult.firstVisibleRow));
                dataTreeState.firstVisibleRow = treeResult.firstVisibleRow;
            }

            bool scrollbarDragging =
                tab.dataTreeView.scrollbarDragging.load(std::memory_order_acquire);
            if (input.leftButtonReleasedThisFrame || !input.leftButtonDown ||
                !treeResult.scrollbar.isScrollable) {
                scrollbarDragging = false;
                tab.dataTreeView.scrollbarDragging.store(false, std::memory_order_release);
            }

            const bool scrollbarTrackHovered = DataTreeView::HitTestScrollbarTrack(
                treeResult.scrollbar, input.mouseX, input.mouseY);
            const bool scrollbarThumbHovered = DataTreeView::HitTestScrollbarThumb(
                treeResult.scrollbar, input.mouseX, input.mouseY);

            if (input.leftButtonPressedThisFrame && scrollbarTrackHovered &&
                treeResult.scrollbar.isScrollable) {
                float grabOffsetPx = scrollbarThumbHovered
                    ? input.mouseY - treeResult.scrollbar.thumbY
                    : treeResult.scrollbar.thumbHeight * 0.5f;
                tab.dataTreeView.scrollbarDragGrabOffsetPx.store(
                    grabOffsetPx, std::memory_order_release);
                tab.dataTreeView.scrollbarDragging.store(true, std::memory_order_release);
                scrollbarDragging = true;

                const uint64_t targetRow = DataTreeView::ScrollbarRowForMouseY(
                    treeResult, input.mouseY, grabOffsetPx);
                DataTreeView::SetFirstVisibleRow(tab.dataTreeView, targetRow);
                dataTreeState = DataTreeView::Snapshot(tab.dataTreeView);
                treeResult = DataTreeView::BuildRows(treeRequest, dataTreeState);
            } else if (scrollbarDragging && input.leftButtonDown) {
                const float grabOffsetPx =
                    tab.dataTreeView.scrollbarDragGrabOffsetPx.load(std::memory_order_acquire);
                const uint64_t targetRow = DataTreeView::ScrollbarRowForMouseY(
                    treeResult, input.mouseY, grabOffsetPx);
                if (targetRow != dataTreeState.firstVisibleRow) {
                    DataTreeView::SetFirstVisibleRow(tab.dataTreeView, targetRow);
                    dataTreeState = DataTreeView::Snapshot(tab.dataTreeView);
                    treeResult = DataTreeView::BuildRows(treeRequest, dataTreeState);
                }
            }

            const uint32_t scrollbarTrackColor = 0x66333333;
            const uint32_t scrollbarThumbColor = scrollbarDragging
                ? 0xFF3399FF
                : (scrollbarThumbHovered ? 0xFF5CB4FF : 0xCC8A8A8A);
            pushRect(treeResult.scrollbar.trackX, treeResult.scrollbar.trackY,
                treeResult.scrollbar.trackWidth, treeResult.scrollbar.trackHeight,
                scrollbarTrackColor);
            pushRect(treeResult.scrollbar.thumbX, treeResult.scrollbar.thumbY,
                treeResult.scrollbar.thumbWidth, treeResult.scrollbar.thumbHeight,
                scrollbarThumbColor);

            const std::vector<DataTreeView::Row>& treeRows = treeResult.rows;
            uint64_t hoveredToggleObjectId = 0;
            const bool toggleHovered =
                DataTreeView::HitTestToggle(treeRows, input.mouseX, input.mouseY, hoveredToggleObjectId);
            uint64_t hoveredBranchObjectId = 0;
            const bool branchHovered = !toggleHovered &&
                DataTreeView::HitTestActiveBranch(
                    treeRows, input.mouseX, input.mouseY, hoveredBranchObjectId);

            if (input.leftButtonPressedThisFrame) {
                if (toggleHovered) {
                    if (hoveredToggleObjectId == 0) {
                        PushUIAction(DataTreeView::kToggleEverythingUIAction, static_cast<uint32_t>(activeTabIndex), 0);
                    } else {
                        PushUIAction(DataTreeView::kToggleNodeUIAction,
                            static_cast<uint32_t>(activeTabIndex), hoveredToggleObjectId);
                    }
                } else if (branchHovered) {
                    PushUIAction(DataTreeView::kSetActiveBranchUIAction,
                        static_cast<uint32_t>(activeTabIndex), hoveredBranchObjectId);
                    if (input.leftButtonDoubleClickedThisFrame) {
                        PushUIAction(InternalSubTabs::kOpenUIAction,
                            static_cast<uint32_t>(activeTabIndex), hoveredBranchObjectId);
                    }
                    // Arm a potential drag-to-compose from this branch. It only becomes a real drag
                    // below once the pointer moves past a threshold, so a plain click still selects
                    // and a double-click still opens (10M plan Step 6). Non-Scene3D branches arm too;
                    // the engineering-thread handler rejects a drop that is not a Scene3D.
                    window.draggedContainerId = hoveredBranchObjectId;
                    window.draggedContainerOriginX = input.mouseX;
                    window.draggedContainerOriginY = input.mouseY;
                    window.draggingContainer = false;
                }
            }

            /* Drag-to-compose: a container dragged out of the tree and released over the scene area
            is composed into the active SubTab's container set (10M plan Step 6). Promoted past a
            small threshold so a plain click/double-click is unaffected; the drop is valid only below
            the ribbon and outside the tree, i.e. over the inline 3D scene. */
            if (window.draggedContainerId != 0) {
                if (!input.leftButtonDown || input.leftButtonReleasedThisFrame) {
                    if (window.draggingContainer) {
                        const bool overScene =
                            input.mouseY > static_cast<float>(topUITotalHeightPx) &&
                            !DataTreeView::ContainsPoint(treeLayout, input.mouseX, input.mouseY);
                        if (overScene) {
                            PushUIAction(InternalSubTabs::kAddContainerToViewUIAction,
                                static_cast<uint32_t>(activeTabIndex), window.draggedContainerId);
                        }
                    }
                    window.draggedContainerId = 0;
                    window.draggingContainer = false;
                } else {
                    const float dragDX = input.mouseX - window.draggedContainerOriginX;
                    const float dragDY = input.mouseY - window.draggedContainerOriginY;
                    constexpr float kComposeDragThresholdPx = 6.0f;
                    if (dragDX * dragDX + dragDY * dragDY >
                        kComposeDragThresholdPx * kComposeDragThresholdPx) {
                        window.draggingContainer = true;
                    }
                    if (window.draggingContainer) {
                        // Drag ghost: a small chip near the cursor carrying the container's name.
                        const char32_t* ghostLabel = U"";
                        for (const DataTreeView::Row& row : treeRows) {
                            if (row.objectId == window.draggedContainerId) {
                                ghostLabel = row.label.c_str();
                                break;
                            }
                        }
                        const float ghostTextWidth = MeasureUIStringWidth(ghostLabel, uiTextScale);
                        const float ghostPadX = 6.0f * uiTextScale;
                        const float ghostH = 20.0f * uiTextScale;
                        const float ghostW = ghostTextWidth + ghostPadX * 2.0f;
                        const float ghostX = input.mouseX + 12.0f;
                        const float ghostY = input.mouseY + 12.0f;
                        PushRoundedRectangle(ctx, ghostX, ghostY, ghostW, ghostH,
                            4.0f * uiTextScale, 0xCC3399FFu, uiRes);
                        pushTextClipped(ghostX + ghostPadX,
                            textBaselineY(ghostY, ghostH, uiTextScale), ghostLabel,
                            ghostTextWidth + 1.0f, 0xFFFFFFFFu, uiTextScale);
                    }
                }
            }

            for (const DataTreeView::Row& row : treeRows) {
                const bool rowToggleHovered = toggleHovered && row.objectId == hoveredToggleObjectId;
                const bool rowBranchHovered = branchHovered && row.objectId == hoveredBranchObjectId;
                const bool rowActive = row.isActiveBranch || row.isHighlighted;
                const uint32_t labelColor = rowActive
                    ? dataTreeActiveColor
                    : (rowBranchHovered ? dataTreeHoverColor : dataTreeTextColor);
                const uint32_t toggleColor = rowActive
                    ? dataTreeActiveColor
                    : (rowToggleHovered ? dataTreeHoverColor : dataTreeTextColor);
                const float baselineY = textBaselineY(row.y, row.height, uiTextScale);

                if (row.hasToggle) {
                    const char32_t toggleText[2] = { row.isExpanded ? U'-' : U'+', U'\0' };
                    pushTextClipped(row.toggleX, baselineY, toggleText, row.toggleWidth,
                        toggleColor, uiTextScale);
                }

                pushTextClipped(row.textX, baselineY, row.label.c_str(), row.textMaxWidth,
                    labelColor, uiTextScale, rowActive);
            }
        }

        /* Composed-container chips (10M plan Step 6). When the active Scene3D SubTab shows more than
        its home container, a strip at the top-centre of the scene names each composed Scene3D; the
        home has no close control, every additional one carries an 'x' that drops it from the set.
        Drawn independent of the data tree so it survives hiding the tree. Names are resolved under
        storageObjectsMutex, the same locked read the tree build uses. */
        if (activeInternalSubTabType == VishwakarmaStorage::ObjectType::Scene3D &&
            activeInternalSubTabMemoryId != 0 && tab.storageObjectsMutex) {
            struct ComposedChip { uint64_t id; std::u32string label; bool isHome; };
            std::vector<ComposedChip> chips;
            {
                std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
                const int slot = FindPublishedSubTabSlot(tab, activeInternalSubTabMemoryId);
                if (slot >= 0 && tab.subTabs[slot].containers.count > 1) {
                    const InternalSubTab& subTab = tab.subTabs[slot];
                    for (uint8_t i = 0; i < subTab.containers.count; ++i) {
                        ComposedChip chip;
                        chip.id = subTab.containers.ids[i];
                        chip.isHome = (chip.id == subTab.containerMemoryId);
                        if (chip.isHome) {
                            chip.label = DataTreeView::AsciiToDisplayText(subTab.title.c_str());
                        } else {
                            if (ResolvedObject obj = FindLogicalObject(tab, chip.id)) {
                                chip.label = BuildTreeNodeLabel(obj.objectType, obj.object,
                                    chip.id);
                            }
                            if (chip.label.empty()) chip.label = U"Scene3D";
                        }
                        chips.push_back(std::move(chip));
                    }
                }
            }

            if (!chips.empty()) {
                const float chipH = 22.0f * uiTextScale;
                const float chipPadX = 8.0f * uiTextScale;
                const float chipGap = 4.0f * uiTextScale;
                const float closeW = chipH; // Square close hit area on composed chips.
                std::vector<float> chipW(chips.size());
                float totalW = 0.0f;
                for (size_t i = 0; i < chips.size(); ++i) {
                    const float textW = MeasureUIStringWidth(chips[i].label.c_str(), uiTextScale);
                    chipW[i] = textW + chipPadX * 2.0f + (chips[i].isHome ? 0.0f : closeW);
                    totalW += chipW[i] + (i > 0 ? chipGap : 0.0f);
                }
                float chipX = std::round((W - totalW) * 0.5f);
                const float chipY = static_cast<float>(topUITotalHeightPx) + 6.0f;
                for (size_t i = 0; i < chips.size(); ++i) {
                    const uint32_t bg = chips[i].isHome ? 0xCC444444u : 0xCC2E6DA8u;
                    PushRoundedRectangle(ctx, chipX, chipY, chipW[i], chipH, 4.0f * uiTextScale,
                        bg, uiRes);
                    pushTextClipped(chipX + chipPadX, textBaselineY(chipY, chipH, uiTextScale),
                        chips[i].label.c_str(),
                        chipW[i] - chipPadX * 2.0f - (chips[i].isHome ? 0.0f : closeW),
                        0xFFFFFFFFu, uiTextScale);
                    if (!chips[i].isHome) {
                        const float closeX = chipX + chipW[i] - closeW;
                        const bool closeHovered = input.mouseX >= closeX &&
                            input.mouseX < closeX + closeW && input.mouseY >= chipY &&
                            input.mouseY < chipY + chipH;
                        const char32_t closeText[2] = { U'x', U'\0' };
                        const float closeTextW = MeasureUIStringWidth(closeText, uiTextScale);
                        // Hover affordance matching the sub-tab close button: a rounded background
                        // behind the glyph so the 'x' clearly reads as a removable control. A
                        // brighter grey at rest (vs the sub-tab band's dull grey) keeps it legible
                        // against the blue composed-chip fill so removal is discoverable.
                        if (closeHovered) {
                            const float closeInset = 2.0f * uiTextScale;
                            PushRoundedRectangle(ctx, closeX + closeInset, chipY + closeInset,
                                closeW - 2.0f * closeInset, chipH - 2.0f * closeInset,
                                3.0f * uiTextScale, 0xFF444444u, uiRes);
                        }
                        pushTextClipped(closeX + (closeW - closeTextW) * 0.5f,
                            textBaselineY(chipY, chipH, uiTextScale), closeText, closeTextW + 1.0f,
                            closeHovered ? 0xFFFFFFFFu : 0xFFCCCCCCu, uiTextScale);
                        if (closeHovered && input.leftButtonPressedThisFrame) {
                            PushUIAction(InternalSubTabs::kRemoveContainerFromViewUIAction,
                                static_cast<uint32_t>(activeTabIndex), chips[i].id);
                        }
                    }
                    chipX += chipW[i] + chipGap;
                }
            }
        }
    }

    // ---- Right icon bar + object properties pane (website/content/software/propertiesPane.md) ----
    // Not drawn on the Application Tab: it holds no geometry, so there is nothing to inspect and the
    // bar would be a dead strip - one that sits exactly on top of the Stats view's scrollbar and
    // swallows the wheel meant for it.
    if (!(activeTabIndex >= 0 && ApplicationTab::IsApplicationTab(static_cast<uint64_t>(activeTabIndex)))) {
        const float rightIconBarWidthPx = std::round(UI_RIGHT_ICONBAR_WIDTH_MM * pixelsPerMMx);
        const float rightPaneWidthPx = std::round(UI_RIGHT_PANE_WIDTH_MM * pixelsPerMMx);
        const float overlayTop = topUITotalHeightPx;
        const float overlayHeight = std::max(0.0f, contentBottomPx - overlayTop);
        const float iconBarX = W - rightIconBarWidthPx;

        // Icon bar background + left separator.
        pushRect(iconBarX, overlayTop, rightIconBarWidthPx, overlayHeight, uiActiveColors.actionGroupBackground);
        pushRect(iconBarX, overlayTop, 1.0f, overlayHeight, uiActiveColors.actionGroupSeperator);

        // Properties toggle button (square, at the top of the bar). Toggles UI-only state directly.
        const float btnSize = rightIconBarWidthPx;
        const bool btnHovered = input.mouseX >= iconBarX && input.mouseX < iconBarX + btnSize &&
            input.mouseY >= overlayTop && input.mouseY < overlayTop + btnSize;
        uint32_t btnColor = window.rightPaneOpen ? dataTreeActiveColor : uiActiveColors.actionGroupBackground;
        if (btnHovered) btnColor = uiActiveColors.actionGroupHoverBackground;
        pushRect(iconBarX, overlayTop, btnSize, btnSize, btnColor);
        const float iconInset = std::max(1.0f, std::round(1.0f * pixelsPerMMx));
        PushIcon(ctx, iconBarX + iconInset, overlayTop + iconInset, btnSize - 2.0f * iconInset,
            btnSize - 2.0f * iconInset, UIIconForCommand(Commands::PROPERTIES_PANE), 0xFF333333u, uiRes);
        if (btnHovered && input.leftButtonPressedThisFrame) {
            window.rightPaneOpen = !window.rightPaneOpen;
            window.assetInsertPaneOpen = false; // The panes share the right-side slot.
            window.toolSettingsPaneOpen = false;
            ImprovementData::RecordRibbonAction(static_cast<uint32_t>(Commands::PROPERTIES_PANE));
        }

        UITextEditState& edit = window.textEditState;
        float paneWidthPx = 0.0f;

        // Edge-triggered Tool Settings pane (fixes the same-frame auto-close race when switching
        // into Fillet/Chamfer/Array/Hatch/Nurbs/Grid2D/RevCloud/Paragraph/Table from the ribbon).
        uint8_t curToolSettingsMode = 0;
        if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS && allTabs[activeTabIndex].cad2d) {
            TabCad2DStorage& ts = *allTabs[activeTabIndex].cad2d;
            if (ts.filletMode.load(std::memory_order_acquire)) curToolSettingsMode = 1;
            else if (ts.chamferMode.load(std::memory_order_acquire)) curToolSettingsMode = 2;
            else if (ts.arrayMode.load(std::memory_order_acquire)) curToolSettingsMode = 3;
            else if (ts.hatchCreationMode.load(std::memory_order_acquire)) curToolSettingsMode = 4;
            else if (ts.nurbsCreationMode.load(std::memory_order_acquire)) curToolSettingsMode = 5;
            else if (ts.grid2DCreationMode.load(std::memory_order_acquire)) curToolSettingsMode = 6;
            else if (ts.revCloudCreationMode.load(std::memory_order_acquire)) curToolSettingsMode = 7;
            else if (ts.paragraphCreationMode.load(std::memory_order_acquire)) curToolSettingsMode = 8;
            else if (ts.tableCreationMode.load(std::memory_order_acquire)) curToolSettingsMode = 9;
        }
        if (curToolSettingsMode != window.lastToolSettingsMode) {
            window.lastToolSettingsMode = curToolSettingsMode;
            if (curToolSettingsMode != 0) {
                window.toolSettingsPaneOpen = true;
                window.rightPaneOpen = false;
                window.assetInsertPaneOpen = false;
            } else {
                window.toolSettingsPaneOpen = false;
            }
            if (edit.focusedFieldKey >= 0xF1000001ULL && edit.focusedFieldKey <= 0xF10000FFULL) {
                edit.focusedFieldKey = 0;
            }
        }

        if (window.toolSettingsPaneOpen && curToolSettingsMode != 0 &&
            activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS && allTabs[activeTabIndex].cad2d) {
            TabCad2DStorage& cad2d = *allTabs[activeTabIndex].cad2d;
            paneWidthPx = rightPaneWidthPx;
            const float paneX = W - rightIconBarWidthPx - rightPaneWidthPx;
            pushRect(paneX, overlayTop, rightPaneWidthPx, overlayHeight, uiActiveColors.actionGroupBackground);
            pushRect(paneX, overlayTop, 1.0f, overlayHeight, uiActiveColors.actionGroupSeperator);

            const float pad = std::round(2.0f * pixelsPerMMx);
            const float rowH = buttonHeightPx;
            const float rowGap = std::max(1.0f, std::round(0.8f * pixelsPerMMy));
            float rowY = overlayTop + pad;

            static constexpr const char32_t* kToolTitles[10] = {
                U"", U"Fillet Settings", U"Chamfer Settings", U"Array Settings",
                U"Hatch Settings", U"NURBS Settings", U"Grid 2D Settings",
                U"RevCloud Settings", U"Paragraph Settings", U"Table Settings"
            };
            pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale),
                kToolTitles[curToolSettingsMode], rightPaneWidthPx - 2.0f * pad,
                uiActiveColors.actionText, uiTextScale);
            rowY += rowH + rowGap;

            auto drawNumericSetting = [&](const char32_t* label, uint64_t fieldKey,
                std::atomic<double>& target, bool allowNegative = false,
                std::atomic<bool>* dirtyFlag = nullptr) {
                const float labelW = rightPaneWidthPx * 0.48f;
                const float fieldX = paneX + pad + labelW;
                const float fieldW = std::max(20.0f, rightPaneWidthPx - 2.0f * pad - labelW);
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale * 0.9f),
                    label, labelW - 2.0f, uiActiveColors.actionText, uiTextScale * 0.9f);

                const bool focused = (edit.focusedFieldKey == fieldKey);
                const bool hovered = input.mouseX >= fieldX && input.mouseX < fieldX + fieldW &&
                                     input.mouseY >= rowY && input.mouseY < rowY + rowH;
                if (input.leftButtonPressedThisFrame) {
                    if (hovered && !focused) {
                        edit.focusedFieldKey = fieldKey;
                        edit.editingSelectionSig = 0;
                        char buf[32]{};
                        auto res = std::to_chars(buf, buf + 31, target.load(std::memory_order_acquire));
                        *res.ptr = '\0';
                        edit.length = 0;
                        for (const char* p = buf; *p && edit.length < 127; ++p) {
                            edit.buffer[edit.length++] = static_cast<char32_t>(*p);
                        }
                        edit.caret = edit.length;
                    } else if (!hovered && focused) {
                        edit.focusedFieldKey = 0;
                    }
                }

                bool applyNow = false;
                if (edit.focusedFieldKey == fieldKey) {
                    for (uint8_t i = 0; i < input.textInputCount; ++i) {
                        const char32_t ch = input.textInputThisFrame[i];
                        if (ch == U'\b') {
                            if (edit.caret > 0) {
                                for (uint8_t k = edit.caret - 1; k + 1 < edit.length; ++k) edit.buffer[k] = edit.buffer[k + 1];
                                --edit.length; --edit.caret; applyNow = true;
                            }
                        } else if (ch == U'\r' || ch == U'\n') {
                            applyNow = true; edit.focusedFieldKey = 0;
                        } else if (ch == 27u) {
                            edit.focusedFieldKey = 0;
                        } else if (((ch >= U'0' && ch <= U'9') || ch == U'.' || (allowNegative && ch == U'-')) && edit.length < 30) {
                            edit.buffer[edit.length++] = ch;
                            edit.caret = edit.length;
                            applyNow = true;
                        }
                    }
                }
                if (applyNow) {
                    char ascii[36]{};
                    for (uint8_t k = 0; k < edit.length && k < 35; ++k) ascii[k] = static_cast<char>(edit.buffer[k]);
                    char* endPtr = nullptr;
                    const double val = std::strtod(ascii, &endPtr);
                    if (endPtr != ascii && std::isfinite(val) && (allowNegative || val >= 0.0)) {
                        target.store(val, std::memory_order_release);
                        if (dirtyFlag) dirtyFlag->store(true, std::memory_order_release);
                    }
                }

                pushRect(fieldX, rowY, fieldW, rowH, focused ? 0xFFFFFFFFu : 0xFFF5F5F5u);
                pushRect(fieldX, rowY, fieldW, 1.0f, focused ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionGroupSeperator);
                pushRect(fieldX, rowY + rowH - 1.0f, fieldW, 1.0f, focused ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionGroupSeperator);
                if (focused) {
                    std::u32string txt(edit.buffer, edit.buffer + edit.length);
                    pushTextClipped(fieldX + 3.0f, textBaselineY(rowY, rowH, uiTextScale * 0.9f),
                        txt.c_str(), fieldW - 6.0f, uiActiveColors.actionText, uiTextScale * 0.9f);
                } else {
                    char buf[32]{};
                    auto res = std::to_chars(buf, buf + 31, target.load(std::memory_order_acquire));
                    *res.ptr = '\0';
                    std::u32string txt = DataTreeView::AsciiToDisplayText(buf);
                    pushTextClipped(fieldX + 3.0f, textBaselineY(rowY, rowH, uiTextScale * 0.9f),
                        txt.c_str(), fieldW - 6.0f, uiActiveColors.actionText, uiTextScale * 0.9f);
                }
                rowY += rowH + rowGap;
            };

            auto drawIntSetting = [&](const char32_t* label, uint64_t fieldKey,
                std::atomic<uint32_t>& target, uint32_t minV, uint32_t maxV,
                std::atomic<bool>* dirtyFlag = nullptr) {
                const float labelW = rightPaneWidthPx * 0.48f;
                const float fieldX = paneX + pad + labelW;
                const float fieldW = std::max(20.0f, rightPaneWidthPx - 2.0f * pad - labelW);
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale * 0.9f),
                    label, labelW - 2.0f, uiActiveColors.actionText, uiTextScale * 0.9f);

                const bool focused = (edit.focusedFieldKey == fieldKey);
                const bool hovered = input.mouseX >= fieldX && input.mouseX < fieldX + fieldW &&
                                     input.mouseY >= rowY && input.mouseY < rowY + rowH;
                if (input.leftButtonPressedThisFrame) {
                    if (hovered && !focused) {
                        edit.focusedFieldKey = fieldKey;
                        edit.editingSelectionSig = 0;
                        char buf[16]{};
                        std::snprintf(buf, sizeof(buf), "%u", target.load(std::memory_order_acquire));
                        edit.length = 0;
                        for (const char* p = buf; *p && edit.length < 15; ++p) edit.buffer[edit.length++] = static_cast<char32_t>(*p);
                        edit.caret = edit.length;
                    } else if (!hovered && focused) {
                        edit.focusedFieldKey = 0;
                    }
                }
                bool applyNow = false;
                if (edit.focusedFieldKey == fieldKey) {
                    for (uint8_t i = 0; i < input.textInputCount; ++i) {
                        const char32_t ch = input.textInputThisFrame[i];
                        if (ch == U'\b') {
                            if (edit.caret > 0) { --edit.length; --edit.caret; applyNow = true; }
                        } else if (ch == U'\r' || ch == U'\n') {
                            applyNow = true; edit.focusedFieldKey = 0;
                        } else if (ch == 27u) {
                            edit.focusedFieldKey = 0;
                        } else if (ch >= U'0' && ch <= U'9' && edit.length < 10) {
                            edit.buffer[edit.length++] = ch; edit.caret = edit.length; applyNow = true;
                        }
                    }
                }
                if (applyNow) {
                    char ascii[16]{};
                    for (uint8_t k = 0; k < edit.length && k < 15; ++k) ascii[k] = static_cast<char>(edit.buffer[k]);
                    char* endPtr = nullptr;
                    const unsigned long v = std::strtoul(ascii, &endPtr, 10);
                    if (endPtr != ascii) {
                        target.store(std::clamp(static_cast<uint32_t>(v), minV, maxV), std::memory_order_release);
                        if (dirtyFlag) dirtyFlag->store(true, std::memory_order_release);
                    }
                }
                pushRect(fieldX, rowY, fieldW, rowH, focused ? 0xFFFFFFFFu : 0xFFF5F5F5u);
                pushRect(fieldX, rowY, fieldW, 1.0f, focused ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionGroupSeperator);
                pushRect(fieldX, rowY + rowH - 1.0f, fieldW, 1.0f, focused ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionGroupSeperator);
                if (focused) {
                    std::u32string txt(edit.buffer, edit.buffer + edit.length);
                    pushTextClipped(fieldX + 3.0f, textBaselineY(rowY, rowH, uiTextScale * 0.9f),
                        txt.c_str(), fieldW - 6.0f, uiActiveColors.actionText, uiTextScale * 0.9f);
                } else {
                    char buf[16]{};
                    std::snprintf(buf, sizeof(buf), "%u", target.load(std::memory_order_acquire));
                    std::u32string txt = DataTreeView::AsciiToDisplayText(buf);
                    pushTextClipped(fieldX + 3.0f, textBaselineY(rowY, rowH, uiTextScale * 0.9f),
                        txt.c_str(), fieldW - 6.0f, uiActiveColors.actionText, uiTextScale * 0.9f);
                }
                rowY += rowH + rowGap;
            };

            auto drawStringSetting = [&](const char32_t* label, uint64_t fieldKey, std::string& target) {
                const float labelW = rightPaneWidthPx * 0.44f;
                const float fieldX = paneX + pad + labelW;
                const float fieldW = std::max(20.0f, rightPaneWidthPx - 2.0f * pad - labelW);
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale * 0.9f),
                    label, labelW - 2.0f, uiActiveColors.actionText, uiTextScale * 0.9f);

                const bool focused = (edit.focusedFieldKey == fieldKey);
                const bool hovered = input.mouseX >= fieldX && input.mouseX < fieldX + fieldW &&
                                     input.mouseY >= rowY && input.mouseY < rowY + rowH;
                if (input.leftButtonPressedThisFrame) {
                    if (hovered && !focused) {
                        edit.focusedFieldKey = fieldKey;
                        edit.editingSelectionSig = 0;
                        std::string cur;
                        { std::lock_guard<std::mutex> lk(cad2d.toolDraftMutex); cur = target; }
                        edit.length = 0;
                        for (unsigned char c : cur) {
                            if (edit.length >= 120) break;
                            edit.buffer[edit.length++] = static_cast<char32_t>(c);
                        }
                        edit.caret = edit.length;
                    } else if (!hovered && focused) {
                        edit.focusedFieldKey = 0;
                    }
                }
                bool applyNow = false;
                if (edit.focusedFieldKey == fieldKey) {
                    for (uint8_t i = 0; i < input.textInputCount; ++i) {
                        const char32_t ch = input.textInputThisFrame[i];
                        if (ch == U'\b') {
                            if (edit.caret > 0) { --edit.length; --edit.caret; applyNow = true; }
                        } else if (ch == U'\r' || ch == U'\n') {
                            applyNow = true; edit.focusedFieldKey = 0;
                        } else if (ch == 27u) {
                            edit.focusedFieldKey = 0;
                        } else if (ch >= 32u && ch <= 126u && edit.length < 120) {
                            edit.buffer[edit.length++] = ch; edit.caret = edit.length; applyNow = true;
                        }
                    }
                }
                if (applyNow) {
                    std::string out;
                    out.reserve(edit.length);
                    for (uint8_t k = 0; k < edit.length; ++k) out.push_back(static_cast<char>(edit.buffer[k]));
                    std::lock_guard<std::mutex> lk(cad2d.toolDraftMutex);
                    target = std::move(out);
                }
                pushRect(fieldX, rowY, fieldW, rowH, focused ? 0xFFFFFFFFu : 0xFFF5F5F5u);
                pushRect(fieldX, rowY, fieldW, 1.0f, focused ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionGroupSeperator);
                pushRect(fieldX, rowY + rowH - 1.0f, fieldW, 1.0f, focused ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionGroupSeperator);
                if (focused) {
                    std::u32string txt(edit.buffer, edit.buffer + edit.length);
                    pushTextClipped(fieldX + 3.0f, textBaselineY(rowY, rowH, uiTextScale * 0.85f),
                        txt.c_str(), fieldW - 6.0f, uiActiveColors.actionText, uiTextScale * 0.85f);
                } else {
                    std::string cur;
                    { std::lock_guard<std::mutex> lk(cad2d.toolDraftMutex); cur = target; }
                    std::u32string txt = DataTreeView::AsciiToDisplayText(cur.c_str());
                    pushTextClipped(fieldX + 3.0f, textBaselineY(rowY, rowH, uiTextScale * 0.85f),
                        txt.c_str(), fieldW - 6.0f, uiActiveColors.actionText, uiTextScale * 0.85f);
                }
                rowY += rowH + rowGap;
            };

            auto drawPaneButton = [&](float bx, float bw, const char32_t* lbl, bool activeHighlight) -> bool {
                const bool hov = input.mouseX >= bx && input.mouseX < bx + bw &&
                                 input.mouseY >= rowY && input.mouseY < rowY + rowH;
                const uint32_t bg = activeHighlight ? uiActiveColors.actionLatchedPillBackground
                    : (hov ? uiActiveColors.internalTabHover : 0xFFF0F2F0u);
                const uint32_t bd = activeHighlight ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionGroupSeperator;
                pushRect(bx, rowY, bw, rowH, bg);
                pushRect(bx, rowY, bw, 1.0f, bd);
                pushRect(bx, rowY + rowH - 1.0f, bw, 1.0f, bd);
                pushRect(bx, rowY, 1.0f, rowH, bd);
                pushRect(bx + bw - 1.0f, rowY, 1.0f, rowH, bd);
                pushTextClipped(bx + 4.0f, textBaselineY(rowY, rowH, uiTextScale * 0.88f),
                    lbl, bw - 8.0f, uiActiveColors.actionText, uiTextScale * 0.88f);
                return hov && input.leftButtonPressedThisFrame;
            };

            const float fullW = rightPaneWidthPx - 2.0f * pad;
            const float halfW = (fullW - 4.0f) * 0.5f;

            if (curToolSettingsMode == 1) {
                drawNumericSetting(U"Radius (CU)", 0xF1000001ULL, cad2d.filletRadiusCU);
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale * 0.8f),
                    U"0 = sharp corner join", fullW, 0xFF666666u, uiTextScale * 0.8f);
            } else if (curToolSettingsMode == 2) {
                drawNumericSetting(U"Dist 1 (CU)", 0xF1000002ULL, cad2d.chamferDist1CU);
                drawNumericSetting(U"Dist 2 (CU)", 0xF1000003ULL, cad2d.chamferDist2CU);
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale * 0.8f),
                    U"0 = sharp corner join", fullW, 0xFF666666u, uiTextScale * 0.8f);
            } else if (curToolSettingsMode == 3) {
                const uint32_t kind = cad2d.arrayKind.load(std::memory_order_acquire);
                if (drawPaneButton(paneX + pad, halfW, U"Rectangular", kind == 0)) {
                    cad2d.arrayKind.store(0, std::memory_order_release);
                    cad2d.arrayPreviewDirty.store(true, std::memory_order_release);
                }
                if (drawPaneButton(paneX + pad + halfW + 4.0f, halfW, U"Polar", kind == 1)) {
                    cad2d.arrayKind.store(1, std::memory_order_release);
                    cad2d.arrayPreviewDirty.store(true, std::memory_order_release);
                }
                rowY += rowH + rowGap;
                if (kind == 0) {
                    drawIntSetting(U"Rows", 0xF1000010ULL, cad2d.arrayRows, 1, 200, &cad2d.arrayPreviewDirty);
                    drawIntSetting(U"Cols", 0xF1000011ULL, cad2d.arrayCols, 1, 200, &cad2d.arrayPreviewDirty);
                    drawNumericSetting(U"Spacing X", 0xF1000012ULL, cad2d.arraySpacingXCU, true, &cad2d.arrayPreviewDirty);
                    drawNumericSetting(U"Spacing Y", 0xF1000013ULL, cad2d.arraySpacingYCU, true, &cad2d.arrayPreviewDirty);
                    drawNumericSetting(U"Angle (deg)", 0xF1000014ULL, cad2d.arrayAngleDeg, true, &cad2d.arrayPreviewDirty);
                } else {
                    drawIntSetting(U"Count", 0xF1000015ULL, cad2d.arrayPolarCount, 1, 360, &cad2d.arrayPreviewDirty);
                    const bool useStep = cad2d.arrayPolarUseStepAngle.load(std::memory_order_acquire);
                    if (drawPaneButton(paneX + pad, fullW, useStep ? U"Mode: Step Angle" : U"Mode: Total Angle", false)) {
                        cad2d.arrayPolarUseStepAngle.store(!useStep, std::memory_order_release);
                        cad2d.arrayPreviewDirty.store(true, std::memory_order_release);
                    }
                    rowY += rowH + rowGap;
                    if (useStep) drawNumericSetting(U"Step (deg)", 0xF1000016ULL, cad2d.arrayPolarStepAngleDeg, true, &cad2d.arrayPreviewDirty);
                    else drawNumericSetting(U"Total (deg)", 0xF1000017ULL, cad2d.arrayPolarTotalAngleDeg, true, &cad2d.arrayPreviewDirty);
                    const bool rotItems = cad2d.arrayPolarRotateItems.load(std::memory_order_acquire);
                    if (drawPaneButton(paneX + pad, fullW, rotItems ? U"Rotate Items: ON" : U"Rotate Items: OFF", rotItems)) {
                        cad2d.arrayPolarRotateItems.store(!rotItems, std::memory_order_release);
                        cad2d.arrayPreviewDirty.store(true, std::memory_order_release);
                    }
                    rowY += rowH + rowGap;
                    drawNumericSetting(U"Center X", 0xF1000018ULL, cad2d.arrayPolarCenterXCU, true, &cad2d.arrayPreviewDirty);
                    drawNumericSetting(U"Center Y", 0xF1000019ULL, cad2d.arrayPolarCenterYCU, true, &cad2d.arrayPreviewDirty);
                    if (drawPaneButton(paneX + pad, fullW, U"Pick Center on Canvas", !cad2d.arrayPolarHasCenter.load(std::memory_order_acquire))) {
                        cad2d.arrayPolarHasCenter.store(false, std::memory_order_release);
                    }
                    rowY += rowH + rowGap;
                }
                if (drawPaneButton(paneX + pad, halfW, U"Apply", true)) {
                    PushUIAction(kCommitArray2DUIAction);
                }
                if (drawPaneButton(paneX + pad + halfW + 4.0f, halfW, U"Cancel", false)) {
                    PushUIAction(kCancelArray2DUIAction);
                }
                rowY += rowH + rowGap;
            } else if (curToolSettingsMode == 4) {
                const uint32_t hm = cad2d.hatchInputMode.load(std::memory_order_acquire);
                if (drawPaneButton(paneX + pad, halfW, U"Select Loop", hm == 0)) {
                    cad2d.hatchInputMode.store(0, std::memory_order_release);
                }
                if (drawPaneButton(paneX + pad + halfW + 4.0f, halfW, U"Pick Point", hm == 1)) {
                    cad2d.hatchInputMode.store(1, std::memory_order_release);
                }
                rowY += rowH + rowGap;
                static constexpr const char32_t* kPatNames[8] = {
                    U"Pattern: Solid", U"Pattern: ANSI31", U"Pattern: ANSI32", U"Pattern: Cross",
                    U"Pattern: DiagCross", U"Pattern: Horizontal", U"Pattern: Vertical", U"Pattern: Dots"
                };
                const uint32_t pat = cad2d.hatchPattern.load(std::memory_order_acquire) % 8u;
                if (drawPaneButton(paneX + pad, fullW, kPatNames[pat], false)) {
                    cad2d.hatchPattern.store((pat + 1u) % 8u, std::memory_order_release);
                    cad2d.hatchPreviewDirty.store(true, std::memory_order_release);
                }
                rowY += rowH + rowGap;
                drawNumericSetting(U"Scale", 0xF1000020ULL, cad2d.hatchScale, false, &cad2d.hatchPreviewDirty);
                drawNumericSetting(U"Angle (deg)", 0xF1000021ULL, cad2d.hatchAngleDeg, true, &cad2d.hatchPreviewDirty);
                drawNumericSetting(U"Opacity (%)", 0xF1000022ULL, cad2d.hatchOpacityPct, false, &cad2d.hatchPreviewDirty);
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale * 0.78f),
                    hm == 0 ? U"Click closed shapes; Enter finishes" : U"Click inside enclosed region",
                    fullW, 0xFF666666u, uiTextScale * 0.78f);
            } else if (curToolSettingsMode == 5) {
                const uint32_t nm = cad2d.nurbsMethod.load(std::memory_order_acquire);
                if (drawPaneButton(paneX + pad, halfW, U"Control Verts", nm == 0)) {
                    cad2d.nurbsMethod.store(0, std::memory_order_release);
                }
                if (drawPaneButton(paneX + pad + halfW + 4.0f, halfW, U"Fit Points", nm == 1)) {
                    cad2d.nurbsMethod.store(1, std::memory_order_release);
                }
                rowY += rowH + rowGap;
                drawIntSetting(U"Degree (1-5)", 0xF1000030ULL, cad2d.nurbsDegree, 1, 5);
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale * 0.78f),
                    U"Enter/RMB: open | C: closed", fullW, 0xFF666666u, uiTextScale * 0.78f);
            } else if (curToolSettingsMode == 6) {
                drawStringSetting(U"X Spacings", 0xF1000040ULL, cad2d.grid2DXSpacingsDraft);
                drawStringSetting(U"Y Spacings", 0xF1000041ULL, cad2d.grid2DYSpacingsDraft);
                drawStringSetting(U"X Labels", 0xF1000042ULL, cad2d.grid2DXLabelsDraft);
                drawStringSetting(U"Y Labels", 0xF1000043ULL, cad2d.grid2DYLabelsDraft);
                drawNumericSetting(U"Bubble Rad.", 0xF1000044ULL, cad2d.grid2DBubbleRadiusCU);
                drawNumericSetting(U"Extension", 0xF1000045ULL, cad2d.grid2DExtensionCU);
                drawNumericSetting(U"Text Height", 0xF1000046ULL, cad2d.grid2DTextHeightCU);
                const uint32_t bs = cad2d.grid2DBubbleSides.load(std::memory_order_acquire);
                const char32_t* bsLbl = (bs == 0x0Fu) ? U"Bubbles: All 4" : ((bs == 0x05u) ? U"Bubbles: Bot+Left" : U"Bubbles: Top+Right");
                if (drawPaneButton(paneX + pad, fullW, bsLbl, false)) {
                    const uint32_t nextBs = (bs == 0x0Fu) ? 0x05u : ((bs == 0x05u) ? 0x0Au : 0x0Fu);
                    cad2d.grid2DBubbleSides.store(nextBs, std::memory_order_release);
                }
            } else if (curToolSettingsMode == 7) {
                const uint32_t rm = cad2d.revCloudInputMode.load(std::memory_order_acquire);
                const float thirdW = (fullW - 6.0f) / 3.0f;
                if (drawPaneButton(paneX + pad, thirdW, U"Rect", rm == 0)) cad2d.revCloudInputMode.store(0, std::memory_order_release);
                if (drawPaneButton(paneX + pad + thirdW + 3.0f, thirdW, U"Poly", rm == 1)) cad2d.revCloudInputMode.store(1, std::memory_order_release);
                if (drawPaneButton(paneX + pad + (thirdW + 3.0f) * 2.0f, thirdW, U"Free", rm == 2)) cad2d.revCloudInputMode.store(2, std::memory_order_release);
                rowY += rowH + rowGap;
                drawNumericSetting(U"Arc Length", 0xF1000050ULL, cad2d.revCloudArcLengthCU);
                const bool inv = cad2d.revCloudInvertBulge.load(std::memory_order_acquire);
                if (drawPaneButton(paneX + pad, halfW, inv ? U"Invert: ON" : U"Invert: OFF", inv)) {
                    cad2d.revCloudInvertBulge.store(!inv, std::memory_order_release);
                }
                const bool cl = cad2d.revCloudClosed.load(std::memory_order_acquire);
                if (drawPaneButton(paneX + pad + halfW + 4.0f, halfW, cl ? U"Closed: ON" : U"Closed: OFF", cl)) {
                    cad2d.revCloudClosed.store(!cl, std::memory_order_release);
                }
            } else if (curToolSettingsMode == 8) {
                drawNumericSetting(U"Text Height", 0xF1000060ULL, cad2d.paragraphTextHeightCU);
                drawNumericSetting(U"Box Width", 0xF1000061ULL, cad2d.paragraphBoxWidthCU);
                drawNumericSetting(U"Line Space", 0xF1000062ULL, cad2d.paragraphLineSpacing);
                const bool sb = cad2d.paragraphShowBorder.load(std::memory_order_acquire);
                if (drawPaneButton(paneX + pad, fullW, sb ? U"Show Border: ON" : U"Show Border: OFF", sb)) {
                    cad2d.paragraphShowBorder.store(!sb, std::memory_order_release);
                }
                rowY += rowH + rowGap;
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale * 0.78f),
                    U"2 clicks: anchor+width; Ctrl+Enter", fullW, 0xFF666666u, uiTextScale * 0.78f);
            } else if (curToolSettingsMode == 9) {
                drawIntSetting(U"Rows", 0xF1000070ULL, cad2d.tableRows, 1, 200);
                drawIntSetting(U"Cols", 0xF1000071ULL, cad2d.tableCols, 1, 64);
                drawNumericSetting(U"Col Width", 0xF1000072ULL, cad2d.tableColWidthCU);
                drawNumericSetting(U"Row Height", 0xF1000073ULL, cad2d.tableRowHeightCU);
                drawNumericSetting(U"Text Height", 0xF1000074ULL, cad2d.tableTextHeightCU);
                drawIntSetting(U"Header Rows", 0xF1000075ULL, cad2d.tableHeaderRows, 0, 10);
            }
        } else if (window.assetInsertPaneOpen) {
            edit.focusedFieldKey = 0; // No property edit while the Insert Asset pane is shown.
            paneWidthPx = rightPaneWidthPx;
            const float paneX = W - rightIconBarWidthPx - rightPaneWidthPx;
            pushRect(paneX, overlayTop, rightPaneWidthPx, overlayHeight, uiActiveColors.actionGroupBackground);
            pushRect(paneX, overlayTop, 1.0f, overlayHeight, uiActiveColors.actionGroupSeperator);

            const float pad = std::round(2.0f * pixelsPerMMx);
            const float rowH = buttonHeightPx;
            const float rowGap = std::max(1.0f, std::round(0.6f * pixelsPerMMy));
            float rowY = overlayTop + pad;

            pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale),
                LocalizedUIString(UITextID::INSERT_ASSET2D), rightPaneWidthPx - 2.0f * pad,
                uiActiveColors.actionText, uiTextScale);
            rowY += rowH + rowGap;

            // Snapshot the active tab's asset definitions: their numeric ids fill the dropdown.
            constexpr int kMaxAssetItems = 64;
            char itemText[kMaxAssetItems][12];
            const char* itemPtrs[kMaxAssetItems];
            uint64_t itemDefinitionIds[kMaxAssetItems];
            int itemCount = 0;
            uint64_t selectedDefinitionId = 0;
            TabCad2DStorage* cad2d = nullptr;
            DATASETTAB* activeTab = nullptr;
            if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS) {
                activeTab = &allTabs[activeTabIndex];
                cad2d = activeTab->cad2d.get();
            }
            if (activeTab && cad2d && activeTab->storageObjectsMutex) {
                selectedDefinitionId =
                    cad2d->assetInsertSelectedDefinitionId.load(std::memory_order_acquire);
                std::lock_guard<std::mutex> lock(*activeTab->storageObjectsMutex);
                for (const Cad2DAssetDefinitionRecordCPU* d : activeTab->assetDefinitions2D) {
                    if (!d || d->isDeleted) continue;
                    if (itemCount >= kMaxAssetItems) break;
                    auto res = std::to_chars(itemText[itemCount], itemText[itemCount] + 11, d->assetNumber);
                    *res.ptr = '\0';
                    itemPtrs[itemCount] = itemText[itemCount];
                    itemDefinitionIds[itemCount] = d->memoryID;
                    ++itemCount;
                }
            }

            if (itemCount == 0) {
                pushTextClipped(paneX + pad, textBaselineY(rowY, rowH, uiTextScale),
                    U"No assets defined yet.", rightPaneWidthPx - 2.0f * pad,
                    uiActiveColors.actionText, uiTextScale);
            } else {
                int selectedIndex = 0; // Defaults to the first definition when none is chosen.
                for (int i = 0; i < itemCount; ++i) {
                    if (itemDefinitionIds[i] == selectedDefinitionId) { selectedIndex = i; break; }
                }
                const int newIndex = BuildUIDropdown(ctx, uiRes, input, window.assetInsertDropdown,
                    paneX + pad, rowY, rightPaneWidthPx - 2.0f * pad, rowH, uiTextScale,
                    itemPtrs, itemCount, selectedIndex);
                if (cad2d && newIndex >= 0 && newIndex < itemCount) {
                    cad2d->assetInsertSelectedDefinitionId.store(itemDefinitionIds[newIndex],
                        std::memory_order_release);
                }
            }
        } else if (window.rightPaneOpen) {
            paneWidthPx = rightPaneWidthPx;
            const float paneX = W - rightIconBarWidthPx - rightPaneWidthPx;
            pushRect(paneX, overlayTop, rightPaneWidthPx, overlayHeight, uiActiveColors.actionGroupBackground);
            pushRect(paneX, overlayTop, 1.0f, overlayHeight, uiActiveColors.actionGroupSeperator);

            // T2 Snapshot Read: zero storageObjectsMutex locks on the render thread.
            PropertyPaneSnapshotChannel* channel = nullptr;
            if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS) {
                if (window.rightPaneCachedTabIndex != activeTabIndex) {
                    window.rightPaneCachedSnapshot = PropertyPaneSnapshot{};
                    window.rightPaneCachedTabIndex = activeTabIndex;
                    window.rightPaneLastSelectionSig = 0;
                    window.rightPaneScrollOffsetPx = 0.0f;
                    window.rightPaneExpandedEnumKey = 0;
                    edit.focusedFieldKey = 0;
                }
                channel = allTabs[activeTabIndex].propertyPane.get();
                if (channel) {
                    ReadPublishedPropertySnapshot(*channel, window.rightPaneCachedSnapshot);
                }
            } else {
                window.rightPaneCachedSnapshot = PropertyPaneSnapshot{};
            }

            const PropertyPaneSnapshot& snap = window.rightPaneCachedSnapshot;
            if (snap.selectionSignature != window.rightPaneLastSelectionSig) {
                window.rightPaneLastSelectionSig = snap.selectionSignature;
                window.rightPaneScrollOffsetPx = 0.0f;
                window.rightPaneExpandedEnumKey = 0;
                edit.focusedFieldKey = 0;
                window.rightPaneCollapsedTypesMask = 0;
                for (const PropertyPaneSectionSnapshot& sec : snap.sections) {
                    if (!sec.isCommonSection && sec.defaultCollapsed) {
                        const uint32_t bit = static_cast<uint32_t>(sec.scopeObjectType);
                        if (bit < 64u) window.rightPaneCollapsedTypesMask |= (1ULL << bit);
                    }
                }
            }
            if (edit.focusedFieldKey != 0 && edit.editingSelectionSig != snap.selectionSignature) {
                edit.focusedFieldKey = 0;
            }

            // Layout metrics: label ~24mm, value ~36mm, 2mm padding (4px reserved on right for scrollbar).
            const float pad = std::round(2.0f * pixelsPerMMx);
            const float scrollbarW = std::max(3.0f, std::round(0.8f * pixelsPerMMx));
            const float rowH = buttonHeightPx;
            const float rowGap = std::max(1.0f, std::round(0.6f * pixelsPerMMy));
            const float rowStride = rowH + rowGap;
            const float labelW = std::round(24.0f * pixelsPerMMx);
            const float fieldW = std::max(20.0f, rightPaneWidthPx - 2.0f * pad - labelW - scrollbarW - 2.0f);
            const float contentX = paneX + pad;
            const float fieldX = contentX + labelW;
            const float textPad = std::max(1.0f, std::round(0.5f * pixelsPerMMx));
            const float paneBottom = overlayTop + overlayHeight;

            auto asciiToU32 = [](const char* s, char32_t* out, size_t cap) {
                size_t i = 0;
                for (; s && s[i] && i + 1 < cap; ++i) out[i] = static_cast<char32_t>(static_cast<unsigned char>(s[i]));
                out[i] = 0;
            };
            auto utf8ToU32 = [](std::string_view sv, char32_t* out, size_t cap) -> uint8_t {
                size_t outIdx = 0;
                size_t i = 0;
                const size_t n = sv.size();
                while (i < n && outIdx + 1 < cap) {
                    const unsigned char b0 = static_cast<unsigned char>(sv[i]);
                    char32_t cp = 0;
                    if (b0 < 0x80) {
                        cp = b0; i += 1;
                    } else if ((b0 & 0xE0) == 0xC0 && i + 1 < n) {
                        cp = ((b0 & 0x1Fu) << 6) | (static_cast<unsigned char>(sv[i + 1]) & 0x3Fu);
                        i += 2;
                    } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n) {
                        cp = ((b0 & 0x0Fu) << 12) |
                             ((static_cast<unsigned char>(sv[i + 1]) & 0x3Fu) << 6) |
                             (static_cast<unsigned char>(sv[i + 2]) & 0x3Fu);
                        i += 3;
                    } else if ((b0 & 0xF8) == 0xF0 && i + 3 < n) {
                        cp = ((b0 & 0x07u) << 18) |
                             ((static_cast<unsigned char>(sv[i + 1]) & 0x3Fu) << 12) |
                             ((static_cast<unsigned char>(sv[i + 2]) & 0x3Fu) << 6) |
                             (static_cast<unsigned char>(sv[i + 3]) & 0x3Fu);
                        i += 4;
                    } else {
                        cp = U'?'; i += 1;
                    }
                    out[outIdx++] = cp;
                }
                out[outIdx] = 0;
                return static_cast<uint8_t>(outIdx);
            };
            auto u32ToUtf8 = [](const char32_t* src, uint8_t len, std::string& out) {
                out.clear();
                out.reserve(len);
                for (uint8_t i = 0; i < len; ++i) {
                    const uint32_t cp = static_cast<uint32_t>(src[i]);
                    if (cp < 0x80u) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800u) {
                        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    } else if (cp < 0x10000u) {
                        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    } else if (cp <= 0x10FFFFu) {
                        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
                        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    }
                }
            };
            auto measureU32 = [&](const char32_t* s, uint8_t len) {
                float w = 0.0f;
                for (uint8_t i = 0; i < len; ++i) {
                    auto it = glyphLookup.find(s[i]);
                    if (it != glyphLookup.end()) w += static_cast<float>(it->second.advanceX) * uiTextScale;
                }
                return w;
            };
            auto formatColorHex = [](uint32_t abgr, char* out) {
                static const char kHex[] = "0123456789ABCDEF";
                const uint32_t r = abgr & 0xFFu;
                const uint32_t g = (abgr >> 8) & 0xFFu;
                const uint32_t b = (abgr >> 16) & 0xFFu;
                out[0] = '#';
                out[1] = kHex[(r >> 4) & 0xFu]; out[2] = kHex[r & 0xFu];
                out[3] = kHex[(g >> 4) & 0xFu]; out[4] = kHex[g & 0xFu];
                out[5] = kHex[(b >> 4) & 0xFu]; out[6] = kHex[b & 0xFu];
                out[7] = '\0';
            };
            auto parseColorHex = [](std::string_view sv, uint32_t& outAbgr) -> bool {
                if (!sv.empty() && sv[0] == '#') sv.remove_prefix(1);
                if (sv.size() != 6) return false;
                auto hexVal = [](char c) -> int {
                    if (c >= '0' && c <= '9') return c - '0';
                    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                    return -1;
                };
                int d[6];
                for (int k = 0; k < 6; ++k) {
                    d[k] = hexVal(sv[k]);
                    if (d[k] < 0) return false;
                }
                const uint32_t r = static_cast<uint32_t>((d[0] << 4) | d[1]);
                const uint32_t g = static_cast<uint32_t>((d[2] << 4) | d[3]);
                const uint32_t b = static_cast<uint32_t>((d[4] << 4) | d[5]);
                outAbgr = 0xFF000000u | (b << 16) | (g << 8) | r;
                return true;
            };
            auto formatRowFullPrecision = [&](const PropertyPaneRowSnapshot& row, char* outAscii, size_t cap) {
                outAscii[0] = '\0';
                if (row.kind == PropertyFieldKind::Float) {
                    auto r = std::to_chars(outAscii, outAscii + cap - 1, static_cast<float>(row.numericValue));
                    *r.ptr = '\0';
                } else if (row.kind == PropertyFieldKind::Real) {
                    auto r = std::to_chars(outAscii, outAscii + cap - 1, row.numericValue);
                    *r.ptr = '\0';
                } else if (row.kind == PropertyFieldKind::Int) {
                    auto r = std::to_chars(outAscii, outAscii + cap - 1, static_cast<long long>(std::llround(row.numericValue)));
                    *r.ptr = '\0';
                } else if (row.kind == PropertyFieldKind::Uint) {
                    auto r = std::to_chars(outAscii, outAscii + cap - 1, static_cast<unsigned long long>(std::llround(std::max(0.0, row.numericValue))));
                    *r.ptr = '\0';
                } else if (row.kind == PropertyFieldKind::ColorABGR) {
                    if (cap >= 8) formatColorHex(static_cast<uint32_t>(row.numericValue), outAscii);
                } else if (row.kind == PropertyFieldKind::Bool) {
                    const char* s = (row.numericValue != 0.0) ? "True" : "False";
                    size_t k = 0; for (; s[k] && k + 1 < cap; ++k) outAscii[k] = s[k]; outAscii[k] = '\0';
                }
            };
            // Unfocused display: up to 3 decimal places for Float/Real (trailing zeros trimmed).
            auto formatRowCompactDisplay = [&](const PropertyPaneRowSnapshot& row, char* outAscii, size_t cap) {
                outAscii[0] = '\0';
                if (row.kind == PropertyFieldKind::Float || row.kind == PropertyFieldKind::Real) {
                    double v = (row.kind == PropertyFieldKind::Float)
                        ? static_cast<double>(static_cast<float>(row.numericValue))
                        : row.numericValue;
                    if (!std::isfinite(v)) {
                        formatRowFullPrecision(row, outAscii, cap);
                        return;
                    }
                    if (std::abs(v) < 0.0005) v = 0.0; // Avoid "-0" after 3-decimal rounding.
                    auto r = std::to_chars(outAscii, outAscii + cap - 1, v, std::chars_format::fixed, 3);
                    if (r.ec != std::errc()) {
                        formatRowFullPrecision(row, outAscii, cap);
                        return;
                    }
                    char* end = r.ptr;
                    *end = '\0';
                    // Trim trailing fractional zeros and bare decimal point.
                    char* dot = nullptr;
                    for (char* p = outAscii; p < end; ++p) {
                        if (*p == '.') { dot = p; break; }
                    }
                    if (dot) {
                        while (end > dot + 1 && *(end - 1) == '0') --end;
                        if (end > dot && *(end - 1) == '.') --end;
                        *end = '\0';
                    }
                } else {
                    formatRowFullPrecision(row, outAscii, cap);
                }
            };
            auto isSectionCollapsed = [&](const PropertyPaneSectionSnapshot& sec) -> bool {
                if (sec.isCommonSection || snap.totalSelectedCount <= 1) return false;
                const uint32_t bit = static_cast<uint32_t>(sec.scopeObjectType);
                return bit < 64u && ((window.rightPaneCollapsedTypesMask & (1ULL << bit)) != 0ULL);
            };
            auto makeRowKey = [](const PropertyPaneSectionSnapshot& sec, PropertyID pid) -> uint64_t {
                return (static_cast<uint64_t>(static_cast<uint32_t>(sec.scopeObjectType) + 1u) << 33) |
                       (static_cast<uint64_t>(sec.isCommonSection ? 1u : 0u) << 32) |
                       static_cast<uint64_t>(static_cast<uint32_t>(pid));
            };

            // Fixed non-scrolling pane header bar ("Properties - <Type>" + close 'x' button).
            const float paneHeaderH = std::max(rowH + 6.0f, std::round(5.4f * pixelsPerMMy));
            const float bodyTop = overlayTop + paneHeaderH;
            const float bodyHeight = std::max(0.0f, overlayHeight - paneHeaderH);
            {
                pushRect(paneX + 1.0f, overlayTop, rightPaneWidthPx - 1.0f, paneHeaderH,
                    uiActiveColors.internalTabBackground);
                pushRect(paneX + 1.0f, bodyTop - 1.0f, rightPaneWidthPx - 1.0f, 1.0f,
                    uiActiveColors.actionGroupSeperator);

                std::string hdrTitle = "Properties";
                if (snap.totalSelectedCount == 1) {
                    hdrTitle += " - ";
                    hdrTitle += VishwakarmaStorage::ObjectTypeDisplayName(snap.singleObjectType);
                } else if (snap.totalSelectedCount > 1) {
                    char cnt[24];
                    auto rc = std::to_chars(cnt, cnt + 23, static_cast<unsigned long long>(snap.totalSelectedCount));
                    *rc.ptr = '\0';
                    hdrTitle += " (";
                    hdrTitle += cnt;
                    hdrTitle += ")";
                }
                const float closeBtnSize = std::max(14.0f, paneHeaderH - 4.0f);
                const float closeBtnX = paneX + rightPaneWidthPx - closeBtnSize - 2.0f;
                const float closeBtnY = overlayTop + (paneHeaderH - closeBtnSize) * 0.5f;
                const bool closeHovered = input.mouseX >= closeBtnX && input.mouseX < closeBtnX + closeBtnSize &&
                    input.mouseY >= closeBtnY && input.mouseY < closeBtnY + closeBtnSize;
                if (closeHovered) {
                    PushRoundedRectangle(ctx, closeBtnX, closeBtnY, closeBtnSize, closeBtnSize, 3.0f,
                        uiActiveColors.internalTabHover, uiRes);
                    if (input.leftButtonPressedThisFrame) {
                        window.rightPaneOpen = false;
                        edit.focusedFieldKey = 0;
                        window.rightPaneExpandedEnumKey = 0;
                    }
                }
                const float closeGlyphSz = std::max(8.0f, std::round(closeBtnSize * 0.50f));
                PushIcon(ctx,
                    closeBtnX + (closeBtnSize - closeGlyphSz) * 0.5f,
                    closeBtnY + (closeBtnSize - closeGlyphSz) * 0.5f,
                    closeGlyphSz, closeGlyphSz, kWindowCloseCodepoint, 0xFF555555u, uiRes);

                char32_t hdrU32[96];
                utf8ToU32(hdrTitle, hdrU32, 96);
                pushTextClipped(contentX, textBaselineY(overlayTop, paneHeaderH, uiTextScale), hdrU32,
                    std::max(10.0f, closeBtnX - contentX - 4.0f), uiActiveColors.actionText, uiTextScale, true);
            }

            // Category header metrics for single-selection grouping (GENERAL / GEOMETRY / APPEARANCE / METADATA).
            const float catHeaderH = std::max(rowH * 0.85f, std::round(2.8f * pixelsPerMMy));
            const float catHeaderStride = catHeaderH + rowGap;
            const float catHeaderScale = uiTextScale * 0.82f;
            const float sectionDividerGap = std::max(3.0f, std::round(1.0f * pixelsPerMMy));

            bool hasSingleCat[3] = { false, false, false };
            if (snap.totalSelectedCount == 1) {
                for (const PropertyPaneSectionSnapshot& sec : snap.sections) {
                    for (const PropertyPaneRowSnapshot& row : sec.rows) {
                        const uint8_t cat = PropertyCategoryGroup(row.propertyID);
                        if (cat < 3) hasSingleCat[cat] = true;
                    }
                }
            }

            // Pre-compute total virtual content height inside bodyHeight to clamp scroll smoothly.
            float totalContentHeight = pad * 2.0f;
            if (snap.totalSelectedCount == 0) {
                totalContentHeight += rowStride;
            } else if (snap.totalSelectedCount == 1) {
                int shownCats = 0;
                for (int c = 0; c < 3; ++c) {
                    if (!hasSingleCat[c]) continue;
                    if (shownCats > 0) totalContentHeight += sectionDividerGap;
                    totalContentHeight += catHeaderStride;
                    ++shownCats;
                }
                for (const PropertyPaneSectionSnapshot& sec : snap.sections) {
                    for (const PropertyPaneRowSnapshot& row : sec.rows) {
                        totalContentHeight += rowStride;
                        if (row.kind == PropertyFieldKind::Enum &&
                            window.rightPaneExpandedEnumKey == makeRowKey(sec, row.propertyID)) {
                            totalContentHeight += rowStride * static_cast<float>(row.enumOptionCount);
                        }
                        if (row.propertyID == PropertyID::ProfileId) {
                            totalContentHeight += rowStride * 2.0f;
                        }
                    }
                }
                if (shownCats > 0) totalContentHeight += sectionDividerGap;
                totalContentHeight += catHeaderStride + rowStride * 2.0f; // METADATA header + Type + ID
            } else {
                for (const PropertyPaneSectionSnapshot& sec : snap.sections) {
                    totalContentHeight += rowStride; // Section header bar
                    if (!isSectionCollapsed(sec)) {
                        for (const PropertyPaneRowSnapshot& row : sec.rows) {
                            totalContentHeight += rowStride;
                            if (row.kind == PropertyFieldKind::Enum &&
                                window.rightPaneExpandedEnumKey == makeRowKey(sec, row.propertyID)) {
                                totalContentHeight += rowStride * static_cast<float>(row.enumOptionCount);
                            }
                            if (row.propertyID == PropertyID::ProfileId) {
                                totalContentHeight += rowStride * 2.0f;
                            }
                        }
                    }
                }
            }

            const float maxScroll = std::max(0.0f, totalContentHeight - bodyHeight);
            const bool paneHovered = input.mouseX >= paneX && input.mouseX < paneX + rightPaneWidthPx &&
                input.mouseY >= bodyTop && input.mouseY < paneBottom;
            if (paneHovered && input.mouseWheelDelta != 0 && maxScroll > 0.0f) {
                const float wheelSteps = static_cast<float>(input.mouseWheelDelta) / static_cast<float>(WHEEL_DELTA);
                window.rightPaneScrollOffsetPx -= wheelSteps * rowStride * 2.0f;
            }
            window.rightPaneScrollOffsetPx = std::clamp(window.rightPaneScrollOffsetPx, 0.0f, maxScroll);

            float rowY = bodyTop + pad - window.rightPaneScrollOffsetPx;
            auto isRowVisible = [&](float y, float h) -> bool {
                return y >= bodyTop - 0.5f && (y + h) <= paneBottom + 0.5f;
            };
            auto drawStaticRowU32 = [&](const char32_t* label, const char32_t* valueU32, uint32_t valColor) {
                if (isRowVisible(rowY, rowH)) {
                    pushTextClipped(contentX, textBaselineY(rowY, rowH, uiTextScale), label, labelW,
                        uiActiveColors.actionText, uiTextScale);
                    pushTextClipped(fieldX + textPad, textBaselineY(rowY, rowH, uiTextScale), valueU32,
                        std::max(4.0f, fieldW - 2.0f * textPad), valColor, uiTextScale);
                }
                rowY += rowStride;
            };
            auto drawStaticRow = [&](const char32_t* label, const char* value, uint32_t valColor = 0) {
                char32_t valueU32[128];
                utf8ToU32(value ? value : "", valueU32, 128);
                drawStaticRowU32(label, valueU32, valColor ? valColor : uiActiveColors.actionText);
            };
            auto drawCategoryHeader = [&](const char32_t* titleU32, bool withTopDivider) {
                if (withTopDivider) {
                    const float divY = rowY + sectionDividerGap * 0.4f;
                    if (isRowVisible(divY, 1.0f)) {
                        pushRect(contentX, divY, labelW + fieldW, 1.0f, 0xFFE6E6E6u);
                    }
                    rowY += sectionDividerGap;
                }
                if (isRowVisible(rowY, catHeaderH)) {
                    pushTextClipped(contentX, textBaselineY(rowY, catHeaderH, catHeaderScale), titleU32,
                        labelW + fieldW, 0xFF7A7A7Au, catHeaderScale, true);
                }
                rowY += catHeaderStride;
            };

            const uint32_t kMutedTextColor   = 0xFF777777u;
            const uint32_t kFieldBgNormal    = 0xFFF7F7F7u;
            const uint32_t kFieldBorderRest  = 0xFFDCDCDCu;
            const uint32_t kFieldBorderHover = 0xFFB0B0B0u;
            const uint32_t kFieldBgYellow    = 0xFFB0F3FFu; // ABGR for soft warm yellow (#FFF3B0)
            const uint32_t kBorderYellow     = 0xFF00A8E8u; // ABGR for amber (#E8A800)
            const uint32_t kFieldBgRed       = 0xFFD6D6FFu; // ABGR for soft red (#FFD6D6)
            const uint32_t kBorderRed        = 0xFF0000FFu; // ABGR for red (#FF0000)
            const float mmUnitW = measureU32(U"mm", 2) + textPad * 2.0f;

            bool interactiveClicked = false;
            bool enumPopupClicked = false;

            if (snap.totalSelectedCount == 0) {
                if (isRowVisible(rowY, rowH)) {
                    pushTextClipped(contentX, textBaselineY(rowY, rowH, uiTextScale),
                        U"No selection", rightPaneWidthPx - 2.0f * pad - scrollbarW, kMutedTextColor, uiTextScale);
                }
                rowY += rowStride;
            }

            // Read latest lock-free engineering draft validation verdict once per frame.
            const PropertyDraftVerdict latestVerdict = channel
                ? UnpackPropertyDraftVerdict(channel->draftVerdictPacked.load(std::memory_order_acquire))
                : PropertyDraftVerdict{};

            // Helper to parse the edit buffer (syntax-only on UI thread; authoritative validation on engineering thread).
            auto parseEditSyntax = [&](PropertyFieldKind kind, double& outNum, std::string& outStr) -> bool {
                if (kind == PropertyFieldKind::Utf8String) {
                    u32ToUtf8(edit.buffer, edit.length, outStr);
                    return true;
                }
                char ascii[64];
                size_t n = 0;
                for (uint8_t k = 0; k < edit.length && n + 1 < sizeof(ascii); ++k) {
                    if (edit.buffer[k] >= 128) return false;
                    ascii[n++] = static_cast<char>(edit.buffer[k]);
                }
                if (n == 0) return false;
                if (kind == PropertyFieldKind::ColorABGR) {
                    uint32_t abgr = 0;
                    if (!parseColorHex(std::string_view(ascii, n), abgr)) return false;
                    outNum = static_cast<double>(abgr);
                    return true;
                }
                auto res = fast_float::from_chars(ascii, ascii + n, outNum);
                if (res.ec != std::errc() || res.ptr != ascii + n || !std::isfinite(outNum)) return false;
                if (kind == PropertyFieldKind::Int || kind == PropertyFieldKind::Uint) {
                    if (std::floor(outNum) != outNum) return false;
                    if (kind == PropertyFieldKind::Uint && outNum < 0.0) return false;
                }
                return true;
            };

            auto pushPropertyCmd = [&](const PropertyPaneSectionSnapshot& sec, const PropertyPaneRowSnapshot& row,
                bool isDraft, bool isStr, double numVal, const std::string& strVal, uint32_t draftSeq) {
                if (!channel) return;
                PropertyEditCommand cmd;
                cmd.isDraft = isDraft;
                cmd.isStringValue = isStr;
                cmd.draftSeq = draftSeq;
                cmd.propertyID = row.propertyID;
                cmd.scopeObjectType = sec.isCommonSection ? VishwakarmaStorage::ObjectType::Unknown : sec.scopeObjectType;
                cmd.expectedSingleObjectId = (snap.totalSelectedCount == 1) ? snap.singleObjectId : 0;
                cmd.numericValue = numVal;
                cmd.stringValue = strVal;
                PushPropertyEditCommand(*channel, std::move(cmd));
            };

            auto renderPropertyRow = [&](const PropertyPaneSectionSnapshot& sec, const PropertyPaneRowSnapshot& row) {
                    const uint64_t rowKey = makeRowKey(sec, row.propertyID);
                    const float fy = rowY;
                    const bool visible = isRowVisible(fy, rowH);
                    const char32_t* labelU32 = LocalizedUIString(row.labelStringID);

                    // Read-only rows render statically.
                    if (row.isReadOnly) {
                        if (row.isMixed) {
                            drawStaticRowU32(labelU32, LocalizedUIString(UITextID::PropVaries), kMutedTextColor);
                        } else if (!row.isSet) {
                            drawStaticRowU32(labelU32, LocalizedUIString(UITextID::PropUnset), kMutedTextColor);
                        } else if (row.kind == PropertyFieldKind::Utf8String) {
                            drawStaticRow(labelU32, row.stringValue.c_str());
                        } else {
                            char valAscii[40];
                            formatRowCompactDisplay(row, valAscii, sizeof(valAscii));
                            drawStaticRow(labelU32, valAscii);
                        }
                        return;
                    }

                    const bool fieldHovered = visible &&
                        input.mouseX >= fieldX && input.mouseX < fieldX + fieldW &&
                        input.mouseY >= fy && input.mouseY < fy + rowH;

                    // --- Enum row (inline dropdown) ---
                    if (row.kind == PropertyFieldKind::Enum && row.enumOptions && row.enumOptionCount > 0) {
                        const bool isOpen = (window.rightPaneExpandedEnumKey == rowKey);
                        if (fieldHovered && input.leftButtonPressedThisFrame) {
                            interactiveClicked = true;
                            enumPopupClicked = true;
                            edit.focusedFieldKey = 0;
                            window.rightPaneExpandedEnumKey = isOpen ? 0 : rowKey;
                        }
                        if (visible) {
                            pushTextClipped(contentX, textBaselineY(fy, rowH, uiTextScale), labelU32, labelW,
                                uiActiveColors.actionText, uiTextScale);
                            const uint32_t bg = (isOpen || fieldHovered) ? uiActiveColors.tabBackgroundHover : kFieldBgNormal;
                            const uint32_t borderCol = isOpen ? dataTreeActiveColor
                                : (fieldHovered ? kFieldBorderHover : kFieldBorderRest);
                            pushRect(fieldX, fy, fieldW, rowH, borderCol);
                            pushRect(fieldX + 1.0f, fy + 1.0f, fieldW - 2.0f, rowH - 2.0f, bg);
                            const char32_t* displayOpt = LocalizedUIString(UITextID::PropVaries);
                            uint32_t txtCol = kMutedTextColor;
                            if (!row.isSet) {
                                displayOpt = LocalizedUIString(UITextID::PropUnset);
                            } else if (!row.isMixed) {
                                const uint32_t curVal = static_cast<uint32_t>(row.numericValue);
                                txtCol = 0xFF000000u;
                                for (uint8_t oi = 0; oi < row.enumOptionCount; ++oi) {
                                    if (row.enumOptions[oi].value == curVal) {
                                        displayOpt = LocalizedUIString(row.enumOptions[oi].labelStringID);
                                        break;
                                    }
                                }
                            }
                            const float chevW = std::round(3.6f * pixelsPerMMx);
                            pushTextClipped(fieldX + textPad, textBaselineY(fy, rowH, uiTextScale),
                                displayOpt, std::max(4.0f, fieldW - chevW - 2.0f * textPad), txtCol, uiTextScale);
                            PushChevron(ctx, uiRes, fieldX + fieldW - chevW * 0.5f, fy + rowH * 0.5f,
                                std::max(3.0f, rowH * 0.18f), std::max(1.8f, rowH * 0.10f),
                                isOpen, 0xFF555555u);
                        }
                        rowY += rowStride;

                        if (window.rightPaneExpandedEnumKey == rowKey) {
                            for (uint8_t oi = 0; oi < row.enumOptionCount; ++oi) {
                                const float oy = rowY;
                                const bool optVis = isRowVisible(oy, rowH);
                                const bool optHov = optVis &&
                                    input.mouseX >= fieldX && input.mouseX < fieldX + fieldW &&
                                    input.mouseY >= oy && input.mouseY < oy + rowH;
                                if (optHov && input.leftButtonPressedThisFrame) {
                                    interactiveClicked = true;
                                    enumPopupClicked = true;
                                    pushPropertyCmd(sec, row, false, false,
                                        static_cast<double>(row.enumOptions[oi].value), std::string{}, 0);
                                    window.rightPaneExpandedEnumKey = 0;
                                }
                                if (optVis) {
                                    const bool selected = !row.isMixed && row.isSet &&
                                        static_cast<uint32_t>(row.numericValue) == row.enumOptions[oi].value;
                                    const uint32_t optBg = optHov ? uiActiveColors.actionGroupHoverBackground
                                        : (selected ? uiActiveColors.tabBackground : 0xFFFFFFFFu);
                                    pushRect(fieldX, oy, fieldW, rowH, dataTreeActiveColor);
                                    pushRect(fieldX + 1.0f, oy, fieldW - 2.0f, rowH - 1.0f, optBg);
                                    pushTextClipped(fieldX + textPad, textBaselineY(oy, rowH, uiTextScale),
                                        LocalizedUIString(row.enumOptions[oi].labelStringID),
                                        fieldW - 2.0f * textPad, 0xFF000000u, uiTextScale);
                                }
                                rowY += rowStride;
                            }
                        }
                        return;
                    }

                    // --- Bool row (click toggle) ---
                    if (row.kind == PropertyFieldKind::Bool) {
                        if (fieldHovered && input.leftButtonPressedThisFrame) {
                            interactiveClicked = true;
                            edit.focusedFieldKey = 0;
                            window.rightPaneExpandedEnumKey = 0;
                            const double nextVal = (row.isMixed || !row.isSet || row.numericValue == 0.0) ? 1.0 : 0.0;
                            pushPropertyCmd(sec, row, false, false, nextVal, std::string{}, 0);
                        }
                        if (visible) {
                            pushTextClipped(contentX, textBaselineY(fy, rowH, uiTextScale), labelU32, labelW,
                                uiActiveColors.actionText, uiTextScale);
                            pushRect(fieldX, fy, fieldW, rowH, fieldHovered ? kFieldBorderHover : kFieldBorderRest);
                            pushRect(fieldX + 1.0f, fy + 1.0f, fieldW - 2.0f, rowH - 2.0f,
                                fieldHovered ? uiActiveColors.tabBackgroundHover : kFieldBgNormal);
                            if (row.isMixed) {
                                pushTextClipped(fieldX + textPad, textBaselineY(fy, rowH, uiTextScale),
                                    LocalizedUIString(UITextID::PropVaries), fieldW - 2.0f * textPad, kMutedTextColor, uiTextScale);
                            } else if (!row.isSet) {
                                pushTextClipped(fieldX + textPad, textBaselineY(fy, rowH, uiTextScale),
                                    LocalizedUIString(UITextID::PropUnset), fieldW - 2.0f * textPad, kMutedTextColor, uiTextScale);
                            } else {
                                char32_t bU32[8];
                                asciiToU32(row.numericValue != 0.0 ? "True" : "False", bU32, 8);
                                pushTextClipped(fieldX + textPad, textBaselineY(fy, rowH, uiTextScale),
                                    bU32, fieldW - 2.0f * textPad, 0xFF000000u, uiTextScale);
                            }
                        }
                        rowY += rowStride;
                        return;
                    }

                    // --- Editable text-backed rows (Real, Float, Int, Uint, ColorABGR, Utf8String) ---
                    bool focused = (edit.focusedFieldKey == rowKey && edit.editingSelectionSig == snap.selectionSignature);

                    char fullAscii[40];
                    char compactAscii[40];
                    formatRowFullPrecision(row, fullAscii, sizeof(fullAscii));
                    formatRowCompactDisplay(row, compactAscii, sizeof(compactAscii));

                    if (fieldHovered && input.leftButtonPressedThisFrame) {
                        interactiveClicked = true;
                        window.rightPaneExpandedEnumKey = 0;
                        if (!focused) {
                            edit.length = 0;
                            if (!row.isMixed && row.isSet) {
                                if (row.kind == PropertyFieldKind::Utf8String) {
                                    edit.length = utf8ToU32(row.stringValue, edit.buffer, 128);
                                } else {
                                    // Populate edit buffer with full exact precision on click.
                                    for (const char* p = fullAscii; *p && edit.length < 127; ++p) {
                                        edit.buffer[edit.length++] = static_cast<char32_t>(static_cast<unsigned char>(*p));
                                    }
                                    edit.buffer[edit.length] = 0;
                                }
                            } else {
                                edit.buffer[0] = 0;
                            }
                            edit.caret = edit.length;
                            edit.focusedFieldKey = rowKey;
                            edit.editingSelectionSig = snap.selectionSignature;
                            focused = true;
                            double parsedNum = 0.0;
                            std::string parsedStr;
                            edit.draftSyntaxValid = parseEditSyntax(row.kind, parsedNum, parsedStr);
                            if (edit.draftSyntaxValid) {
                                edit.draftSeq = ++window.rightPaneDraftSeq;
                                pushPropertyCmd(sec, row, true, row.kind == PropertyFieldKind::Utf8String,
                                    parsedNum, parsedStr, edit.draftSeq);
                            }
                        }
                    }

                    if (focused && input.textInputCount > 0) {
                        bool bufferChanged = false;
                        for (uint8_t c = 0; c < input.textInputCount; ++c) {
                            const char32_t ch = input.textInputThisFrame[c];
                            if (ch == U'\r' || ch == U'\n') {
                                double parsedNum = 0.0;
                                std::string parsedStr;
                                if (parseEditSyntax(row.kind, parsedNum, parsedStr)) {
                                    const bool verdictExplicitlyInvalid =
                                        (latestVerdict.seq == edit.draftSeq &&
                                         latestVerdict.status == PropertyDraftStatus::AllInvalid);
                                    if (!verdictExplicitlyInvalid) {
                                        pushPropertyCmd(sec, row, false, row.kind == PropertyFieldKind::Utf8String,
                                            parsedNum, parsedStr, 0);
                                        edit.focusedFieldKey = 0;
                                        focused = false;
                                    }
                                }
                                break;
                            } else if (ch == 0x1B) { // Escape: revert + drop focus.
                                edit.focusedFieldKey = 0;
                                focused = false;
                                break;
                            } else if (ch == U'\b') {
                                if (edit.length > 0) {
                                    edit.buffer[--edit.length] = 0;
                                    edit.caret = edit.length;
                                    bufferChanged = true;
                                }
                            } else {
                                bool accepted = false;
                                if (row.kind == PropertyFieldKind::Utf8String) {
                                    accepted = (ch >= 0x20u);
                                } else if (row.kind == PropertyFieldKind::ColorABGR) {
                                    accepted = (ch == U'#' || (ch >= U'0' && ch <= U'9') ||
                                        (ch >= U'a' && ch <= U'f') || (ch >= U'A' && ch <= U'F'));
                                } else if (row.kind == PropertyFieldKind::Int) {
                                    accepted = ((ch >= U'0' && ch <= U'9') || ch == U'-' || ch == U'+');
                                } else if (row.kind == PropertyFieldKind::Uint) {
                                    accepted = (ch >= U'0' && ch <= U'9');
                                } else { // Real / Float
                                    accepted = ((ch >= U'0' && ch <= U'9') || ch == U'.' || ch == U'-' ||
                                        ch == U'+' || ch == U'e' || ch == U'E');
                                }
                                if (accepted && edit.length < 127) {
                                    edit.buffer[edit.length++] = ch;
                                    edit.buffer[edit.length] = 0;
                                    edit.caret = edit.length;
                                    bufferChanged = true;
                                }
                            }
                        }
                        if (focused && bufferChanged) {
                            double parsedNum = 0.0;
                            std::string parsedStr;
                            edit.draftSyntaxValid = parseEditSyntax(row.kind, parsedNum, parsedStr);
                            if (edit.draftSyntaxValid) {
                                edit.draftSeq = ++window.rightPaneDraftSeq;
                                pushPropertyCmd(sec, row, true, row.kind == PropertyFieldKind::Utf8String,
                                    parsedNum, parsedStr, edit.draftSeq);
                            }
                        }
                    }

                    if (visible) {
                        uint32_t bg = kFieldBgNormal;
                        uint32_t border = fieldHovered ? kFieldBorderHover : kFieldBorderRest;
                        if (focused) {
                            bg = 0xFFFFFFFFu;
                            border = dataTreeActiveColor;
                            if (!edit.draftSyntaxValid) {
                                bg = kFieldBgRed;
                                border = kBorderRed;
                            } else if (latestVerdict.seq == edit.draftSeq) {
                                if (latestVerdict.status == PropertyDraftStatus::AllInvalid) {
                                    bg = kFieldBgRed;
                                    border = kBorderRed;
                                } else if (latestVerdict.status == PropertyDraftStatus::PartialValid) {
                                    bg = kFieldBgYellow;
                                    border = kBorderYellow;
                                }
                            }
                        }
                        pushRect(fieldX, fy, fieldW, rowH, border);
                        pushRect(fieldX + 1.0f, fy + 1.0f, fieldW - 2.0f, rowH - 2.0f, bg);

                        pushTextClipped(contentX, textBaselineY(fy, rowH, uiTextScale), labelU32, labelW,
                            uiActiveColors.actionText, uiTextScale);

                        float textStartX = fieldX + textPad + 1.0f;
                        float textAvailW = std::max(4.0f, fieldW - 2.0f * textPad - 2.0f);
                        if (row.kind == PropertyFieldKind::ColorABGR) {
                            const float swatchSz = std::max(6.0f, rowH - 4.0f);
                            uint32_t swatchColor = (!row.isMixed && row.isSet)
                                ? (static_cast<uint32_t>(row.numericValue) | 0xFF000000u)
                                : 0xFFCCCCCCu;
                            if (focused) {
                                double parsedNum = 0.0; std::string dummy;
                                if (parseEditSyntax(PropertyFieldKind::ColorABGR, parsedNum, dummy)) {
                                    swatchColor = static_cast<uint32_t>(parsedNum) | 0xFF000000u;
                                }
                            }
                            pushRect(fieldX + 2.0f, fy + 2.0f, swatchSz, swatchSz, 0xFF404040u);
                            pushRect(fieldX + 3.0f, fy + 3.0f, swatchSz - 2.0f, swatchSz - 2.0f, swatchColor);
                            textStartX = fieldX + swatchSz + 4.0f;
                            textAvailW = std::max(4.0f, fieldX + fieldW - textPad - textStartX);
                        }

                        if (focused) {
                            pushTextClipped(textStartX, textBaselineY(fy, rowH, uiTextScale), edit.buffer,
                                textAvailW, 0xFF000000u, uiTextScale);
                            if (((GetTickCount64() / 500ULL) % 2ULL) == 0ULL) {
                                const float caretX = std::min(textStartX + measureU32(edit.buffer, edit.length),
                                    fieldX + fieldW - textPad);
                                pushRect(caretX, fy + 2.0f, 1.0f, rowH - 4.0f, 0xFF000000u);
                            }
                        } else if (row.isMixed) {
                            pushTextClipped(textStartX, textBaselineY(fy, rowH, uiTextScale),
                                LocalizedUIString(UITextID::PropVaries), textAvailW, kMutedTextColor, uiTextScale);
                        } else if (!row.isSet) {
                            pushTextClipped(textStartX, textBaselineY(fy, rowH, uiTextScale),
                                LocalizedUIString(UITextID::PropUnset), textAvailW, kMutedTextColor, uiTextScale);
                        } else if (row.kind == PropertyFieldKind::Utf8String) {
                            char32_t strU32[128];
                            utf8ToU32(row.stringValue, strU32, 128);
                            pushTextClipped(textStartX, textBaselineY(fy, rowH, uiTextScale), strU32,
                                textAvailW, 0xFF000000u, uiTextScale);
                        } else {
                            const bool showMM = PropertyHasLinearUnitMM(row.propertyID) &&
                                (row.kind == PropertyFieldKind::Float || row.kind == PropertyFieldKind::Real) &&
                                fieldW > mmUnitW + 24.0f;
                            const float numAvailW = showMM ? std::max(4.0f, textAvailW - mmUnitW) : textAvailW;
                            char32_t compactU32[40];
                            asciiToU32(compactAscii, compactU32, 40);
                            pushTextClipped(textStartX, textBaselineY(fy, rowH, uiTextScale), compactU32,
                                numAvailW, 0xFF000000u, uiTextScale);
                            if (showMM) {
                                const float unitX = fieldX + fieldW - mmUnitW + textPad;
                                pushTextClipped(unitX, textBaselineY(fy, rowH, uiTextScale),
                                    U"mm", mmUnitW - textPad, kMutedTextColor, uiTextScale);
                            }
                        }
                    }

                    rowY += rowStride;

                    if (row.propertyID == PropertyID::ProfileId) {
                        const float bannerH = rowH * 2.0f + rowGap;
                        if (isRowVisible(rowY, bannerH)) {
                            const float bannerW = labelW + fieldW;
                            pushRect(contentX, rowY, bannerW, bannerH, kBorderYellow);
                            pushRect(contentX + 1.0f, rowY + 1.0f, bannerW - 2.0f, bannerH - 2.0f, kFieldBgYellow);
                            const float warnAvailW = std::max(4.0f, bannerW - 2.0f * textPad - 2.0f);
                            pushTextClipped(contentX + textPad + 1.0f, textBaselineY(rowY, rowH, uiTextScale),
                                U"DRAFT / UNVERIFIED CATALOG", warnAvailW, 0xFF000000u, uiTextScale);
                            pushTextClipped(contentX + textPad + 1.0f, textBaselineY(rowY + rowH + rowGap, rowH, uiTextScale),
                                U"NOT FOR PRODUCTION DESIGN", warnAvailW, 0xFF000000u, uiTextScale);
                        }
                        rowY += rowStride * 2.0f;
                    }
            };

            // Render body sections: grouped micro-headers for single selection, U2 sections for multi-selection.
            if (snap.totalSelectedCount == 1) {
                static constexpr const char32_t* kCatNames[3] = { U"GENERAL", U"GEOMETRY", U"APPEARANCE" };
                bool drewAnySection = false;
                for (uint8_t cat = 0; cat < 3; ++cat) {
                    if (!hasSingleCat[cat]) continue;
                    drawCategoryHeader(kCatNames[cat], drewAnySection);
                    drewAnySection = true;
                    for (const PropertyPaneSectionSnapshot& sec : snap.sections) {
                        for (const PropertyPaneRowSnapshot& row : sec.rows) {
                            if (PropertyCategoryGroup(row.propertyID) == cat) {
                                renderPropertyRow(sec, row);
                            }
                        }
                    }
                }
                // Metadata tucked cleanly at the bottom (Object Type + Crockford Base32 Object ID).
                drawCategoryHeader(U"METADATA", drewAnySection);
                drawStaticRow(LocalizedUIString(UITextID::PropObjectType),
                    VishwakarmaStorage::ObjectTypeDisplayName(snap.singleObjectType), kMutedTextColor);
                char idText[vishwakarma::crockford_base32::kEncodedUInt64LengthWithNull];
                vishwakarma::crockford_base32::EncodeUInt64ToCString(snap.singleObjectId, idText);
                drawStaticRow(LocalizedUIString(UITextID::PropObjectId), idText, kMutedTextColor);
            } else if (snap.totalSelectedCount > 1) {
                for (const PropertyPaneSectionSnapshot& sec : snap.sections) {
                    const bool collapsed = isSectionCollapsed(sec);
                    const float hy = rowY;
                    const float headerW = rightPaneWidthPx - 2.0f * pad - scrollbarW - 2.0f;
                    const bool visible = isRowVisible(hy, rowH);
                    const bool hovered = visible && !sec.isCommonSection &&
                        input.mouseX >= contentX && input.mouseX < contentX + headerW &&
                        input.mouseY >= hy && input.mouseY < hy + rowH;
                    if (hovered && input.leftButtonPressedThisFrame) {
                        interactiveClicked = true;
                        const uint32_t bit = static_cast<uint32_t>(sec.scopeObjectType);
                        if (bit < 64u) window.rightPaneCollapsedTypesMask ^= (1ULL << bit);
                    }
                    if (visible) {
                        const uint32_t hdrBg = hovered ? uiActiveColors.tabBackgroundHover : uiActiveColors.tabBackground;
                        pushRect(contentX, hy, headerW, rowH, hdrBg);
                        if (sec.isCommonSection) {
                            std::string labelUtf8;
                            const char32_t* loc = LocalizedUIString(UITextID::PropCommonSection);
                            uint8_t locLen = 0; while (loc && loc[locLen] && locLen < 60) ++locLen;
                            u32ToUtf8(loc, locLen, labelUtf8);
                            char countBuf[20];
                            auto rc = std::to_chars(countBuf, countBuf + 19, static_cast<unsigned long long>(sec.objectCount));
                            *rc.ptr = '\0';
                            std::string full = labelUtf8 + " (" + countBuf + ")";
                            char32_t hdrU32[96];
                            utf8ToU32(full, hdrU32, 96);
                            pushTextClipped(contentX + textPad, textBaselineY(hy, rowH, uiTextScale), hdrU32,
                                headerW - 2.0f * textPad, uiActiveColors.tabBackgroundText, uiTextScale);
                        } else {
                            char countBuf[20];
                            auto rc = std::to_chars(countBuf, countBuf + 19, static_cast<unsigned long long>(sec.objectCount));
                            *rc.ptr = '\0';
                            const char* prefix = collapsed ? "> " : "v ";
                            std::string full = std::string(prefix) +
                                VishwakarmaStorage::ObjectTypeDisplayName(sec.scopeObjectType) +
                                " (" + countBuf + ")";
                            char32_t hdrU32[96];
                            utf8ToU32(full, hdrU32, 96);
                            pushTextClipped(contentX + textPad, textBaselineY(hy, rowH, uiTextScale), hdrU32,
                                headerW - 2.0f * textPad, uiActiveColors.tabBackgroundText, uiTextScale);
                        }
                    }
                    rowY += rowStride;

                    if (collapsed) continue;
                    for (const PropertyPaneRowSnapshot& row : sec.rows) {
                        renderPropertyRow(sec, row);
                    }
                }
            }

            // Draw thin vertical scrollbar thumb when content exceeds body height.
            if (maxScroll > 0.0f && bodyHeight > 12.0f) {
                const float trackX = paneX + rightPaneWidthPx - scrollbarW - 1.0f;
                const float thumbRatio = std::clamp(bodyHeight / totalContentHeight, 0.08f, 1.0f);
                const float thumbH = std::max(14.0f, bodyHeight * thumbRatio);
                const float scrollFrac = window.rightPaneScrollOffsetPx / maxScroll;
                const float thumbY = bodyTop + scrollFrac * (bodyHeight - thumbH);
                pushRect(trackX, bodyTop, scrollbarW, bodyHeight, 0xFFEAEAEAu);
                pushRect(trackX, thumbY, scrollbarW, thumbH, 0xFFA0A0A0u);
            }

            // Click outside active controls drops text focus and closes any open enum popup.
            if (input.leftButtonPressedThisFrame) {
                if (!interactiveClicked) edit.focusedFieldKey = 0;
                if (!enumPopupClicked) window.rightPaneExpandedEnumKey = 0;
            }
        } else {
            edit.focusedFieldKey = 0; // Pane closed -> no active edit.
            window.rightPaneExpandedEnumKey = 0;
        }

        // Publish overlay width + keyboard-capture state for the WndProc / engineering input guards.
        window.rightOverlayWidthPx.store(
            static_cast<uint32_t>(std::lround(rightIconBarWidthPx + paneWidthPx)), std::memory_order_release);
        window.uiKeyboardCaptureCount.store(edit.focusedFieldKey != 0 ? 1u : 0u, std::memory_order_release);
    } else {
        // Same published state as a closed pane, so the WndProc guards see no overlay to swallow
        // input and no keyboard capture. Clearing the focused field matters because the pane that
        // owned it is gone from this frame on - it must not stay focused behind the tab switch.
        window.textEditState.focusedFieldKey = 0;
        window.rightPaneExpandedEnumKey = 0;
        window.rightOverlayWidthPx.store(0, std::memory_order_release);
        window.uiKeyboardCaptureCount.store(0, std::memory_order_release);
    }

    // ACTIVE DROPDOWN (z-index 2 popup drawn above all panels and viewports; clicks were
    // already resolved at the top of BuildUIOverlay so underlying widgets never see click-through).
    if (window.activeDropdownAction != Commands::INVALID) {
        const RibbonDropdownPopupMetrics pm = ComputeRibbonDropdownPopup(window, topRibbonLayout, W, H);
        if (pm.itemCount == 0) {
            window.activeDropdownAction = Commands::INVALID;
            window.activeDropdownControlIndex = -1;
        } else {
            const uint8_t selectedOffset = window.ribbonDropdownSelectedOffset[pm.slotIndex];
            pushRect(pm.dropX + 2.0f, pm.dropY + 3.0f, pm.popupW, pm.popupH, 0x33000000u);
            PushRoundedRectangle(ctx, pm.dropX, pm.dropY, pm.popupW, pm.popupH, 4.0f, 0xFFBBBBBBu, uiRes);
            if (pm.popupW > 2.0f && pm.popupH > 2.0f) {
                PushRoundedRectangle(ctx, pm.dropX + 1.0f, pm.dropY + 1.0f, pm.popupW - 2.0f, pm.popupH - 2.0f,
                    3.0f, 0xFFFFFFFFu, uiRes);
            }

            for (uint8_t k = 0; k < pm.itemCount; ++k) {
                const float itemY = pm.dropY + pm.padY + static_cast<float>(k) * pm.itemH;
                const bool itemHovered =
                    rawInput.mouseX >= pm.dropX + 2.0f && rawInput.mouseX < pm.dropX + pm.popupW - 2.0f &&
                    rawInput.mouseY >= itemY && rawInput.mouseY < itemY + pm.itemH;
                const bool isSelected = (k == selectedOffset);

                if (itemHovered) {
                    PushRoundedRectangle(ctx, pm.dropX + 3.0f, itemY + 1.0f, pm.popupW - 6.0f, pm.itemH - 2.0f,
                        3.0f, 0xFF555555u, uiRes);
                } else if (isSelected) {
                    PushRoundedRectangle(ctx, pm.dropX + 3.0f, itemY + 1.0f, pm.popupW - 6.0f, pm.itemH - 2.0f,
                        3.0f, uiActiveColors.actionLatchedPillBackground, uiRes);
                    pushRect(pm.dropX + 3.0f, itemY + 3.0f, 2.5f, std::max(2.0f, pm.itemH - 6.0f),
                        uiActiveColors.actionLatchedPillBorder);
                }

                const float itemIconX = pm.dropX + pm.padX + 2.0f + (iconReservedWidthPx - iconSizePx) * 0.5f;
                const float itemIconY = itemY + (pm.itemH - iconSizePx) * 0.5f;
                if (pm.items[k].iconChar != SVGIconRenderer::NoIcon) {
                    PushIcon(ctx, itemIconX, itemIconY, iconSizePx, iconSizePx,
                        pm.items[k].iconChar, 0xFFFFFFFFu, uiRes);
                }

                const char32_t* itemLabel = LocalizedUIString(pm.items[k].nameStringID);
                const float itemTextX = pm.dropX + pm.padX + 2.0f + iconReservedWidthPx + 4.0f;
                const float itemTextW = std::max(0.0f, pm.popupW - (itemTextX - pm.dropX) - pm.padX);
                const uint32_t itemTextCol = itemHovered ? 0xFFFFFFFFu : uiActiveColors.actionText;
                pushTextClipped(itemTextX, textBaselineY(itemY, pm.itemH, uiTextScale),
                    itemLabel, itemTextW, itemTextCol, uiTextScale);
            }
        }
    }
    window.activeDropdownIsOpen.store(window.activeDropdownAction != Commands::INVALID, std::memory_order_release);

    if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS &&
        activeInternalSubTabType == VishwakarmaStorage::ObjectType::Page2D) {
        DATASETTAB& tab = allTabs[activeTabIndex];
        const bool lineCreationMode =
            tab.cad2d && tab.cad2d->lineCreationMode.load(std::memory_order_acquire);
        const bool polylineCreationMode =
            tab.cad2d && tab.cad2d->polylineCreationMode.load(std::memory_order_acquire);
        const bool polygonCreationMode =
            tab.cad2d && tab.cad2d->polygonCreationMode.load(std::memory_order_acquire);
        const bool rectangleCreationMode =
            tab.cad2d && tab.cad2d->rectangleCreationMode.load(std::memory_order_acquire);
        const bool pointCreationMode =
            tab.cad2d && tab.cad2d->pointCreationMode.load(std::memory_order_acquire);
        const bool trimMode =
            tab.cad2d && tab.cad2d->trimMode.load(std::memory_order_acquire);
        const bool extendMode =
            tab.cad2d && tab.cad2d->extendMode.load(std::memory_order_acquire);
        const bool circleCreationMode =
            tab.cad2d && tab.cad2d->circleCreationMode.load(std::memory_order_acquire);
        const bool ellipseCreationMode =
            tab.cad2d && tab.cad2d->ellipseCreationMode.load(std::memory_order_acquire);
        const bool arcCreationMode =
            tab.cad2d && tab.cad2d->arcCreationMode.load(std::memory_order_acquire);
        const bool textCreationMode =
            tab.cad2d && tab.cad2d->textCreationMode.load(std::memory_order_acquire);
        const bool dimensionCreationMode =
            tab.cad2d && tab.cad2d->dimensionCreationMode.load(std::memory_order_acquire);
        const bool radiusDimCreationMode =
            tab.cad2d && tab.cad2d->radiusDimCreationMode.load(std::memory_order_acquire);
        const bool leaderCreationMode =
            tab.cad2d && tab.cad2d->leaderCreationMode.load(std::memory_order_acquire);
        const bool filletMode =
            tab.cad2d && tab.cad2d->filletMode.load(std::memory_order_acquire);
        const bool chamferMode =
            tab.cad2d && tab.cad2d->chamferMode.load(std::memory_order_acquire);
        const bool stretchMode =
            tab.cad2d && tab.cad2d->stretchMode.load(std::memory_order_acquire);
        const bool arrayMode =
            tab.cad2d && tab.cad2d->arrayMode.load(std::memory_order_acquire);
        const bool hatchCreationMode =
            tab.cad2d && tab.cad2d->hatchCreationMode.load(std::memory_order_acquire);
        const bool nurbsCreationMode =
            tab.cad2d && tab.cad2d->nurbsCreationMode.load(std::memory_order_acquire);
        const bool grid2DCreationMode =
            tab.cad2d && tab.cad2d->grid2DCreationMode.load(std::memory_order_acquire);
        const bool revCloudCreationMode =
            tab.cad2d && tab.cad2d->revCloudCreationMode.load(std::memory_order_acquire);
        const bool paragraphCreationMode =
            tab.cad2d && tab.cad2d->paragraphCreationMode.load(std::memory_order_acquire);
        const bool tableCreationMode =
            tab.cad2d && tab.cad2d->tableCreationMode.load(std::memory_order_acquire);
        const auto transformKind = static_cast<Cad2DTransformKind>(tab.cad2d
            ? tab.cad2d->transform2DKind.load(std::memory_order_acquire) : 0u);
        if (lineCreationMode || polylineCreationMode || polygonCreationMode ||
            rectangleCreationMode || pointCreationMode || trimMode || extendMode ||
            dimensionCreationMode || radiusDimCreationMode || leaderCreationMode ||
            filletMode || chamferMode || stretchMode || arrayMode ||
            hatchCreationMode || nurbsCreationMode || grid2DCreationMode ||
            revCloudCreationMode || paragraphCreationMode || tableCreationMode ||
            circleCreationMode || ellipseCreationMode || arcCreationMode ||
            transformKind != Cad2DTransformKind::None) {
            const float cursorIconSize = iconSizePx;
            const float cursorIconGap = 6.0f;
            Commands cursorCommand = Commands::CREATE_LINE;
            if (polygonCreationMode) {
                switch (tab.cad2d->polygonCreationSegmentCount.load(std::memory_order_acquire)) {
                case 3u:  cursorCommand = Commands::CREATE_POLYGON_TRIANGLE; break;
                case 5u:  cursorCommand = Commands::CREATE_POLYGON_PENTAGON; break;
                case 6u:  cursorCommand = Commands::CREATE_POLYGON_HEXAGON;  break;
                case 7u:  cursorCommand = Commands::CREATE_POLYGON_HEPTAGON; break;
                case 8u:  cursorCommand = Commands::CREATE_POLYGON_OCTAGON;  break;
                default:  cursorCommand = Commands::CREATE_POLYGON;          break;
                }
            }
            else if (rectangleCreationMode) {
                const uint8_t cpType = tab.cad2d->rectangleCreationControlPointType.load(std::memory_order_acquire);
                cursorCommand = (cpType == 1)
                    ? Commands::CREATE_RECTANGLE_CORNERS : Commands::CREATE_RECTANGLE_CENTER;
            }
            else if (pointCreationMode) cursorCommand = Commands::CREATE_POINT;
            else if (trimMode) cursorCommand = Commands::EDIT_TRIM;
            else if (extendMode) cursorCommand = Commands::EDIT_EXTEND;
            else if (stretchMode) cursorCommand = Commands::EDIT_STRETCH;
            else if (arrayMode) cursorCommand = Commands::CREATE_ARRAY;
            else if (hatchCreationMode) cursorCommand = Commands::CREATE_HATCH;
            else if (nurbsCreationMode) cursorCommand = Commands::CREATE_NURBS;
            else if (grid2DCreationMode) cursorCommand = Commands::CREATE_GRID2D;
            else if (revCloudCreationMode) cursorCommand = Commands::CREATE_CLOUD;
            else if (paragraphCreationMode) cursorCommand = Commands::CREATE_SPECIALTEXT;
            else if (tableCreationMode) cursorCommand = Commands::CREATE_TABLE;
            else if (dimensionCreationMode) cursorCommand = Commands::CREATE_DIMENSION;
            else if (radiusDimCreationMode) cursorCommand = Commands::CREATE_RADIUS;
            else if (leaderCreationMode) cursorCommand = Commands::CREATE_LEADER;
            else if (filletMode) cursorCommand = Commands::EDIT_FILLET;
            else if (chamferMode) cursorCommand = Commands::EDIT_CHAMFER;
            else if (polylineCreationMode) cursorCommand = Commands::CREATE_POLYLINE;
            else if (circleCreationMode) cursorCommand = Commands::CREATE_CIRCLE;
            else if (ellipseCreationMode) cursorCommand = Commands::CREATE_ELLIPSE;
            else if (arcCreationMode) cursorCommand = Commands::CREATE_ARC;
            else if (transformKind == Cad2DTransformKind::Copy) cursorCommand = Commands::EDIT_COPY;
            else if (transformKind == Cad2DTransformKind::Offset) cursorCommand = Commands::EDIT_OFFSET;
            else if (transformKind == Cad2DTransformKind::Mirror) cursorCommand = Commands::EDIT_MIRROR;
            else if (transformKind == Cad2DTransformKind::Rotate) cursorCommand = Commands::EDIT_ROTATE;
            else if (transformKind == Cad2DTransformKind::Move) cursorCommand = Commands::EDIT_MOVE;
            else if (transformKind == Cad2DTransformKind::Scale) cursorCommand = Commands::EDIT_SCALE;
            const char32_t cursorIcon =
                SVGIconRenderer::IconForID(static_cast<uint32_t>(cursorCommand));
            const float iconX = std::clamp(
                input.mouseX - cursorIconSize * 0.5f, 0.0f, std::max(0.0f, W - cursorIconSize));
            const float iconY = std::clamp(
                input.mouseY + cursorIconGap, 0.0f, std::max(0.0f, H - cursorIconSize));
            PushIcon(ctx, iconX, iconY, cursorIconSize, cursorIconSize, cursorIcon, 0xFF000000u, uiRes);
        }

        const int page2DViewSlot = FindPublishedSubTabSlot(tab, activeInternalSubTabMemoryId);
        if (tab.cad2d && tab.cad2d->marqueeActive.load(std::memory_order_acquire) &&
            tab.cad2d->marqueeSubTabSlot.load(std::memory_order_acquire) == page2DViewSlot) {
            const int32_t sx = tab.cad2d->marqueeStartXPx.load(std::memory_order_acquire);
            const int32_t sy = tab.cad2d->marqueeStartYPx.load(std::memory_order_acquire);
            const int32_t cx = tab.cad2d->marqueeCurXPx.load(std::memory_order_acquire);
            const int32_t cy = tab.cad2d->marqueeCurYPx.load(std::memory_order_acquire);
            const bool isCrossing = (cx < sx) || stretchMode;
            const float x0 = std::clamp(static_cast<float>((std::min)(sx, cx)), 0.0f, W);
            const float y0 = std::clamp(static_cast<float>((std::min)(sy, cy)), topUITotalHeightPx, std::max(topUITotalHeightPx, H - statusBarHeightPx));
            const float x1 = std::clamp(static_cast<float>((std::max)(sx, cx)), 0.0f, W);
            const float y1 = std::clamp(static_cast<float>((std::max)(sy, cy)), topUITotalHeightPx, std::max(topUITotalHeightPx, H - statusBarHeightPx));
            const float boxW = std::max(1.0f, x1 - x0);
            const float boxH = std::max(1.0f, y1 - y0);
            // Window (L->R) = translucent blue + solid border; Crossing (R->L) = translucent green + dashed border.
            const uint32_t fillColor = isCrossing ? 0x2845A028u : 0x28D47800u;
            const uint32_t borderColor = isCrossing ? 0xFF45A028u : 0xFFD47800u;
            pushRect(x0, y0, boxW, boxH, fillColor);
            if (!isCrossing) {
                pushRect(x0, y0, boxW, 1.0f, borderColor);
                pushRect(x0, y1 - 1.0f, boxW, 1.0f, borderColor);
                pushRect(x0, y0, 1.0f, boxH, borderColor);
                pushRect(x1 - 1.0f, y0, 1.0f, boxH, borderColor);
            } else {
                constexpr float kDash = 6.0f;
                constexpr float kStep = 10.0f;
                for (float dx = 0.0f; dx < boxW; dx += kStep) {
                    const float segW = std::min(kDash, boxW - dx);
                    pushRect(x0 + dx, y0, segW, 1.0f, borderColor);
                    pushRect(x0 + dx, y1 - 1.0f, segW, 1.0f, borderColor);
                }
                for (float dy = 0.0f; dy < boxH; dy += kStep) {
                    const float segH = std::min(kDash, boxH - dy);
                    pushRect(x0, y0 + dy, 1.0f, segH, borderColor);
                    pushRect(x1 - 1.0f, y0 + dy, 1.0f, segH, borderColor);
                }
            }
        }

        if (textCreationMode && page2DViewSlot >= 0 &&
            tab.cad2d->textCreationHasAnchor.load(std::memory_order_acquire) &&
            ((GetTickCount64() / 500ULL) % 2ULL) == 0ULL) {
            int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
            if (GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop) &&
                viewportWidth > 0 && viewportHeight > 0) {
                const Cad2DViewState& view = tab.viewports[page2DViewSlot].page2DView;
                const float zoom = std::max(
                    view.zoomPixelsPerCU.load(std::memory_order_acquire),
                    kCad2DZoomMinPixelsPerCU);
                const double centerX = view.centerXCU.load(std::memory_order_acquire);
                const double centerY = view.centerYCU.load(std::memory_order_acquire);
                const double anchorX = tab.cad2d->textCreationXCU.load(std::memory_order_acquire);
                const double anchorY = tab.cad2d->textCreationYCU.load(std::memory_order_acquire);
                std::string draftText;
                {
                    std::lock_guard<std::mutex> lock(tab.cad2d->toolDraftMutex);
                    draftText = tab.cad2d->textCreationDraft;
                }

                float caretOffsetCU = 0.0f;
                if (!draftText.empty()) {
                    const float textScale = 9.0f / NotoSansMSDF_Size;
                    float cursorXCU = 0.0f;
                    float minX = FLT_MAX;
                    float maxX = -FLT_MAX;
                    bool hasGlyphBounds = false;
                    for (unsigned char c : draftText) {
                        if (c > 0x7F) continue;
                        const auto glyphIt = glyphLookup.find(static_cast<char32_t>(c));
                        if (glyphIt == glyphLookup.end()) continue;

                        const Glyph& glyph = glyphIt->second;
                        if (glyph.width > 0 && glyph.height > 0) {
                            const float x0 = cursorXCU + static_cast<float>(glyph.bearingX) * textScale;
                            const float x1 = x0 + static_cast<float>(glyph.width) * textScale;
                            minX = std::min(minX, x0);
                            maxX = std::max(maxX, x1);
                            hasGlyphBounds = true;
                        }
                        cursorXCU += static_cast<float>(glyph.advanceX) * textScale;
                    }
                    const float alignX = hasGlyphBounds ? -(minX + maxX) * 0.5f : -cursorXCU * 0.5f;
                    caretOffsetCU = cursorXCU + alignX;
                }

                const float caretScreenX = static_cast<float>((double)viewportWidth * 0.5 +
                    (anchorX + (double)caretOffsetCU - centerX) * (double)zoom);
                const float caretScreenY = static_cast<float>((double)viewportTop +
                    (double)viewportHeight * 0.5 - (anchorY - centerY) * (double)zoom);

                if (caretScreenX >= 0.0f && caretScreenX < static_cast<float>(viewportWidth) &&
                    caretScreenY >= static_cast<float>(viewportTop) &&
                    caretScreenY < static_cast<float>(viewportTop + viewportHeight)) {
                    const float caretHeight = std::clamp(9.0f * zoom, 10.0f,
                        std::max(10.0f, static_cast<float>(viewportHeight)));
                    const float caretWidth = 2.0f;
                    const float caretX = std::clamp(caretScreenX - caretWidth * 0.5f,
                        0.0f, std::max(0.0f, W - caretWidth));
                    const float caretY = std::clamp(caretScreenY - caretHeight * 0.5f,
                        static_cast<float>(viewportTop),
                        std::max(static_cast<float>(viewportTop),
                            static_cast<float>(viewportTop + viewportHeight) - caretHeight));
                    pushRect(caretX, caretY, caretWidth, caretHeight, 0xFF000000u);
                }
            }
        }
    }

    if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS &&
        activeInternalSubTabType == VishwakarmaStorage::ObjectType::Scene3D) {
        DATASETTAB& tab = allTabs[activeTabIndex];
        const auto primitiveType = static_cast<VishwakarmaStorage::ObjectType>(
            tab.activePrimitive3DPlacementType.load(std::memory_order_acquire));
        Commands cursorCommand = Commands::INVALID;
        switch (primitiveType) {
        case VishwakarmaStorage::ObjectType::Cuboid:
            cursorCommand = Commands::CREATE_CUBOID;
            break;
        case VishwakarmaStorage::ObjectType::Cylinder:
            cursorCommand = Commands::CREATE_CYLINDER;
            break;
        case VishwakarmaStorage::ObjectType::Sphere:
            cursorCommand = Commands::CREATE_SPHERE;
            break;
        case VishwakarmaStorage::ObjectType::Pyramid:
            cursorCommand = Commands::CREATE_PYRAMID;
            break;
        case VishwakarmaStorage::ObjectType::Cone:
            cursorCommand = Commands::CREATE_CONE;
            break;
        case VishwakarmaStorage::ObjectType::Torus:
            cursorCommand = Commands::CREATE_TORUS;
            break;
        case VishwakarmaStorage::ObjectType::Ellipsoid:
            cursorCommand = Commands::CREATE_ELLIPSOID;
            break;
        default:
            break;
        }

        if (cursorCommand != Commands::INVALID) {
            const float cursorIconSize = iconSizePx;
            const float cursorIconGap = 6.0f;
            const char32_t cursorIcon =
                SVGIconRenderer::IconForID(static_cast<uint32_t>(cursorCommand));
            const float iconX = std::clamp(
                input.mouseX - cursorIconSize * 0.5f, 0.0f, std::max(0.0f, W - cursorIconSize));
            const float iconY = std::clamp(
                input.mouseY + cursorIconGap, 0.0f, std::max(0.0f, H - cursorIconSize));
            PushIcon(ctx, iconX, iconY, cursorIconSize, cursorIconSize, cursorIcon, 0xFF000000u, uiRes);
        }
    }

    // Zoom Window mode cursor: trail the command icon while the mode waits for its 2 corner
    // clicks. Unlike primitive placement this applies to both Scene3D and Page2D views.
    if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS &&
        (activeInternalSubTabType == VishwakarmaStorage::ObjectType::Scene3D ||
         activeInternalSubTabType == VishwakarmaStorage::ObjectType::Page2D) &&
        allTabs[activeTabIndex].zoomWindowMode.load(std::memory_order_acquire)) {
        const float cursorIconSize = iconSizePx;
        const float cursorIconGap = 6.0f;
        const char32_t cursorIcon =
            SVGIconRenderer::IconForID(static_cast<uint32_t>(Commands::ZOOM_WINDOW));
        const float iconX = std::clamp(
            input.mouseX - cursorIconSize * 0.5f, 0.0f, std::max(0.0f, W - cursorIconSize));
        const float iconY = std::clamp(
            input.mouseY + cursorIconGap, 0.0f, std::max(0.0f, H - cursorIconSize));
        PushIcon(ctx, iconX, iconY, cursorIconSize, cursorIconSize, cursorIcon, 0xFF000000u, uiRes);
    }

    /* SNAP HOVER MARKER (snapping.md sections 12 and 13). The engineering thread resolved this with
    the same call the next click will make, so the glyph is a promise the click keeps.

    Drawn only in the view that produced it: the state carries its sub-tab slot, and a marker from
    another view would sit on this one's drawing pointing at nothing. */
    if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS &&
        (activeInternalSubTabType == VishwakarmaStorage::ObjectType::Scene3D ||
         activeInternalSubTabType == VishwakarmaStorage::ObjectType::Page2D)) {
        const DATASETTAB& tab = allTabs[activeTabIndex];
        if (tab.snapHover.valid.load(std::memory_order_acquire) &&
            tab.snapHover.subTabSlot.load(std::memory_order_acquire) == InputViewSlot(tab)) {
            const auto kind = static_cast<SnapKind>(tab.snapHover.kind.load(std::memory_order_acquire));
            const float markerSize = iconSizePx;
            const float markerX = std::clamp(
                (float)tab.snapHover.screenX.load(std::memory_order_acquire) - markerSize * 0.5f,
                0.0f, std::max(0.0f, W - markerSize));
            const float markerY = std::clamp(
                (float)tab.snapHover.screenY.load(std::memory_order_acquire) - markerSize * 0.5f,
                0.0f, std::max(0.0f, H - markerSize));
            PushIcon(ctx, markerX, markerY, markerSize, markerSize,
                SVGIconRenderer::IconForID(SnapMarkerIconForKind(kind)),
                uiActiveColors.actionLatchedBackground, uiRes);

            // The name, once the point has held still long enough that a label is information
            // rather than flicker.
            const uint64_t nowMs = GetTickCount64();   // Same clock the writer used.
            const uint64_t sinceMs = tab.snapHover.sinceMs.load(std::memory_order_acquire);
            if (nowMs >= sinceMs && nowMs - sinceMs >= kSnapHoverLabelDelayMs) {
                const char32_t* labelText = LocalizedUIString(SnapMarkerLabelForKind(kind));
                const float labelWidth = MeasureUIStringWidth(labelText, uiTextScale);
                const float labelX = std::clamp(markerX + markerSize + 4.0f, 0.0f,
                    std::max(0.0f, W - labelWidth));
                pushTextClipped(labelX, textBaselineY(markerY, markerSize, uiTextScale),
                    labelText, labelWidth + 1.0f, uiActiveColors.actionLatchedBackground, uiTextScale);
            }
        }
    }

    // Direct Numerical Input floating pill: drawn as the FINAL overlay after all 2D/3D content,
    // trailing tool icon, and snap marker so typing triggers zero GPU page activity.
    auto measureAsciiWidth = [&](const char* s, float scale) -> float {
        if (!s) return 0.0f;
        float w = 0.0f;
        for (const char* p = s; *p; ++p) {
            auto it = glyphLookup.find(static_cast<char32_t>(static_cast<unsigned char>(*p)));
            if (it != glyphLookup.end()) w += static_cast<float>(it->second.advanceX) * scale;
        }
        return w;
    };

    DirectNumericOverlaySnapshot numOverlaySnap{};
    bool hasNumOverlaySnap = false;
    int32_t numOverlayRenderSlot = -1;
    if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS &&
        (activeInternalSubTabType == VishwakarmaStorage::ObjectType::Page2D ||
         activeInternalSubTabType == VishwakarmaStorage::ObjectType::Scene3D)) {
        const DATASETTAB& tab = allTabs[activeTabIndex];
        numOverlaySnap = tab.directNumericOverlay.Read();
        numOverlayRenderSlot = FindPublishedSubTabSlot(tab, activeInternalSubTabMemoryId);
        hasNumOverlaySnap = true;
    }

    if (hasNumOverlaySnap && numOverlaySnap.active &&
        numOverlaySnap.subTabSlot == numOverlayRenderSlot &&
        numOverlaySnap.slotCount > 0) {
        const float pillScale = uiTextScale * 0.92f;
        const float pillPadX = 6.0f;
        const float pillH = std::round(std::max(18.0f, uiTextScale * NotoSansMSDF_Size * 1.45f));
        const char* prefix = numOverlaySnap.polarMode ? "" :
                             (numOverlaySnap.relativeMode ? "@ " : "# ");
        const float prefixW = prefix[0] ? measureAsciiWidth(prefix, pillScale) : 0.0f;
        const char* sepText = numOverlaySnap.polarMode ? " < " : " , ";
        const float sepW = measureAsciiWidth(sepText, pillScale);
        const float caretW = 1.5f;

        float totalW = pillPadX * 2.0f + prefixW;
        const uint8_t count = (std::min)(numOverlaySnap.slotCount, static_cast<uint8_t>(3));
        for (uint8_t i = 0; i < count; ++i) {
            if (i > 0) totalW += sepW;
            totalW += measureAsciiWidth(numOverlaySnap.slots[i].label, pillScale) + 2.0f;
            totalW += std::max(measureAsciiWidth(numOverlaySnap.slots[i].text, pillScale), 18.0f);
            if (i == numOverlaySnap.activeSlot) totalW += caretW + 2.0f;
        }
        totalW = std::ceil(totalW);

        const float belowOffsetY = iconSizePx + 10.0f;
        const float minY = topUITotalHeightPx + 2.0f;
        const float maxY = std::max(minY, H - statusBarHeightPx - pillH - 2.0f);
        const float pillX = std::clamp(
            std::round(input.mouseX - totalW * 0.5f),
            2.0f, std::max(2.0f, W - totalW - 2.0f));
        const float pillY = std::clamp(
            std::round(input.mouseY + belowOffsetY),
            minY, maxY);

        const uint32_t pillBg = 0xF8FFFFFFu;
        const uint32_t pillBorder = numOverlaySnap.valid
            ? uiActiveColors.actionLatchedPillBorder
            : 0xFF2B2BE5u; // Red in ABGR when invalid
        pushRect(pillX, pillY, totalW, pillH, pillBg);
        pushRect(pillX, pillY, totalW, 1.0f, pillBorder);
        pushRect(pillX, pillY + pillH - 1.0f, totalW, 1.0f, pillBorder);
        pushRect(pillX, pillY, 1.0f, pillH, pillBorder);
        pushRect(pillX + totalW - 1.0f, pillY, 1.0f, pillH, pillBorder);

        const float baseY = textBaselineY(pillY + 1.0f, pillH - 2.0f, pillScale);
        const uint32_t labelColor = 0xFF666666u;
        const uint32_t liveColor = 0xFF888888u;
        const uint32_t errColor = 0xFF2B2BE5u;
        const bool caretVisible = ((GetTickCount64() / 500ULL) % 2ULL) == 0ULL;

        float curX = pillX + pillPadX;
        if (prefix[0]) {
            PushWidgetText(ctx, uiRes, curX, baseY, prefix, prefixW + 2.0f, labelColor, pillScale);
            curX += prefixW;
        }
        for (uint8_t i = 0; i < count; ++i) {
            if (i > 0) {
                PushWidgetText(ctx, uiRes, curX, baseY, sepText, sepW + 2.0f, labelColor, pillScale);
                curX += sepW;
            }
            const DirectNumericSlotSnapshot& slot = numOverlaySnap.slots[i];
            const float lblW = measureAsciiWidth(slot.label, pillScale);
            PushWidgetText(ctx, uiRes, curX, baseY, slot.label, lblW + 2.0f, labelColor, pillScale);
            curX += lblW + 2.0f;

            const bool isActive = (i == numOverlaySnap.activeSlot);
            const uint32_t valColor = !slot.valid ? errColor :
                ((slot.locked || isActive) ? uiActiveColors.actionText : liveColor);
            const float valW = measureAsciiWidth(slot.text, pillScale);
            PushWidgetText(ctx, uiRes, curX, baseY, slot.text, valW + 2.0f, valColor, pillScale);
            curX += std::max(valW, 18.0f);
            if (isActive) {
                if (caretVisible) {
                    const float caretH = std::max(10.0f, pillH - 6.0f);
                    pushRect(std::round(curX), std::round(pillY + (pillH - caretH) * 0.5f),
                        caretW, caretH, uiActiveColors.actionText);
                }
                curX += caretW + 2.0f;
            }
        }
    }

    // Bottom status bar: active tool & short prompt (read lock-free from per-tab atomics).
    if (statusBarHeightPx > 0.0f && H > topUITotalHeightPx + statusBarHeightPx) {
        const float barY = H - statusBarHeightPx;
        pushRect(0.0f, barY, W, statusBarHeightPx, uiActiveColors.internalTabBackground);
        pushRect(0.0f, barY, W, 1.0f, uiActiveColors.internalTabBorder);

        const char* activeToolLabel = "Select";
        const char* activeToolHint = nullptr;

        if (activeTabIndex >= 0 && ApplicationTab::IsApplicationTab(static_cast<uint64_t>(activeTabIndex))) {
            activeToolLabel = "Application Hub";
        } else if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS) {
            const DATASETTAB& tab = allTabs[activeTabIndex];
            if (tab.zoomWindowMode.load(std::memory_order_acquire)) {
                activeToolLabel = "Zoom Window";
                activeToolHint = "Pick two opposite corners (click Zoom Window again to exit)";
            } else if (activeInternalSubTabType == VishwakarmaStorage::ObjectType::Page2D && tab.cad2d) {
                const auto tk = static_cast<Cad2DTransformKind>(
                    tab.cad2d->transform2DKind.load(std::memory_order_acquire));
                if (tab.cad2d->lineCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Create Line 2D";
                    activeToolHint = "Pick start and end points (click Line again to exit)";
                } else if (tab.cad2d->polylineCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Create Polyline 2D";
                    activeToolHint = "Pick vertices, C or click start to close, Right-click/Enter to finish";
                } else if (tab.cad2d->polygonCreationMode.load(std::memory_order_acquire)) {
                    switch (tab.cad2d->polygonCreationSegmentCount.load(std::memory_order_acquire)) {
                    case 3u:  activeToolLabel = "Create Triangle 2D"; break;
                    case 5u:  activeToolLabel = "Create Pentagon 2D"; break;
                    case 6u:  activeToolLabel = "Create Hexagon 2D";  break;
                    case 7u:  activeToolLabel = "Create Heptagon 2D"; break;
                    case 8u:  activeToolLabel = "Create Octagon 2D";  break;
                    default:  activeToolLabel = "Create Polygon 2D";  break;
                    }
                    activeToolHint = "Pick center and vertex point (Esc to exit)";
                } else if (tab.cad2d->rectangleCreationMode.load(std::memory_order_acquire)) {
                    const uint8_t cpType = tab.cad2d->rectangleCreationControlPointType.load(std::memory_order_acquire);
                    if (cpType == 1) {
                        activeToolLabel = "Create Rectangle (Opposite Corners)";
                        activeToolHint = "Pick two opposite corners (Esc to exit)";
                    } else {
                        activeToolLabel = "Create Rectangle (Center & Size)";
                        activeToolHint = "Pick center point, then corner (Esc to exit)";
                    }
                } else if (tab.cad2d->pointCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Create Point 2D";
                    activeToolHint = "Click to place point (Esc to exit)";
                } else if (tab.cad2d->trimMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Trim 2D";
                    activeToolHint = "Click segment/arc to trim against cutting edges (Esc to exit)";
                } else if (tab.cad2d->extendMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Extend 2D";
                    activeToolHint = "Click near end of line/polyline/arc to extend (Esc to exit)";
                } else if (tab.cad2d->stretchMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Stretch 2D";
                    const uint32_t sStep = tab.cad2d->stretchStep.load(std::memory_order_acquire);
                    if (sStep <= 1) {
                        activeToolHint = "Drag or click two corners for stretch window (Esc to exit)";
                    } else if (sStep == 2) {
                        activeToolHint = "Pick base point (Esc to exit)";
                    } else {
                        activeToolHint = "Pick destination point or type displacement (Esc to exit)";
                    }
                } else if (tab.cad2d->circleCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Create Circle 2D";
                    activeToolHint = "Pick center and radius point";
                } else if (tab.cad2d->ellipseCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Create Ellipse 2D";
                    activeToolHint = "Pick center and axes";
                } else if (tab.cad2d->arcCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Create Arc 2D";
                    activeToolHint = "Pick arc points";
                } else if (tab.cad2d->textCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Create Text 2D";
                    activeToolHint = "Click to place anchor, type text, Enter to commit";
                } else if (tab.cad2d->dimensionCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Dimension 2D";
                    activeToolHint = "Pick P1, P2, then offset (Shift = Aligned, Esc to exit)";
                } else if (tab.cad2d->radiusDimCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Radius Dimension 2D";
                    activeToolHint = "Pick circle/arc (or center + radius), then place label";
                } else if (tab.cad2d->leaderCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Leader 2D";
                    activeToolHint = "Pick arrow tip + points; Enter/Right-click to type text";
                } else if (tab.cad2d->filletMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Fillet 2D";
                    activeToolHint = "Pick two lines to round corner (Radius in right pane, Esc to exit)";
                } else if (tab.cad2d->chamferMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Chamfer 2D";
                    activeToolHint = "Pick two lines to bevel corner (Distances in right pane, Esc to exit)";
                } else if (tab.cad2d->arrayMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Array 2D";
                    activeToolHint = "Adjust settings in right pane; Polar: pick center; Apply/Enter to commit";
                } else if (tab.cad2d->hatchCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Hatch 2D";
                    activeToolHint = "Select closed shapes + Enter, or switch to Pick Point in right pane";
                } else if (tab.cad2d->nurbsCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "NURBS 2D";
                    activeToolHint = "Pick points; Enter/Right-click = open, C = closed (Esc to exit)";
                } else if (tab.cad2d->grid2DCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Grid 2D";
                    activeToolHint = "Click origin to place grid (spacings/labels in right pane)";
                } else if (tab.cad2d->revCloudCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "RevCloud 2D";
                    activeToolHint = "Rect: 2 clicks | Poly: multi-click + Enter | Free: drag";
                } else if (tab.cad2d->paragraphCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Paragraph 2D";
                    activeToolHint = "Pick anchor + width, type text (Enter = newline, Ctrl+Enter = commit)";
                } else if (tab.cad2d->tableCreationMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Table 2D";
                    activeToolHint = "Click insertion corner to place table (dimensions in right pane)";
                } else if (tab.cad2d->assetInsertMode.load(std::memory_order_acquire)) {
                    activeToolLabel = "Insert Asset 2D";
                    activeToolHint = "Click on Page2D to place selected asset";
                } else if (tk == Cad2DTransformKind::Copy) {
                    activeToolLabel = "Copy 2D";
                    activeToolHint = "Pick base point and destination";
                } else if (tk == Cad2DTransformKind::Offset) {
                    activeToolLabel = "Offset 2D";
                    activeToolHint = "Pick offset side / distance";
                } else if (tk == Cad2DTransformKind::Mirror) {
                    activeToolLabel = "Mirror 2D";
                    activeToolHint = "Pick two points defining the mirror axis";
                } else if (tk == Cad2DTransformKind::Rotate) {
                    activeToolLabel = "Rotate 2D";
                    activeToolHint = "Pick center of rotation and target angle";
                } else if (tk == Cad2DTransformKind::Move) {
                    activeToolLabel = "Move 2D";
                    activeToolHint = "Pick base point and destination";
                } else if (tk == Cad2DTransformKind::Scale) {
                    activeToolLabel = "Scale 2D";
                    activeToolHint = "Pick base point, reference point, and target point";
                }
            } else if (activeInternalSubTabType == VishwakarmaStorage::ObjectType::Scene3D) {
                const auto prim = static_cast<VishwakarmaStorage::ObjectType>(
                    tab.activePrimitive3DPlacementType.load(std::memory_order_acquire));
                if (prim != VishwakarmaStorage::ObjectType::Unknown) {
                    activeToolLabel = VishwakarmaStorage::ObjectTypeDisplayName(prim);
                    activeToolHint = "Click in 3D view to place (click tool again to exit)";
                }
            }
        }

        const float padX = std::round(2.5f * pixelsPerMMx);
        const float textScaleStatus = uiTextScale * 0.92f;
        const float baseY = textBaselineY(barY + 1.0f, statusBarHeightPx - 1.0f, textScaleStatus);
        std::string statusLine = "Active Tool: ";
        statusLine += activeToolLabel;
        if (activeToolHint) {
            statusLine += "   |   ";
            statusLine += activeToolHint;
        }

        float rightReserveW = 0.0f;
        char coordBuf[128]{};
        if (hasNumOverlaySnap && numOverlaySnap.hasHoverCoord &&
            numOverlaySnap.subTabSlot == numOverlayRenderSlot) {
            auto cleanZero = [](double v) { return std::abs(v) < 0.005 ? 0.0 : v; };
            if (numOverlaySnap.is3D) {
                std::snprintf(coordBuf, sizeof(coordBuf), "X: %.2f   Y: %.2f   Z: %.2f",
                    cleanZero(numOverlaySnap.hoverX), cleanZero(numOverlaySnap.hoverY), cleanZero(numOverlaySnap.hoverZ));
            } else {
                std::snprintf(coordBuf, sizeof(coordBuf), "X: %.2f   Y: %.2f",
                    cleanZero(numOverlaySnap.hoverX), cleanZero(numOverlaySnap.hoverY));
            }
            const float coordW = measureAsciiWidth(coordBuf, textScaleStatus);
            const float coordX = std::max(padX, W - padX - coordW);
            PushWidgetText(ctx, uiRes, coordX, baseY, coordBuf, coordW + 2.0f,
                uiActiveColors.actionText, textScaleStatus);
            rightReserveW = coordW + 16.0f;
        }

        if (activeTabIndex >= 0 && activeTabIndex < MV_MAX_TABS &&
            !ApplicationTab::IsApplicationTab(static_cast<uint64_t>(activeTabIndex)) &&
            activeInternalSubTabType == VishwakarmaStorage::ObjectType::Page2D &&
            allTabs[activeTabIndex].cad2d) {
            const auto layerSnap = allTabs[activeTabIndex].cad2d->activeLayerStatus.Read();
            if (layerSnap.pageMemoryId != 0) {
                std::string layerLabel = "Layer: ";
                layerLabel += layerSnap.name[0] ? layerSnap.name : "Default";
                const bool layerWarn = (!layerSnap.isVisible || layerSnap.isLocked);
                if (!layerSnap.isVisible) layerLabel += " [Hidden]";
                if (layerSnap.isLocked) layerLabel += " [Locked]";
                const float layerW = measureAsciiWidth(layerLabel.c_str(), textScaleStatus);
                const float layerX = std::max(padX, W - padX - rightReserveW - layerW);
                const uint32_t layerColor = layerWarn ? 0xFF005CB8u : uiActiveColors.actionText; // Dark amber ABGR on warning
                PushWidgetText(ctx, uiRes, layerX, baseY, layerLabel.c_str(), layerW + 2.0f,
                    layerColor, textScaleStatus);
                rightReserveW += layerW + 18.0f;
            }
        }

        PushWidgetText(ctx, uiRes, padX, baseY, statusLine.c_str(),
            std::max(20.0f, W - 2.0f * padX - rightReserveW), uiActiveColors.actionText, textScaleStatus);

        window.bottomOverlayHeightPx.store(
            static_cast<uint32_t>(std::lround(statusBarHeightPx)), std::memory_order_release);
    } else {
        window.bottomOverlayHeightPx.store(0, std::memory_order_release);
    }

    // "Restart to Update" toast: the launcher's update thread has installed a newer verified
    // version folder ready for the next launch. Bottom-right corner, purely informational.
    if (SoftwareUpdateIsStagedForRestart()) {
        const char32_t* toastText = LocalizedUIString(UITextID::RestartToUpdate);
        const float toastPaddingXPx = 3.0f * pixelsPerMMx;
        const float toastMarginPx = 3.0f * pixelsPerMMy;
        const float toastHeightPx = buttonHeightPx;
        const float toastTextWidthPx = MeasureUIStringWidth(toastText, uiTextScale);
        const float toastWidthPx = toastTextWidthPx + 2.0f * toastPaddingXPx;
        const float toastX = W - toastWidthPx - toastMarginPx;
        const float toastY = contentBottomPx - toastHeightPx - toastMarginPx;
        PushRoundedRectangle(ctx, toastX, toastY, toastWidthPx, toastHeightPx,
            roundedCornerRadiusPx, 0xFF333333u, uiRes);
        pushTextClipped(toastX + toastPaddingXPx, textBaselineY(toastY, toastHeightPx, uiTextScale),
            toastText, toastTextWidthPx + 1.0f, 0xFFFFFFFFu, uiTextScale);
    }

    // Launch splash: a centred credit card shown for the first kSplashDurationMs of the run, from
    // the moment the GPU engine and every monitor's icon atlas came up (wWinMain sets the tick).
    // Purely informational — no hover, no click, no dismissal; it simply stops being drawn. Pushed
    // last so it lands on top of everything else in the frame's single draw call. English only:
    // two of the lines are URLs and one is a proper name, so there is nothing to localize.
    const uint64_t splashStartTick = g_splashOverlayStartTick.load(std::memory_order_relaxed);
    if (splashStartTick != 0) {
        if (GetTickCount64() - splashStartTick >= kSplashDurationMs) {
            g_splashOverlayStartTick.store(0, std::memory_order_relaxed); // Expired: skip every later frame.
        } else {
            static constexpr const char32_t* splashLines[] = {
                U"Developed with Love by Team INDIA",
                U"Lead by Ram Shanker",
                U"https://mv.ramshanker.in",
                U"https://github.com/ramshankerji/Vishwakarma",
            };
            constexpr size_t splashLineCount = std::size(splashLines);

            // 20 px at the UI_MIN_LAYOUT_DPI reference, scaling with DPI like every other UI dimension.
            const float splashTextHeightPx = std::round(20.0f * monitorDPIY / UI_MIN_LAYOUT_DPI);
            const float splashTextScale = TextScaleForHeight(splashTextHeightPx);
            const float splashLineHeightPx = splashTextHeightPx * 1.6f; // Text height plus leading.
            const float splashPaddingXPx = splashTextHeightPx * 1.5f;
            const float splashPaddingYPx = splashTextHeightPx * 0.8f;

            float splashLineWidthPx[splashLineCount] = {};
            float splashWidestLinePx = 0.0f;
            for (size_t i = 0; i < splashLineCount; ++i) {
                splashLineWidthPx[i] = MeasureUIStringWidth(splashLines[i], splashTextScale);
                splashWidestLinePx = std::max(splashWidestLinePx, splashLineWidthPx[i]);
            }

            const float splashHeightPx =
                splashLineHeightPx * (float)splashLineCount + 2.0f * splashPaddingYPx;
            // A logo flanks the text on both sides at 40 % of the card height, sitting on the card's
            // horizontal centreline. Layout is [pad][logo][pad][text][pad][logo][pad].
            const float splashLogoSizePx = std::round(splashHeightPx * 0.4f);
            const float splashWidthPx =
                splashWidestLinePx + 2.0f * splashLogoSizePx + 4.0f * splashPaddingXPx;
            const float splashX = std::round((W - splashWidthPx) * 0.5f);
            const float splashY = std::round((H - splashHeightPx) * 0.5f);

            PushRoundedRectangle(ctx, splashX, splashY, splashWidthPx, splashHeightPx,
                roundedCornerRadiusPx * 2.0f, kSplashBackgroundColor, uiRes);
            const float splashLogoY = splashY + (splashHeightPx - splashLogoSizePx) * 0.5f;
            PushIcon(ctx, splashX + splashPaddingXPx, splashLogoY,
                splashLogoSizePx, splashLogoSizePx, kSplashLogoCodepoint, 0xFFFFFFFFu, uiRes);
            PushIcon(ctx, splashX + splashWidthPx - splashPaddingXPx - splashLogoSizePx, splashLogoY,
                splashLogoSizePx, splashLogoSizePx, kSplashLogoCodepoint, 0xFFFFFFFFu, uiRes);
            for (size_t i = 0; i < splashLineCount; ++i) {
                const float lineY = splashY + splashPaddingYPx + splashLineHeightPx * (float)i;
                const float lineX = std::round(splashX + (splashWidthPx - splashLineWidthPx[i]) * 0.5f);
                pushTextClipped(lineX, textBaselineY(lineY, splashLineHeightPx, splashTextScale),
                    splashLines[i], splashLineWidthPx[i] + 1.0f, kSplashTextColor, splashTextScale,
                    i == 0);
            }
        }
    }
}
