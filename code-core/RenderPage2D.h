// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <queue>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CommonNamedNumbers.h"   // VishwakarmaStorage::ObjectType
#include "UserInputProcessing.h"
/* Fully decoupled from the 2D object model (डेटा-सामान्य-2D.h): this header carries only the
GPU parametric record ABI, view state, lock-free preview payload, and the copy-thread command
queue - matching RenderScene3D.h, which defines no engineering object at all. */

struct DATASETTAB;
struct META_DATA;
struct StoredObject2D;
struct PropertyTypeDescriptor;
namespace ExtensionCommunications { struct ImportedAsset2DDefinition; }

// Page2D zoom bounds in pixels per ComputerUnit, shared by every place that clamps or
// defaults the view zoom (input mapping, wheel zoom, zoom max/window, render constants,
// printing). The low bound must stay small enough that a whole imported DXF drawing
// (which can span 100,000+ drawing units) fits in the viewport at once.
constexpr float kCad2DZoomMinPixelsPerCU = 0.0001f;
constexpr float kCad2DZoomMaxPixelsPerCU = 5000.0f;

enum class CommandToCopyThread2DType : uint8_t {
    UpsertLine = 0,           // Single parametric Cad2DLineGPURecord (Line2D)
    UpsertMultiLines = 1,     // Multiple parametric Cad2DLineGPURecord (Polyline2D / Polygon2D)
    UpsertCurve = 2,          // Single analytic Cad2DCurveGPURecord (Circle2D / Ellipse2D / Arc2D)
    AppendText = 3,           // Baked MSDF glyph quads for one newly added Text2D
    RebuildContainerText = 4, // Baked MSDF glyph quads for all live Text2D of a container
    HideObject = 5,           // Hide existing GPU run (soft-delete or degenerate geometry)
    SetSelection = 6,         // Authoritative selected IDs for this tab (eliminates selection mutex on copy thread)
    ClearTab = 7,             // Retire all active GPU pages/locations for this tab (.bha reload)
    ReportIngestStats = 8,    // Debug diagnostics
    UpsertFill = 9,           // Triangulated Hatch2D fill/pattern records (Cad2DPageKind::Fill)
    UpsertMultiCurves = 10    // Multiple analytic Cad2DCurveGPURecord (RevCloud2D scallops)
};

// GPU record 'flags' bit set for the currently selected 2D objects; the 2D vertex shaders read it
// and override the stroke color to the deep-blue selection color. See selection.md.
constexpr uint32_t kCad2DSelectedFlag = 1u;

/* GPU record 'flags' bit that takes a record out of the drawing without moving anything: the 2D
vertex shaders collapse its quad to zero area. It is what makes a modify O(1) - the copy thread
appends the object's new records and sets this on the old ones, instead of rebuilding the page.
The hidden records stay resident until compaction packs them out.
Both bits are literals in the HLSL (1u / 2u); changing either means editing the shaders too. */
constexpr uint32_t kCad2DHiddenFlag = 2u;

// ---------- GPU record ABI layouts (shared by the HLSL / future SPIR-V / MSL shaders) ----------
// Byte-exact shader input layouts, identical on every platform. The static_asserts are the
// cross-platform ABI contract - do not change sizes without updating every Shader2D_* shader.

// Two floats spelled portably (same layout as HLSL float2 / DirectX::XMFLOAT2 / GLSL vec2).
struct Cad2DFloat2 {
    float x;
    float y;
};

struct Cad2DDouble2 {
    double x = 0.0;
    double y = 0.0;
};

struct Cad2DLineGPURecord {
    float x1;
    float y1;
    float x2;
    float y2;
    float lineWeight;
    uint32_t lineWeightMode;
    uint32_t colorABGR;
    uint32_t flags;
};
static_assert(sizeof(Cad2DLineGPURecord) == 32, "Cad2DLineGPURecord must be 32 bytes.");

