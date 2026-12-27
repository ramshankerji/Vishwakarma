// Copyright (c) 2025-2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstdint>
#include <vector>
#include <mutex>
#include <string>
#include <algorithm>
#include "MemoryManagerCPU.h"
#include "GPUPlatformSelector.h"
#include "RenderPage2D-DirectX12.h"
#include "UserInputProcessing.h"
#include "CommonNamedNumbers.h"
#include "DataTreeView.h"
#include "PropertyPane.h"
#include "TransactionLog.h"
#include "डेटा.h"
#include "Snap.h"

#pragma once //It prevents multiple inclusions of the same header file.

class ThreadSafeQueueCPU {
	//This class supports safer transfer of user inputs from main thread to engineering thread.
	//This also helps tabs maintain their own internal engineering todo queue. See DATASETTAB structure.
public:
    void push(ACTION_DETAILS value) {
        std::lock_guard<std::mutex> lock(mutex);
        fifoQueue.push(std::move(value));
        cond.notify_one();
    }

    // Non-blocking pop
    bool try_pop(ACTION_DETAILS& value) {
        std::lock_guard<std::mutex> lock(mutex);
        if (fifoQueue.empty()) {
            return false;
        }
        value = std::move(fifoQueue.front());
        fifoQueue.pop();
        return true;
    }

    // Shuts down the queue, waking up any waiting threads
    void shutdownQueue() {
        std::lock_guard<std::mutex> lock(mutex);
        shutdown = true;
        cond.notify_all();
    }

    ThreadSafeQueueCPU() = default; //default constructor
    ThreadSafeQueueCPU(ThreadSafeQueueCPU&&) noexcept = default; // Disable copy. Otherwise it can't reside in std::vector.
    ThreadSafeQueueCPU& operator=(ThreadSafeQueueCPU&&) noexcept = default;
    ThreadSafeQueueCPU(const ThreadSafeQueueCPU&) = delete; // Allow move
    ThreadSafeQueueCPU& operator=(const ThreadSafeQueueCPU&) = delete;

private:
    std::queue<ACTION_DETAILS> fifoQueue; // fifo = First-In First-Out
    std::mutex mutex;
    std::condition_variable cond;
    bool shutdown = false;
};

struct NETWORK_INTERFACE {
    uint16_t type; // 0: IPv6, 1: IPv4
    uint16_t port; // The port we are either accepting connection or connecting to.
    char* ipAddress[16]; // IPv6 are 128 byte (=16 Byte), IPv4 will 32 bits i.e. 1st 4 Byte Only. 
};

// VIEW_INSIDE_DATASETTAB is gone (graphics.md, 10M plan Step 6 item 1). It was the first sketch of
// a "view", predating the fixed-slot subTabs[] registry that actually shipped, and by the end it was
// referenced by nothing but its own declaration. The live concepts are InternalSubTab (what content
// is shown) and Viewport (how it is shown - camera, rectangle, input ownership).

/* One open SubTab: WHAT content is shown. A SubTab has exactly one content type - Scene3D or
Page2D, never mixed, because a mixed SubTab would have ambiguous renderer and interaction
semantics - and holds a SET of containers of that type (graphics.md, 10M plan Step 6). */
struct InternalSubTab {
    VishwakarmaStorage::ObjectType containerType = VishwakarmaStorage::ObjectType::Unknown;
    // Primary container: the one the sub-tab is titled after and that new geometry is parented to.
    // It is also always containers.ids[0]; the rest of the set is additional content shown
    // alongside it. Kept as a named field because the identity of a sub-tab is still "its"
    // container - the set governs rendering, not identity.
    uint64_t containerMemoryId = 0;
    SubTabContainerSet containers;
    std::string title;
};

/* One Viewport: HOW that content is shown (graphics.md, 10M plan Step 6, item 2).

The split matters because the two have genuinely different lifetimes and cardinalities. A SubTab is
content selection; a Viewport is a camera pointed at it. SEVERAL Viewports may reference ONE SubTab
with different cameras - two windows showing the same Scene3D from different angles, or a window
later hosting several side by side - which is impossible while the camera lives inside the SubTab.

Today the mapping is 1:1 (viewport slot i drives sub-tab slot i), so this changes no behaviour; what
it changes is that nothing outside here assumes the mapping. Engineering thread writes, render
threads read lock-free - the same benign 1-frame-staleness contract the camera always had. */
struct Viewport {
    int16_t subTabSlot = -1;    // SubTab whose content this Viewport draws. -1 = unused slot.
    CameraState camera;         // Scene3D view state.
    Cad2DViewState page2DView;  // Page2D pan/zoom view state.
    /* The plane a 3D screen ray resolves onto (snapping.md section 9). It lives HERE, beside the
    camera, for the same reason the camera does: a view will eventually host several Scene3D
    containers at once, so the plane cannot belong to any one of them. Working context, never
    written to file - a reassigned slot resets it to the default horizontal plane.

    Note the deliberate split: the snap MASK is per tab (persistent drafting convention), the work
    PLANE is per view (transient working context). Do not conflate them. */
    SnapWorkPlane workPlane;
};

