// Copyright (c) 2025-2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>
#include <iostream>

#include "डेटा.h"
#include "colors.h"

/*
This file represents our 2D CAD Modules. These are the only ~20 entity we are going to have in 2D.
We are going to optimize the hell out of them.
Target CHALLENGE: Any combination of 100k Elements in 8 mili-seconds (125 fps) at 4K resolution.

TWO GENERATIONS LIVE IN THIS FILE, and the split is deliberate.

PART 1 is the Page2D object model that is actually in service. It was written during the Page2D
MVP and, until now, sat in RenderPage2D.h - a rendering header. That was the wrong home: the 3D
half keeps its engineering objects in डेटा-सामान्य-3D.h and its rendering structs in
RenderScene3D.h, which defines no engineering object at all. The 2D half had them in one file, so
PropertyPane.cpp had to include a RENDER header to see the object model. Part 1 is that content,
moved here unchanged. RenderPage2D.h now includes this file and keeps only what is genuinely
rendering: the GPU record ABI, view constants, and the copy-thread command queue.

PART 2 is the ORIGINAL 2D schema, below. None of it is in service - not one of those types is
referenced anywhere in the application. It is kept, annotated, because it is not superseded
junk: it carries design the shipped MVP went around rather than through. Layers, line types,
indexed colour palettes and back-to-front draw order are all in Part 2 and absent from Part 1,
and roughly half its types (DIMENSION, LEADER, NURBS, TABLE, HATCH_STYLE, POINT2D) have no Part 1
counterpart at all. Merging the two is a design decision per field - MVP-deferred versus
genuinely superseded - not a refactor, and it belongs with the object-model migration described
at mv.ramshanker.in/software/2drendering, "The 2D object model".

Every Part 2 struct is annotated with its Part 1 replacement, or with the fact that it has none.
*/

/* ================================================================================================
   PART 1 - THE LIVE Page2D OBJECT MODEL
   These are the nine record types the application actually creates, edits, draws and persists.
   Moved here from RenderPage2D.h; the field layouts are unchanged.

   They all derive META_DATA, so identity is shared with the 3D world. What is NOT yet shared is
   residency - see the note on Cad2DLineRecordCPU below.
   ============================================================================================= */

enum class Cad2DPrintThicknessMode : uint8_t {
    ModelComputerUnit = 0, // thickness is in Page2D ComputerUnits and zooms with the drawing
    ScreenPixel = 1,       // thickness is fixed in screen pixels
    PaperMM = 2            // thickness is millimeters converted through monitor DPI
};
using Cad2DLineWeightMode = Cad2DPrintThicknessMode;

enum class Cad2DLineType : uint8_t {
    Solid   = 0,
    Dashed  = 1,
    Center  = 2,
    Hidden  = 3,
    DashDot = 4,
    Dotted  = 5,
    Phantom = 6
};

enum class Cad2DPropertySource : uint8_t {
    ByUser      = 0, // Default 0 so legacy / zero-init records read own values directly
    ByLayer     = 1,
    ByGenerator = 2,
    ByPage2D    = 3,
    ByFile      = 4
};

// Compact 32-bit propertyMode packing (3 bits per property; remaining 23 bits reserved 0):
//   bits 0..2 : Color origin
//   bits 3..5 : LineType origin
//   bits 6..8 : PrintThickness origin
constexpr uint32_t kCad2DPropSourceMask = 0x7u;
constexpr uint32_t kCad2DColorSourceShift = 0u;
constexpr uint32_t kCad2DLineTypeSourceShift = 3u;
constexpr uint32_t kCad2DPrintThicknessSourceShift = 6u;