struct Cad2DCurveGPURecord {
    float centerX;
    float centerY;
    float radiusX;
    float radiusY;
    float startX;
    float startY;
    float endX;
    float endY;
    float lineWeight;
    uint32_t lineWeightMode;
    uint32_t colorABGR;
    uint32_t curveType;
    uint32_t flags;
    float rotationRadians; // CCW rotation of the radius axes about the center.
    uint32_t padding1;
    uint32_t padding2;
};
static_assert(sizeof(Cad2DCurveGPURecord) == 64, "Cad2DCurveGPURecord must be 64 bytes.");

struct Cad2DFillGPURecord {
    float x0, y0;
    float x1, y1;
    float x2, y2;
    float originX, originY;
    float patternScale;
    float patternAngleRad;
    float lineWeight;
    uint32_t patternAndMode; // low 16b: Cad2DHatchPattern; bits 16..23: printThicknessMode
    uint32_t colorABGR;
    uint32_t flags;          // bit 0: selected, bit 1: hidden
    uint32_t bgColorABGR;
    uint32_t pad1;
};
static_assert(sizeof(Cad2DFillGPURecord) == 64, "Cad2DFillGPURecord must be 64 bytes.");

struct Cad2DTextVertex {
    float x;
    float y;
    float u;
    float v;
    uint32_t colorABGR;
    uint32_t atlasIndex;
};
static_assert(sizeof(Cad2DTextVertex) == 24, "Cad2DTextVertex must match Shader2D_TextVertex input.");

struct Cad2DViewConstants {
    Cad2DFloat2 viewCenterCU;
    float zoomPixelsPerCU;
    float dpiY;
    Cad2DFloat2 viewportSizePx;
    float minLineWeightPx;
    float padding0;
};
static_assert(sizeof(Cad2DViewConstants) == 32, "Cad2DViewConstants must stay 16-byte aligned.");

struct Cad2DViewState {
    std::atomic<double> centerXCU{ 0.0 };
    std::atomic<double> centerYCU{ 0.0 };
    std::atomic<float> zoomPixelsPerCU{ 2.0f };

    // Back to the default view. Used when a sub-tab slot is (re)assigned to a Page2D so a recycled
    // slot does not inherit the previous Page2D's pan/zoom.
    void Reset() {
        centerXCU.store(0.0, std::memory_order_release);
        centerYCU.store(0.0, std::memory_order_release);
        zoomPixelsPerCU.store(2.0f, std::memory_order_release);
    }
};

// Modal transforms applied to the current 2D selection of the active Page2D. Armed by the ribbon
// EDIT_* buttons; the next mouse clicks provide the reference points (2 for Copy/Offset/Mirror/
// Move, 3 for Rotate: center, start line, end line). Move/Rotate edit in place; Copy/Offset/
// Mirror create new objects and keep the source.
enum class Cad2DTransformKind : uint32_t {
    None = 0,
    Copy = 1,
    Offset = 2,
    Mirror = 3,
    Rotate = 4,
    Move = 5,
    Scale = 6
};

/* One frame's worth of live tool preview, already converted to parametric GPU records (lines/curves)
and text glyph quads on the engineering thread and published lock-free via atomic RCU pointer swap.
The render thread reads activePreview with zero mutexes and copies straight into its frame upload
buffer. Never holds META_DATA / Cad2D*RecordCPU values, so Optional64's deleted copy/move never
conflicts with previews and mouse moves burn zero MemoryIDs. */
struct Cad2DPreviewGpu {
    int32_t subTabSlot = -1;      // The view whose cursor produced it; other views must not draw it.
    uint64_t containerMemoryId = 0;
    std::vector<Cad2DLineGPURecord> lines;
    std::vector<Cad2DCurveGPURecord> curves;
    std::vector<Cad2DFillGPURecord> fills;
    std::vector<Cad2DTextVertex> textVertices;
    std::vector<uint32_t> textIndices;

