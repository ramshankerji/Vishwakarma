// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dx12.h>
#include <wrl.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ConstantsApplication.h" // MV_MAX_SUBTABS: one Cad2DViewState per sub-tab slot.
#include "RenderPage2D.h" // GPU record ABI layouts (Cad2D*GPURecord, Cad2DViewConstants, Cad2DViewState).

struct DX12ResourcesPerWindow;
struct DX12ResourcesUI;

using Microsoft::WRL::ComPtr;

/* A Page2D GPU page: ONE container, ONE record class, fixed capacity. One class per page because
no 2D object emits more than one, so a page never mixes strides.
Design and measurements: 2Drendering.md, "Page2D memory paging". */
enum class Cad2DPageKind : uint8_t { Line = 0, Curve = 1, Text = 2, Fill = 3 };

/* 1 MB of records per page: 32,768 lines, 16,384 curves, 16,384 fill triangles or 10,922 glyph quads. An object needing
more than this gets a page sized to fit it - a 40,000-segment polyline has to land somewhere. */
constexpr uint32_t kCad2DPageBytes = 1u << 20;
constexpr uint32_t kCad2DLinePageCapacity = kCad2DPageBytes / sizeof(Cad2DLineGPURecord);
constexpr uint32_t kCad2DCurvePageCapacity = kCad2DPageBytes / sizeof(Cad2DCurveGPURecord);
constexpr uint32_t kCad2DFillPageCapacity = kCad2DPageBytes / sizeof(Cad2DFillGPURecord);
// Rounded down to whole quads, with the index region sized to match exactly: 6 indices per 4
// vertices, so neither region can fill before the other.
constexpr uint32_t kCad2DTextPageVertexCapacity =
    (kCad2DPageBytes / sizeof(Cad2DTextVertex)) / 4 * 4;
constexpr uint32_t kCad2DTextPageIndexCapacity = kCad2DTextPageVertexCapacity / 4 * 6;

/* Preview upload budget, per window and per frame in flight (128 KB + 64 KB). The preview does not
go through the paging allocator at all: it is rewritten every frame, so it lives in a small mapped
upload buffer and draws with a plain DrawInstanced instead of a page + ExecuteIndirect.

It is also the cap. A creation preview is one record (a polygon, up to 16 lines); a transform
preview is the whole selection, and a selection whose preview would not fit simply is not
previewed. The COMMIT is never capped - only the picture of it. */
constexpr uint32_t kCad2DPreviewMaxLines = 4096;
constexpr uint32_t kCad2DPreviewMaxCurves = 1024;
constexpr uint32_t kCad2DPreviewMaxFills = 8192;
// 1024 glyphs. Text is dropped from the preview rather than truncated when it overflows: the
// indices are absolute into the vertex array, so half a glyph run is not a drawable thing.
constexpr uint32_t kCad2DPreviewMaxTextVertices = 4096;
constexpr uint32_t kCad2DPreviewMaxTextIndices = kCad2DPreviewMaxTextVertices / 4 * 6;
// SnapGrid2D caps each axis at 1000 lines (2002 max total); 2048 fits every possible grid in
// 128 KB (2 frames in flight) so the per-window upload buffer never reallocates during zoom.
constexpr uint32_t kCad2DGridMaxLines = 2048;

/* Which run of a page's records one object owns. An object is never split across pages - the
filler opens a new page rather than straddle one - so a single run says all of it, which is what
lets a modify find the records to hide from the objectId alone. */
struct Cad2DPagePlacement {
    uint64_t objectId = 0;
    uint32_t firstRecord = 0;
    uint32_t count = 0;
};

struct Cad2DPageGPU {
    uint64_t containerMemoryId = 0;
    Cad2DPageKind kind = Cad2DPageKind::Line;

    ComPtr<ID3D12Resource> buffer;         // Line / curve records, or text vertices.
    ComPtr<ID3D12Resource> indexBuffer;    // Text only.
    ComPtr<ID3D12Resource> indirectBuffer; // Line / curve only: one command, InstanceCount = count.