constexpr Cad2DPropertySource Cad2DGetColorSource(uint32_t mode) noexcept {
    return static_cast<Cad2DPropertySource>((mode >> kCad2DColorSourceShift) & kCad2DPropSourceMask);
}
constexpr uint32_t Cad2DSetColorSource(uint32_t mode, Cad2DPropertySource src) noexcept {
    return (mode & ~(kCad2DPropSourceMask << kCad2DColorSourceShift)) |
           ((static_cast<uint32_t>(src) & kCad2DPropSourceMask) << kCad2DColorSourceShift);
}
constexpr Cad2DPropertySource Cad2DGetLineTypeSource(uint32_t mode) noexcept {
    return static_cast<Cad2DPropertySource>((mode >> kCad2DLineTypeSourceShift) & kCad2DPropSourceMask);
}
constexpr uint32_t Cad2DSetLineTypeSource(uint32_t mode, Cad2DPropertySource src) noexcept {
    return (mode & ~(kCad2DPropSourceMask << kCad2DLineTypeSourceShift)) |
           ((static_cast<uint32_t>(src) & kCad2DPropSourceMask) << kCad2DLineTypeSourceShift);
}
constexpr Cad2DPropertySource Cad2DGetPrintThicknessSource(uint32_t mode) noexcept {
    return static_cast<Cad2DPropertySource>((mode >> kCad2DPrintThicknessSourceShift) & kCad2DPropSourceMask);
}
constexpr uint32_t Cad2DSetPrintThicknessSource(uint32_t mode, Cad2DPropertySource src) noexcept {
    return (mode & ~(kCad2DPropSourceMask << kCad2DPrintThicknessSourceShift)) |
           ((static_cast<uint32_t>(src) & kCad2DPropSourceMask) << kCad2DPrintThicknessSourceShift);
}

constexpr uint32_t kCad2DPropertyModeAllByLayer =
    (static_cast<uint32_t>(Cad2DPropertySource::ByLayer) << kCad2DColorSourceShift) |
    (static_cast<uint32_t>(Cad2DPropertySource::ByLayer) << kCad2DLineTypeSourceShift) |
    (static_cast<uint32_t>(Cad2DPropertySource::ByLayer) << kCad2DPrintThicknessSourceShift);

enum class Cad2DDimensionKind : uint8_t {
    LinearHorizontal = 0,
    LinearVertical   = 1,
    Aligned          = 2,
    Radius           = 3
};

enum class Cad2DTextJustification : uint32_t {
    TopLeft = 0,
    TopMiddle = 1,
    TopRight = 2,
    MiddleLeft = 3,
    Center = 4,
    MiddleRight = 5,
    BottomLeft = 6,
    BottomCenter = 7,
    BottomRight = 8
};

struct Cad2DPoint2D {
    double x = 0.0;
    double y = 0.0;
};

/* Arena-resident dynamic buffers for variable-length 2D fields (polyline points & text UTF-8).
Allocated inside ArenaPageType::DynamicBlob with a 16-byte DynamicBlobHeader carrying the owning
META_DATA::memoryID and slotKind so individual DynamicBlob pages can be compacted without scanning
the tab. Because neither holds a CRT-heap pointer, all nine Cad2D*RecordCPU structs are trivially
destructible and decommit with zero leaks on notifyTabClosed. */
struct ArenaPoint2DArray {
    ByteArrayData blob{ राम::kInvalidChunkIndex, 0, 0 }; // blob.size = count * sizeof(Cad2DPoint2D)

    uint32_t count() const { return blob.size / static_cast<uint32_t>(sizeof(Cad2DPoint2D)); }
    bool empty() const { return count() == 0; }

    const Cad2DPoint2D* data() const {
        if (blob.size == 0 || blob.chunkIndex == राम::kInvalidChunkIndex) return nullptr;
        return reinterpret_cast<const Cad2DPoint2D*>(cpu.AddressOf(blob.chunkIndex, blob.offset));
    }
    Cad2DPoint2D* data() {
        if (blob.size == 0 || blob.chunkIndex == राम::kInvalidChunkIndex) return nullptr;
        return reinterpret_cast<Cad2DPoint2D*>(cpu.AddressOf(blob.chunkIndex, blob.offset));
    }

    void assign(uint32_t memoryGroupNo, uint64_t ownerMemoryID,
        const Cad2DPoint2D* src, uint32_t pointCount) {
        release();
        if (!src || pointCount == 0) return;
        const uint64_t bytes = static_cast<uint64_t>(pointCount) * sizeof(Cad2DPoint2D);
        if (bytes > Optional64::kMaxDynamicPropertyBytes) return;
        std::byte* dst = cpu.AllocateDynamicBlob(static_cast<uint32_t>(bytes), memoryGroupNo,
            ownerMemoryID, DynamicBlobSlotKind::PolylinePoints, 0);
        std::memcpy(dst, src, static_cast<size_t>(bytes));
        blob = { cpu.ChunkIndexOf(dst), cpu.OffsetInChunkOf(dst), static_cast<uint32_t>(bytes) };
    }