/* One frame's worth of snap hover, published by the engineering thread and read by the render
thread each frame under the same lock-free, one-frame-stale contract as CameraState. Plain data,
one direction only: a CLICK never reads this back - the chokepoint re-resolves synchronously from
the click's own pixel, so the committed coordinate is never stale (snapping.md section 12). */
struct SnapHoverState {
    std::atomic<bool> valid{ false };
    std::atomic<int32_t> screenX{ 0 };   // Client pixels of the snapped point, for the marker.
    std::atomic<int32_t> screenY{ 0 };
    std::atomic<uint8_t> kind{ 0 };      // SnapKind that produced it; also the marker glyph selector.
    std::atomic<int32_t> subTabSlot{ -1 };  // The view it belongs to; other views must not draw it.
    // Steady-clock milliseconds at which this point first became the hover result. The text label
    // appears only after kSnapHoverLabelDelayMs, so a cursor sweeping a dense drawing does not
    // strobe labels (snapping.md section 16).
    std::atomic<uint64_t> sinceMs{ 0 };

    void Clear() {
        valid.store(false, std::memory_order_release);
        subTabSlot.store(-1, std::memory_order_release);
    }
};
constexpr uint64_t kSnapHoverLabelDelayMs = 400;

/* Direct Numerical Input floating overlay + live bottom-status-bar coordinate readout.
Single-writer (engineering thread), lock-free double-buffered readers (render threads).
Typing into the beneath-cursor pill only updates this channel and the mapped preview buffer:
zero Cad2DPageGPU or arena mutations occur until Enter commits. */
struct DirectNumericSlotSnapshot {
    char text[32] = {};
    char label[12] = {};
    bool locked = false;
    bool valid = true;
};

struct DirectNumericOverlaySnapshot {
    bool active = false;          // true when the beneath-cursor floating pill is visible
    bool is3D = false;            // false = Page2D (X, Y), true = Scene3D (X, Y, Z)
    bool hasHoverCoord = false;   // true when bottom status bar shows live cursor coordinates
    bool polarMode = false;       // true when '<' polar mode is active (Length < Angle°)
    bool relativeMode = false;    // true when input is relative (@ / anchored default)
    bool valid = true;            // false when any typed field fails parsing/validation
    uint8_t slotCount = 2;        // 2 for Page2D, 3 for Scene3D
    uint8_t activeSlot = 0;       // 0..slotCount-1
    int32_t subTabSlot = -1;      // view that produced this snapshot
    double hoverX = 0.0;
    double hoverY = 0.0;
    double hoverZ = 0.0;
    DirectNumericSlotSnapshot slots[3]{};
};

struct DirectNumericInputChannel {
    DirectNumericOverlaySnapshot buffers[2]{};
    std::atomic<uint8_t> activeBuffer{ 0 };
    std::atomic<uint64_t> publishSeq{ 0 };

    void Publish(const DirectNumericOverlaySnapshot& snap) {
        const uint8_t next = static_cast<uint8_t>(activeBuffer.load(std::memory_order_relaxed) ^ 1u);
        buffers[next] = snap;
        activeBuffer.store(next, std::memory_order_release);
        publishSeq.fetch_add(1, std::memory_order_release);
    }

    DirectNumericOverlaySnapshot Read() const {
        for (int tries = 0; tries < 4; ++tries) {
            const uint64_t s0 = publishSeq.load(std::memory_order_acquire);
            const uint8_t idx = activeBuffer.load(std::memory_order_acquire);
            DirectNumericOverlaySnapshot copy = buffers[idx];
            if (publishSeq.load(std::memory_order_acquire) == s0) return copy;
        }
        return buffers[activeBuffer.load(std::memory_order_acquire)];
    }
};

// Lifecycle of one fixed sub-tab slot inside DATASETTAB.
// FREE -> OPEN -> PENDING_GPU_RELEASE -> FREE. A closed slot is only reused after every monitor's
// render fence passed the value recorded at close time, so in-flight frames finish first.
constexpr uint8_t SUBTAB_FREE = 0;
constexpr uint8_t SUBTAB_OPEN = 1;
constexpr uint8_t SUBTAB_PENDING_GPU_RELEASE = 2;

// SingleUIWindow kinds. A tab-host window shows the full top ribbon and a tab band.
// A view window shows only the content of one extracted sub-tab (no ribbon, no bands).
constexpr uint8_t WINDOW_KIND_TABHOST = 0;
constexpr uint8_t WINDOW_KIND_VIEW = 1;

struct Cad2DAssetDefinitionRecordCPU;
struct Cad2DTextRecordCPU;
struct Cad2DLayerRecordCPU;

struct DATASETTAB {
    uint64_t tabID;
    std::wstring fileName;
    std::wstring storageFilePath;
    float color[4] = {};
    float colorHue = 0;

    // Each opened dataSet is considered / shown as a TAB. It could consist of multiple .bha & .in file.
    // It could either load from local disc attached to OS OR loaded from remote network share OR loaded from same application running on other computer on network.
    // Network share is different because we don't want to submit overburden remote shared server with design calculation transient files.
    