    uint32_t capacity = 0;      // Records (or vertices) the buffer can hold. Immutable.
    uint32_t indexCapacity = 0; // Text only. Immutable.

    /* THE ONE FIELD MUTATED AFTER PUBLISH, and the reason appends need no clone. New records are
    written into the unpublished tail [count, capacity), which no drawing frame reads, and only
    then does this advance - a single aligned 4-byte store whose old and new values are both
    valid, so a render thread reads one or the other and never a torn count. That is invariant 2's
    stated exception, the same one InstanceSlotOf and VisibilityMask already use on the 3D side.

    Step 2d added the SECOND such field, inside the records: a record's 4-byte `flags` word, where
    selection and hiding are single aligned stores at a known offset. Everything else about a
    published page is still immutable. */
    /* A text page's index count is DERIVED from this, never stored: glyph quads are emitted 4
    vertices to 6 indices in lockstep, so `count / 4 * 6` is exact. A second atomic would be a
    second source of truth, and a reader that loaded the two on either side of an append could
    size an index view past the end of the vertices it can see. One load, both numbers. */
    std::atomic<uint32_t> count{ 0 };

    /* COPY-THREAD PRIVATE - no render thread reads this. What the page holds, in fill order,
    including the runs a modify has since hidden. Retiring the page needs it to take exactly its
    own objects out of TabCad2DStorage::gpuLocation, and the compaction needs it to re-place the
    survivors. Text pages leave it empty: glyph quads carry no flags word, so a text object is
    never hidden and never registered. */
    std::vector<Cad2DPagePlacement> placements;

    /* COPY-THREAD PRIVATE. Records of the `count` above that no live object owns any more - the
    runs append-plus-hide left behind. A placement is a hole exactly when gpuLocation no longer
    names it, which is why this is incremented at the two places that stop naming one rather than
    derived by a scan. */
    uint32_t holeRecords = 0;
};

/* Compact a page once this fraction of its CAPACITY - not its fill - is holes.
Why capacity: 2Drendering.md, "Compaction". */
constexpr uint32_t kCad2DCompactionHoleShare = 4;

struct Cad2DPageSnapshot {
    std::vector<Cad2DPageGPU*> pages;
    /* containerMemoryId -> that container's pages, built once when the snapshot is published and
    read-only thereafter - the same directory GeometryPageSnapshot carries, and for the same
    reason: a view visits only the pages it can draw instead of walking every page in the tab. */
    std::unordered_map<uint64_t, std::vector<Cad2DPageGPU*>> pagesByContainer;
};

struct DX12Resources2DPerTab {
    ComPtr<ID3D12RootSignature> lineRootSignature;
    ComPtr<ID3D12PipelineState> linePSO;
    ComPtr<ID3D12CommandSignature> lineCommandSignature;

    ComPtr<ID3D12RootSignature> curveRootSignature;
    ComPtr<ID3D12PipelineState> curvePSO;
    ComPtr<ID3D12CommandSignature> curveCommandSignature;

    ComPtr<ID3D12RootSignature> fillRootSignature;
    ComPtr<ID3D12PipelineState> fillPSO;
    ComPtr<ID3D12CommandSignature> fillCommandSignature;

    ComPtr<ID3D12RootSignature> textRootSignature;
    ComPtr<ID3D12PipelineState> textPSO;
    // The view constant buffer is per window (DX12ResourcesPerWindow::cad2dViewConstantBuffer),
    // not here, so two windows showing different Page2Ds of this tab render independent views.
};

// Opaque platform alias (same pattern as PlatformTabGpu / PlatformWindowGpu): TabCad2DStorage
// holds its GPU-side state through this name; other platforms bind it to their own struct.
using Page2DGpuResources = DX12Resources2DPerTab;

/* Where an object's LIVE GPU records are. The mirror of InstanceRegistry on the 3D side, and the
same caveat applies: this maps to a GPU location and is explicitly NOT the CPU object directory
that id.md §3 specifies - DATASETTAB::storageObjects2D is the CPU directory.

An object appears here at most once. A modify erases the entry, hides the old run and re-registers
the object wherever its new records landed, so the entry always names the run that is drawn. An
object with no entry has no drawn records: text (no flags word, never registered), a degenerate
shape that expanded to nothing, or a deleted one. */
struct Cad2DGpuLocation {
    Cad2DPageGPU* page = nullptr;
    uint32_t firstRecord = 0;
    uint32_t count = 0;
};