    void release() {
        if (blob.size != 0 && blob.chunkIndex != राम::kInvalidChunkIndex) {
            cpu.Free(cpu.AddressOf(blob.chunkIndex, blob.offset));
        }
        blob = { राम::kInvalidChunkIndex, 0, 0 };
    }
};

struct ArenaUtf8Text {
    ByteArrayData blob{ राम::kInvalidChunkIndex, 0, 0 }; // UTF-8 byte sequence (blob.size bytes)

    uint32_t size() const { return blob.size; }
    bool empty() const { return blob.size == 0; }

    const char* data() const {
        if (blob.size == 0 || blob.chunkIndex == राम::kInvalidChunkIndex) return nullptr;
        return reinterpret_cast<const char*>(cpu.AddressOf(blob.chunkIndex, blob.offset));
    }
    std::string_view view() const {
        const char* p = data();
        return p ? std::string_view(p, blob.size) : std::string_view{};
    }

    void assign(uint32_t memoryGroupNo, uint64_t ownerMemoryID, const char* src, uint32_t byteLen) {
        release();
        if (!src || byteLen == 0) return;
        if (byteLen > Optional64::kMaxDynamicPropertyBytes) return;
        std::byte* dst = cpu.AllocateDynamicBlob(byteLen, memoryGroupNo,
            ownerMemoryID, DynamicBlobSlotKind::TextUtf8, 0);
        std::memcpy(dst, src, byteLen);
        blob = { cpu.ChunkIndexOf(dst), cpu.OffsetInChunkOf(dst), byteLen };
    }
    void assign(uint32_t memoryGroupNo, uint64_t ownerMemoryID, std::string_view sv) {
        assign(memoryGroupNo, ownerMemoryID, sv.data(), static_cast<uint32_t>(sv.size()));
    }

    void release() {
        if (blob.size != 0 && blob.chunkIndex != राम::kInvalidChunkIndex) {
            cpu.Free(cpu.AddressOf(blob.chunkIndex, blob.offset));
        }
        blob = { राम::kInvalidChunkIndex, 0, 0 };
    }
};

/* ALL NINE 2D RECORD TYPES DERIVE META_DATA AND LIVE IN THE CPU RAM ARENA (ArenaPageType::World2D).
See Migrate2DtoAreana.md and mv.ramshanker.in/software/2drendering, "The 2D object model".
All nine types are trivially destructible: variable-length payloads (polyline points, text UTF-8)
live in ArenaPageType::DynamicBlob with 16-byte self-describing headers carrying ownerMemoryID. */
struct Cad2DLineRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Line2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
    Cad2DLineRecordCPU() {
        dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Line2D);
    }
    double x1 = 0.0;
    double y1 = 0.0;
    double x2 = 0.0;
    double y2 = 0.0;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM; // 1 B
    Cad2DLineType lineType = Cad2DLineType::Solid;                                 // 1 B
    uint16_t layerIndex = 0;                                                       // 2 B (total 4 B)
    uint32_t propertyMode = 0;                                                     // 4 B

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};
static_assert(sizeof(Cad2DLineRecordCPU) == 120,
    "Cad2DLineRecordCPU grew - see 2Drendering.md, Measured sizes.");

