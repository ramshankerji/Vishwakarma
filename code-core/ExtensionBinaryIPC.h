// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// High-throughput packed binary POD wire protocol for out-of-process 2D importers
// (e.g. Interoperability-DXF). Eliminates protobuf reflection and per-entity heap
// allocations on both sides: the host streams raw file bytes on a sender thread
// while concurrently reading validated flat POD arrays from the worker.
//
// All multi-byte fields are little-endian (native on x86-64 and ARM64 Windows/Linux/macOS).
// Every struct is explicitly padded with static_asserts matching Python struct.Struct formats.

#pragma once

#include <cstdint>

namespace ExtensionBinaryIPC {

constexpr uint32_t kHostStreamMagic   = 0x58444B56u; // 'VKDX' little-endian
constexpr uint32_t kProtocolVersion   = 1u;
constexpr uint32_t kMaxFramePayload   = 32u * 1024u * 1024u; // 32 MiB max single worker->host frame
constexpr uint32_t kAssetMasterFlag   = 0x80000000u;         // Routes element frame into current Asset2DDefinition

// Worker -> Host message type ids (low 31 bits of BinaryFrameHeader::msgType).
enum class MsgType : uint32_t {
    Layers               = 1,
    Lines                = 2,
    Circles              = 3,
    Arcs                 = 4,
    Ellipses             = 5,
    Polygons             = 6,
    Points               = 7,
    Polylines            = 8,
    Texts                = 9,
    Leaders              = 10,
    Hatches              = 11,
    Nurbs                = 12,
    AssetDefinitionBegin = 13,
    AssetInserts         = 14,
    RecenterOffset       = 15,
    Log                  = 16,
    Result               = 17,
    Dimensions           = 18,
};

// Host -> Worker stream header (12 B fixed + file_name_utf8[nameBytes] + uint64_t totalFileBytes + raw file bytes).
// Python format: '<III' then nameBytes bytes then '<Q' then raw stream until EOF.
struct HostStreamHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t nameBytes;
};
static_assert(sizeof(HostStreamHeader) == 12, "HostStreamHeader must be 12 bytes.");

// Worker -> Host frame prefix (12 B). Python format: '<III'.
struct BinaryFrameHeader {
    uint32_t msgType;      // MsgType | optional kAssetMasterFlag
    uint32_t recordCount;  // Element count in payload (or 0 for control frames)
    uint32_t payloadBytes; // Byte count immediately following this header
};
static_assert(sizeof(BinaryFrameHeader) == 12, "BinaryFrameHeader must be 12 bytes.");

// Packed style flags bitfield inside WireStyle::flags:
//   bits  0..8 : propertyMode (9 bits: color/linetype/thickness Cad2DPropertySource)
//   bits  9..11: lineType (0..6)
//   bits 12..13: printThicknessMode (0..2)
//   bit  14    : hasColor
//   bit  15    : hasStyle
constexpr uint32_t kStyleFlagHasColor = 1u << 14;
constexpr uint32_t kStyleFlagHasStyle = 1u << 15;

// 16-byte POD visual style embedded in every 2D wire record. Python format: '<IIIf'.
struct WireStyle {
    uint32_t colorABGR;
    uint32_t layerKey;
    uint32_t flags;
    float    printThickness;
};
static_assert(sizeof(WireStyle) == 16, "WireStyle must be 16 bytes.");

// Variable-length Layer entry header (24 B) + nameUtf8[nameBytes]. Python format: '<IIIIfI'.
// flags: bit 0 = isVisible, bit 1 = isLocked, bits 8..10 = lineType, bits 12..13 = printThicknessMode.
struct WireLayerHeader {
    uint32_t layerKey;
    uint32_t colorABGR;
    uint32_t flags;
    uint32_t nameBytes;
    float    printThickness;
    uint32_t reserved;
};
static_assert(sizeof(WireLayerHeader) == 24, "WireLayerHeader must be 24 bytes.");

// Fixed POD element records (zero per-record framing inside a batch).

// Python format: '<4dIIIf' (48 B)
struct WireLine {
    double    x1, y1, x2, y2;
    WireStyle style;
};
static_assert(sizeof(WireLine) == 48, "WireLine must be 48 bytes.");

// Python format: '<3dIIIf' (40 B)
struct WireCircle {
    double    centerX, centerY, radius;
    WireStyle style;
};
static_assert(sizeof(WireCircle) == 40, "WireCircle must be 40 bytes.");

// Python format: '<9dIIIf' (88 B)
struct WireArc {
    double    centerX, centerY;
    double    radiusX, radiusY;
    double    rotationRadians;
    double    startX, startY;
    double    endX, endY;
    WireStyle style;
};
static_assert(sizeof(WireArc) == 88, "WireArc must be 88 bytes.");