    /* Tab Codes.
    0 : Unsaved Tab. All data is in memory only.
    1 : Directly Opened from local file storage.
    2 : Directly Opened from Network file storage.
    3 : Subscribed to peers
    Tab codes.*/
    int mode = 0;

    uint32_t tabNo=0; //This also act as memoryGroupNo of the memory chunks in which engineering objects created under this tabs are located.

    /* In general, unless explicitly tuned, windows file full path including the "c:\" and terminating NULL character is 3+256+1=260
    character long. If long path is enabled, it is 2^16-1=32767
    https://learn.microsoft.com/en-us/windows/win32/fileio/maximum-file-path-limitation
    Linux also has 255 Character as file system Limit.  https://en.wikipedia.org/wiki/Ext4
    */
    int isShortPath = 0; //0: when it's a short path, 1 when it is long.
    char shortFileName[256] = {}; // Example: "DesignFile.bha"
    char shortFilePath[256] = {}; // Example: "C:\Folder1\Folder2\Folder3\"
    char* longFileName = NULL;
    char* longFilePath = NULL;
    NETWORK_INTERFACE networkFile; //If we are loading from same application running on another network computer.

    // Encryption Keys and ID of the file.
    char* filePublicKey[57] = {}; //ED448 Public Key
    char* fileSecretKey[57] = {}; //ED448 Private Key
    char* fileNonce[16] = {}; //Internal AES encryption key of the file.
    char* fileID[16] = {}; //SHA256 of Public Key truncated to 1st 128 bits.

    std::vector<uint64_t> allIDsInThisTab; //List of all engineering object IDs in this tab.
    std::vector<StoredLogicalObject> storageLogicalObjects; // Persisted organization objects in this tab.
    std::vector<StoredGeometryObject3D> storageObjects3D; // MVP persisted geometry objects in this tab.
    std::vector<StoredObject2D> storageObjects2D; // Sorted by memoryId; all 2D objects in ArenaPageType::World2D.
    // Tiny non-owning side lists into storageObjects2D (0 B for lines/curves) so Insert Asset dropdown
    // and container text re-layout stay O(definitions) / O(texts) instead of scanning all 2D geometry.
    std::vector<Cad2DAssetDefinitionRecordCPU*> assetDefinitions2D;
    std::vector<Cad2DTextRecordCPU*> textObjects2D;
    std::vector<Cad2DLayerRecordCPU*> layers2D;
    // File-level defaults used by Cad2DPropertySource::ByFile.
    uint64_t default2DColorRGBA12 = 0x0000FFF000000000ULL; // Opaque black, 12-bit RGBA
    float default2DPrintThickness = 0.25f;
    uint8_t default2DPrintThicknessMode = 2; // PaperMM
    uint8_t default2DLineType = 0;           // Solid
    std::vector<uint64_t> expandedDataTreeNodeIds; // Expanded logical nodes in the visible data tree.

    // Fixed-slot registry of open sub-tabs (views), mirroring the allTabs/activeTabIndexes pattern.
    // Slots are engineering-thread owned (written under storageObjectsMutex before the list is
    // published); the index list is double buffered and published atomically so render/UI threads
    // read it lock-free. Fixed size avoids std::vector reallocation issues.
    InternalSubTab subTabs[MV_MAX_SUBTABS];
    // Viewports, one per sub-tab slot today (viewports[i] draws subTabs[i]). Separate array so the
    // 1:1 mapping is a current fact rather than a structural assumption - see Viewport.
    Viewport viewports[MV_MAX_SUBTABS];
    uint16_t subTabIndexesA[MV_MAX_SUBTABS] = {}, subTabIndexesB[MV_MAX_SUBTABS] = {};
    std::atomic<uint16_t*> publishedSubTabIndexes{ nullptr };
    std::atomic<uint16_t>  publishedSubTabCount{ 0 };
    // Per-slot lifecycle enabling delayed release: a closed slot stays SUBTAB_PENDING_GPU_RELEASE
    // until every monitor's render fence passes subTabReleaseFenceValues[slot]; only then does it
    // become SUBTAB_FREE for reuse, so frames still referencing the view's GPU assets are done.
    std::atomic<uint8_t> subTabStates[MV_MAX_SUBTABS] = {};
    uint64_t subTabReleaseFenceValues[MV_MAX_SUBTABS] = {};
    // -1 = view is inline in the sub-tab band; >= 0 = allWindows slot of its extracted dedicated window.
    std::atomic<int16_t> subTabHostWindowSlots[MV_MAX_SUBTABS];

    // The allWindows slot currently hosting this tab's button in its tab band. A tab is hosted by
    // exactly one window; extraction / drag-drop merge just retargets this slot.
    std::atomic<int16_t> hostWindowSlot{ 0 };