struct Cad2DPolylineRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Polyline2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DPolylineSchemaVersion;
    Cad2DPolylineRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Polyline2D); }
    ArenaPoint2DArray points;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;
    uint8_t isClosed = 0; // Non-zero when closed (closing segment pts[n-1] -> pts[0]; requires >= 3 pts).

    void setPoints(const Cad2DPoint2D* src, uint32_t count) {
        points.assign(cpu.MemoryGroupOf(this), memoryID, src, count);
    }
    void setPoints(const std::vector<Cad2DPoint2D>& src) {
        points.assign(cpu.MemoryGroupOf(this), memoryID, src.data(), static_cast<uint32_t>(src.size()));
    }
    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DPolygonRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Polygon2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DPolygonSchemaVersion;
    Cad2DPolygonRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Polygon2D); }
    uint32_t lineSegmentCount = 4;
    double centerX = 0.0;
    double centerY = 0.0;
    double radius = 0.0;
    double rotationDegrees = 45.0;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DCircleRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Circle2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DCircleSchemaVersion;
    Cad2DCircleRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Circle2D); }
    double centerX = 0.0;
    double centerY = 0.0;
    double radius = 0.0;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DEllipseRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Ellipse2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DEllipseSchemaVersion;
    Cad2DEllipseRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Ellipse2D); }
    double centerX = 0.0;
    double centerY = 0.0;
    double radiusX = 0.0;
    double radiusY = 0.0;
    double rotationRadians = 0.0; // CCW rotation of the radius axes about the center.
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DArcRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Arc2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
    Cad2DArcRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Arc2D); }
    double centerX = 0.0;
    double centerY = 0.0;
    double radiusX = 0.0;
    double radiusY = 0.0;
    // CCW rotation of the radius axes about the center. Start/end stay world coordinates; the
    // sweep runs CCW between their parameter angles measured in the rotated local frame.
    double rotationRadians = 0.0;
    double startX = 0.0;
    double startY = 0.0;
    double endX = 0.0;
    double endY = 0.0;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DRectangleRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Rectangle2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DRectangleSchemaVersion;
    Cad2DRectangleRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Rectangle2D); }
    double centerX = 0.0;
    double centerY = 0.0;
    double width = 0.0;
    double height = 0.0;
    double rotationRadians = 0.0; // CCW rotation of the rectangle axes about the center.
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DPointRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Point2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DPointSchemaVersion;
    Cad2DPointRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Point2D); }
    double x = 0.0;
    double y = 0.0;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float sizePx = 5.0f;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DTextRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Text2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DTextSchemaVersion;
    Cad2DTextRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Text2D); }
    double x = 0.0;
    double y = 0.0;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float textHeightCU = 3.5f;
    float rotationRadians = 0.0f;
    uint64_t font = 0; // 0 = Noto Sans MVP font
    Cad2DTextJustification justification = Cad2DTextJustification::Center;
    float xOffsetCU = 0.0f;
    float yOffsetCU = 0.0f;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;
    ArenaUtf8Text text;

    void setText(std::string_view sv) {
        text.assign(cpu.MemoryGroupOf(this), memoryID, sv);
    }
    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DLayerRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Layer2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kLayer2DSchemaVersion;
    Cad2DLayerRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Layer2D); }
    char name[64] = "Default";
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint8_t isVisible = 1;
    uint8_t isLocked = 0;

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DDimensionRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Dimension2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DDimensionSchemaVersion;
    Cad2DDimensionRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Dimension2D); }
    double p1X = 0.0;
    double p1Y = 0.0;
    double p2X = 0.0;
    double p2Y = 0.0;
    double dimLineX = 0.0;
    double dimLineY = 0.0;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    float textHeightCU = 3.5f;
    float arrowSizeCU = 2.5f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;
    Cad2DDimensionKind kind = Cad2DDimensionKind::Aligned;
    ArenaUtf8Text textOverride;

    void setTextOverride(std::string_view sv) {
        textOverride.assign(cpu.MemoryGroupOf(this), memoryID, sv);
    }
    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

struct Cad2DLeaderRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Leader2D;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kGeometry2DLeaderSchemaVersion;
    Cad2DLeaderRecordCPU() { dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Leader2D); }
    ArenaPoint2DArray points;
    ArenaUtf8Text text;
    uint64_t colorRGBA12 = kCad2DDefaultColorRGBA12;
    float printThickness = 0.25f;
    float textHeightCU = 3.5f;
    float arrowSizeCU = 2.5f;
    Cad2DPrintThicknessMode printThicknessMode = Cad2DPrintThicknessMode::PaperMM;
    Cad2DLineType lineType = Cad2DLineType::Solid;
    uint16_t layerIndex = 0;
    uint32_t propertyMode = 0;

    void setPoints(const Cad2DPoint2D* src, uint32_t count) {
        points.assign(cpu.MemoryGroupOf(this), memoryID, src, count);
    }
    void setPoints(const std::vector<Cad2DPoint2D>& src) {
        points.assign(cpu.MemoryGroupOf(this), memoryID, src.data(), static_cast<uint32_t>(src.size()));
    }
    void setText(std::string_view sv) {
        text.assign(cpu.MemoryGroupOf(this), memoryID, sv);
    }
    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