struct TabCad2DStorage {
    Page2DGpuResources dx;
    // Pan/zoom moved OUT of here into DATASETTAB::viewports[slot].page2DView (graphics.md, 10M plan
    // Step 6, item 2). It is view state, not content state, and it now sits beside the Scene3D
    // camera in the Viewport that owns both - which is what lets several Viewports show one Page2D
    // panned differently. This struct keeps only what belongs to the CONTENT.

    // 2D click-selection (CPU hit-testing). Engineering thread writes and ships a SetSelection
    // command to the copy thread; selection2DMutex only coordinates with the UI Properties Pane
    // (never taken on RenderPage2D or ProcessCad2DCopyBatch).
    std::mutex selection2DMutex;
    std::unordered_set<uint64_t> selectedObjectIds;

    // Guards ONLY interactive draft state (polylineCreationPoints, textCreationDraft) between
    // engineering thread and the UI text caret. Never acquired by RenderPage2D or ProcessCad2DCopyBatch.
    std::mutex toolDraftMutex;

    std::atomic<Cad2DPageSnapshot*> activeSnapshot{ nullptr };
    std::vector<std::unique_ptr<Cad2DPageGPU>> activePages;

    /* COPY-THREAD PRIVATE, the two of them - written and read only inside ProcessCad2DCopyBatch,
    which is why neither takes a mutex (decision 4). They are what step 2d needs and 2c did not:
    to hide a record you have to find it, and to know which flags to change you have to know which
    ones you last wrote.

    stampedSelection is the selection set as the GPU records currently carry it. Diffing it against
    selectedObjectIds is what turns a selection click into a handful of 4-byte stores instead of a
    container rebuild - and it is why SelectionRefresh no longer has to name a container. */
    std::unordered_map<uint64_t, Cad2DGpuLocation> gpuLocation;
    std::unordered_set<uint64_t> stampedSelection;

    struct RetiredSnapshot { Cad2DPageSnapshot* snapshot = nullptr; uint64_t retireFence = 0; };
    struct RetiredPage { std::unique_ptr<Cad2DPageGPU> page; uint64_t retireFence = 0; };
    std::vector<RetiredSnapshot> retiredSnapshots;
    std::vector<RetiredPage> retiredPages;

    std::atomic<uint32_t> demoLineCounter{ 0 };
    std::atomic<bool> demoTextQueued{ false };
    // Grid cell the next Cad2DGenerateBulkLines line lands in. Separate from demoLineCounter so
    // the benchmark sheet stays byte-identical between runs whether or not Auto Random has been on.
    std::atomic<uint32_t> bulkLineCounter{ 0 };

    std::atomic<bool> lineCreationMode{ false };
    std::atomic<bool> lineCreationHasPreviousPoint{ false };
    std::atomic<double> lineCreationPreviousXCU{ 0.0 };
    std::atomic<double> lineCreationPreviousYCU{ 0.0 };

    std::atomic<bool> polylineCreationMode{ false };
    uint64_t polylineCreationObjectId = 0;
    std::vector<Cad2DDouble2> polylineCreationPoints;

    std::atomic<bool> polygonCreationMode{ false };
    std::atomic<uint32_t> polygonCreationSegmentCount{ 3 };
    std::atomic<bool> polygonCreationHasCenter{ false };
    std::atomic<double> polygonCreationCenterXCU{ 0.0 };
    std::atomic<double> polygonCreationCenterYCU{ 0.0 };

    std::atomic<bool> rectangleCreationMode{ false };
    std::atomic<uint8_t> rectangleCreationControlPointType{ 0 }; // 0 = center + size, 1 = opposite corners
    std::atomic<bool> rectangleCreationHasFirstCorner{ false };
    std::atomic<double> rectangleCreationFirstXCU{ 0.0 };
    std::atomic<double> rectangleCreationFirstYCU{ 0.0 };