    uint64_t activeInternalSubTabMemoryId = 0; // Zero means no high-level container is currently visible.
    // The view (sub-tab slot) scene/page input currently applies to. -1 = the inline-active
    // sub-tab; >= 0 = an extracted view the user last interacted with. Written by the UI thread
    // (WndProc), read by the engineering thread; also read by render threads to place selection
    // overlays / picks in the interacting window.
    std::atomic<int32_t> inputViewSubTabSlot{ -1 };
    uint64_t defaultScene3DMemoryId = 0;
    uint64_t activeScene3DMemoryId = 0; // Organizational parent for newly generated 3D objects.
    std::atomic<uint32_t> activePrimitive3DPlacementType{
        VishwakarmaStorage::ToNumber(VishwakarmaStorage::ObjectType::Unknown) };
    // Zoom Window mode: armed by Commands::ZOOM_WINDOW, the next 2 clicks define the rectangle to
    // zoom onto. The atomic is also read by the render thread to trail the cursor icon; the corner
    // fields are engineering-thread only.
    std::atomic<bool> zoomWindowMode{ false };
    bool zoomWindowHasFirstCorner = false;
    int zoomWindowFirstX = 0;
    int zoomWindowFirstY = 0;

    /* SNAPPING SETTINGS (website/content/software/snapping.md sections 12 and 13).

    Per TAB and hot: resolution runs at input rate on the engineering thread and the ribbon reads
    the latched state on the render thread every frame, so these have to be plain atomics rather
    than a locked scan through storageLogicalObjects. They are working state, not persisted -
    section 12's file/container storage is a later stage.

    TWO masks, not one, because the two worlds genuinely disagree: an Endpoint means a polyline
    vertex in a drawing and a cuboid corner in a model, and a Member End has no 2D meaning at all.
    The ribbon reflects that with separate Snap2D and Snap3D subgroups writing separate masks. */
    std::atomic<uint32_t> snapMask2D{ kDefaultSnapMask2D };
    std::atomic<uint32_t> snapMask3D{ kDefaultSnapMask3D };
    /* The F3 master switch. OFF disables every OBJECT snap and leaves the ambient grid running,
    which is why it is separate from the mask rather than a "clear every bit" operation: turning it
    back on must restore the user's kind selection, not a default. */
    std::atomic<bool> snapObjectEnabled2D{ true };
    std::atomic<bool> snapObjectEnabled3D{ true };
    /* Ortho (F8). Mode state rather than a mask bit by section 12 - it constrains the DIRECTION
    from the anchor, it does not produce a candidate point of its own. */
    std::atomic<bool> snapOrtho2D{ false };
    std::atomic<bool> snapOrtho3D{ false };
    /* Grid snap & visible grid lines (F7). Default ON for 2D. */
    std::atomic<bool> snapGridEnabled2D{ true };
    /* The "from" point every 3D direction constraint is measured against (section 11). The 2D tools
    each already hold their own anchor privately and Cad2DSnapAnchorLocked reads whichever is
    running; 3D placement had nowhere to keep one, so it keeps it here. Engineering-thread only. */
    bool snapHasPlacementAnchor3D = false;
    DirectX::XMFLOAT3 snapPlacementAnchor3D{};
    /* Coalesced hover request (section 8). A high-polling-rate mouse delivers MOUSEMOVE at up to
    1000 Hz and resolving each one buys nothing the screen can show, so the input handlers only
    record the LATEST cursor position here and the drain loop resolves it once afterwards.
    Engineering-thread only. */
    bool snapHoverPending = false;
    ACTION_DETAILS snapHoverInput{};
    // Hover marker, engineering -> render, one direction. See SnapHoverState.
    SnapHoverState snapHover;
    // Direct Numerical Input overlay & live cursor coordinates (engineering -> render, lock-free).
    DirectNumericInputChannel directNumericOverlay;
    std::unique_ptr<std::mutex> storageObjectsMutex;

	PlatformTabGpu dx; // Per-tab GPU resources (DX12/Vulkan/Metal via GPUPlatformSelector.h).
    //ThreadSafeQueueCPU userInputQueue; // Dedicated Input Queue for this tab's engineering thread.
    //ThreadSafeQueueCPU todoCPUQueue;   // Dedicated Work Queue for this tab's engineering thread. Self TODOs.
    std::unique_ptr<ThreadSafeQueueCPU> userInputQueue;
    std::unique_ptr<ThreadSafeQueueCPU> todoCPUQueue;
    TabGeometryStorage geometry;
    std::unique_ptr<TabCad2DStorage> cad2d;

    /*Self TODOs are modification to enginering world data, like create new Beam, Modify existing Column etc.
    This is different from userInputQueue because this 2nd queue can come from filesystem thread, 
    network thread, engineering calculation thread, undo/redo action etc. */

    bool mouseLeftDown = false;
    bool mouseMiddleDown = false;
    bool mouseRightDown = false;
    bool isAltDown = false;
    bool isShiftDown = false;
    bool isCtrlDown = false;

    int lastMouseX = 0;
    int lastMouseY = 0;
    