// Non-parametric asset definition. Virtual container object: never rendered or hit-tested itself.
// Its master geometry is regular Cad2D*RecordCPU records with memoryIDGenerator = this memoryID and
// memoryIDContainer = 0 (so no page ever draws them). assetNumber is the user-visible numeric id.
struct Cad2DAssetDefinitionRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Asset2DDefinition;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kAsset2DDefinitionSchemaVersion;
    Cad2DAssetDefinitionRecordCPU() {
        dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Asset2DDefinition);
    }
    // memoryIDContainer and memoryIDGenerator stay 0: a definition is TAB-level, so no page holds
    // it and nothing generates it. BuildRowsFromTab writes its parent_id as 0 to match.
    uint32_t assetNumber = 0; // Random numeric id shown in the Insert Asset dropdown.
    double baseX = 0.0; // Insert base point: middle of the bounding box of the source objects.
    double baseY = 0.0; // Master geometry keeps source page coordinates; each insert places
                        // members at insert + R(rotation) * S(scale) * (master - base).

    bool encode(std::vector<uint8_t>& payload, std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload);
};

// One placed instance of an asset on a Page2D. Virtual container object: never rendered itself;
// its member records live on the page (memoryIDContainer = page) with memoryIDGenerator = this
// memoryID, so the draw side needs no asset awareness. Selection expands through the parent.
struct Cad2DAssetInsertRecordCPU : META_DATA {
    static constexpr VishwakarmaStorage::ObjectType storageObjectType = VishwakarmaStorage::ObjectType::Asset2DInsert;
    static constexpr uint16_t storageSchemaVersion = VishwakarmaStorage::kAsset2DInsertSchemaVersion;
    Cad2DAssetInsertRecordCPU() {
        dataType = static_cast<uint16_t>(VishwakarmaStorage::ObjectType::Asset2DInsert);
    }
    // memoryIDContainer is the owning Page2D. memoryIDGenerator stays 0: an insert is placed by a
    // user, not stamped out of anything.
    uint64_t definitionObjectId = 0; // Memory id of the Cad2DAssetDefinitionRecordCPU.
    double x = 0.0; // Insert point in page ComputerUnits.
    double y = 0.0;
    // Per-instance transform (schema v2), baked into the member records at placement:
    // member = insert + R(rotation) * S(scale) * (master - base). Negative scale = mirror.
    double scaleX = 1.0;
    double scaleY = 1.0;
    double rotationDegrees = 0.0; // Counter-clockwise.

    bool encode(uint64_t definitionId, std::vector<uint8_t>& payload,
        std::string* errorMessage = nullptr) const;
    bool decode(const std::vector<uint8_t>& payload, uint64_t& outDefinitionId);
};

// Arena decommit never invokes C++ destructors (notifyTabClosed decommits whole 4 MB chunks).
// Asserting trivial destructibility guarantees zero CRT-heap leaks across all nine 2D types.
static_assert(std::is_trivially_destructible_v<Cad2DLineRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DPolylineRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DPolygonRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DCircleRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DEllipseRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DArcRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DRectangleRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DPointRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DTextRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DLayerRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DDimensionRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DLeaderRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DAssetDefinitionRecordCPU>);
static_assert(std::is_trivially_destructible_v<Cad2DAssetInsertRecordCPU>);