    std::atomic<bool> pointCreationMode{ false };

    std::atomic<bool> trimMode{ false };
    std::atomic<bool> extendMode{ false };
    // Engineering-thread private cutting/boundary edge set (empty = all live page geometry).
    std::unordered_set<uint64_t> trimExtendBoundaryIds;

    std::atomic<bool> circleCreationMode{ false };
    std::atomic<bool> circleCreationHasCenter{ false };
    std::atomic<double> circleCreationCenterXCU{ 0.0 };
    std::atomic<double> circleCreationCenterYCU{ 0.0 };

    std::atomic<bool> ellipseCreationMode{ false };
    std::atomic<uint32_t> ellipseCreationStep{ 0 };
    std::atomic<double> ellipseCreationCenterXCU{ 0.0 };
    std::atomic<double> ellipseCreationCenterYCU{ 0.0 };
    std::atomic<double> ellipseCreationRadiusXCU{ 0.0 };

    std::atomic<bool> arcCreationMode{ false };
    std::atomic<uint32_t> arcCreationStep{ 0 };
    std::atomic<double> arcCreationCenterXCU{ 0.0 };
    std::atomic<double> arcCreationCenterYCU{ 0.0 };
    std::atomic<double> arcCreationStartXCU{ 0.0 };
    std::atomic<double> arcCreationStartYCU{ 0.0 };

    std::atomic<bool> textCreationMode{ false };
    std::atomic<bool> textCreationHasAnchor{ false };
    std::atomic<double> textCreationXCU{ 0.0 };
    std::atomic<double> textCreationYCU{ 0.0 };
    uint64_t textCreationObjectId = 0;
    std::string textCreationDraft;

    // Dimension2D (Linear/Aligned), Radius Dimension, and Leader2D interactive creation state.
    std::atomic<bool> dimensionCreationMode{ false };
    std::atomic<uint32_t> dimensionCreationStep{ 0 };
    std::atomic<double> dimensionP1XCU{ 0.0 };
    std::atomic<double> dimensionP1YCU{ 0.0 };
    std::atomic<double> dimensionP2XCU{ 0.0 };
    std::atomic<double> dimensionP2YCU{ 0.0 };

    std::atomic<bool> radiusDimCreationMode{ false };
    std::atomic<bool> radiusDimHasCircle{ false };
    std::atomic<double> radiusDimCenterXCU{ 0.0 };
    std::atomic<double> radiusDimCenterYCU{ 0.0 };
    std::atomic<double> radiusDimRadiusCU{ 0.0 };

    std::atomic<bool> leaderCreationMode{ false };
    std::atomic<bool> leaderTextEntryMode{ false };
    std::vector<Cad2DDouble2> leaderCreationPoints; // Guarded by toolDraftMutex.
    std::string leaderCreationDraft;                // Guarded by toolDraftMutex.

    // EDIT_FILLET / EDIT_CHAMFER mode state + right-side tool-settings parameters.
    std::atomic<bool> filletMode{ false };
    std::atomic<bool> chamferMode{ false };
    std::atomic<double> filletRadiusCU{ 5.0 };
    std::atomic<double> chamferDist1CU{ 5.0 };
    std::atomic<double> chamferDist2CU{ 5.0 };
    uint64_t filletChamferFirstLineId = 0;
    double filletChamferFirstClickXCU = 0.0;
    double filletChamferFirstClickYCU = 0.0;