    CameraState camera; //Currently it is per tab. Latter we may move it to per view.
    SelectionState selection; // 3D click-selection state (Selection3D module).
#ifdef _DEBUG
    bool autoCameraRotation = true;
    std::atomic<bool> autoGenerateRandomGeometry{ true };
#else
    bool autoCameraRotation = false;
    std::atomic<bool> autoGenerateRandomGeometry{ false };
#endif
    // When true, OpenInitialLogicalContainerSubTabs activates Page2D last (used by Launcher Import DXF).
    bool activatePage2DOnStartup = false;
    DataTreeView::State dataTreeView;
    // T2 double-buffered Properties Pane snapshot + UI->Engineering command queue.
    // Render thread reads snapshots here without ever touching storageObjectsMutex.
    std::unique_ptr<PropertyPaneSnapshotChannel> propertyPane;
    uint64_t selectedLogicalObjectId = 0; // Data-tree logical selection (Folder/Page2D/Scene3D).
    // Per-tab local undo/redo transaction log (undo-redo.md §3). undoLog is engineering-thread-only;
    // UI/render threads read only canUndo / canRedo / sessionEditable atomics.
    TransactionLogState undoLog;
    std::atomic<bool> canUndo{ false };
    std::atomic<bool> canRedo{ false };
    std::atomic<bool> sessionEditable{ true };
    std::atomic<bool> closeRequested{ false };
    std::atomic<bool> engineeringReleased{ false };
    // Tab-close GPU teardown handshake. The UI thread (CleanupReleasedTabs) requests with 1 after
    // the engineering thread has exited; GpuCopyThread tags the global render fence (2) and does
    // the actual release once every monitor's fence has passed it. All per-tab GPU state (dx
    // matrix writes, RCU geometry pages, cad2d records) is copy-thread-owned, so the release
    // must never run on the UI thread (a copy iteration may hold the pre-close published list).
    std::atomic<uint8_t> gpuReleaseState{ 0 }; // 0 = none, 1 = requested, 2 = fence-tagged
    uint64_t gpuReleaseFence = 0;              // Written/read by the copy thread only.
    
    DATASETTAB() {
        userInputQueue = std::make_unique<ThreadSafeQueueCPU>();
        todoCPUQueue = std::make_unique<ThreadSafeQueueCPU>();
        storageObjectsMutex = std::make_unique<std::mutex>();
        cad2d = std::make_unique<TabCad2DStorage>();
        propertyPane = std::make_unique<PropertyPaneSnapshotChannel>();
        publishedSubTabIndexes.store(subTabIndexesA, std::memory_order_relaxed);
        for (int i = 0; i < MV_MAX_SUBTABS; ++i) {
            subTabHostWindowSlots[i].store(-1, std::memory_order_relaxed);
        }
    }
    DATASETTAB(const DATASETTAB&) = delete;// Disable copy (mutex cannot copy). Otherwise it can't reside in std::vector.
    DATASETTAB& operator=(const DATASETTAB&) = delete;
    DATASETTAB(DATASETTAB&&) noexcept = default;// Allow move
    DATASETTAB& operator=(DATASETTAB&&) noexcept = default;
};

// Look up a 3D geometry object by memoryID in O(log N) via binary search (id.md §3.4).
inline ResolvedObject FindGeometryObject3D(const DATASETTAB& tab, uint64_t memoryId) {
    return FindObjectInStorage(tab.storageObjects3D, memoryId);
}

// Look up a 2D geometry or asset object by memoryID in O(log N) via binary search (id.md §3.4).
inline ResolvedObject FindGeometryObject2D(const DATASETTAB& tab, uint64_t memoryId) {
    return FindObjectInStorage(tab.storageObjects2D, memoryId);
}

// Look up a logical container / organizational object by memoryID in O(log N) via binary search (id.md §3.4).
inline ResolvedObject FindLogicalObject(const DATASETTAB& tab, uint64_t memoryId) {
    return FindObjectInStorage(tab.storageLogicalObjects, memoryId);
}

// Resolve any object (3D geometry, 2D geometry/asset, or logical) by memoryID in the calling tab (id.md §3.5).
inline ResolvedObject ResolveObject(const DATASETTAB& tab, uint64_t memoryId) {
    if (memoryId == 0) return {};
    if (auto res = FindGeometryObject3D(tab, memoryId)) return res;
    if (auto res = FindGeometryObject2D(tab, memoryId)) return res;
    if (auto res = FindLogicalObject(tab, memoryId)) return res;
    return {};
}

// Tab 0 id default application launch screen tab. It can't be closed.
// Tab 0 is also used to do all the experiments and benchmark during development.
inline uint32_t activeTab = 0; 

struct SingleUIWindow {
    //It can represent either collection of tabs ( 1 or more ) or single view belong to some tab in other windows.

    HWND hWnd = nullptr;
    std::vector<int> tabIds;
    int activeTabIndex = -1;
    int currentMonitorIndex; // The index of monitor returned by Windows API. It changes on monitor addition/removal.
    int requestedMonitorIndex;

    // WINDOW_KIND_TABHOST (full ribbon + tab band) or WINDOW_KIND_VIEW (extracted sub-tab content only).
    uint8_t windowKind = WINDOW_KIND_TABHOST;
    int viewParentTabIndex = -1; // View windows: tab whose sub-tab is shown (mirrors activeTabIndex).
    uint16_t viewSubTabSlot = 0; // View windows: slot into the parent tab's subTabs[].