    void Clear() {
        subTabSlot = -1;
        containerMemoryId = 0;
        lines.clear();
        curves.clear();
        fills.clear();
        textVertices.clear();
        textIndices.clear();
    }
    bool Empty() const {
        return lines.empty() && curves.empty() && fills.empty() && textIndices.empty();
    }
};

/* Pure GPU-domain command carrying parametric GPU records (never Cad2D*RecordCPU or META_DATA).
Single Line2D (32 B) and Circle/Ellipse/Arc (64 B) travel inline with zero heap allocation;
multi-segment polylines/polygons and text quads use their vectors only when needed. */
struct CommandToCopyThread2D {
    CommandToCopyThread2DType type = CommandToCopyThread2DType::UpsertLine;
    uint64_t id = 0;
    uint64_t tabID = 0;
    uint64_t containerMemoryId = 0;
    union {
        Cad2DLineGPURecord line;
        Cad2DCurveGPURecord curve;
    };
    std::vector<Cad2DLineGPURecord> multiLines;
    std::vector<Cad2DCurveGPURecord> multiCurves;
    std::vector<Cad2DFillGPURecord> fills;
    std::vector<Cad2DTextVertex> textVertices;
    std::vector<uint32_t> textIndices;
    std::vector<uint64_t> selectionIds;

    CommandToCopyThread2D() : curve{} {}
};

void EnqueueCad2DGpuCommand(CommandToCopyThread2D command);
void EnqueueCad2DGpuCommandBatch(std::vector<CommandToCopyThread2D>& commands);
void EnqueueCad2DSelectionSnapshot(uint64_t tabID, uint64_t containerMemoryId,
    std::vector<uint64_t> selectedIds);
void EnqueueCad2DClearTab(uint64_t tabID);
void EnqueueCad2DIngestStatsReport(uint64_t tabID, uint64_t containerMemoryId);
bool HasPendingCad2DCopyCommands();
void PopAllCad2DCopyCommands(std::vector<CommandToCopyThread2D>& outCommands);

// Engineering-side arena registration & parametric GPU conversion helpers (implemented in RenderPage2D.cpp).
void Cad2DAppendObjectToTab(DATASETTAB& tab, VishwakarmaStorage::ObjectType type, META_DATA* object);
void Cad2DEnqueueObjectForGpu(DATASETTAB& tab, VishwakarmaStorage::ObjectType type,
    const META_DATA* object, bool isModify = false);
bool Cad2DBuildGpuCommandForObject(const DATASETTAB& tab, VishwakarmaStorage::ObjectType type,
    const META_DATA* object, bool isModify, CommandToCopyThread2D& outCmd);
void Cad2DEnqueueObjectsBatchForGpu(DATASETTAB& tab, const std::vector<StoredObject2D>& objects);
void Cad2DRebuildContainerTextForGpu(DATASETTAB& tab, uint64_t containerMemoryId);
void Cad2DRefreshPageForLayer(DATASETTAB& tab, uint64_t pageMemoryId, uint16_t layerIndex);
void Cad2DRefreshPageAllObjects(DATASETTAB& tab, uint64_t pageMemoryId);
void Cad2DCreateNewLayer(DATASETTAB& tab);
void Cad2DCreateDefaultLayerForPage(DATASETTAB& tab, uint64_t pageMemoryId);
void Cad2DSetActiveLayer(DATASETTAB& tab, uint64_t layerMemoryId);
void Cad2DPublishActiveLayerStatus(DATASETTAB& tab);
uint16_t Cad2DGetActiveLayerIndex(DATASETTAB& tab, uint64_t pageMemoryId);
uint64_t Cad2DCreateAssetDefinitionFromImported(DATASETTAB& tab,
    const ExtensionCommunications::ImportedAsset2DDefinition& definition,
    const std::unordered_map<uint32_t, uint16_t>& layerKeyToIndex);