    // CREATE_ARRAY (1B parametric Array2D) mode state + tool-settings parameters.
    std::atomic<bool> arrayMode{ false };
    std::atomic<uint32_t> arrayKind{ 0 }; // 0=Rectangular, 1=Polar
    std::atomic<uint32_t> arrayRows{ 2 };
    std::atomic<uint32_t> arrayCols{ 3 };
    std::atomic<double> arraySpacingXCU{ 25.0 };
    std::atomic<double> arraySpacingYCU{ 25.0 };
    std::atomic<double> arrayAngleDeg{ 0.0 };
    std::atomic<uint32_t> arrayPolarCount{ 6 };
    std::atomic<double> arrayPolarTotalAngleDeg{ 360.0 };
    std::atomic<double> arrayPolarStepAngleDeg{ 60.0 };
    std::atomic<bool> arrayPolarUseStepAngle{ false };
    std::atomic<bool> arrayPolarRotateItems{ true };
    std::atomic<bool> arrayPolarHasCenter{ false };
    std::atomic<double> arrayPolarCenterXCU{ 0.0 };
    std::atomic<double> arrayPolarCenterYCU{ 0.0 };
    std::atomic<bool> arrayPreviewDirty{ false };
    std::vector<uint64_t> arraySourceIds; // Engineering-thread private.
    double arraySourceCentroidXCU = 0.0;
    double arraySourceCentroidYCU = 0.0;

    // CREATE_HATCH (2A) mode state + tool-settings parameters.
    std::atomic<bool> hatchCreationMode{ false };
    std::atomic<uint32_t> hatchInputMode{ 0 }; // 0=Select Closed Entities, 1=Pick Internal Point
    std::atomic<uint32_t> hatchPattern{ 1 };   // Default Ansi31 (0=Solid)
    std::atomic<double> hatchScale{ 1.0 };
    std::atomic<double> hatchAngleDeg{ 0.0 };
    std::atomic<double> hatchOpacityPct{ 35.0 }; // Solid default 35% opacity (2A)
    std::vector<uint64_t> hatchBoundaryIds;      // Guarded by toolDraftMutex.
    std::atomic<bool> hatchPreviewDirty{ false };

    // CREATE_NURBS (3A) mode state + tool-settings parameters.
    std::atomic<bool> nurbsCreationMode{ false };
    std::atomic<uint32_t> nurbsMethod{ 0 }; // 0=Control Vertices, 1=Fit Points
    std::atomic<uint32_t> nurbsDegree{ 3 };
    std::vector<Cad2DDouble2> nurbsCreationPoints; // Guarded by toolDraftMutex.

    // CREATE_GRID2D (4A) mode state + tool-settings parameters.
    std::atomic<bool> grid2DCreationMode{ false };
    std::atomic<double> grid2DBubbleRadiusCU{ 400.0 };
    std::atomic<double> grid2DExtensionCU{ 1200.0 };
    std::atomic<double> grid2DTextHeightCU{ 350.0 };
    std::atomic<uint32_t> grid2DBubbleSides{ 0x0Fu };
    std::string grid2DXSpacingsDraft = "5000, 5000, 6000"; // Guarded by toolDraftMutex.
    std::string grid2DYSpacingsDraft = "5000, 5000";       // Guarded by toolDraftMutex.
    std::string grid2DXLabelsDraft = "A,B,C,D";            // Guarded by toolDraftMutex.
    std::string grid2DYLabelsDraft = "1,2,3";              // Guarded by toolDraftMutex.

    // CREATE_CLOUD (4A) mode state + tool-settings parameters.
    std::atomic<bool> revCloudCreationMode{ false };
    std::atomic<uint32_t> revCloudInputMode{ 0 }; // 0=Rectangular, 1=Polygonal, 2=Freehand
    std::atomic<double> revCloudArcLengthCU{ 15.0 };
    std::atomic<bool> revCloudInvertBulge{ false };
    std::atomic<bool> revCloudClosed{ true };
    std::atomic<bool> revCloudHasFirstCorner{ false };
    std::atomic<double> revCloudFirstXCU{ 0.0 };
    std::atomic<double> revCloudFirstYCU{ 0.0 };
    bool revCloudFreehandDragging = false;
    std::vector<Cad2DDouble2> revCloudPoints; // Guarded by toolDraftMutex.

    // CREATE_SPECIALTEXT (5B Paragraph2D) mode state + tool-settings parameters.
    std::atomic<bool> paragraphCreationMode{ false };
    std::atomic<uint32_t> paragraphCreationStep{ 0 }; // 0=anchor, 1=width box, 2=typing
    std::atomic<double> paragraphAnchorXCU{ 0.0 };
    std::atomic<double> paragraphAnchorYCU{ 0.0 };
    std::atomic<double> paragraphBoxWidthCU{ 60.0 };
    std::atomic<double> paragraphTextHeightCU{ 3.5 };
    std::atomic<double> paragraphLineSpacing{ 1.25 };
    std::atomic<bool> paragraphShowBorder{ false };
    uint64_t paragraphCreationObjectId = 0; // Guarded by toolDraftMutex.
    std::string paragraphCreationDraft;     // Guarded by toolDraftMutex.