    // Drag-to-extract state (owned by the render thread that draws this window, immediate-mode UI).
    int pressedTabId = -1;      // Tab button under the initial left-button press. -1 = none.
    int pressedSubTabSlot = -1; // Sub-tab button under the initial left-button press. -1 = none.

    // Drag-a-Scene3D-from-the-data-tree-onto-the-Viewport state (compose; 10M plan Step 6). Armed on
    // a tree-branch press; promoted to a real drag once the pointer moves past a threshold; a release
    // over the scene area composes the container into the active SubTab's set. Immediate-mode, owned
    // by this window's render thread like the extract-drag state above.
    uint64_t draggedContainerId = 0; // Container under the initial tree-branch press. 0 = none.
    float draggedContainerOriginX = 0.0f, draggedContainerOriginY = 0.0f; // Press origin, for the threshold.
    bool draggingContainer = false;  // True once past the movement threshold (vs a plain click).
    std::atomic<uint32_t> migrationState{ 0 };
    /*  0 : Normal rendering, 1 : UI requested migration, 2 : Source render thread released window
    3 : Destination render thread acquiring, 4 : Destination initialized resources, 0 : Back to normal */

    std::atomic<uint32_t> resizeState{ 0 }; // Resize state machine. 0:idle, 1:resize requested by UI thread
    std::atomic<uint32_t> nextRequestedWidth{ 800 }, nextRequestedHeight{ 600 };

    RECT tabBandRect{};
    RECT viewBandRect{};
    RECT contentRect{};

    std::atomic<bool> isMigrating{ false };;// The "Switch" to turn rendering ON/OFF during migration.
    std::atomic<bool> isResizing{ false };
    bool isInSizeMove = false;
	uint16_t currentWidth = 800, currentHeight = 600;

    UIInput uiInput; // per-window input snapshot
    Commands activeDropdownAction = Commands::INVALID;
    int16_t activeDropdownControlIndex = -1; // Direct index into UITopRibbonLayout::controls[] (-1 = closed).
    float activeDropdownAnchorX = 0.0f;
    float activeDropdownAnchorY = 0.0f;
    std::atomic<bool> activeDropdownIsOpen{ false }; // Published by BuildUIOverlay; WndProc swallows scene clicks while open.
    static constexpr size_t kMaxRibbonDropdownSelections = 32;
    // Direct-indexed by UITopRibbonControlLayout::dropdownSlotIndex: stores 0-based offset into
    // the control's contiguous slice of AllUIDropdownItems[] (0 = first/default item).
    std::array<uint8_t, kMaxRibbonDropdownSelections> ribbonDropdownSelectedOffset{};

    // Right-side object properties pane (website/content/software/propertiesPane.md). UI-only state,
    // same class as activeDropdownAction: toggled directly in the immediate-mode hit test.
    bool rightPaneOpen = false;
    // T2 render-thread cached snapshot & UI-only view state (scroll, collapsed per-type mask, enum popup).
    PropertyPaneSnapshot rightPaneCachedSnapshot;
    int rightPaneCachedTabIndex = -1;
    int lastActiveViewTabIndex = -1;      // Last (tab, sub-tab) observed by BuildUIOverlay for view-switch events.
    uint64_t lastActiveViewSubTabId = 0;
    float rightPaneScrollOffsetPx = 0.0f;
    uint64_t rightPaneLastSelectionSig = 0;
    uint64_t rightPaneCollapsedTypesMask = 0; // Bit (1ULL << ObjectType) = per-type section collapsed.
    uint64_t rightPaneExpandedEnumKey = 0;    // Currently open inline Enum dropdown row key (0 = none).
    uint32_t rightPaneDraftSeq = 0;           // Monotonic sequence for draft validation verdicts.
    // Insert Asset pane: opened by the INSERT_ASSET2D ribbon button; shares the right-side pane
    // slot with the properties pane. Its dropdown picks the asset the next Page2D clicks place.
    bool assetInsertPaneOpen = false;
    UIDropdownState assetInsertDropdown;
    // Right-side tool-settings pane for 2D modal tools (shares the right slot).
    bool toolSettingsPaneOpen = false;
    uint8_t lastToolSettingsMode = 0; // Edge-triggered open/close (avoids same-frame auto-close).
    UITextEditState textEditState;                    // In-progress property-field edit (render thread owned).
    std::atomic<uint64_t> uiKeyboardCaptureCount{ 0 }; // != 0 while a UI text field has focus (WndProc suppresses shortcuts).
    std::atomic<uint32_t> rightOverlayWidthPx{ 0 };    // Icon bar (+ pane) width in px; input guards read it.
    std::atomic<uint32_t> bottomOverlayHeightPx{ 0 };  // Bottom status bar height in px; input guards read it.