/* ================================================================================================
   PART 2 - THE ORIGINAL 2D SCHEMA. NOT IN SERVICE. KEPT FOR THE MERGE.

   Nothing below is referenced anywhere in the application. Do not wire any of it up piecemeal;
   the merge with Part 1 is a per-field decision and wants doing in one pass.

   WHAT PART 1 DOES NOT HAVE, and these do - the reason this half is worth keeping:
     layerIndex ................ layers. Part 1 has no layer concept whatsoever.
     lineTypeIndex/Scale ....... dashed / centre / hidden line types. Absent from Part 1.
     backToFrontOrderNo ........ explicit draw order. Absent from Part 1.
     colorIndex ................ an indexed palette; Part 1 went direct with colorABGR.
     optionalFieldsFlags ....... the hand-rolled precursor to Optional64 (OptionalProperties.h),
                                 which now exists properly and would replace it.

   WHAT PART 1 HAS AND THESE DO NOT: container / owner ids, lineWeightMode's three modes,
   rotationRadians on arc and ellipse, text justification and offsets, isDeleted, schemaVersion.

   So neither half is a superset of the other. That is the whole difficulty.

   These also use META_DATA by COMPOSITION (a metaData member) rather than inheritance, which is
   the opposite of every 3D type. Inheritance is what the unification settles on.
   ============================================================================================= */

// DEAD. Replaced by Cad2DLineRecordCPU (Part 1).
// Carries over to the merge: layerIndex, lineTypeIndex, lineTypeScale, colorIndex,
// backToFrontOrderNo. Part 1's lineWeight + lineWeightMode supersede printThicknessMM.
struct SIMPLE_LINE {
    META_DATA metaData;

    //Mandatory Properties
    double x1, y1, x2, y2;
    uint32_t backToFrontOrderNo;
    uint32_t lineTypeIndex;   // For 2D we, maintain a line-type Index array in application for fast access.
    uint32_t colorIndex;      // Similarly indexed for fast access.
    uint32_t layerIndex;      // Index into a fast access index array of Layers. Stored different in database.
    uint16_t lineTypeScale;   // Stored as pair of 2 8-bit number. One for before decimal, one after decimal.
    uint16_t printThicknessMM;// Stored as pair of 2 8-bit number. One for before decimal, one after decimal.

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t color; // This optional attribute is for override. In general they will refer to Index.
};

// DEAD. Replaced by Cad2DPolylineRecordCPU (Part 1), which splits this type in two: the open case
// is the polyline, and the closed case became the separate parametric Cad2DPolygonRecordCPU
// (centre + radius + segment count) rather than an isClosed flag on a point list. An arbitrary
// CLOSED point list - which this struct expresses and Part 1 does not - is still missing.
struct POLY_LINE { //Closed poly lines acts as polygon.
    META_DATA metaData;

    //Mandatory Properties
    double x1, y1, x2, y2;
    uint32_t backToFrontOrderNo;
    uint32_t lineTypeIndex;   // For 2D we, maintain a line-type Index array in application for fast access.
    uint32_t colorIndex;      // Similarly indexed for fast access.
    uint32_t layerIndex;      // Index into a fast access index array of Layers. Stored different in database.
    uint16_t lineTypeScale;   // Stored as pair of 2 8-bit number. One for before decimal, one after decimal.
    uint16_t printThicknessMM;// Stored as pair of 2 8-bit number. One for before decimal, one after decimal.

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    bool isClosed; // If it is closed, it becomes a polygon.

    //Optional Properties
    uint64_t color; // This optional attribute is for override. In general they will refer to Index.
};

// DEAD, and NO Part 1 replacement exists. A triangle is currently drawn as three lines or as a
// 3-segment polygon; neither is the same object.
struct TRIANGLE {
    META_DATA metaData;

    //Mandatory Properties
    double x1, y1, x2, y2, x3, y3;
    uint32_t backToFrontOrderNo;
    uint32_t lineTypeIndex;   // For 2D we, maintain a line-type Index array in application for fast access.
    uint32_t colorIndex;      // Similarly indexed for fast access.
    uint32_t layerIndex;      // Index into a fast access index array of Layers. Stored different in database.
    uint16_t lineTypeScale;   // Stored as pair of 2 8-bit number. One for before decimal, one after decimal.
    uint16_t printThicknessMM;// Stored as pair of 2 8-bit number. One for before decimal, one after decimal.

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t color; // This optional attribute is for override. In general they will refer to Index.
};

// DEAD, and NO true Part 1 replacement. Cad2DPolygonRecordCPU with lineSegmentCount 4 draws a
// SQUARE about a centre - it cannot express independent xLength and yWidth, so a rectangle is
// currently four lines. This one is a genuine gap, not a supersession.
struct RECTANGLE {
    META_DATA metaData;