    // CREATE_TABLE (5B Table2D) mode state + tool-settings parameters.
    std::atomic<bool> tableCreationMode{ false };
    std::atomic<uint32_t> tableRows{ 3 };
    std::atomic<uint32_t> tableCols{ 3 };
    std::atomic<double> tableColWidthCU{ 30.0 };
    std::atomic<double> tableRowHeightCU{ 8.0 };
    std::atomic<double> tableTextHeightCU{ 3.5 };
    std::atomic<uint32_t> tableHeaderRows{ 1 };

    // Asset-insert mode: armed by Commands::INSERT_ASSET2D; each Page2D click places an instance.
    // The selected definition id is written by the UI thread (Insert Asset pane dropdown) and read
    // by the engineering thread on click; 0 / stale falls back to the first definition.
    std::atomic<bool> assetInsertMode{ false };
    std::atomic<uint64_t> assetInsertSelectedDefinitionId{ 0 };

    // Selection transform mode (Cad2DTransformKind). The kind atomic is also read by the render
    // thread to trail the EDIT_* command icon next to the cursor.
    std::atomic<uint32_t> transform2DKind{ 0 };
    std::atomic<uint32_t> transform2DStep{ 0 };
    std::atomic<double> transform2DP1XCU{ 0.0 };
    std::atomic<double> transform2DP1YCU{ 0.0 };
    std::atomic<double> transform2DP2XCU{ 0.0 };
    std::atomic<double> transform2DP2YCU{ 0.0 };

    // EDIT_STRETCH modal state (step 0: window corner 1, step 1: window corner 2,
    // step 2: base point P1, step 3: destination point P2 with live preview).
    struct Stretch2DTarget {
        uint64_t objectId = 0;
        VishwakarmaStorage::ObjectType objectType = VishwakarmaStorage::ObjectType::Unknown;
        bool translateOnly = false;
    };
    std::atomic<bool> stretchMode{ false };
    std::atomic<uint32_t> stretchStep{ 0 };
    std::atomic<double> stretchP1XCU{ 0.0 };
    std::atomic<double> stretchP1YCU{ 0.0 };
    bool stretchWindowDragging = false;
    int32_t stretchDownXPx = 0;
    int32_t stretchDownYPx = 0;
    double stretchCorner1XCU = 0.0;
    double stretchCorner1YCU = 0.0;
    double stretchBoxMinXCU = 0.0;
    double stretchBoxMinYCU = 0.0;
    double stretchBoxMaxXCU = 0.0;
    double stretchBoxMaxYCU = 0.0;
    std::vector<Stretch2DTarget> stretchTargets;

    // Box / marquee selection drag state (engineering thread writes, UI render thread reads lock-free).
    // Right-to-left (curX < startX) = crossing (green dashed); left-to-right = enclosed (blue solid).
    std::atomic<bool> marqueeActive{ false };
    std::atomic<int32_t> marqueeSubTabSlot{ -1 };
    std::atomic<int32_t> marqueeStartXPx{ 0 };
    std::atomic<int32_t> marqueeStartYPx{ 0 };
    std::atomic<int32_t> marqueeCurXPx{ 0 };
    std::atomic<int32_t> marqueeCurYPx{ 0 };
    // Engineering-thread private press state.
    bool marqueePending = false;
    int32_t marqueeDownXPx = 0;
    int32_t marqueeDownYPx = 0;
    double marqueeDownXCU = 0.0;
    double marqueeDownYCU = 0.0;

    // Engineering-thread private Direct Numerical Input state (no GPU page churn per keypress).
    bool numericActive = false;
    bool numericPolarMode = false;
    bool numericForceAbsolute = false;