uint64_t Cad2DFindTargetPage2DMemoryId(DATASETTAB& tab);
bool Cad2DIsActivePage2D(DATASETTAB& tab);
void Cad2DCancelCreation(DATASETTAB& tab);
void Cad2DBeginLineCreation(DATASETTAB& tab);
void Cad2DBeginPolylineCreation(DATASETTAB& tab);
void Cad2DBeginPolygonCreation(DATASETTAB& tab, uint32_t segmentCount = 3);
void Cad2DBeginRectangleCreation(DATASETTAB& tab, uint8_t controlPointType = 0);
void Cad2DBeginPointCreation(DATASETTAB& tab);
void Cad2DBeginCircleCreation(DATASETTAB& tab);
void Cad2DBeginEllipseCreation(DATASETTAB& tab);
void Cad2DBeginArcCreation(DATASETTAB& tab);
void Cad2DBeginTextCreation(DATASETTAB& tab);
void Cad2DBeginDimensionCreation(DATASETTAB& tab);
void Cad2DBeginRadiusDimCreation(DATASETTAB& tab);
void Cad2DBeginLeaderCreation(DATASETTAB& tab);
void Cad2DBeginFillet2D(DATASETTAB& tab);
void Cad2DBeginChamfer2D(DATASETTAB& tab);
void Cad2DBeginArray2D(DATASETTAB& tab);
void Cad2DCommitArray2D(DATASETTAB& tab);
void Cad2DCancelArray2D(DATASETTAB& tab);
void Cad2DRefreshArrayPreviewIfDirty(DATASETTAB& tab);
void Cad2DRegenerateArray2D(DATASETTAB& tab, uint64_t arrayMemoryId);
void Cad2DBeginHatchCreation(DATASETTAB& tab);
void Cad2DCommitHatchDraft(DATASETTAB& tab);
void Cad2DBeginNurbsCreation(DATASETTAB& tab);
void Cad2DBeginGrid2DCreation(DATASETTAB& tab);
void Cad2DBeginRevCloudCreation(DATASETTAB& tab);
void Cad2DBeginSpecialTextCreation(DATASETTAB& tab);
void Cad2DBeginTableCreation(DATASETTAB& tab);
// Arms a selection transform (Cad2DTransformKind) on the active Page2D. No-op when the 2D
// selection is empty. The following clicks are consumed by Cad2DHandleInput; ESC cancels.
void Cad2DBeginTransform2D(DATASETTAB& tab, Cad2DTransformKind kind);
void Cad2DBeginStretch2D(DATASETTAB& tab);
void Cad2DExplodeSelection(DATASETTAB& tab);
void Cad2DBeginTrim2D(DATASETTAB& tab);
void Cad2DBeginExtend2D(DATASETTAB& tab);
// Converts the current 2D selection into a new asset: creates a Asset2DDefinition (random
// assetNumber, base point = bounding-box center, hidden master copies) plus the first
// Asset2DInsert, and re-parents the selected records to that insert. Drawing stays unchanged.
void Cad2DCreateAssetFromSelection(DATASETTAB& tab);
// Soft-deletes the current 2D selection on the active Page2D in one undoable transaction, cascading
// any selected Asset2DInsert (or member of one) to the insert and all its live members.
void Cad2DDeleteSelectedObjects(DATASETTAB& tab);
// Selects every live geometry object on the active Page2D (Ctrl+A).
void Cad2DSelectAll(DATASETTAB& tab);
// Arms asset-insert mode: every following Page2D click places an instance of the asset selected
// in the Insert Asset pane (assetInsertSelectedDefinitionId; falls back to the first definition).
void Cad2DBeginAssetInsert(DATASETTAB& tab);
// Reusable asset instantiation, shared by the interactive Insert Asset click path and the DXF
// importer. Places one instance of the definition (by memory id) at (xCU, yCU) on containerMemoryId:
// creates a Cad2DAssetInsertRecordCPU and page copies of the definition's master records with the
// instance transform baked in (member = insert + R(rotation) * S(scale) * (master - base),
// parentObjectId = the new insert), enqueued for rendering. Negative scale mirrors along that
// axis. Returns false if the definition id is unknown or a scale is zero / non-finite. Locks the
// tab's storageObjectsMutex internally.
bool Cad2DInstantiateAsset(DATASETTAB& tab, uint64_t containerMemoryId, uint64_t definitionObjectId,
    double xCU, double yCU, double scaleX = 1.0, double scaleY = 1.0, double rotationDegrees = 0.0);