    //Mandatory Properties
    double centerX, centerY, xLength, yWidth;
    float rotationDegree = 0;
    uint32_t backToFrontOrderNo;
    uint32_t lineTypeIndex;   // For 2D we, maintain a line-type Index array in application for fast access.
    uint32_t colorIndex;      // Similarly indexed for fast access.
    uint32_t layerIndex;      // Index into a fast access index array of Layers. Stored different in database.
    uint16_t lineTypeScale;   // Stored as pair of 2 8-bit number. One for before decimal, one after decimal.
    uint16_t printThicknessMM;// Stored as pair of 2 8-bit number. One for before decimal, one after decimal.

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t color; // This optional attribute is for override. In general they will refer to Index.
};

// DEAD. Replaced by Cad2DCircleRecordCPU (Part 1). Same geometry; the presentation fields differ.
struct CIRCLE {
    META_DATA metaData;

    //Mandatory Properties
    double centerX, centerY, radius;
    uint32_t backToFrontOrderNo;
    uint32_t lineTypeIndex;   // For 2D we, maintain a line-type Index array in application for fast access.
    uint32_t colorIndex;      // Similarly indexed for fast access.
    uint32_t layerIndex;      // Index into a fast access index array of Layers. Stored different in database.
    uint16_t lineTypeScale;   // Stored as pair of 2 8-bit number. One for before decimal, one after decimal.
    uint16_t printThicknessMM;// Stored as pair of 2 8-bit number. One for before decimal, one after decimal.

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t color; // This optional attribute is for override. In general they will refer to Index.
};

// DEAD. Replaced by Cad2DEllipseRecordCPU (Part 1), which stores rotation in RADIANS as
// rotationRadians rather than the rotationDegree here. Watch that unit change when merging.
struct ELLIPSE {
    META_DATA metaData;

    //Mandatory Properties
    double centerX, centerY, majorRadiusX, minorRadiusY;
    float rotationDegree;
    uint32_t backToFrontOrderNo;
    uint32_t lineTypeIndex;   // For 2D we, maintain a line-type Index array in application for fast access.
    uint32_t colorIndex;      // Similarly indexed for fast access.
    uint32_t layerIndex;      // Index into a fast access index array of Layers. Stored different in database.
    uint16_t lineTypeScale;   // Stored as pair of 2 8-bit number. One for before decimal, one after decimal.
    uint16_t printThicknessMM;// Stored as pair of 2 8-bit number. One for before decimal, one after decimal.

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t color; // This optional attribute is for override. In general they will refer to Index.
};

// DEAD. Replaced by Cad2DArcRecordCPU (Part 1). Note the two are not the same shape at all: this
// one is two points, while Part 1's is an elliptical arc - centre, two radii, rotation, and start
// and end points whose parameter angles bound a CCW sweep.
struct ARC {
    META_DATA metaData;

    //Mandatory Properties
    double x1, y1, x2, y2;
    uint32_t backToFrontOrderNo;
    uint32_t lineTypeIndex;   // For 2D we, maintain a line-type Index array in application for fast access.
    uint32_t colorIndex;      // Similarly indexed for fast access.
    uint32_t layerIndex;      // Index into a fast access index array of Layers. Stored different in database.
    uint16_t lineTypeScale;   // Stored as pair of 2 8-bit number. One for before decimal, one after decimal.
    uint16_t printThicknessMM;// Stored as pair of 2 8-bit number. One for before decimal, one after decimal.

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t color; // This optional attribute is for override. In general they will refer to Index.
};

// DEAD, and NO Part 1 replacement. Points are a snapping and surveying primitive; the Page2D world
// has no way to author one today.
struct POINT2D { //Windows header already defines 'POINTS' for some other purpose.
    META_DATA metaData;

    //Mandatory Properties
    double x, y;
    uint32_t backToFrontOrderNo;
    uint32_t layerIndex;      // Index into a fast access index array of Layers. Stored different in database.

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t color; // This optional attribute is for override. In general they will refer to Index.
    uint64_t pointRepresentation;
};