    // Lock-free active layer status channel (engineering -> UI render thread, for bottom status bar).
    struct ActiveLayerStatusSnapshot {
        uint64_t pageMemoryId = 0;
        uint16_t layerIndex = 0;
        uint8_t isVisible = 1;
        uint8_t isLocked = 0;
        char name[64] = "Default";
    };
    struct ActiveLayerStatusChannel {
        ActiveLayerStatusSnapshot buffers[2]{};
        std::atomic<uint8_t> activeBuffer{ 0 };
        std::atomic<uint64_t> publishSeq{ 0 };

        void Publish(const ActiveLayerStatusSnapshot& snap) {
            const uint8_t cur = activeBuffer.load(std::memory_order_relaxed);
            const uint8_t next = static_cast<uint8_t>(1u - cur);
            buffers[next] = snap;
            activeBuffer.store(next, std::memory_order_release);
            publishSeq.fetch_add(1, std::memory_order_release);
        }

        ActiveLayerStatusSnapshot Read() const {
            for (int tries = 0; tries < 4; ++tries) {
                const uint64_t s0 = publishSeq.load(std::memory_order_acquire);
                const uint8_t idx = activeBuffer.load(std::memory_order_acquire);
                ActiveLayerStatusSnapshot copy = buffers[idx];
                if (publishSeq.load(std::memory_order_acquire) == s0) return copy;
            }
            return buffers[activeBuffer.load(std::memory_order_acquire)];
        }
    };
    ActiveLayerStatusChannel activeLayerStatus;
    bool numericForceRelative = false;
    uint8_t numericActiveSlot = 0;
    bool numericSlotLocked[2] = { false, false };
    std::string numericSlotText[2];
    double lastHoverXCU = 0.0;
    double lastHoverYCU = 0.0;
    bool lastHoverValid = false;

    /* Lock-free RCU live tool preview (engineering thread publishes baked GPU records via atomic
    pointer exchange; every render thread reads activePreview with zero mutexes). Retired previews
    are recycled back into freePreviews once gSafeRetireFence passes their retireFence, so steady-
    state mouse moves do zero heap allocations and zero locks. */
    std::atomic<Cad2DPreviewGpu*> activePreview{ nullptr };
    struct RetiredPreview { Cad2DPreviewGpu* preview = nullptr; uint64_t retireFence = 0; };
    std::vector<RetiredPreview> retiredPreviews; // Engineering-thread private.
    std::vector<Cad2DPreviewGpu*> freePreviews;  // Engineering-thread private.
};

void InitCad2DTabResources(TabCad2DStorage& storage);
void CleanupCad2DTabResources(TabCad2DStorage& storage);
// Takes the pan/zoom as a parameter, mirroring how the Scene3D renderer takes a camera: the two
// renderers receive a container, a view state and a viewport, and never reach for view state
// themselves (graphics.md, "Key boundary rule" + 10M plan Step 6).
// renderSlot is the sub-tab this window displays. It is needed for the creation preview and only
// for that: the preview belongs to the view whose cursor produced it, exactly as the snap marker
// does, and a second window onto the same Page2D must not draw another view's rubber band.
void RenderPage2D(ID3D12GraphicsCommandList* commandList, DX12ResourcesPerWindow& winRes,
    TabCad2DStorage& storage, DX12ResourcesUI& uiResources, int monitorId,
    uint64_t activeContainerMemoryId, const Cad2DViewState& view, int renderSlot,
    bool gridSnapEnabled = true);
// 2D half of the copy thread. Staging goes through the global upload ring and the COPY-type
// allocator/list are owned by GpuCopyThread and passed in, exactly as ProcessScene3DCopyBatch takes
// them (graphics.md, 10M plan Step 0). Contract: the list is CLOSED on entry and CLOSED on return.
void ProcessCad2DCopyBatch(const std::vector<CommandToCopyThread2D>& batch,
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator>& commandAllocator,
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& commandList);
void PruneCad2DRetiredResources(TabCad2DStorage& storage, uint64_t safeRetireFence);
void ReleaseCad2DRetiredResources(TabCad2DStorage& storage);