// Python format: '<5dIIIf' (56 B)
struct WireEllipse {
    double    centerX, centerY;
    double    radiusX, radiusY;
    double    rotationRadians;
    WireStyle style;
};
static_assert(sizeof(WireEllipse) == 56, "WireEllipse must be 56 bytes.");

// Python format: '<4dIIIIIf' (56 B)
struct WirePolygon {
    double    centerX, centerY, radius, rotationDegrees;
    uint32_t  segmentCount;
    uint32_t  reserved;
    WireStyle style;
};
static_assert(sizeof(WirePolygon) == 56, "WirePolygon must be 56 bytes.");

// Python format: '<2dfIIIIf' (40 B)
struct WirePoint {
    double    x, y;
    float     sizePx;
    uint32_t  reserved;
    WireStyle style;
};
static_assert(sizeof(WirePoint) == 40, "WirePoint must be 40 bytes.");

// Variable-length element headers (followed immediately by packed double arrays / UTF-8 bytes).

// Followed by double xy[pointCount * 2]. Python format: '<IIIIIf' (24 B)
struct WirePolylineHeader {
    uint32_t  pointCount;
    uint32_t  isClosed;
    WireStyle style;
};
static_assert(sizeof(WirePolylineHeader) == 24, "WirePolylineHeader must be 24 bytes.");

// Followed by char utf8[textBytes]. Python format: '<2dffIIIIIf' (48 B)
struct WireTextHeader {
    double    x, y;
    float     heightCU;
    float     rotationRadians;
    uint32_t  justification;
    uint32_t  textBytes;
    WireStyle style;
};
static_assert(sizeof(WireTextHeader) == 48, "WireTextHeader must be 48 bytes.");

// Followed by double xy[pointCount * 2] then char utf8[textBytes]. Python format: '<IIffIIIf' (32 B)
struct WireLeaderHeader {
    uint32_t  pointCount;
    uint32_t  textBytes;
    float     textHeightCU;
    float     arrowSizeCU;
    WireStyle style;
};
static_assert(sizeof(WireLeaderHeader) == 32, "WireLeaderHeader must be 32 bytes.");

// Followed by loopCount repeats of: uint32_t ptCount + double xy[ptCount * 2].
// Python format: '<2dIIffIIIf' (48 B)
struct WireHatchHeader {
    double    originX, originY;
    uint32_t  loopCount;
    uint32_t  pattern;
    float     patternScale;
    float     patternAngleDeg;
    WireStyle style;
};
static_assert(sizeof(WireHatchHeader) == 48, "WireHatchHeader must be 48 bytes.");

// Followed by double xyw[cpCount * 3] then double knots[knotCount].
// Python format: '<IIIIIIIf' (32 B)
struct WireNurbsHeader {
    uint32_t  cpCount;
    uint32_t  knotCount;
    uint32_t  degree;
    uint32_t  isClosed;
    WireStyle style;
};
static_assert(sizeof(WireNurbsHeader) == 32, "WireNurbsHeader must be 32 bytes.");

// Followed by char textOverrideUtf8[textBytes].
// Python format: '<6dffIIIIIf' (80 B)
struct WireDimensionHeader {
    double    p1X, p1Y;
    double    p2X, p2Y;
    double    dimLineX, dimLineY;
    float     textHeightCU;
    float     arrowSizeCU;
    uint32_t  kind;       // 0=LinearHorizontal, 1=LinearVertical, 2=Aligned, 3=Radius
    uint32_t  textBytes;
    WireStyle style;
};
static_assert(sizeof(WireDimensionHeader) == 80, "WireDimensionHeader must be 80 bytes.");

// Asset2DDefinitionBegin payload (24 B). Python format: '<II2d'.
struct WireAssetDefBegin {
    uint32_t assetKey;
    uint32_t reserved;
    double   baseX, baseY;
};
static_assert(sizeof(WireAssetDefBegin) == 24, "WireAssetDefBegin must be 24 bytes.");

// Fixed POD Asset2DInsert record (48 B). Python format: '<II5d'.
struct WireAssetInsert {
    uint32_t assetKey;
    uint32_t reserved;
    double   x, y;
    double   scaleX, scaleY;
    double   rotationDegrees;
};
static_assert(sizeof(WireAssetInsert) == 48, "WireAssetInsert must be 48 bytes.");

// RecenterOffset payload (16 B). Python format: '<2d'.
struct WireRecenterOffset {
    double dx, dy;
};
static_assert(sizeof(WireRecenterOffset) == 16, "WireRecenterOffset must be 16 bytes.");

// Result payload header (12 B) + char errorUtf8[errorBytes]. Python format: '<III'.
struct WireResultHeader {
    uint32_t success;
    uint32_t totalElements;
    uint32_t errorBytes;
};
static_assert(sizeof(WireResultHeader) == 12, "WireResultHeader must be 12 bytes.");

} // namespace ExtensionBinaryIPC