    // Chrome-style frameless window (website/content/software/tabs.md). The render thread publishes the
    // tab-band caption geometry here each frame; WndProc reads it in WM_NCHITTEST to place the OS
    // caption drag zone and the min/max/close buttons. Same publish-through-atomic pattern as
    // rightOverlayWidthPx. All zero until the first frame publishes them (WndProc falls back safely).
    std::atomic<int32_t> frameTabBarBottomPx{ 0 };    // Bottom of the draggable tab-bar strip, client px.
    std::atomic<int32_t> frameControlsLeftPx{ 0 };    // Left edge of the min/max/close block; it spans to the client right.
    std::atomic<int32_t> frameCaptionDragLeftPx{ 0 }; // Left edge of the empty drag zone (right of the '+' button).
    std::atomic<bool> isMaximized{ false };           // Set in WM_SIZE; selects the maximize vs restore glyph.
    std::atomic<bool> isMinimized{ false };           // Set in WM_SIZE; pauses rendering/Present while minimized.

    PlatformWindowGpu dx;

    // BOILERPLATE TO FIX C2672 ERROR
    SingleUIWindow() = default;// Default Constructor
    SingleUIWindow(const SingleUIWindow& other)// Copy Constructor (Manually copy the atomic value)
        : hWnd(other.hWnd),
        tabIds(other.tabIds),
        activeTabIndex(other.activeTabIndex),
        currentMonitorIndex(other.currentMonitorIndex),
        requestedMonitorIndex(other.requestedMonitorIndex),
        windowKind(other.windowKind),
        viewParentTabIndex(other.viewParentTabIndex),
        viewSubTabSlot(other.viewSubTabSlot),
        tabBandRect(other.tabBandRect),
        viewBandRect(other.viewBandRect),
        contentRect(other.contentRect),
        dx(other.dx) // ComPtrs handle copying correctly
    {
        isMigrating.store(other.isMigrating.load());
        migrationState.store(other.migrationState.load());
        isResizing.store(other.isResizing.load());
        isInSizeMove = other.isInSizeMove;
        frameTabBarBottomPx.store(other.frameTabBarBottomPx.load());
        frameControlsLeftPx.store(other.frameControlsLeftPx.load());
        frameCaptionDragLeftPx.store(other.frameCaptionDragLeftPx.load());
        isMaximized.store(other.isMaximized.load());
        isMinimized.store(other.isMinimized.load());
        activeDropdownAction = other.activeDropdownAction;
        activeDropdownControlIndex = other.activeDropdownControlIndex;
        activeDropdownAnchorX = other.activeDropdownAnchorX;
        activeDropdownAnchorY = other.activeDropdownAnchorY;
        activeDropdownIsOpen.store(other.activeDropdownIsOpen.load());
        ribbonDropdownSelectedOffset = other.ribbonDropdownSelectedOffset;
    }

    // Move Constructor (Critical for std::vector performance)
    SingleUIWindow(SingleUIWindow&& other) noexcept
        : hWnd(other.hWnd),
        tabIds(std::move(other.tabIds)),
        activeTabIndex(other.activeTabIndex),
        currentMonitorIndex(other.currentMonitorIndex),
        requestedMonitorIndex(other.requestedMonitorIndex),
        windowKind(other.windowKind),
        viewParentTabIndex(other.viewParentTabIndex),
        viewSubTabSlot(other.viewSubTabSlot),
        tabBandRect(other.tabBandRect),
        viewBandRect(other.viewBandRect),
        contentRect(other.contentRect),
        dx(std::move(other.dx)) // Transfer ownership
    {
        migrationState.store(other.migrationState.load());
        isMigrating.store(other.isMigrating.load());
        isResizing.store(other.isResizing.load());
        isInSizeMove = other.isInSizeMove;
        frameTabBarBottomPx.store(other.frameTabBarBottomPx.load());
        frameControlsLeftPx.store(other.frameControlsLeftPx.load());
        frameCaptionDragLeftPx.store(other.frameCaptionDragLeftPx.load());
        isMaximized.store(other.isMaximized.load());
        isMinimized.store(other.isMinimized.load());
        activeDropdownAction = other.activeDropdownAction;
        activeDropdownControlIndex = other.activeDropdownControlIndex;
        activeDropdownAnchorX = other.activeDropdownAnchorX;
        activeDropdownAnchorY = other.activeDropdownAnchorY;
        activeDropdownIsOpen.store(other.activeDropdownIsOpen.load());
        ribbonDropdownSelectedOffset = other.ribbonDropdownSelectedOffset;
    }

    // Assignment Operator
    SingleUIWindow& operator=(const SingleUIWindow& other) {
        if (this != &other) {
            hWnd = other.hWnd;
            tabIds = other.tabIds;
            activeTabIndex = other.activeTabIndex;
            currentMonitorIndex = other.currentMonitorIndex;
            requestedMonitorIndex = other.requestedMonitorIndex;
            windowKind = other.windowKind;
            viewParentTabIndex = other.viewParentTabIndex;
            viewSubTabSlot = other.viewSubTabSlot;
            tabBandRect = other.tabBandRect;
            viewBandRect = other.viewBandRect;
            contentRect = other.contentRect;
            dx = other.dx;
            migrationState.store(other.migrationState.load());
            isMigrating.store(other.isMigrating.load());
            isResizing.store(other.isResizing.load());
            isInSizeMove = other.isInSizeMove;
            frameTabBarBottomPx.store(other.frameTabBarBottomPx.load());
            frameControlsLeftPx.store(other.frameControlsLeftPx.load());
            frameCaptionDragLeftPx.store(other.frameCaptionDragLeftPx.load());
            isMaximized.store(other.isMaximized.load());
            isMinimized.store(other.isMinimized.load());
            activeDropdownAction = other.activeDropdownAction;
            activeDropdownControlIndex = other.activeDropdownControlIndex;
            activeDropdownAnchorX = other.activeDropdownAnchorX;
            activeDropdownAnchorY = other.activeDropdownAnchorY;
            activeDropdownIsOpen.store(other.activeDropdownIsOpen.load());
            ribbonDropdownSelectedOffset = other.ribbonDropdownSelectedOffset;
        }
        return *this;
    }
};