// DEAD, and NO Part 1 replacement - Part 1 has no line-type concept, so every 2D line the
// application draws today is solid. This is the style table the lineTypeIndex fields point into.
struct LINE_TYPE_STYLE {
    META_DATA metaData;

    //Mandatory Properties
    uint16_t systemDefinedLineTypeNo;

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t customLineTypeDashDot;
};

// DEAD, and NO Part 1 replacement. Nothing in the application hatches a region yet.
struct HATCH_STYLE {
    META_DATA metaData;

    //Mandatory Properties
    uint16_t systemDefinedHatchTypeNo;

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
    uint64_t customHatchDetails;
};

// DEAD. Replaced by Cad2DTextRecordCPU (Part 1), which is the fuller type - it carries the string
// itself, a position, justification and offsets, none of which are here.
// NAMING HAZARD: TEXT is also a Windows macro (winnt.h). It survives only because that macro is
// function-like and `struct TEXT {` has no following parenthesis. Rename on merge.
struct TEXT {
    META_DATA metaData;

    //Mandatory Properties
    uint64_t font;
    float fontSize;
    uint16_t fontVarientNo;

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
};

// DEAD, and NO Part 1 replacement. Cad2DTextRecordCPU is a single run of text; multi-line flowed
// paragraphs with wrapping are a separate type and do not exist.
struct PARAGRAPH {
    META_DATA metaData;

    //Mandatory Properties
    uint64_t font;
    float fontSize;
    uint16_t fontVarientNo;

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
};

// DEAD, NO Part 1 replacement, and never fleshed out here either - it has no geometry fields at
// all. Dimensions are the largest single gap in the 2D feature set.
struct DIMENSION {
    META_DATA metaData;

    //Mandatory Properties

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
};

// DEAD, NO Part 1 replacement, no geometry fields yet.
struct LEADER { //Implement this simply as minor variant of poly-line with special line endings.
    META_DATA metaData;

    //Mandatory Properties

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
};

// DEAD, NO Part 1 replacement, no geometry fields yet. Every curve the application draws today is
// a circular or elliptical arc; free-form splines do not exist.
struct NURBS {
    META_DATA metaData;

    //Mandatory Properties

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
};

// DEAD, NO Part 1 replacement, no fields yet.
struct TABLE {
    META_DATA metaData;

    //Mandatory Properties

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
};

// DEAD. Replaced by Cad2DAssetInsertRecordCPU (Part 1) - one placed instance of an asset, which
// additionally carries the per-instance scale and rotation this struct never had.
struct BLOCK {
    META_DATA metaData;

    //Mandatory Properties

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
};

// DEAD. Replaced by Cad2DAssetDefinitionRecordCPU (Part 1). Note the spelling - DEFINATION.
struct BLOCK_DEFINATION {
    META_DATA metaData;

    //Mandatory Properties

    uint16_t optionalFieldsFlags;  // Bit-mask for up to 16 Optional Fields - 8 Bytes.
    uint16_t systemFlags;          // 32 booleans for internal use only. Not persisted.

    //Optional Properties
};

/*
LEGACY FUNCTION FROM GDI ERA OF DEVELOPMENT. TO BE DISCARDED. KEPT FOR ALGORITHMIC REFERENCE.

To draw a line from (𝑥1,𝑦1) (x1, y1) to (𝑥2,𝑦2)(x2, y2) using the
SetPixel function in C++, you can use Bresenham's Line Algorithm.
This algorithm is efficient and works well with integer arithmetic,
making it suitable for drawing lines on raster displays.

void Draw2DLine(HDC hdc, int x1, int y1, int x2, int y2) {
    int dx = abs(x2 - x1);
    int dy = abs(y2 - y1);
    int sx = (x1 < x2) ? 1 : -1;
    int sy = (y1 < y2) ? 1 : -1;
    int err = dx - dy;

    while (true) {
        SetPixel(hdc, x1, y1, RGB(0, 0, 0)); // Set the pixel at (x1, y1)

        if (x1 == x2 && y1 == y2) break;
        int e2 = 2 * err;
        if (e2 > -dy) {
            err -= dy;
            x1 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y1 += sy;
        }
    }
}
*/