struct Cad2DAssetInstanceRequest {
    uint64_t definitionObjectId = 0;
    double xCU = 0.0;
    double yCU = 0.0;
    double scaleX = 1.0;
    double scaleY = 1.0;
    double rotationDegrees = 0.0;
};
// High-throughput batch asset instantiation for importers (DXF): indexes master geometry once,
// precommits World2D arena pages, creates all inserts/members under one lock, and issues a single
// GPU command batch + single text rebuild. Returns the number of placed instances.
size_t Cad2DInstantiateAssetsBatch(DATASETTAB& tab, uint64_t containerMemoryId,
    const std::vector<Cad2DAssetInstanceRequest>& requests);
// Creates an asset definition from imported master geometry (DXF BLOCK) - declared above as
// Cad2DCreateAssetDefinitionFromImported so RenderPage2D.h stays decoupled from डेटा-सामान्य-2D.h.
bool Cad2DHandleInput(DATASETTAB& tab, const ACTION_DETAILS& input);
/* Resolves the snap under `input` ONCE and publishes both things that depend on it: the hover
marker (snapping.md sections 8 and 12) and the in-progress creation / transform preview
(2Drendering.md, "Live creation preview"). One resolve, because the candidate scan is the expensive
part and the two publications want the identical answer - a preview drawn to a different point than
the marker promises would be worse than no preview. Called ONCE per drain of the tab's input queue,
from the coalesced snapHoverInput - never per mouse report. No-op unless the input view is a Page2D. */
void Cad2DPublishHoverAndPreview(DATASETTAB& tab, const ACTION_DETAILS& input);
void Cad2DAutoGenerateDemoContent(DATASETTAB& tab);
/* Benchmark harness for the Page2D paging work. Appends `count` lines to the active Page2D on a
deterministic 10 CU grid - deterministic so a frame can be compared against an earlier build. The
whole burst goes onto the copy queue under ONE lock so it arrives as one batch; enqueuing line by
line would let the copy thread drain partial batches and rebuild the growing sheet dozens of times
over. */
void Cad2DGenerateBulkLines(DATASETTAB& tab, uint32_t count);
/* The other half of that harness, for compaction. Moves the last `count` lines of the active
Page2D up by half a CU - `count` DISTINCT objects modified once each, which is what makes holes:
each one appends a new run and hides its old. `count` 0 means every line of the container. Pressing it
repeatedly is the acceptance test, and what to watch is `holes=` in the [cad2d][perf] line rising
to about a quarter of a page and then being packed back, while `pages=+N/-N` stays balanced. */
void Cad2DModifyBulkLines(DATASETTAB& tab, uint32_t count);
// Zoom Max / Zoom Focus: recenter the view on the objects of the active Page2D and rescale
// zoomPixelsPerCU so they fit the viewport. selectedOnly limits the fit to the current 2D
// selection (falls back to all objects when nothing is selected).
void Cad2DZoomToExtents(DATASETTAB& tab, bool selectedOnly);
// Zoom Window: the two clicked pixels define a rectangle; the view recenters on it and the zoom
// grows so the rectangle fills the viewport.
void Cad2DZoomToWindow(DATASETTAB& tab, int x0, int y0, int x1, int y1);