void विश्वकर्मा(uint64_t tabID);
// Makes a tab-host window Chrome-style frameless (client extends over the caption + a DWM top margin
// for the drop shadow). Called once per tab-host window at creation and after DPI changes (tabs.md).
void ApplyFramelessFrame(HWND hWnd);
bool GetVisibleSceneViewportForTab(const DATASETTAB& tab, int& widthPx, int& heightPx, int& topPx);
/* Windows' scale factor for the monitor showing this tab's input view (1.0 at 96 DPI). Snap
apertures are quoted in LOGICAL pixels, so on a 4K panel a fixed device-pixel aperture would feel
half the size (snapping.md section 5). Resolved through the same window walk as the viewport above;
returns 1.0 when no window can be resolved. */
double SnapDpiScaleForTab(const DATASETTAB& tab);

// Lock-free scan of the published sub-tab list. Returns the slot index, or -1 when not open.
int FindPublishedSubTabSlot(const DATASETTAB& tab, uint64_t containerMemoryId);
// The sub-tab slot scene/page input currently targets: the extracted view the user last
// interacted with (inputViewSubTabSlot), else the inline-active sub-tab. -1 when none resolves.
int InputViewSlot(const DATASETTAB& tab);
// Container memoryId of the input view slot (0 when none).
uint64_t InputViewContainerId(const DATASETTAB& tab);
/* True when the Debug save/load round-trip driver has been asked to run
(VISHWAKARMA_ROUNDTRIP_IN / _OUT, handled in Input_UI_Network_File.h). THREE places need to know,
because all three would otherwise put content into the file being tested: the driver itself,
CreateEngineeringTab, and wWinMain's direct spawn of the startup tab - demo objects land in the
tab being round-tripped and are then written into the output file, where the comparison correctly
reports objects that appeared from nowhere.
Always false in Release; the environment is not consulted there.
See validations/bha_roundtrip/README.md. */
inline bool RoundTripModeRequested() {
#ifdef _DEBUG
    wchar_t buffer[MAX_PATH] = {};
    return GetEnvironmentVariableW(L"VISHWAKARMA_ROUNDTRIP_IN", buffer, MAX_PATH) > 0 &&
        GetEnvironmentVariableW(L"VISHWAKARMA_ROUNDTRIP_OUT", buffer, MAX_PATH) > 0;
#else
    return false;
#endif
}

// Marks every open sub-tab slot for delayed GPU release and publishes an empty list.
// storageObjectsMutex must already be held by the caller.
void CloseAllInternalSubTabsLocked(DATASETTAB& tab);

// The tab that produced the most recent UI click (any window). ProcessPendingUIActions uses it to
// route ribbon commands to the tab of the window the user actually clicked in. -1 = none yet.
extern std::atomic<int32_t> g_uiActionSourceTabIndex;

// Register a newly created engineering std::thread into the global registry (takes ownership)
void AddEngineeringThread(std::thread&& t);
void JoinAllEngineeringThreads();

// Sync modifier key flags (Ctrl/Shift/Alt) across window focus and tab switches so a tab never
// keeps a stuck isCtrlDown after losing focus (Main.cpp).
void PushModifierSyncToTab(int tabIndex, int modifierMask);
void NotifyTabFocusChange(int oldTabIndex, int newTabIndex);

//Atomic ID generator for unique IDs across the application.
static std::atomic<uint64_t> global_id{1}; // start at 1 to reserve 0 .
inline uint64_t GetNewTempID(){ //fetch_add returns the old value before increment,
    return global_id.fetch_add(1, std::memory_order_relaxed); 
} 

//These variables are defined in this .h file so that we don't have to extern define them in all .cpp files again.
extern DATASETTAB allTabs[MV_MAX_TABS]; //They are all the dataset tabs opened in the application.
extern uint16_t activeTabIndexesA[MV_MAX_TABS], activeTabIndexesB[MV_MAX_TABS]; // double buffered index list
extern std::atomic<uint16_t*> publishedTabIndexes;
extern std::atomic<uint16_t>  publishedTabCount;

extern SingleUIWindow allWindows[MV_MAX_WINDOWS];
extern uint16_t activeWindowIndexesA[MV_MAX_WINDOWS], activeWindowIndexesB[MV_MAX_WINDOWS];
extern std::atomic<uint16_t*> publishedWindowIndexes;
extern std::atomic<uint16_t>  publishedWindowCount;
