// Copyright (c) 2025-2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

/*This is the application's orchestrator. It consumes commands, updates the scene database, 
identifies dirty objects, and generates work for the GPU threads.
This thread is also responsible for engineering calculations, consistency of Data etc.
*/

#include <iostream>
#include <thread>
#include <chrono>
#include <vector>
#include <algorithm>
#include <cstring>
#include <string>
#include <random> // Required for std::uniform_int_distribution
#include <unordered_map>
#include <memory>
#include <bit> // std::bit_cast for the property-edit value payload.
#include "MemoryManagerCPU.h"
#include "विश्वकर्मा.h"
#include "डेटा.h"
#include "डेटा-सामान्य-2D.h"
#include "डेटा-सामान्य-3D.h"
#include "डेटा-पाइप.h"
#include "डेटा-संरचना.h"
#include "PropertyPane.h"
#include "ExtensionCommunications.h"
#include "GPUPlatformSelector.h"

राम cpu;
शंकर gpu;

// Global Variables.
extern std::atomic<bool> shutdownSignal; // Externs for communication
std::atomic<uint64_t> g_nextPyramidId = 1;

// UI action queue (produced by UI thread, consumed by engineering threads)
// TODO: WARNING: We must not have mutex contention on this queue. Get rid of this soon.
// If the UI thread is producing actions at a very high rate, it can cause performance issues.
std::mutex g_actionQueueMutex;
std::deque<UIActionEntry> g_actionQueue;

// Helper for engineering thread to pop all pending actions (thread-safe)
static void PopAllUIActions(std::vector<UIActionEntry>& out) {
    std::lock_guard<std::mutex> lk(g_actionQueueMutex);
    while (!g_actionQueue.empty()) {
        out.push_back(g_actionQueue.front());
        g_actionQueue.pop_front();
    }
}
// Engineering thread registry (threads created dynamically)
struct EngineeringThreadRecord {
    uint64_t tabID;
    std::thread thread;
};

static std::mutex g_engineThreadsMutex;
static std::vector<EngineeringThreadRecord> g_engineeringThreads;

void AddEngineeringThread(uint64_t tabID, std::thread&& t) {
    std::lock_guard<std::mutex> lk(g_engineThreadsMutex);
    g_engineeringThreads.push_back({ tabID, std::move(t) });
}

void JoinReleasedEngineeringThreads() {
    std::vector<std::thread> threadsToJoin;
    {
        std::lock_guard<std::mutex> lk(g_engineThreadsMutex);
        auto it = g_engineeringThreads.begin();
        while (it != g_engineeringThreads.end()) {
            if (it->tabID < MV_MAX_TABS &&
                allTabs[it->tabID].engineeringReleased.load(std::memory_order_acquire)) {
                threadsToJoin.emplace_back(std::move(it->thread));
                it = g_engineeringThreads.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (auto& t : threadsToJoin) {
        if (t.joinable()) t.join();
    }
}

void JoinAllEngineeringThreads() {
    std::lock_guard<std::mutex> lk(g_engineThreadsMutex);
    for (auto & et : g_engineeringThreads) {
        if (et.thread.joinable()) et.thread.join();
    }
    g_engineeringThreads.clear();
}


/* Different tabs represent different files opened in the software.
Just like different website links open in different Internet browser tab. Tab No. 0 Show the opening screen.
i.e.Not associated with any particular opened file. 1 DATASET = 1 TAB visible to user / to website. */
uint8_t noOfOpenedDataset = 0;

/* Initially we started with std:vector. , but latter changed to static array to simplify software design.
std::vector Grows exponentially. 1.5x for GCC/Clang, 2x for MSVC.
activeTabIndexesA/B are used to quickly iterate over active tabs without checking all slots in allTabs array.
We will maintain this list in sorted order for better cache performance.
Tab Lifecycle : creation → activation → rendering → deactivation → deferred destruction.
Static slot-based tab registry. Double-buffered index lists are published atomically.
Only UI thread modifies structure (creation/deletion). 
Engineering threads and Render threads only read published snapshot and modify runtime fields.
Tab Lifecycle : creation → activation → rendering → deactivation → deferred destruction.
*/
DATASETTAB allTabs[MV_MAX_TABS]; //They are all the dataset tabs opened in the application.
uint16_t activeTabIndexesA[MV_MAX_TABS], activeTabIndexesB[MV_MAX_TABS]; // double buffered index list
std::atomic<uint16_t*> publishedTabIndexes;
std::atomic<uint16_t>  publishedTabCount;

SingleUIWindow allWindows[MV_MAX_WINDOWS];
uint16_t activeWindowIndexesA[MV_MAX_WINDOWS], activeWindowIndexesB[MV_MAX_WINDOWS];
std::atomic<uint16_t*> publishedWindowIndexes;
std::atomic<uint16_t>  publishedWindowCount;

std::atomic<int32_t> g_uiActionSourceTabIndex{ -1 };

static int SceneTopUIHeightPxForWindow(const SingleUIWindow& window, int windowHeight) {
    if (window.windowKind == WINDOW_KIND_VIEW) return 0; // Extracted views render content only.
    int topUITotalHeightPx = 0;
    const int monitorId = window.currentMonitorIndex;
    if (monitorId >= 0 && monitorId < gpu.currentMonitorCount) {
        const UITopRibbonLayout& layout = gpu.screens[monitorId].topRibbonLayout;
        if (layout.isValid && layout.topUITotalHeightPx > 0.0f) {
            topUITotalHeightPx = static_cast<int>(std::round(layout.topUITotalHeightPx));
        }
        else {
            const float dpiY = gpu.screens[monitorId].physicalDpiY > 0
                ? static_cast<float>(gpu.screens[monitorId].physicalDpiY)
                : 96.0f;
            const float pixelsPerMMy = dpiY / 25.4f;
            topUITotalHeightPx = static_cast<int>(std::round((UI_TAB_BAR_HEIGHT_MM + UI_DIVIDER_GAP_PX +
                UI_ACTION_GROUP_LABEL_HEIGHT_MM + UI_DIVIDER_GAP_PX +
                UI_ACTION_GROUP_HEIGHT_MM + UI_DIVIDER_GAP_PX +
                UI_ACTION_GROUP_LABEL_HEIGHT_MM + UI_DIVIDER_GAP_PX +
                UI_INTERNAL_TAB_BAR_HEIGHT_MM) * pixelsPerMMy)) + 7;
        }
    }

    return std::clamp(topUITotalHeightPx, 0, windowHeight);
}

bool GetVisibleSceneViewportForTab(const DATASETTAB& tab, int& widthPx, int& heightPx, int& topPx) {
    widthPx = 0;
    heightPx = 0;
    topPx = 0;

    // When the input view is an extracted sub-tab, measure its dedicated window (content-only);
    // otherwise measure the tab-host window showing the inline view.
    const int inputSlot = InputViewSlot(tab);
    const int16_t viewWindowSlot = inputSlot >= 0
        ? tab.subTabHostWindowSlots[inputSlot].load(std::memory_order_acquire)
        : static_cast<int16_t>(-1);

    uint16_t* windowList = publishedWindowIndexes.load(std::memory_order_acquire);
    const uint16_t windowCount = publishedWindowCount.load(std::memory_order_acquire);
    for (uint16_t i = 0; i < windowCount; ++i) {
        const SingleUIWindow& window = allWindows[windowList[i]];
        if (viewWindowSlot >= 0) {
            if (windowList[i] != static_cast<uint16_t>(viewWindowSlot)) continue;
        } else {
            if (window.windowKind != WINDOW_KIND_TABHOST) continue;
            if (window.activeTabIndex != static_cast<int>(tab.tabID)) continue;
        }

        const int windowWidth = window.dx.WindowWidth > 0 ? window.dx.WindowWidth : window.currentWidth;
        const int windowHeight = window.dx.WindowHeight > 0 ? window.dx.WindowHeight : window.currentHeight;
        if (windowWidth <= 0 || windowHeight <= 0) continue;

        topPx = SceneTopUIHeightPxForWindow(window, windowHeight);
        widthPx = windowWidth;
        heightPx = windowHeight - topPx;
        return heightPx > 0;
    }

    return false;
}

// See the contract in विश्वकर्मा.h. Same window resolution as GetVisibleSceneViewportForTab above,
// so the aperture scales with the monitor the user is actually pointing at rather than the primary.
double SnapDpiScaleForTab(const DATASETTAB& tab) {
    const int inputSlot = InputViewSlot(tab);
    const int16_t viewWindowSlot = inputSlot >= 0
        ? tab.subTabHostWindowSlots[inputSlot].load(std::memory_order_acquire)
        : static_cast<int16_t>(-1);

    uint16_t* windowList = publishedWindowIndexes.load(std::memory_order_acquire);
    const uint16_t windowCount = publishedWindowCount.load(std::memory_order_acquire);
    for (uint16_t i = 0; i < windowCount; ++i) {
        const SingleUIWindow& window = allWindows[windowList[i]];
        if (viewWindowSlot >= 0) {
            if (windowList[i] != static_cast<uint16_t>(viewWindowSlot)) continue;
        } else {
            if (window.windowKind != WINDOW_KIND_TABHOST) continue;
            if (window.activeTabIndex != static_cast<int>(tab.tabID)) continue;
        }
        if (window.currentMonitorIndex < 0 || window.currentMonitorIndex >= gpu.currentMonitorCount) {
            return 1.0;
        }
        const double scale = gpu.screens[window.currentMonitorIndex].scaleFactor;
        return scale > 0.0 ? scale : 1.0;
    }
    return 1.0;
}

// True when client-space x falls inside the right icon bar / properties pane overlay of the window
// hosting this tab. Backup guard for scene interaction (see propertiesPane.md §6); the WndProc side
// is the primary guard, this covers events already queued when the pane opens.
static bool IsOverRightOverlay(const DATASETTAB& tab, int x) {
    // Extracted view windows have no right overlay: input targeting one is never over it.
    const int inputSlot = InputViewSlot(tab);
    if (inputSlot >= 0 &&
        tab.subTabHostWindowSlots[inputSlot].load(std::memory_order_acquire) >= 0) {
        return false;
    }

    uint16_t* windowList = publishedWindowIndexes.load(std::memory_order_acquire);
    const uint16_t windowCount = publishedWindowCount.load(std::memory_order_acquire);
    for (uint16_t i = 0; i < windowCount; ++i) {
        const SingleUIWindow& window = allWindows[windowList[i]];
        if (window.windowKind != WINDOW_KIND_TABHOST) continue;
        if (window.activeTabIndex != static_cast<int>(tab.tabID)) continue;

        const int windowWidth = window.dx.WindowWidth > 0 ? window.dx.WindowWidth : window.currentWidth;
        const uint32_t overlayWidth = window.rightOverlayWidthPx.load(std::memory_order_acquire);
        if (overlayWidth == 0 || windowWidth <= 0) return false;
        return x >= windowWidth - static_cast<int>(overlayWidth);
    }
    return false;
}

/*Each tab will be hosted in exactly 1 windows.
However some of the views of the tab can be extracted to other windows.
Each tab gets its own engineering thread, capable of doing background processing, receiving network data, file I/O etc.
However engineering threads do not directly talk to GPU. They submit the screen visible changes to the GPU Copy thread.
More importantly, engineering thread are responsible for maintaining data consistency,
tracking which objects are visible in which views, what are the dirty objects to be cleaned up from GPU memory etc.
*/

// Latter move this to विश्वकर्मा.h
//Remember these global codes outside any function run even before main() starts.
std::random_device rd; //Universal random number generator seed. Non-Deterministic. Obtained from OS.
std::mt19937 gen(rd()); //rd(): Calls the device we made above to get a single random number.
//std::mt19937: A specific algorithm famous for being very fast and having high statistical quality.
// Period of 2^{19937}-1. All subsequent random numbers are generated from this seeded mt19937 object.

static void CopyAsciiName(char* target, size_t capacity, const char* value) {
    if (!target || capacity == 0) return;
    std::memset(target, 0, capacity);
    if (!value) return;
    const size_t copyLength = (std::min)(std::strlen(value), capacity - 1);
    if (copyLength > 0) std::memcpy(target, value, copyLength);
}

static void InitializeLogicalMeta(META_DATA* object, VishwakarmaStorage::ObjectType objectType,
    uint64_t parentMemoryId) {
    if (!object) return;
    object->dataType = static_cast<uint16_t>(VishwakarmaStorage::ToNumber(objectType));
    object->schemaVersion = VishwakarmaStorage::kLogicalElementSchemaVersion;
    object->memoryIDContainer = parentMemoryId;
}

static uint32_t CountLogicalObjectsOfType(DATASETTAB* targetTab, VishwakarmaStorage::ObjectType objectType) {
    if (!targetTab || !targetTab->storageObjectsMutex) return 0;

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    uint32_t count = 0;
    for (const StoredLogicalObject& entry : targetTab->storageLogicalObjects) {
        if (entry.objectType == objectType) ++count;
    }
    return count;
}

static void ExpandDataTreeNode(DATASETTAB* targetTab, uint64_t memoryId) {
    if (!targetTab || memoryId == 0) return;
    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    auto& expanded = targetTab->expandedDataTreeNodeIds;
    if (std::find(expanded.begin(), expanded.end(), memoryId) == expanded.end()) {
        expanded.push_back(memoryId);
    }
}

static void ToggleDataTreeNode(DATASETTAB* targetTab, uint64_t memoryId) {
    if (!targetTab || memoryId == 0) return;
    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    auto& expanded = targetTab->expandedDataTreeNodeIds;
    auto it = std::find(expanded.begin(), expanded.end(), memoryId);
    if (it == expanded.end()) {
        expanded.push_back(memoryId);
    } else {
        expanded.erase(it);
    }
}

static void SetActiveDataTreeBranch(DATASETTAB* targetTab, uint64_t memoryId) {
    if (!targetTab || memoryId == 0) return;
    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();

    if (DataTreeView::IsVirtualTreeNodeId(memoryId)) {
        ToggleDataTreeNode(targetTab, memoryId);
        return;
    }

    enum class BranchKind { None, Logical, Layer2D, Geometry2D };
    BranchKind kind = BranchKind::None;
    uint64_t containerId = 0;
    VishwakarmaStorage::ObjectType objType = VishwakarmaStorage::ObjectType::Unknown;
    {
        std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
        ResolvedObject resolved = FindLogicalObject(*targetTab, memoryId);
        if (resolved) {
            targetTab->selectedLogicalObjectId = memoryId;
            if (resolved.objectType == VishwakarmaStorage::ObjectType::Scene3D) {
                targetTab->activeScene3DMemoryId = memoryId;
            }
            kind = BranchKind::Logical;
        } else {
            ResolvedObject res2D = FindGeometryObject2D(*targetTab, memoryId);
            if (res2D && res2D.object && !res2D.object->isDeleted) {
                objType = res2D.objectType;
                containerId = res2D.object->memoryIDContainer;
                if (objType == VishwakarmaStorage::ObjectType::Layer2D ||
                    objType == VishwakarmaStorage::ObjectType::Array2D) {
                    targetTab->selectedLogicalObjectId = memoryId;
                    kind = BranchKind::Layer2D;
                } else {
                    targetTab->selectedLogicalObjectId = 0;
                    kind = BranchKind::Geometry2D;
                }
            }
        }
    }

    if ((kind == BranchKind::Logical || kind == BranchKind::Layer2D) && targetTab->cad2d) {
        bool cleared = false;
        {
            std::lock_guard<std::mutex> selLock(targetTab->cad2d->selection2DMutex);
            if (!targetTab->cad2d->selectedObjectIds.empty()) {
                targetTab->cad2d->selectedObjectIds.clear();
                cleared = true;
            }
        }
        if (cleared) {
            const uint64_t pageId = Cad2DFindTargetPage2DMemoryId(*targetTab);
            EnqueueCad2DSelectionSnapshot(targetTab->tabID, pageId, {});
            if (pageId != 0) Cad2DRebuildContainerTextForGpu(*targetTab, pageId);
        }
    } else if (kind == BranchKind::Geometry2D && targetTab->cad2d) {
        {
            std::lock_guard<std::mutex> selLock(targetTab->cad2d->selection2DMutex);
            targetTab->cad2d->selectedObjectIds.clear();
            targetTab->cad2d->selectedObjectIds.insert(memoryId);
        }
        const uint64_t pageId = containerId != 0 ? containerId : Cad2DFindTargetPage2DMemoryId(*targetTab);
        EnqueueCad2DSelectionSnapshot(targetTab->tabID, pageId, { memoryId });
        if (pageId != 0 && (objType == VishwakarmaStorage::ObjectType::Text2D ||
                            objType == VishwakarmaStorage::ObjectType::Dimension2D ||
                            objType == VishwakarmaStorage::ObjectType::Leader2D ||
                            objType == VishwakarmaStorage::ObjectType::Grid2D ||
                            objType == VishwakarmaStorage::ObjectType::Table2D ||
                            objType == VishwakarmaStorage::ObjectType::Paragraph2D)) {
            Cad2DRebuildContainerTextForGpu(*targetTab, pageId);
        }
    }
}

static const char* LogicalObjectNameForInternalSubTab(
    VishwakarmaStorage::ObjectType objectType, const META_DATA* object) {
    if (!object) return "";

    switch (objectType) {
    case VishwakarmaStorage::ObjectType::Page2D:
        return static_cast<const PAGE2D*>(object)->name;
    case VishwakarmaStorage::ObjectType::Scene3D:
        return static_cast<const SCENE3D*>(object)->name;
    default:
        return "";
    }
}

int FindPublishedSubTabSlot(const DATASETTAB& tab, uint64_t containerMemoryId) {
    if (containerMemoryId == 0) return -1;
    uint16_t* list = tab.publishedSubTabIndexes.load(std::memory_order_acquire);
    const uint16_t count = tab.publishedSubTabCount.load(std::memory_order_acquire);
    if (!list) return -1;
    for (uint16_t i = 0; i < count; ++i) {
        if (tab.subTabs[list[i]].containerMemoryId == containerMemoryId) return list[i];
    }
    return -1;
}

int InputViewSlot(const DATASETTAB& tab) {
    const int32_t forced = tab.inputViewSubTabSlot.load(std::memory_order_acquire);
    if (forced >= 0 && forced < MV_MAX_SUBTABS &&
        tab.subTabStates[forced].load(std::memory_order_acquire) == SUBTAB_OPEN) {
        return forced;
    }
    // Unlocked read of activeInternalSubTabMemoryId is benign: worst case one stale resolution.
    return FindPublishedSubTabSlot(tab, tab.activeInternalSubTabMemoryId);
}

uint64_t InputViewContainerId(const DATASETTAB& tab) {
    const int slot = InputViewSlot(tab);
    return slot >= 0 ? tab.subTabs[slot].containerMemoryId : 0;
}

// Camera the engineering thread's scene input math applies to: the camera of the Viewport driving
// the input SubTab when that SubTab is a Scene3D, else the tab-level fallback camera (content shown
// without any sub-tab). The camera lives in the Viewport now, not the SubTab (10M plan Step 6).
static CameraState& ActiveSceneCamera(DATASETTAB& tab) {
    const int slot = InputViewSlot(tab);
    if (slot >= 0 && tab.subTabs[slot].containerType == VishwakarmaStorage::ObjectType::Scene3D) {
        return tab.viewports[slot].camera;
    }
    return tab.camera;
}

// Swaps to the other double-buffered index list and publishes it atomically.
static void PublishSubTabList(DATASETTAB& tab, const uint16_t* entries, uint16_t count) {
    uint16_t* currentList = tab.publishedSubTabIndexes.load(std::memory_order_acquire);
    uint16_t* nextList = (currentList == tab.subTabIndexesA) ? tab.subTabIndexesB : tab.subTabIndexesA;
    for (uint16_t i = 0; i < count; ++i) nextList[i] = entries[i];
    tab.publishedSubTabIndexes.store(nextList, std::memory_order_release);
    tab.publishedSubTabCount.store(count, std::memory_order_release);
}

// Marks a slot for delayed release. Frames submitted up to the recorded fence may still reference
// this view's GPU assets; CleanupReleasedSubTabs frees the slot once every monitor passed it.
static void RetireSubTabSlot(DATASETTAB& tab, uint16_t slot) {
    tab.subTabReleaseFenceValues[slot] = gpu.renderFenceValue.load(std::memory_order_acquire);
    tab.subTabStates[slot].store(SUBTAB_PENDING_GPU_RELEASE, std::memory_order_release);
    const int16_t hostWindow = tab.subTabHostWindowSlots[slot].load(std::memory_order_acquire);
    if (hostWindow >= 0) {
        // The view lives in its own extracted window; ask the UI thread to close that window.
        PushUIAction(kCloseViewWindowUIAction, tab.tabID, slot);
    }
}

void CloseAllInternalSubTabsLocked(DATASETTAB& tab) {
    uint16_t* list = tab.publishedSubTabIndexes.load(std::memory_order_acquire);
    const uint16_t count = tab.publishedSubTabCount.load(std::memory_order_acquire);
    PublishSubTabList(tab, nullptr, 0);
    for (uint16_t i = 0; list && i < count; ++i) RetireSubTabSlot(tab, list[i]);
    tab.activeInternalSubTabMemoryId = 0;
}

// Delayed slot release: PENDING_GPU_RELEASE -> FREE once every monitor's render fence passed the
// value recorded at close time. Idle monitors that never reached that value count as drained once
// they completed everything they actually submitted.
static bool AllMonitorRenderFencesPassed(uint64_t fenceValue) {
    for (int i = 0; i < gpu.currentMonitorCount; ++i) {
        OneMonitorController& screen = gpu.screens[i];
        if (!screen.renderFence) continue;
        const uint64_t target = (std::min)(fenceValue, screen.renderFenceValue);
        if (screen.renderFence->GetCompletedValue() < target) return false;
    }
    return true;
}

static void CleanupReleasedSubTabs(DATASETTAB* targetTab) {
    if (!targetTab || !targetTab->storageObjectsMutex) return;
    std::vector<uint16_t> freedSlots;
    for (uint16_t slot = 0; slot < MV_MAX_SUBTABS; ++slot) {
        if (targetTab->subTabStates[slot].load(std::memory_order_acquire) != SUBTAB_PENDING_GPU_RELEASE) continue;
        if (!AllMonitorRenderFencesPassed(targetTab->subTabReleaseFenceValues[slot])) continue;

        {
            std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
            targetTab->subTabs[slot] = InternalSubTab{}; // Release title string memory.
            targetTab->subTabHostWindowSlots[slot].store(-1, std::memory_order_release);
            targetTab->subTabStates[slot].store(SUBTAB_FREE, std::memory_order_release);
        }
        freedSlots.push_back(slot);
    }

    /* Hand each freed slot's VisibilityMask bit back clean (graphics.md, 10M plan Step 5). Slots
    are recycled, so without this the next sub-tab to land in one would silently inherit hides
    authored for a view that no longer exists, and the user would have no way to see why objects
    are missing. The copy thread touches only the objects actually hiding that bit.

    Deliberately HERE and not in RetireSubTabSlot, for two reasons. Correctness: this is the
    fence-gated FREE transition, so frames still drawing the closing view keep their hides until
    they retire, instead of having objects pop back mid-flight. And locking: RetireSubTabSlot runs
    under storageObjectsMutex (CloseAllInternalSubTabsLocked), so enqueueing there would nest that
    mutex inside toCopyThreadMutex - against the never-nested discipline the geometry producers
    follow, and a way to stall every render thread (they take storageObjectsMutex each frame in
    ResolveWindowViewTarget) behind a copy-thread drain. Both locks above are released by now. */
    if (freedSlots.empty()) return;
    {
        std::lock_guard<std::mutex> lock(toCopyThreadMutex);
        for (uint16_t slot : freedSlots) {
            const uint32_t bit = SubTabVisibilityBit(slot);
            if (bit == kNoSubTabBit) continue; // Defensive: every slot has a bit at MV_MAX_SUBTABS 64.
            CommandToCopyThread command;
            command.type = CommandToCopyThreadType::CLEAR_SUBTAB_HIDES;
            command.tabID = targetTab->tabID;
            command.visibilityBits = 1ull << bit;
            commandToCopyThreadQueue.push(std::move(command));
        }
    }
    toCopyThreadCV.notify_one();
}

static void OpenInternalSubTab(DATASETTAB* targetTab, uint64_t memoryId) {
    if (!targetTab || memoryId == 0) return;
    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    ResolvedObject resolved = FindLogicalObject(*targetTab, memoryId);
    if (!resolved) {
        ResolvedObject res2D = FindGeometryObject2D(*targetTab, memoryId);
        if (res2D && res2D.object && !res2D.object->isDeleted &&
            res2D.objectType == VishwakarmaStorage::ObjectType::Layer2D) {
            auto* layer = static_cast<const Cad2DLayerRecordCPU*>(res2D.object);
            ResolvedObject pageRes = FindLogicalObject(*targetTab, layer->memoryIDContainer);
            if (pageRes && pageRes.object && !pageRes.object->isDeleted &&
                pageRes.objectType == VishwakarmaStorage::ObjectType::Page2D) {
                static_cast<PAGE2D*>(pageRes.object)->activeLayerIndex = layer->layerIndex;
            }
        }
        return;
    }
    if (resolved.objectType != VishwakarmaStorage::ObjectType::Scene3D &&
        resolved.objectType != VishwakarmaStorage::ObjectType::Page2D) {
        return;
    }

    // A container (in particular Page2D) is only ever open in 1 sub-tab: reuse it if found.
    if (FindPublishedSubTabSlot(*targetTab, memoryId) < 0) {
        int freeSlot = -1;
        for (uint16_t slot = 0; slot < MV_MAX_SUBTABS; ++slot) {
            if (targetTab->subTabStates[slot].load(std::memory_order_acquire) == SUBTAB_FREE) {
                freeSlot = slot;
                break;
            }
        }
        if (freeSlot < 0) return; // All MV_MAX_SUBTABS slots occupied (open or draining).

        const char* objectName = LogicalObjectNameForInternalSubTab(resolved.objectType, resolved.object);
        InternalSubTab& subTab = targetTab->subTabs[freeSlot];
        subTab.containerType = resolved.objectType;
        subTab.containerMemoryId = memoryId;
        // The container SET the renderers iterate (10M plan Step 6). Opening a container seeds
        // it with exactly that container; the set exists so more can be added later without
        // the renderers - or the VisibilityMask - having to learn anything new.
        subTab.containers.Clear();
        subTab.containers.Add(memoryId);
        subTab.title = objectName && objectName[0] != '\0'
            ? objectName
            : VishwakarmaStorage::ObjectTypeDisplayName(resolved.objectType);
        // Bind a Viewport to this SubTab and give it fresh view state (10M plan Step 6). The
        // mapping is 1:1 today; subTabSlot is what makes that a stored fact rather than an
        // assumption baked into every reader.
        Viewport& viewport = targetTab->viewports[freeSlot];
        viewport.subTabSlot = static_cast<int16_t>(freeSlot);
        viewport.camera.Initialize(); // Fresh 3D camera.
        viewport.page2DView.Reset();  // Fresh Page2D pan/zoom.
        targetTab->subTabHostWindowSlots[freeSlot].store(-1, std::memory_order_release);
        targetTab->subTabStates[freeSlot].store(SUBTAB_OPEN, std::memory_order_release);

        uint16_t* currentList = targetTab->publishedSubTabIndexes.load(std::memory_order_acquire);
        const uint16_t count = targetTab->publishedSubTabCount.load(std::memory_order_acquire);
        uint16_t entries[MV_MAX_SUBTABS];
        for (uint16_t i = 0; i < count; ++i) entries[i] = currentList[i];
        entries[count] = static_cast<uint16_t>(freeSlot);
        PublishSubTabList(*targetTab, entries, count + 1);
    }

    targetTab->activeInternalSubTabMemoryId = memoryId;
    if (resolved.objectType == VishwakarmaStorage::ObjectType::Scene3D) {
        targetTab->activeScene3DMemoryId = memoryId;
    }
}

static void ActivateInternalSubTab(DATASETTAB* targetTab, uint64_t memoryId) {
    if (!targetTab || memoryId == 0 || !targetTab->storageObjectsMutex) return;

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    const int slot = FindPublishedSubTabSlot(*targetTab, memoryId);
    if (slot < 0) return;

    targetTab->activeInternalSubTabMemoryId = memoryId;
    if (targetTab->subTabs[slot].containerType == VishwakarmaStorage::ObjectType::Scene3D) {
        targetTab->activeScene3DMemoryId = memoryId;
    }
}

/* Compose a Scene3D container INTO the active SubTab's container set (graphics.md, 10M plan Step 6).
No geometry is copied: the set is a list of container IDs the renderers iterate, so the dragged
Scene3D's pages are simply drawn alongside the home container's. The active SubTab is the drop target
because the same-window drag drops onto the inline viewport, which shows the active SubTab. Mutating
under storageObjectsMutex matches how the set is seeded at open time; render threads read it lock-free
next frame (ResolveWindowViewTarget copies it by value). */
static void AddContainerToActiveSubTab(DATASETTAB* targetTab, uint64_t containerId) {
    if (!targetTab || containerId == 0 || !targetTab->storageObjectsMutex) return;

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    const int slot = FindPublishedSubTabSlot(*targetTab, targetTab->activeInternalSubTabMemoryId);
    if (slot < 0) return;
    InternalSubTab& subTab = targetTab->subTabs[slot];
    // Composition is Scene3D-only: a mixed-type SubTab has ambiguous renderer/interaction semantics.
    if (subTab.containerType != VishwakarmaStorage::ObjectType::Scene3D) return;
    // The dragged id must be an existing Scene3D in this tab (not a Page2D, folder or logical node).
    ResolvedObject resolved = FindLogicalObject(*targetTab, containerId);
    if (!resolved || resolved.objectType != VishwakarmaStorage::ObjectType::Scene3D) return;
    subTab.containers.Add(containerId); // Dedupes the home + duplicates, caps at 8.
}

// Remove a composed container from the active SubTab's set. The home/primary container defines the
// SubTab and is never removable.
static void RemoveContainerFromActiveSubTab(DATASETTAB* targetTab, uint64_t containerId) {
    if (!targetTab || containerId == 0 || !targetTab->storageObjectsMutex) return;

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    const int slot = FindPublishedSubTabSlot(*targetTab, targetTab->activeInternalSubTabMemoryId);
    if (slot < 0) return;
    InternalSubTab& subTab = targetTab->subTabs[slot];
    if (containerId == subTab.containerMemoryId) return; // Cannot drop the home container.
    subTab.containers.Remove(containerId);
}

static void CloseInternalSubTab(DATASETTAB* targetTab, uint64_t memoryId) {
    if (!targetTab || memoryId == 0 || !targetTab->storageObjectsMutex) return;

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    uint16_t* currentList = targetTab->publishedSubTabIndexes.load(std::memory_order_acquire);
    const uint16_t count = targetTab->publishedSubTabCount.load(std::memory_order_acquire);
    if (!currentList) return;

    uint16_t entries[MV_MAX_SUBTABS];
    uint16_t nextCount = 0;
    int closedPosition = -1;
    uint16_t closedSlot = 0;
    for (uint16_t i = 0; i < count; ++i) {
        if (targetTab->subTabs[currentList[i]].containerMemoryId == memoryId) {
            closedPosition = i;
            closedSlot = currentList[i];
            continue;
        }
        entries[nextCount++] = currentList[i];
    }
    if (closedPosition < 0) return;

    const bool closedActive = targetTab->activeInternalSubTabMemoryId == memoryId;
    PublishSubTabList(*targetTab, entries, nextCount);
    RetireSubTabSlot(*targetTab, closedSlot);

    if (!closedActive) return;
    if (nextCount == 0) {
        targetTab->activeInternalSubTabMemoryId = 0;
        return;
    }

    const uint16_t replacementSlot = entries[(std::min)(
        static_cast<uint16_t>(closedPosition), static_cast<uint16_t>(nextCount - 1))];
    const InternalSubTab& replacement = targetTab->subTabs[replacementSlot];
    targetTab->activeInternalSubTabMemoryId = replacement.containerMemoryId;
    if (replacement.containerType == VishwakarmaStorage::ObjectType::Scene3D) {
        targetTab->activeScene3DMemoryId = replacement.containerMemoryId;
    }
}

// An extracted view no longer renders inline: when it was the inline-active sub-tab, hand the
// inline band over to the first still-inline open sub-tab (or none).
static void HandleSubTabExtracted(DATASETTAB* targetTab, uint64_t memoryId) {
    if (!targetTab || memoryId == 0 || !targetTab->storageObjectsMutex) return;

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    if (targetTab->activeInternalSubTabMemoryId != memoryId) return;

    targetTab->activeInternalSubTabMemoryId = 0;
    uint16_t* list = targetTab->publishedSubTabIndexes.load(std::memory_order_acquire);
    const uint16_t count = targetTab->publishedSubTabCount.load(std::memory_order_acquire);
    for (uint16_t i = 0; list && i < count; ++i) {
        const InternalSubTab& candidate = targetTab->subTabs[list[i]];
        if (candidate.containerMemoryId == memoryId) continue;
        if (targetTab->subTabHostWindowSlots[list[i]].load(std::memory_order_acquire) >= 0) continue;
        targetTab->activeInternalSubTabMemoryId = candidate.containerMemoryId;
        if (candidate.containerType == VishwakarmaStorage::ObjectType::Scene3D) {
            targetTab->activeScene3DMemoryId = candidate.containerMemoryId;
        }
        break;
    }
}

static META_DATA* CreateLogicalElement(DATASETTAB* targetTab, VishwakarmaStorage::ObjectType objectType,
    uint64_t parentMemoryId, const char* requestedName = nullptr) {
    if (!targetTab || !VishwakarmaStorage::IsLogicalObjectType(objectType)) return nullptr;

    const uint32_t sequence = CountLogicalObjectsOfType(targetTab, objectType) + 1;
    std::string generatedName = VishwakarmaStorage::ObjectTypeDisplayName(objectType);
    generatedName += " ";
    generatedName += std::to_string(sequence);
    const char* name = requestedName ? requestedName : generatedName.c_str();

    META_DATA* object = nullptr;
    switch (objectType) {
    case VishwakarmaStorage::ObjectType::Folder: {
        FOLDER* folder = new (targetTab->tabNo, ArenaPageType::Logical) FOLDER();
        CopyAsciiName(folder->name, sizeof(folder->name), name);
        CopyAsciiName(folder->shortCode, sizeof(folder->shortCode), "F");
        object = folder;
        break;
    }
    case VishwakarmaStorage::ObjectType::Page2D: {
        PAGE2D* page = new (targetTab->tabNo, ArenaPageType::Logical) PAGE2D();
        CopyAsciiName(page->name, sizeof(page->name), name);
        object = page;
        break;
    }
    case VishwakarmaStorage::ObjectType::Scene3D: {
        SCENE3D* scene = new (targetTab->tabNo, ArenaPageType::Logical) SCENE3D();
        CopyAsciiName(scene->name, sizeof(scene->name), name);
        object = scene;
        break;
    }
    default:
        return nullptr;
    }

    InitializeLogicalMeta(object, objectType, parentMemoryId);

    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();
    {
        std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
#ifdef _DEBUG
        if (!targetTab->storageLogicalObjects.empty() &&
            targetTab->storageLogicalObjects.back().memoryId >= object->memoryID) {
            std::cout << "[logical][warn] storageLogicalObjects out of memoryId order: appending "
                      << object->memoryID << " after "
                      << targetTab->storageLogicalObjects.back().memoryId
                      << " - binary-search lookups are now invalid." << std::endl;
        }
#endif
        targetTab->storageLogicalObjects.push_back({ objectType, object->memoryID, object });
        if (objectType == VishwakarmaStorage::ObjectType::Scene3D) {
            if (targetTab->defaultScene3DMemoryId == 0) {
                targetTab->defaultScene3DMemoryId = object->memoryID;
            }
            if (targetTab->activeScene3DMemoryId == 0) {
                targetTab->activeScene3DMemoryId = object->memoryID;
            }
        }
    }

    targetTab->allIDsInThisTab.push_back(object->memoryID);
    if (objectType == VishwakarmaStorage::ObjectType::Scene3D) {
        ExpandDataTreeNode(targetTab, object->memoryID);
    }
    return object;
}

static uint64_t FindActiveScene3D(DATASETTAB* targetTab) {
    if (!targetTab) return 0;
    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    if (targetTab->activeScene3DMemoryId != 0) {
        ResolvedObject resolved = FindLogicalObject(*targetTab, targetTab->activeScene3DMemoryId);
        if (resolved && resolved.objectType == VishwakarmaStorage::ObjectType::Scene3D) {
            return targetTab->activeScene3DMemoryId;
        }
    }

    for (const StoredLogicalObject& entry : targetTab->storageLogicalObjects) {
        if (entry.objectType == VishwakarmaStorage::ObjectType::Scene3D && entry.object) {
            if (targetTab->defaultScene3DMemoryId == 0) {
                targetTab->defaultScene3DMemoryId = entry.object->memoryID;
            }
            targetTab->activeScene3DMemoryId = entry.object->memoryID;
            auto& expanded = targetTab->expandedDataTreeNodeIds;
            if (std::find(expanded.begin(), expanded.end(), entry.object->memoryID) == expanded.end()) {
                expanded.push_back(entry.object->memoryID);
            }
            return entry.object->memoryID;
        }
    }
    return 0;
}

static uint64_t FindFirstLogicalObject(DATASETTAB* targetTab, VishwakarmaStorage::ObjectType objectType) {
    if (!targetTab || !targetTab->storageObjectsMutex) return 0;

    std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
    for (const StoredLogicalObject& entry : targetTab->storageLogicalObjects) {
        if (entry.objectType == objectType && entry.object) {
            return entry.object->memoryID;
        }
    }
    return 0;
}

static void OpenInitialLogicalContainerSubTabs(DATASETTAB* targetTab) {
    if (!targetTab) return;

    const uint64_t page2DMemoryId =
        FindFirstLogicalObject(targetTab, VishwakarmaStorage::ObjectType::Page2D);
    const uint64_t scene3DMemoryId =
        FindFirstLogicalObject(targetTab, VishwakarmaStorage::ObjectType::Scene3D);

    if (targetTab->activatePage2DOnStartup) {
        if (scene3DMemoryId != 0) {
            SetActiveDataTreeBranch(targetTab, scene3DMemoryId);
            OpenInternalSubTab(targetTab, scene3DMemoryId);
        }
        if (page2DMemoryId != 0) {
            SetActiveDataTreeBranch(targetTab, page2DMemoryId);
            OpenInternalSubTab(targetTab, page2DMemoryId);
        }
    } else {
        if (page2DMemoryId != 0) {
            SetActiveDataTreeBranch(targetTab, page2DMemoryId);
            OpenInternalSubTab(targetTab, page2DMemoryId);
        }
        if (scene3DMemoryId != 0) {
            SetActiveDataTreeBranch(targetTab, scene3DMemoryId);
            OpenInternalSubTab(targetTab, scene3DMemoryId);
        }
    }
}

static void EnsureDefaultLogicalHierarchy(DATASETTAB* targetTab) {
    if (!targetTab) return;
    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();

    bool hasAnyLogicalObject = false;
    bool hasScene3D = false;
    {
        std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
        hasAnyLogicalObject = !targetTab->storageLogicalObjects.empty();
        for (const StoredLogicalObject& entry : targetTab->storageLogicalObjects) {
            if (entry.objectType == VishwakarmaStorage::ObjectType::Scene3D) {
                hasScene3D = true;
                if (targetTab->defaultScene3DMemoryId == 0 && entry.object) {
                    targetTab->defaultScene3DMemoryId = entry.object->memoryID;
                }
                if (targetTab->activeScene3DMemoryId == 0 && entry.object) {
                    targetTab->activeScene3DMemoryId = entry.object->memoryID;
                }
                break;
            }
        }
    }

    if (!hasAnyLogicalObject) {
        CreateLogicalElement(targetTab, VishwakarmaStorage::ObjectType::Scene3D, 0, "Scene3D");
        CreateLogicalElement(targetTab, VishwakarmaStorage::ObjectType::Page2D, 0, "Page2D");
        CreateLogicalElement(targetTab, VishwakarmaStorage::ObjectType::Folder, 0, "Folder");
    } else if (!hasScene3D) {
        CreateLogicalElement(targetTab, VishwakarmaStorage::ObjectType::Scene3D, 0, "Scene3D");
    }
}

static uint64_t EnsureActiveScene3D(DATASETTAB* targetTab) {
    uint64_t sceneMemoryId = FindActiveScene3D(targetTab);
    if (sceneMemoryId != 0) return sceneMemoryId;

    SCENE3D* scene = static_cast<SCENE3D*>(
        CreateLogicalElement(targetTab, VishwakarmaStorage::ObjectType::Scene3D, 0, "Scene3D"));
    return scene ? scene->memoryID : 0;
}

/* Accumulator for BULK geometry creation. Registering one object at a time takes toCopyThreadMutex
and storageObjectsMutex once per object, and - more importantly - lets the copy thread drain between
every push, so it sees batches of a handful of commands and clones a whole 4 MB page to add each
handful. Collecting objects here and handing them over in one locked burst per queue turns that into
one clone per burst. Holding toCopyThreadMutex across the whole burst is the part that actually
groups them: the copy thread's drain loop takes the same mutex, so it cannot interleave.

Only the bulk paths use this; passing nullptr keeps the original immediate behaviour. */
struct GeneratedGeometryBatch {
    std::vector<CommandToCopyThread> copyCommands;
    std::vector<StoredGeometryObject3D> storedObjects;
    std::vector<uint64_t> memoryIds;
};

static void RegisterGeneratedGeometryElement(DATASETTAB* targetTab, VishwakarmaStorage::ObjectType objectType,
    META_DATA* object, GeometryData&& geometry, GeneratedGeometryBatch* batch = nullptr) {
    if (!targetTab || !object) return;

    if (object->memoryIDContainer == 0) {
        object->memoryIDContainer = EnsureActiveScene3D(targetTab);
    }
    object->dataType = static_cast<uint16_t>(VishwakarmaStorage::ToNumber(objectType));
    // Derived from the type, not hardcoded: this used to stamp kGeometry3DMvpSchemaVersion on every
    // 3D object, which labelled a freshly drawn LINE_MEMBER one version behind the format its own
    // payload used. Same function the load and save paths call.
    object->schemaVersion = VishwakarmaStorage::DefaultSchemaVersionForObjectType(objectType);

    /* Compose the object's local -> world matrix, exactly as the load / property-edit path does
    inside GeometryForObject. Every interactive creation path funnels through here, and all of them
    build their GeometryData by calling the type's GetGeometry() DIRECTLY - about 35 call sites
    across CreatePrimitiveGeometryElement, addRandomGeometryElement and the importers - so this is
    the one place that can give them all a correct matrix.

    graphics.md already flagged those call sites as bypassing GeometryForObject, and called it
    harmless "while new objects are unplaced". That stopped being true the moment a type emitted
    vertices in a LOCAL frame: a generator's raw GeometryData carries an IDENTITY matrix, so a
    freshly created SPHERE drew as a unit sphere at the world origin until something moved it. It
    also fixes the originally predicted defect - an object created WITH a placement now shows it
    immediately instead of only after a reload. */
    DirectX::XMStoreFloat4x4(&geometry.worldMatrix, WorldMatrixForObject(objectType, object));

    if (batch) { // Deferred: the caller hands everything over via FlushGeneratedGeometryBatch.
        batch->copyCommands.push_back({ CommandToCopyThreadType::ADD, std::move(geometry),
            object->memoryID, targetTab->tabID, object->memoryIDContainer });
        batch->storedObjects.push_back({ objectType, object->memoryID, object });
        batch->memoryIds.push_back(object->memoryID);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(toCopyThreadMutex);
        // Moved, not copied: geometry is an rvalue reference we own and nothing reads it after
        // this, so copying it deep-copied both vertex and index vectors per object.
        commandToCopyThreadQueue.push({ CommandToCopyThreadType::ADD, std::move(geometry),
            object->memoryID, targetTab->tabID, object->memoryIDContainer });
    }

    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();
    {
        std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
#ifdef _DEBUG
        // The sorted-by-memoryId invariant the id resolver binary searches on (विश्वकर्मा.h).
        // Breaking it returns the wrong object rather than failing, so it has to be said out loud.
        if (!targetTab->storageObjects3D.empty() &&
            targetTab->storageObjects3D.back().memoryId >= object->memoryID) {
            std::cout << "[3d][warn] storageObjects3D out of memoryId order: appending "
                      << object->memoryID << " after "
                      << targetTab->storageObjects3D.back().memoryId
                      << " - binary-search lookups are now invalid." << std::endl;
        }
#endif
        targetTab->storageObjects3D.push_back({ objectType, object->memoryID, object });
    }

    targetTab->allIDsInThisTab.push_back(object->memoryID);
    if (targetTab->undoLog.openTx.active) {
        RecordObjectChange(*targetTab, object->memoryID, TransactionOpType::Insert, objectType);
    }
    toCopyThreadCV.notify_one();
}

// Hand an accumulated batch over: one lock acquisition per queue for the whole burst, one notify.
// Same two-mutexes-never-nested discipline as the immediate path above.
static void FlushGeneratedGeometryBatch(DATASETTAB* targetTab, GeneratedGeometryBatch& batch) {
    if (!targetTab || batch.copyCommands.empty()) return;

    {
        std::lock_guard<std::mutex> lock(toCopyThreadMutex);
        for (CommandToCopyThread& command : batch.copyCommands) {
            commandToCopyThreadQueue.push(std::move(command));
        }
    }

    if (!targetTab->storageObjectsMutex) targetTab->storageObjectsMutex = std::make_unique<std::mutex>();
    {
        // Held briefly and once: the render thread takes this mutex every frame in
        // ResolveWindowViewTarget, so per-object locking here stalls rendering during an import.
        std::lock_guard<std::mutex> lock(*targetTab->storageObjectsMutex);
#ifdef _DEBUG
        if (!targetTab->storageObjects3D.empty() && !batch.storedObjects.empty() &&
            targetTab->storageObjects3D.back().memoryId >= batch.storedObjects.front().memoryId) {
            std::cout << "[3d][warn] storageObjects3D out of memoryId order during batch flush: appending "
                      << batch.storedObjects.front().memoryId << " after "
                      << targetTab->storageObjects3D.back().memoryId
                      << " - binary-search lookups are now invalid." << std::endl;
        }
#endif
        targetTab->storageObjects3D.insert(targetTab->storageObjects3D.end(),
            batch.storedObjects.begin(), batch.storedObjects.end());
    }

    targetTab->allIDsInThisTab.insert(targetTab->allIDsInThisTab.end(),
        batch.memoryIds.begin(), batch.memoryIds.end());

    batch.copyCommands.clear();
    batch.storedObjects.clear();
    batch.memoryIds.clear();
    toCopyThreadCV.notify_one();
}

// Collects the active view's live selection targets (2D if Page2D active, else 3D; falls back to
// selectedLogicalObjectId when viewport selection is empty), along with deterministic FNV-1a
// digests of the selection membership and object dataVersions for fast T2 dirty checks.
static void CollectActivePropertyTargets(DATASETTAB& tab,
    std::vector<PropertySelectionTarget>& outTargets,
    uint64_t& outSelectionSignature, uint64_t& outDataVersionDigest, bool& outIs2DView) {
    outTargets.clear();
    outIs2DView = Cad2DIsActivePage2D(tab);

    constexpr uint64_t kFnvOffset = 0xCBF29CE484222325ULL;
    constexpr uint64_t kFnvPrime  = 0x100000001B3ULL;
    auto foldU64 = [](uint64_t h, uint64_t v) -> uint64_t {
        return (h ^ v) * kFnvPrime;
    };

    uint64_t selSig = foldU64(kFnvOffset, outIs2DView ? 2ULL : 3ULL);
    uint64_t verDig = kFnvOffset;

    std::vector<uint64_t> ids;
    if (outIs2DView && tab.cad2d) {
        std::lock_guard<std::mutex> lock(tab.cad2d->selection2DMutex);
        ids.assign(tab.cad2d->selectedObjectIds.begin(), tab.cad2d->selectedObjectIds.end());
        std::sort(ids.begin(), ids.end()); // Stable ordering regardless of unordered_set bucket layout.
    } else {
        std::lock_guard<std::mutex> lock(tab.selection.selectedMutex);
        ids = tab.selection.selectedObjectIds;
    }

    if (!ids.empty()) {
        // Active geometry selection takes precedence; clear stale logical fallback.
        tab.selectedLogicalObjectId = 0;
        std::unordered_set<uint64_t> seenArrays;
        outTargets.reserve(ids.size());
        for (uint64_t id : ids) {
            ResolvedObject res = outIs2DView
                ? FindGeometryObject2D(tab, id)
                : FindGeometryObject3D(tab, id);
            if (!res || !res.object || res.object->isDeleted) continue;
            outTargets.push_back({ res.objectType, res.object });
            selSig = foldU64(selSig, id);
            verDig = foldU64(verDig, res.object->dataVersion);
            if (outIs2DView && res.object->memoryIDGenerator != 0 &&
                seenArrays.insert(res.object->memoryIDGenerator).second) {
                ResolvedObject arrRes = FindGeometryObject2D(tab, res.object->memoryIDGenerator);
                if (arrRes && arrRes.object && !arrRes.object->isDeleted &&
                    arrRes.objectType == VishwakarmaStorage::ObjectType::Array2D) {
                    outTargets.push_back({ arrRes.objectType, arrRes.object });
                    selSig = foldU64(selSig, arrRes.object->memoryID);
                    verDig = foldU64(verDig, arrRes.object->dataVersion);
                }
            }
        }
    } else if (tab.selectedLogicalObjectId != 0) {
        ResolvedObject res = FindLogicalObject(tab, tab.selectedLogicalObjectId);
        if (!res) res = FindGeometryObject2D(tab, tab.selectedLogicalObjectId);
        if (res && res.object && !res.object->isDeleted) {
            outTargets.push_back({ res.objectType, res.object });
            selSig = foldU64(selSig, res.object->memoryID);
            verDig = foldU64(verDig, res.object->dataVersion);
        } else {
            tab.selectedLogicalObjectId = 0;
        }
    }

    selSig = foldU64(selSig, static_cast<uint64_t>(outTargets.size()));
    outSelectionSignature = selSig;
    outDataVersionDigest = verDig;
}

// Processes queued T2/U2 property edit commits and live draft validation requests on the
// engineering thread. Handles 3D, 2D, and Logical objects uniformly with partial-apply on batch
// edits (valid targets apply in one Undo transaction, invalid targets are skipped).
static void ProcessPropertyEditCommands(DATASETTAB* myTab) {
    if (!myTab || !myTab->propertyPane || !myTab->storageObjectsMutex) return;

    std::deque<PropertyEditCommand> cmds;
    DrainPropertyEditCommands(*myTab->propertyPane, cmds);
    if (cmds.empty()) return;

    std::vector<PropertySelectionTarget> allTargets;
    uint64_t selSig = 0, verDig = 0;
    bool is2DView = false;
    CollectActivePropertyTargets(*myTab, allTargets, selSig, verDig, is2DView);

    // Filter targets for one command (respecting scopeObjectType and single-object guard).
    auto gatherCommandTargets = [&](const PropertyEditCommand& cmd,
        std::vector<ResolvedObject>& outFiltered) {
        outFiltered.clear();
        if (cmd.expectedSingleObjectId != 0) {
            ResolvedObject res = ResolveObject(*myTab, cmd.expectedSingleObjectId);
            if (res && res.object && !res.object->isDeleted) {
                if (cmd.scopeObjectType == VishwakarmaStorage::ObjectType::Unknown ||
                    res.objectType == cmd.scopeObjectType) {
                    outFiltered.push_back(res);
                }
            }
            return;
        }
        outFiltered.reserve(allTargets.size());
        for (const PropertySelectionTarget& t : allTargets) {
            if (!t.object || t.object->isDeleted) continue;
            if (cmd.scopeObjectType != VishwakarmaStorage::ObjectType::Unknown &&
                t.objectType != cmd.scopeObjectType) {
                continue;
            }
            outFiltered.push_back({ t.objectType, const_cast<META_DATA*>(t.object) });
        }
    };

    auto validateTarget = [&](const ResolvedObject& target, const PropertyEditCommand& cmd,
        const PropertyTypeDescriptor*& outTable, uint8_t& outFieldIndex) -> bool {
        outTable = FindPropertyTable(target.objectType);
        if (!outTable) return false;
        outFieldIndex = FindFieldIndexByPropertyID(*outTable, cmd.propertyID);
        if (outFieldIndex == kInvalidPropertyFieldIndex) return false;
        const PropertyFieldDescriptor& fd = outTable->fields[outFieldIndex];
        if (!fd.IsWritable()) return false;
        if (fd.isVisible && !fd.isVisible(target.object)) return false;
        if (cmd.isStringValue) {
            return ValidatePropertyStringEdit(*outTable, outFieldIndex, cmd.stringValue);
        }
        double vals[kMaxPropertyFieldsPerType] = {};
        if (outTable->pointGroupCount > 0) {
            ReadPropertyValuesForDisplay(*outTable, target.object, vals);
        } else {
            ReadPropertyValuesRaw(*outTable, target.object, vals);
        }
        return ValidatePropertyEdit(*outTable, vals, outTable->fieldCount, outFieldIndex, cmd.numericValue);
    };

    std::vector<ResolvedObject> filtered;
    for (const PropertyEditCommand& cmd : cmds) {
        gatherCommandTargets(cmd, filtered);

        if (cmd.isDraft) {
            uint16_t validCount = 0;
            const uint16_t totalCount = static_cast<uint16_t>(
                (std::min)(filtered.size(), static_cast<size_t>(16383u)));
            for (const ResolvedObject& target : filtered) {
                const PropertyTypeDescriptor* tbl = nullptr;
                uint8_t idx = kInvalidPropertyFieldIndex;
                if (validateTarget(target, cmd, tbl, idx)) ++validCount;
            }
            PropertyDraftVerdict verdict;
            verdict.seq = cmd.draftSeq;
            verdict.validCount = validCount;
            verdict.totalCount = totalCount;
            if (totalCount == 0 || validCount == 0) {
                verdict.status = PropertyDraftStatus::AllInvalid;
            } else if (validCount < totalCount) {
                verdict.status = PropertyDraftStatus::PartialValid;
            } else {
                verdict.status = PropertyDraftStatus::AllValid;
            }
            myTab->propertyPane->draftVerdictPacked.store(
                PackPropertyDraftVerdict(verdict), std::memory_order_release);
            continue;
        }

        // Commit path (partial apply: apply to every valid target in ONE Undo transaction).
        struct ValidTarget {
            ResolvedObject resolved;
            const PropertyTypeDescriptor* table;
            uint8_t fieldIndex;
        };
        std::vector<ValidTarget> validTargets;
        validTargets.reserve(filtered.size());
        for (const ResolvedObject& target : filtered) {
            const PropertyTypeDescriptor* tbl = nullptr;
            uint8_t idx = kInvalidPropertyFieldIndex;
            if (validateTarget(target, cmd, tbl, idx)) {
                validTargets.push_back({ target, tbl, idx });
            }
        }
        if (validTargets.empty()) continue;

        std::vector<CommandToCopyThread2D> gpu2DCmds;
        std::vector<uint64_t> dirtyText2DContainers;
        std::vector<std::pair<uint64_t, uint16_t>> dirtyLayers2D;
        std::vector<uint64_t> dirtyAllPages2D;
        std::vector<uint64_t> dirtyArrays2D;
        std::vector<ResolvedObject> dirty3DTargets;

        TransactionBegin(*myTab, Commands::INVALID, TransactionKind::UserEdit);
        for (const ValidTarget& vt : validTargets) {
            RecordObjectChange(*myTab, vt.resolved.object->memoryID,
                TransactionOpType::Update, vt.resolved.objectType);
        }
        {
            std::lock_guard<std::mutex> lock(*myTab->storageObjectsMutex);
            for (const ValidTarget& vt : validTargets) {
                if (cmd.isStringValue) {
                    vt.table->fields[vt.fieldIndex].setString(vt.resolved.object, cmd.stringValue);
                } else {
                    ApplyPropertyValueFromDisplay(*vt.table, vt.resolved.object,
                        vt.fieldIndex, cmd.numericValue);
                }
                vt.resolved.object->dataVersion++;

                if (VishwakarmaStorage::IsGeometry3DObjectType(vt.resolved.objectType)) {
                    dirty3DTargets.push_back(vt.resolved);
                } else if (vt.resolved.objectType == VishwakarmaStorage::ObjectType::Layer2D) {
                    const auto* layer = static_cast<const Cad2DLayerRecordCPU*>(vt.resolved.object);
                    if (layer->memoryIDContainer != 0) {
                        dirtyLayers2D.push_back({ layer->memoryIDContainer, layer->layerIndex });
                    }
                } else if (vt.resolved.objectType == VishwakarmaStorage::ObjectType::Array2D) {
                    const uint64_t aid = vt.resolved.object->memoryID;
                    if (std::find(dirtyArrays2D.begin(), dirtyArrays2D.end(), aid) == dirtyArrays2D.end()) {
                        dirtyArrays2D.push_back(aid);
                    }
                } else if (VishwakarmaStorage::IsGeometry2DObjectType(vt.resolved.objectType)) {
                    if (vt.resolved.objectType == VishwakarmaStorage::ObjectType::Text2D) {
                        const uint64_t cid = vt.resolved.object->memoryIDContainer;
                        if (cid != 0 && std::find(dirtyText2DContainers.begin(),
                            dirtyText2DContainers.end(), cid) == dirtyText2DContainers.end()) {
                            dirtyText2DContainers.push_back(cid);
                        }
                    } else {
                        if (vt.resolved.objectType == VishwakarmaStorage::ObjectType::Dimension2D ||
                            vt.resolved.objectType == VishwakarmaStorage::ObjectType::Leader2D ||
                            vt.resolved.objectType == VishwakarmaStorage::ObjectType::Grid2D ||
                            vt.resolved.objectType == VishwakarmaStorage::ObjectType::Table2D ||
                            vt.resolved.objectType == VishwakarmaStorage::ObjectType::Paragraph2D) {
                            const uint64_t cid = vt.resolved.object->memoryIDContainer;
                            if (cid != 0 && std::find(dirtyText2DContainers.begin(),
                                dirtyText2DContainers.end(), cid) == dirtyText2DContainers.end()) {
                                dirtyText2DContainers.push_back(cid);
                            }
                        }
                        CommandToCopyThread2D gpuCmd{};
                        if (Cad2DBuildGpuCommandForObject(*myTab, vt.resolved.objectType,
                            vt.resolved.object, true, gpuCmd)) {
                            gpu2DCmds.push_back(std::move(gpuCmd));
                        }
                    }
                } else if (VishwakarmaStorage::IsLogicalObjectType(vt.resolved.objectType)) {
                    if (cmd.propertyID == PropertyID::Name) {
                        const int slot = FindPublishedSubTabSlot(*myTab, vt.resolved.object->memoryID);
                        if (slot >= 0) {
                            myTab->subTabs[slot].title = LogicalObjectNameForInternalSubTab(
                                vt.resolved.objectType, vt.resolved.object);
                        }
                    }
                    if (vt.resolved.objectType == VishwakarmaStorage::ObjectType::Page2D &&
                        (cmd.propertyID == PropertyID::Color || cmd.propertyID == PropertyID::LineType ||
                         cmd.propertyID == PropertyID::LineWeight || cmd.propertyID == PropertyID::LineWeightMode)) {
                        dirtyAllPages2D.push_back(vt.resolved.object->memoryID);
                    }
                }
            }
        }
        TransactionCommit(*myTab);

        // Emit GPU updates outside storageObjectsMutex (never nest storageObjectsMutex + toCopyThreadMutex).
        if (!dirty3DTargets.empty()) {
            std::vector<CommandToCopyThread> gpu3DCmds;
            gpu3DCmds.reserve(dirty3DTargets.size());
            for (const ResolvedObject& t3d : dirty3DTargets) {
                GeometryData geo;
                if (GeometryForObject(t3d.objectType, t3d.object, geo)) {
                    gpu3DCmds.push_back({ CommandToCopyThreadType::MODIFY, std::move(geo),
                        t3d.object->memoryID, myTab->tabID, t3d.object->memoryIDContainer });
                }
            }
            if (!gpu3DCmds.empty()) {
                {
                    std::lock_guard<std::mutex> lock(toCopyThreadMutex);
                    for (auto& c : gpu3DCmds) commandToCopyThreadQueue.push(std::move(c));
                }
                toCopyThreadCV.notify_one();
            }
        }
        if (!gpu2DCmds.empty()) EnqueueCad2DGpuCommandBatch(gpu2DCmds);
        for (uint64_t cid : dirtyText2DContainers) {
            Cad2DRebuildContainerTextForGpu(*myTab, cid);
        }
        for (const auto& lp : dirtyLayers2D) {
            Cad2DRefreshPageForLayer(*myTab, lp.first, lp.second);
        }
        for (uint64_t pageId : dirtyAllPages2D) {
            Cad2DRefreshPageAllObjects(*myTab, pageId);
        }
        for (uint64_t arrId : dirtyArrays2D) {
            Cad2DRegenerateArray2D(*myTab, arrId);
        }
    }
}

// Publishes a fresh T2 PropertyPaneSnapshot whenever selection, active view mode, or selected
// objects' dataVersions change. Render threads read only the published snapshot (no storage locks).
static void RefreshPropertyPaneSnapshotIfNeeded(DATASETTAB* myTab) {
    if (!myTab || !myTab->propertyPane) return;
    PropertyPaneSnapshotChannel& ch = *myTab->propertyPane;

    std::vector<PropertySelectionTarget> targets;
    uint64_t selSig = 0, verDig = 0;
    bool is2DView = false;
    CollectActivePropertyTargets(*myTab, targets, selSig, verDig, is2DView);

    if (ch.hasPublishedOnce &&
        ch.lastSelectionSignature == selSig &&
        ch.lastDataVersionDigest == verDig &&
        ch.lastWas2DView == is2DView) {
        return; // Nothing changed — zero work, zero swap lock.
    }

    PropertyPaneSnapshot snap;
    BuildPropertyPaneSnapshot(targets, selSig, is2DView, snap);
    PublishPropertyPaneSnapshot(ch, std::move(snap));
    ch.lastSelectionSignature = selSig;
    ch.lastDataVersionDigest = verDig;
    ch.lastWas2DView = is2DView;
    ch.hasPublishedOnce = true;
}

static XMFLOAT3 AddPoint(const XMFLOAT3& a, const XMFLOAT3& b) {
    return { a.x + b.x, a.y + b.y, a.z + b.z };
}

static XMFLOAT3 OffsetTo(const XMFLOAT3& from, const XMFLOAT3& to) {
    return { to.x - from.x, to.y - from.y, to.z - from.z };
}

static XMFLOAT3 MidPoint(const XMFLOAT3& a, const XMFLOAT3& b) {
    return { (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f };
}

static XMFLOAT3 AveragePoint(const std::vector<XMFLOAT3>& points) {
    if (points.empty()) return {};

    XMFLOAT3 sum{};
    for (const XMFLOAT3& point : points) {
        sum = AddPoint(sum, point);
    }
    const float scale = 1.0f / static_cast<float>(points.size());
    return { sum.x * scale, sum.y * scale, sum.z * scale };
}

static void TranslatePoint(XMFLOAT3& point, const XMFLOAT3& offset) {
    point.x += offset.x;
    point.y += offset.y;
    point.z += offset.z;
}

static void TranslatePoints(std::vector<XMFLOAT3>& points, const XMFLOAT3& offset) {
    for (XMFLOAT3& point : points) {
        TranslatePoint(point, offset);
    }
}

/* --- Snapping in the 3D world (website/content/software/snapping.md) --------------------------

The chokepoint of section 3 splits in two here. Scene3DFocalPointFromInput keeps the old focal-plane
math for NAVIGATION, and Scene3DPlacementPointFromInput below becomes the snapped resolver that
every placement goes through.

The split is locked decision 14 and it is not a detail. The focal plane rotates with the camera, so
placing the same object from two camera angles used to give two different depths - not merely
imprecise but unpredictable. Placement now lands on an explicit work plane instead. Zoom Window,
which is recentring the camera rather than constructing anything, genuinely wants the focal plane
and keeps it: recentring onto a work plane far below the viewed objects would send the camera
flying. */

// The camera basis and the ray through one client pixel. False for a pixel outside the viewport or
// a degenerate camera; every 3D screen-to-world path starts here so they cannot disagree.
static bool Scene3DRayFromInput(DATASETTAB& tab, const ACTION_DETAILS& input,
    DirectX::XMVECTOR& outEye, DirectX::XMVECTOR& outRay, DirectX::XMVECTOR& outForward,
    int& outViewportWidth, int& outViewportHeight, int& outViewportTop) {
    if (!GetVisibleSceneViewportForTab(tab, outViewportWidth, outViewportHeight, outViewportTop)) {
        return false;
    }
    if (input.x < 0 || input.x >= outViewportWidth ||
        input.y < outViewportTop || input.y >= outViewportTop + outViewportHeight) {
        return false;
    }

    const float mouseX = std::clamp(static_cast<float>(input.x), 0.0f, static_cast<float>(outViewportWidth));
    const float mouseY = std::clamp(static_cast<float>(input.y - outViewportTop), 0.0f,
        static_cast<float>(outViewportHeight));
    const float ndcX = mouseX / static_cast<float>(outViewportWidth) * 2.0f - 1.0f;
    const float ndcY = 1.0f - mouseY / static_cast<float>(outViewportHeight) * 2.0f;
    const float aspect = static_cast<float>(outViewportWidth) / static_cast<float>(outViewportHeight);
    const CameraState& cam = ActiveSceneCamera(tab);
    const float tanHalfFov = std::tan(cam.fov * 0.5f);

    outEye = DirectX::XMLoadFloat3(&cam.position);
    DirectX::XMVECTOR target = DirectX::XMLoadFloat3(&cam.target);
    DirectX::XMVECTOR worldUp = DirectX::XMLoadFloat3(&cam.up);
    outForward = DirectX::XMVector3Normalize(DirectX::XMVectorSubtract(target, outEye));
    DirectX::XMVECTOR right = DirectX::XMVector3Cross(worldUp, outForward);
    if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(right)) <= 0.000001f) {
        return false;
    }
    right = DirectX::XMVector3Normalize(right);
    DirectX::XMVECTOR viewUp = DirectX::XMVector3Cross(outForward, right);
    outRay = DirectX::XMVector3Normalize(DirectX::XMVectorAdd(outForward,
        DirectX::XMVectorAdd(
            DirectX::XMVectorScale(right, ndcX * tanHalfFov * aspect),
            DirectX::XMVectorScale(viewUp, ndcY * tanHalfFov))));
    return true;
}

/* The RAW focal-plane mapping: the plane through camera.target, perpendicular to the view
direction. This is what placement used to do and what navigation still wants (decision 14). */
static bool Scene3DFocalPointFromInput(DATASETTAB& tab, const ACTION_DETAILS& input, XMFLOAT3& outPoint) {
    DirectX::XMVECTOR eye{}, ray{}, forward{};
    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!Scene3DRayFromInput(tab, input, eye, ray, forward, viewportWidth, viewportHeight, viewportTop)) {
        return false;
    }

    const CameraState& cam = ActiveSceneCamera(tab);
    DirectX::XMVECTOR target = DirectX::XMLoadFloat3(&cam.target);
    const float distance = DirectX::XMVectorGetX(
        DirectX::XMVector3Length(DirectX::XMVectorSubtract(target, eye)));
    const float denom = DirectX::XMVectorGetX(DirectX::XMVector3Dot(ray, forward));
    if (distance <= 0.0001f || std::abs(denom) <= 0.000001f) {
        return false;
    }

    DirectX::XMStoreFloat3(&outPoint, DirectX::XMVectorAdd(eye, DirectX::XMVectorScale(ray, distance / denom)));
    return true;
}

/* Defined further down with the visibility producers. Every path acting on "what the user is
looking at" must ask this rather than compare against the sub-tab's home container: a sub-tab's
content is a SET, and an object in a composed container is just as visible - and so just as
snappable - as one in the home container. */
static bool SubTabDrawsContainer(const DATASETTAB& tab, int subTabSlot, uint64_t containerMemoryId);

// The Viewport that owns the work plane for the view input currently targets, or nullptr.
static Viewport* Scene3DInputViewport(DATASETTAB& tab) {
    const int slot = InputViewSlot(tab);
    if (slot < 0 || slot >= MV_MAX_SUBTABS) return nullptr;
    return &tab.viewports[slot];
}

/* Where the screen ray meets the work plane. The plane is axis-aligned and named by its normal, so
this is one component of the ray against one component of the origin - no matrix, no general plane.

A ray nearly PARALLEL to the plane, or one meeting it BEHIND the camera, resolves to nothing and
the click is ignored (section 9). No clamping and no guessing: a point invented for a ray that never
reached the plane is a coordinate the user did not choose. */
static bool Scene3DWorkPlaneHit(const SnapWorkPlane& plane, DirectX::FXMVECTOR eye,
    DirectX::FXMVECTOR ray, XMFLOAT3& outPoint, float& outDistance) {
    XMFLOAT3 eyePoint{}, direction{};
    DirectX::XMStoreFloat3(&eyePoint, eye);
    DirectX::XMStoreFloat3(&direction, ray);

    const uint8_t axis = plane.axis <= kWorkPlaneAxisZ ? plane.axis : kWorkPlaneAxisZ;
    const float rayComponent = axis == kWorkPlaneAxisX ? direction.x
        : (axis == kWorkPlaneAxisY ? direction.y : direction.z);
    const float eyeComponent = axis == kWorkPlaneAxisX ? eyePoint.x
        : (axis == kWorkPlaneAxisY ? eyePoint.y : eyePoint.z);
    if (std::abs(rayComponent) <= 1.0e-6f) return false;   // Parallel to the plane.

    const float t = ((float)plane.offset - eyeComponent) / rayComponent;
    if (t <= 0.0f) return false;                           // The plane is behind the camera.

    DirectX::XMStoreFloat3(&outPoint, DirectX::XMVectorAdd(eye, DirectX::XMVectorScale(ray, t)));
    outDistance = t;
    return true;
}

/* The camera basis a frame's worth of projections share. Built ONCE per resolve: the basis costs
two cross products and a normalize, and a dense model offers thousands of candidate points, so
rebuilding it per point was most of the work being done. */
struct Scene3DProjection {
    DirectX::XMVECTOR eye{}, forward{}, right{}, viewUp{};
    float tanHalfFov = 0.0f;
    float aspect = 1.0f;
    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    bool valid = false;
};

static Scene3DProjection Scene3DBuildProjection(const CameraState& cam,
    int viewportWidth, int viewportHeight, int viewportTop) {
    Scene3DProjection projection{};
    if (viewportWidth <= 0 || viewportHeight <= 0) return projection;

    projection.eye = DirectX::XMLoadFloat3(&cam.position);
    DirectX::XMVECTOR target = DirectX::XMLoadFloat3(&cam.target);
    DirectX::XMVECTOR worldUp = DirectX::XMLoadFloat3(&cam.up);
    projection.forward = DirectX::XMVector3Normalize(DirectX::XMVectorSubtract(target, projection.eye));
    DirectX::XMVECTOR right = DirectX::XMVector3Cross(worldUp, projection.forward);
    if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(right)) <= 0.000001f) return projection;
    projection.right = DirectX::XMVector3Normalize(right);
    projection.viewUp = DirectX::XMVector3Cross(projection.forward, projection.right);
    projection.tanHalfFov = std::tan(cam.fov * 0.5f);
    if (!(projection.tanHalfFov > 0.0f)) return projection;
    projection.aspect = static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight);
    projection.viewportWidth = viewportWidth;
    projection.viewportHeight = viewportHeight;
    projection.viewportTop = viewportTop;
    projection.valid = true;
    return projection;
}

/* World point -> client pixel. False when the point is BEHIND the camera: such a candidate has no
screen distance and must be discarded rather than ranked (section 5). Exactly the inverse of the ray
construction in Scene3DRayFromInput, so a point placed at a pixel projects back to that pixel. */
static bool Scene3DProjectPoint(const Scene3DProjection& projection, const XMFLOAT3& world,
    double& outX, double& outY) {
    if (!projection.valid) return false;

    DirectX::XMVECTOR offset = DirectX::XMVectorSubtract(DirectX::XMLoadFloat3(&world), projection.eye);
    const float depth = DirectX::XMVectorGetX(DirectX::XMVector3Dot(offset, projection.forward));
    if (depth <= 0.0001f) return false;

    const float ndcX = DirectX::XMVectorGetX(DirectX::XMVector3Dot(offset, projection.right)) /
        (depth * projection.tanHalfFov * projection.aspect);
    const float ndcY = DirectX::XMVectorGetX(DirectX::XMVector3Dot(offset, projection.viewUp)) /
        (depth * projection.tanHalfFov);
    outX = ((double)ndcX * 0.5 + 0.5) * (double)projection.viewportWidth;
    outY = (double)projection.viewportTop +
        (0.5 - (double)ndcY * 0.5) * (double)projection.viewportHeight;
    return true;
}

/* Stage B of section 9: expand the objects of this view's containers into their snap points and
score them against the cursor in SCREEN pixels.

Stage A here is a CPU scan over storageObjects3D, not the GPU pick the design document specifies.
The engineering thread is the sole writer of that vector so it may walk it without a lock, and it
gives correct results today; what it does not give is O(1) in model size. The GPU broad phase is
stage 9 of section 15 and is deliberately not built yet. The bounded work per object is what keeps
the scan affordable in the meantime.

One imprecision accepted knowingly, exactly as section 9 states: a candidate object's far-side
points project inside the aperture too and are offered like any other. Per-point occlusion would
need another GPU pass, and drafting practice wants the hidden corner more often than not. */
static void Scene3DGatherObjectSnaps(DATASETTAB& tab, const Scene3DProjection& projection,
    double cursorX, double cursorY, SnapCandidateSet& candidates) {
    if (!projection.valid) return;
    const int viewSlot = InputViewSlot(tab);

    std::vector<SnapPoint> points;
    points.reserve(64);
    // The engineering thread is the sole writer of storageObjects3D, so it may iterate without a
    // lock (section 3).
    for (const StoredGeometryObject3D& stored : tab.storageObjects3D) {
        if (!stored.object || stored.object->isDeleted) continue;
        // Only what this view actually draws. Snapping to an object in a container the user cannot
        // see would pull their point to a coordinate with no visible cause.
        if (!SubTabDrawsContainer(tab, viewSlot, stored.object->memoryIDContainer)) continue;

        points.clear();
        if (!SnapPointsForObject(stored.objectType, stored.object, points)) continue;

        // AUTHORED -> WORLD, composed in the one place that composes it for snapping, mirroring
        // WorldMatrixForObject's contract for geometry.
        const Placement3D* placement = PlacementForObject(stored.objectType, stored.object);
        const bool moved = placement && !placement->IsIdentity();

        for (const SnapPoint& authored : points) {
            XMFLOAT3 world = { (float)authored.x, (float)authored.y, (float)authored.z };
            if (moved) {
                DirectX::XMStoreFloat3(&world,
                    placement->TransformPoint(DirectX::XMLoadFloat3(&world)));
            }
            double screenX = 0.0, screenY = 0.0;
            if (!Scene3DProjectPoint(projection, world, screenX, screenY)) continue;
            SnapPoint candidate = authored;
            candidate.x = world.x;
            candidate.y = world.y;
            candidate.z = world.z;
            candidate.objectId = stored.memoryId;
            const double dx = screenX - cursorX, dy = screenY - cursorY;
            candidates.Consider(candidate, std::sqrt(dx * dx + dy * dy));
        }
    }
}

/* THE 3D placement chokepoint, and now the snapped one. Object snap points first, work plane with
ambient rounding as the guaranteed fallback.

outResult, when given, says which rule produced the point - the hover marker needs that, a placement
does not. */
static bool Scene3DPlacementPointFromInput(DATASETTAB& tab, const ACTION_DETAILS& input,
    XMFLOAT3& outPoint, SnapResult* outResult = nullptr) {
    DirectX::XMVECTOR eye{}, ray{}, forward{};
    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!Scene3DRayFromInput(tab, input, eye, ray, forward, viewportWidth, viewportHeight, viewportTop)) {
        return false;
    }

    const Viewport* viewport = Scene3DInputViewport(tab);
    const SnapWorkPlane plane = viewport ? viewport->workPlane : SnapWorkPlane{};
    XMFLOAT3 planePoint{};
    float planeDistance = 0.0f;
    const bool onPlane = Scene3DWorkPlaneHit(plane, eye, ray, planePoint, planeDistance);

    // As in 2D: the master switch and held Shift both silence the OBJECT snaps and leave the
    // ambient grid running, because that one is not an object snap (section 13).
    const uint32_t mask = (tab.snapObjectEnabled3D.load(std::memory_order_acquire) && !tab.isShiftDown)
        ? tab.snapMask3D.load(std::memory_order_acquire)
        : 0u;

    const CameraState& cam = ActiveSceneCamera(tab);
    SnapCandidateSet candidates(mask, SnapDpiScaleForTab(tab));
    if (mask != 0u) {
        const Scene3DProjection projection =
            Scene3DBuildProjection(cam, viewportWidth, viewportHeight, viewportTop);
        Scene3DGatherObjectSnaps(tab, projection, (double)input.x, (double)input.y, candidates);
    }

    SnapResult result{};
    if (candidates.Resolve(result)) {
        outPoint = { (float)result.x, (float)result.y, (float)result.z };
        if (outResult) *outResult = result;
        return true;
    }

    // No object snap won. The work plane is the only thing left that can turn a ray into a point,
    // so a ray that never reached it produces nothing at all.
    if (!onPlane) return false;

    /* Ambient grid, in the plane. Only the two IN-PLANE coordinates are rounded: the third is the
    plane's own offset and is exact by definition (section 9). The step comes from the distance to
    the plane rather than to camera.target, so it tracks how big a metre actually is on screen where
    the user is pointing. */
    const double step = Scene3DAmbientStepM((double)viewportHeight, (double)planeDistance, (double)cam.fov);
    const uint8_t axis = plane.axis <= kWorkPlaneAxisZ ? plane.axis : kWorkPlaneAxisZ;
    if (axis != kWorkPlaneAxisX) planePoint.x = (float)SnapToStep((double)planePoint.x, step);
    if (axis != kWorkPlaneAxisY) planePoint.y = (float)SnapToStep((double)planePoint.y, step);
    if (axis != kWorkPlaneAxisZ) planePoint.z = (float)SnapToStep((double)planePoint.z, step);

    // Ortho: lock the vector from the anchor onto whichever work-plane axis it is closest to, so a
    // vertical member comes out exactly vertical (section 11). The anchor of a 3D placement is the
    // previously placed point; with none, there is nothing to be relative to and ortho is skipped.
    if (tab.snapOrtho3D.load(std::memory_order_acquire) && tab.snapHasPlacementAnchor3D) {
        const XMFLOAT3 anchor = tab.snapPlacementAnchor3D;
        const float delta[3] = { planePoint.x - anchor.x, planePoint.y - anchor.y,
                                 planePoint.z - anchor.z };
        int dominant = 0;
        for (int i = 1; i < 3; ++i) {
            if (std::abs(delta[i]) > std::abs(delta[dominant])) dominant = i;
        }
        if (dominant != 0) planePoint.x = anchor.x;
        if (dominant != 1) planePoint.y = anchor.y;
        if (dominant != 2) planePoint.z = anchor.z;
    }

    outPoint = planePoint;
    if (outResult) {
        outResult->hit = true;
        outResult->kind = tab.snapOrtho3D.load(std::memory_order_acquire) && tab.snapHasPlacementAnchor3D
            ? SnapKind::Ortho : SnapKind::AmbientGrid;
        outResult->priority = 0;
        outResult->x = outPoint.x;
        outResult->y = outPoint.y;
        outResult->z = outPoint.z;
    }
    return true;
}

/* Publishes the 3D hover marker (section 12), the same contract as the 2D one: engineering thread
writes plain data, render thread reads it a frame later, and a click never reads it back. Nothing is
resolved while the camera is being driven - the cursor is not picking a point during an orbit or a
pan (section 8). */
static void Scene3DUpdateSnapHover(DATASETTAB& tab, const ACTION_DETAILS& input) {
    if (tab.mouseMiddleDown || (tab.isAltDown && tab.mouseLeftDown)) {
        tab.snapHover.Clear();
        DirectNumericOverlaySnapshot clearSnap{};
        clearSnap.is3D = true;
        clearSnap.slotCount = 3;
        clearSnap.subTabSlot = InputViewSlot(tab);
        tab.directNumericOverlay.Publish(clearSnap);
        return;
    }

    XMFLOAT3 point{};
    SnapResult result{};
    if (!Scene3DPlacementPointFromInput(tab, input, point, &result)) {
        tab.snapHover.Clear();
        DirectNumericOverlaySnapshot clearSnap{};
        clearSnap.is3D = true;
        clearSnap.slotCount = 3;
        clearSnap.subTabSlot = InputViewSlot(tab);
        tab.directNumericOverlay.Publish(clearSnap);
        return;
    }

    // Publish live 3D cursor coordinate for the bottom status bar regardless of snap hit.
    DirectNumericOverlaySnapshot coordSnap{};
    coordSnap.active = false;
    coordSnap.is3D = true;
    coordSnap.hasHoverCoord = true;
    coordSnap.slotCount = 3;
    coordSnap.subTabSlot = InputViewSlot(tab);
    coordSnap.hoverX = static_cast<double>(point.x);
    coordSnap.hoverY = static_cast<double>(point.y);
    coordSnap.hoverZ = static_cast<double>(point.z);
    tab.directNumericOverlay.Publish(coordSnap);

    if (!result.hit) {
        tab.snapHover.Clear();
        return;
    }

    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop)) {
        tab.snapHover.Clear();
        return;
    }
    double screenX = 0.0, screenY = 0.0;
    const Scene3DProjection projection =
        Scene3DBuildProjection(ActiveSceneCamera(tab), viewportWidth, viewportHeight, viewportTop);
    if (!Scene3DProjectPoint(projection, point, screenX, screenY)) {
        tab.snapHover.Clear();
        return;
    }

    const int markerX = (int)std::lround(screenX);
    const int markerY = (int)std::lround(screenY);
    const uint8_t kind = static_cast<uint8_t>(result.kind);
    // GetTickCount64 is the timestamp this codebase already shares between the engineering and
    // render threads (SelectionState::lastNavInteractionMs). The label delay compares a value
    // written here against one read there, so the two MUST be the same clock.
    const uint64_t nowMs = GetTickCount64();
    const bool sameAsBefore = tab.snapHover.valid.load(std::memory_order_acquire) &&
        tab.snapHover.kind.load(std::memory_order_acquire) == kind &&
        tab.snapHover.screenX.load(std::memory_order_acquire) == markerX &&
        tab.snapHover.screenY.load(std::memory_order_acquire) == markerY;
    if (!sameAsBefore) tab.snapHover.sinceMs.store(nowMs, std::memory_order_release);

    tab.snapHover.screenX.store(markerX, std::memory_order_release);
    tab.snapHover.screenY.store(markerY, std::memory_order_release);
    tab.snapHover.kind.store(kind, std::memory_order_release);
    tab.snapHover.subTabSlot.store(InputViewSlot(tab), std::memory_order_release);
    tab.snapHover.valid.store(true, std::memory_order_release);
}

/* Ribbon / keyboard snap settings, applied on the engineering thread so the atomics have a single
writer. `parameter` is a SnapKind value, or one of the two kSnapTodo* mode codes for the pieces of
state section 12 keeps deliberately out of the mask. */
static void ApplySnapToggle(DATASETTAB& tab, bool threeD, int parameter) {
    if (parameter == kSnapTodoMasterSwitch) {
        std::atomic<bool>& flag = threeD ? tab.snapObjectEnabled3D : tab.snapObjectEnabled2D;
        flag.store(!flag.load(std::memory_order_acquire), std::memory_order_release);
        return;
    }
    if (parameter == kSnapTodoOrtho) {
        std::atomic<bool>& flag = threeD ? tab.snapOrtho3D : tab.snapOrtho2D;
        flag.store(!flag.load(std::memory_order_acquire), std::memory_order_release);
        return;
    }
    if (parameter == kSnapTodoGrid) {
        if (!threeD) {
            tab.snapGridEnabled2D.store(!tab.snapGridEnabled2D.load(std::memory_order_acquire), std::memory_order_release);
        }
        return;
    }
    if (parameter < 0 || parameter >= (int)kSnapKindCount) return;

    const uint32_t bit = SnapMaskBit(static_cast<SnapKind>(parameter));
    std::atomic<uint32_t>& mask = threeD ? tab.snapMask3D : tab.snapMask2D;
    const uint32_t current = mask.load(std::memory_order_acquire);
    mask.store(current ^ bit, std::memory_order_release);
}

// Work plane by normal axis. A RADIO, not a toggle: a screen ray resolves onto exactly one plane,
// so re-pressing the active axis leaves it where it is rather than leaving placement with none.
static void ApplySnapWorkPlaneAxis(DATASETTAB& tab, uint8_t axis) {
    if (axis > kWorkPlaneAxisZ) return;
    if (Viewport* viewport = Scene3DInputViewport(tab)) viewport->workPlane.axis = axis;
}

// --- 3D click-selection glue (see website/content/software/selection.md) ------------------------
// Ask the render thread to run a GPU pick at the given client pixel. The result arrives ~1 frame
// later via SelectionState and is applied by ApplyPickResult below.
static void RequestScenePick(DATASETTAB& tab, int clientX, int clientY, PickPurpose purpose) {
    tab.selection.pickX.store(clientX, std::memory_order_relaxed);
    tab.selection.pickY.store(clientY, std::memory_order_relaxed);
    tab.selection.pickPurpose.store(static_cast<uint32_t>(purpose), std::memory_order_relaxed);
    tab.selection.pickRequested.store(true, std::memory_order_release);
}

// Recenter the orbit/look target on a world point, preserving view direction and distance (the
// image translates so the point glides to the orbit center; no rotation). Used for both the
// selected object's CG and the scrolled-to surface point.
static void CenterCameraOnPoint(CameraState& cam, const DirectX::XMFLOAT3& p) {
    DirectX::XMVECTOR eye = DirectX::XMLoadFloat3(&cam.position);
    DirectX::XMVECTOR target = DirectX::XMLoadFloat3(&cam.target);
    DirectX::XMVECTOR offset = DirectX::XMVectorSubtract(eye, target); // Preserve direction+distance.
    DirectX::XMVECTOR newTarget = DirectX::XMLoadFloat3(&p);
    DirectX::XMStoreFloat3(&cam.target, newTarget);
    DirectX::XMStoreFloat3(&cam.position, DirectX::XMVectorAdd(newTarget, offset));
}

static void ApplyPickResult(DATASETTAB& tab, bool hit, uint64_t objectId,
    const DirectX::XMFLOAT3& cg, const DirectX::XMFLOAT3& surface, uint32_t purposeRaw) {
    const PickPurpose purpose = static_cast<PickPurpose>(purposeRaw);
    CameraState& cam = ActiveSceneCamera(tab);
    if (purpose == PickPurpose::Select) {
        std::lock_guard<std::mutex> lock(tab.selection.selectedMutex);
        tab.selection.selectedObjectIds.clear();
        if (objectId != 0) tab.selection.selectedObjectIds.push_back(objectId); // Single-select.
        /* Selecting deliberately does NOT move the camera. It used to recenter the orbit target on
        the picked object's CG, which meant every click re-framed the whole scene - fine for the
        first pick, disorienting for the tenth. Picking is now a pure selection change; the view is
        moved only by explicit navigation (orbit / wheel) or the Zoom commands. `cg` stays in the
        signature because the pick resolve already computes it and the scroll-to-surface path below
        is the other consumer of the same result. */
    } else if (purpose == PickPurpose::Recenter && hit) {
        // Only recenter when the surface is meaningfully off the current pivot, so a stationary
        // cursor doesn't jitter the view every scroll notch. Tunable UX; see selection.md.
        DirectX::XMVECTOR target = DirectX::XMLoadFloat3(&cam.target);
        DirectX::XMVECTOR eye = DirectX::XMLoadFloat3(&cam.position);
        DirectX::XMVECTOR surf = DirectX::XMLoadFloat3(&surface);
        const float dist = DirectX::XMVectorGetX(
            DirectX::XMVector3Length(DirectX::XMVectorSubtract(eye, target)));
        const float moved = DirectX::XMVectorGetX(
            DirectX::XMVector3Length(DirectX::XMVectorSubtract(surf, target)));
        if (moved > 0.05f * (std::max)(dist, 1.0f)) CenterCameraOnPoint(cam, surface);
    }
}

// Zoom Max / Zoom Focus for the 3D scene: dolly the camera along its existing view direction so
// the objects fit the visible frustum. The look target and view direction stay fixed; only the
// distance between the camera and its target/projection plane changes. selectedOnly limits the
// fit to the current selection (falls back to all objects when nothing is selected).
static void ZoomSceneToExtents(DATASETTAB* myTab, bool selectedOnly) {
    if (!myTab) return;

    std::vector<uint64_t> selected;
    if (selectedOnly) {
        std::lock_guard<std::mutex> lock(myTab->selection.selectedMutex);
        selected = myTab->selection.selectedObjectIds;
    }
    const bool filterBySelection = selectedOnly && !selected.empty(); // Empty selection = fit all.

    CameraState& cam = ActiveSceneCamera(*myTab);
    DirectX::XMVECTOR target = DirectX::XMLoadFloat3(&cam.target);
    DirectX::XMVECTOR eye = DirectX::XMLoadFloat3(&cam.position);
    DirectX::XMVECTOR worldUp = DirectX::XMLoadFloat3(&cam.up);
    DirectX::XMVECTOR forward = DirectX::XMVectorSubtract(target, eye);
    if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(forward)) <= 0.000001f) return;
    forward = DirectX::XMVector3Normalize(forward);
    DirectX::XMVECTOR right = DirectX::XMVector3Cross(worldUp, forward);
    if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(right)) <= 0.000001f) return;
    right = DirectX::XMVector3Normalize(right);
    DirectX::XMVECTOR viewUp = DirectX::XMVector3Cross(forward, right);

    float aspect = cam.aspect;
    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (GetVisibleSceneViewportForTab(*myTab, viewportWidth, viewportHeight, viewportTop) &&
        viewportWidth > 0 && viewportHeight > 0) {
        aspect = static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight);
    }
    const float margin = 0.95f; // Keep a small breathing border around the extents.
    const float tanHalfFovY = std::tan(cam.fov * 0.5f) * margin;
    const float tanHalfFovX = tanHalfFovY * aspect;
    if (tanHalfFovY <= 0.0001f || tanHalfFovX <= 0.0001f) return;

    // The engineering thread is the sole writer of storageObjects3D, so iteration needs no lock.
    float requiredDistance = 0.0f;
    bool hasPoints = false;
    GeometryData geometry;
    for (const StoredGeometryObject3D& stored : myTab->storageObjects3D) {
        if (!stored.object || stored.object->isDeleted) continue;
        if (filterBySelection &&
            std::find(selected.begin(), selected.end(), stored.memoryId) == selected.end()) continue;
        if (!GeometryForObject(stored.objectType, stored.object, geometry)) continue;
        /* Vertices come out of the generator in AUTHORED space, so a placed object has to be
        carried to world space before it can be framed - otherwise zoom-to-fit would point the
        camera at where the object was drawn rather than where it is displayed. The vertex shader
        applies exactly this matrix, so doing it here keeps the fit consistent with what is on
        screen. Identity for anything that has never been moved, which is the common case. */
        const DirectX::XMMATRIX world = DirectX::XMLoadFloat4x4(&geometry.worldMatrix);
        auto framePoint = [&](DirectX::FXMVECTOR localPosition) {
            const DirectX::XMVECTOR worldPosition =
                DirectX::XMVector3Transform(localPosition, world);
            DirectX::XMVECTOR offset = DirectX::XMVectorSubtract(worldPosition, target);
            const float alongForward = DirectX::XMVectorGetX(DirectX::XMVector3Dot(offset, forward));
            const float alongRight = DirectX::XMVectorGetX(DirectX::XMVector3Dot(offset, right));
            const float alongUp = DirectX::XMVectorGetX(DirectX::XMVector3Dot(offset, viewUp));
            // With the camera at distance d behind the target, the point's depth is d + alongForward
            // and it is inside the frustum when |lateral| <= depth * tanHalfFov. Solve for minimum d.
            requiredDistance = (std::max)(requiredDistance, std::abs(alongRight) / tanHalfFovX - alongForward);
            requiredDistance = (std::max)(requiredDistance, std::abs(alongUp) / tanHalfFovY - alongForward);
            requiredDistance = (std::max)(requiredDistance, cam.nearZ - alongForward);
            hasPoints = true;
        };

        /* An INSTANCED object has NO vertices to walk - its shape lives in the global primitive
        library - so framing it needs the eight corners of that shape's canonical AABB instead.
        Without this branch a sphere-only scene contributes nothing at all and zoom-to-fit becomes a
        silent no-op. Note this is a SEPARATE code path from the registry's world-centre shadow,
        which has the same gap for the same reason and is fixed independently on the copy thread. */
        if (geometry.libraryShapeId >= 0) {
            const PrimitiveLibraryEntry& entry =
                gpu.primitiveLibrary.table.At(geometry.libraryShapeId, kPrimitiveFixedLod);
            for (int corner = 0; corner < 8; ++corner) {
                framePoint(DirectX::XMVectorSet(
                    (corner & 1) ? entry.maxX : entry.minX,
                    (corner & 2) ? entry.maxY : entry.minY,
                    (corner & 4) ? entry.maxZ : entry.minZ, 1.0f));
            }
            continue;
        }
        for (const Vertex& vertex : geometry.vertices) {
            framePoint(DirectX::XMLoadFloat3(&vertex.position));
        }
    }
    if (!hasPoints) return;

    // Same distance clamping as the mouse-wheel zoom.
    const float newDistance = std::clamp(requiredDistance, 1.0f, cam.farZ - 10.0f);
    DirectX::XMStoreFloat3(&cam.position,
        DirectX::XMVectorSubtract(target, DirectX::XMVectorScale(forward, newDistance)));
    myTab->selection.lastNavInteractionMs.store(GetTickCount64(), std::memory_order_release);
}

/* Per-object hide / show inside the input view's Scene3D (graphics.md, 10M plan Step 5).

The engineering thread decides WHICH objects change; the copy thread owns the membership word and
does the bit arithmetic. All that crosses between them is one SET_VISIBILITY per affected object,
and each of those costs one aligned 8-byte write - no geometry page cloned, no argument buffer
rebuilt, no snapshot published. That is the entire point: hiding half of a ten-million-object scene
must not touch geometry at all.

The bit is the sub-tab SLOT, so a hide applies to the view the user is looking at rather than to
every view of the same Scene3D.

Objects are filtered through SubTabDrawsContainer, i.e. by the sub-tab's whole container SET, so a
composed container hides along with the home one - matching what the draw and pick paths already
walk. Filtering by the home containerMemoryId instead (which this did until the set existed) let an
object in a composed container be selected and then silently refuse to hide.

Each action touches only the objects it names - "Hide Selected" does not silently un-hide everything
else - so the three compose the way a user expects. */
/* Does the sub-tab in `subTabSlot` draw objects parented to `containerMemoryId`?

Every producer acting on "what the user is looking at" must ask THIS, not compare against the
sub-tab's home containerMemoryId. Step 6 turned a sub-tab's content from one container into a SET
(drag a Scene3D onto the view and it is composed in by reference), and the draw and pick paths were
updated while the move and hide producers were not - so an object in a composed container could be
selected and would then silently refuse to move or hide (graphics.md, 10M plan Step 6).

The empty-set fallback to the home container mirrors ResolveWindowViewTarget exactly: a sub-tab
whose set was never populated still behaves as it always did. */
static bool SubTabDrawsContainer(const DATASETTAB& tab, int subTabSlot, uint64_t containerMemoryId) {
    if (containerMemoryId == 0 || subTabSlot < 0 || subTabSlot >= MV_MAX_SUBTABS) return false;
    const InternalSubTab& subTab = tab.subTabs[subTabSlot];
    if (subTab.containers.Empty()) return containerMemoryId == subTab.containerMemoryId;
    return subTab.containers.Contains(containerMemoryId);
}

enum class SceneVisibilityAction { HideSelected, HideUnselected, ShowAll };

static void ApplySceneVisibilityAction(DATASETTAB* myTab, SceneVisibilityAction action) {
    if (!myTab) return;
    const int viewSlot = InputViewSlot(*myTab);
    if (viewSlot < 0) return;
    if (myTab->subTabs[viewSlot].containerType != VishwakarmaStorage::ObjectType::Scene3D) return;
    const uint32_t bit = SubTabVisibilityBit(viewSlot);
    if (bit == kNoSubTabBit) return; // Defensive: every slot has a bit at MV_MAX_SUBTABS 64.
    if (myTab->subTabs[viewSlot].containerMemoryId == 0) return;

    std::vector<uint64_t> selected;
    if (action != SceneVisibilityAction::ShowAll) {
        std::lock_guard<std::mutex> lock(myTab->selection.selectedMutex);
        selected = myTab->selection.selectedObjectIds;
    }
    // Hiding nothing is not the same as hiding everything: with an empty selection both hide
    // actions are no-ops rather than blanking the view or hiding the whole model.
    if (action != SceneVisibilityAction::ShowAll && selected.empty()) return;

    // The engineering thread is the sole writer of storageObjects3D, so iteration needs no lock.
    std::vector<CommandToCopyThread> commands;
    for (const StoredGeometryObject3D& stored : myTab->storageObjects3D) {
        if (!stored.object || stored.object->isDeleted) continue;
        // The whole container SET the sub-tab draws, so a composed container hides too.
        if (!SubTabDrawsContainer(*myTab, viewSlot, stored.object->memoryIDContainer)) continue;
        const bool isSelected =
            std::find(selected.begin(), selected.end(), stored.memoryId) != selected.end();
        if (action == SceneVisibilityAction::HideSelected && !isSelected) continue;
        if (action == SceneVisibilityAction::HideUnselected && isSelected) continue;

        CommandToCopyThread command;
        command.type = CommandToCopyThreadType::SET_VISIBILITY;
        command.id = stored.memoryId;
        command.tabID = myTab->tabID;
        command.containerMemoryId = stored.object->memoryIDContainer;
        command.visibilityBits = 1ull << bit;
        command.visibilityVisible = action == SceneVisibilityAction::ShowAll;
        commands.push_back(std::move(command));
    }
    if (commands.empty()) return;

    {   // One lock for the whole burst, like FlushGeneratedGeometryBatch: the copy thread's drain
        // takes this same mutex, so holding it across the push is what keeps them in one batch.
        std::lock_guard<std::mutex> lock(toCopyThreadMutex);
        for (CommandToCopyThread& command : commands) {
            commandToCopyThreadQueue.push(std::move(command));
        }
    }
    toCopyThreadCV.notify_one();
}

/* THE MOVE PRODUCER (graphics.md, 10M plan Step 4 - the last missing piece of the Phase 5 hot-drag
item). Translates the current selection by writing each object's rigid PLACEMENT and emitting a
TRANSFORM-ONLY MODIFY: a GeometryData carrying a world matrix but no vertices and no indices, which
is exactly what IsTransformOnlyEdit recognises.

What that buys, and why the whole placement design exists: the copy thread answers such a command
with one fresh 64-byte instance record plus one naturally-aligned 4-byte redirect flip. No geometry
page is cloned, no argument buffer rebuilt, no snapshot published - so moving a thousand objects
scattered over a thousand pages costs ~68 KB of writes instead of ~4 GB of page cloning. Regenerating
geometry instead (which is what a MODIFY carrying vertices does) would clone every page touched.

The delta ACCUMULATES into the existing placement rather than replacing it, so repeated moves
compose and an object that was already placed is translated from where it actually is.

Locking follows the property-edit path exactly: mutate under storageObjectsMutex (render threads read
these objects every frame), release it, then push under toCopyThreadMutex. The two are never nested -
taking the copy-thread mutex while holding the storage mutex would stall every render thread behind a
copy-thread drain. */
// Returns how many objects were actually moved, so a caller (the debug key) can report the truth
// rather than assuming the call did something - an empty selection makes this a silent no-op.
static size_t TranslateSelectedSceneObjects(DATASETTAB* myTab, const XMFLOAT3& delta) {
    if (!myTab) return 0;
    const int viewSlot = InputViewSlot(*myTab);
    if (viewSlot < 0) return 0;
    if (myTab->subTabs[viewSlot].containerType != VishwakarmaStorage::ObjectType::Scene3D) return 0;
    if (myTab->subTabs[viewSlot].containerMemoryId == 0) return 0;

    std::vector<uint64_t> selected;
    {
        std::lock_guard<std::mutex> lock(myTab->selection.selectedMutex);
        selected = myTab->selection.selectedObjectIds;
    }
    if (selected.empty()) return 0; // Moving nothing is a no-op, not "move everything".

    // The engineering thread is the sole writer of storageObjects3D, so iteration needs no lock;
    // only the placement WRITE below does.
    TransactionBegin(*myTab, Commands::EDIT_MOVE, TransactionKind::UserEdit);
    std::vector<CommandToCopyThread> commands;
    for (const StoredGeometryObject3D& stored : myTab->storageObjects3D) {
        if (!stored.object || stored.object->isDeleted) continue;
        // The whole container SET the sub-tab draws, so a composed container moves too.
        if (!SubTabDrawsContainer(*myTab, viewSlot, stored.object->memoryIDContainer)) continue;
        if (std::find(selected.begin(), selected.end(), stored.memoryId) == selected.end()) continue;

        Placement3D* placement = PlacementForObject(stored.objectType, stored.object);
        if (!placement) continue; // Type carries no placement; nothing to move.

        RecordObjectChange(*myTab, stored.memoryId, TransactionOpType::Update, stored.objectType);

        GeometryData transformOnly; // No vertices, no indices: THE transform-only encoding.
        transformOnly.id = stored.memoryId;
        {
            std::lock_guard<std::mutex> lock(*myTab->storageObjectsMutex);
            placement->origin.x += delta.x;
            placement->origin.y += delta.y;
            placement->origin.z += delta.z;
            stored.object->dataVersion++;
            /* WorldMatrixForObject, NOT placement->ToMatrix(). The placement is only the
            authored -> world half; composing it alone silently drops the type's local -> authored
            half, which is identity for every generator that bakes world coordinates into its
            vertices - and is NOT identity for a canonical-frame type. Building it from the
            placement alone redrew a moved SPHERE as a unit sphere at the placement origin, having
            discarded its radius and centre. Same composition as the geometry path, by construction:
            both call this one function. */
            XMStoreFloat4x4(&transformOnly.worldMatrix,
                WorldMatrixForObject(stored.objectType, stored.object));
        }

        CommandToCopyThread command;
        command.type = CommandToCopyThreadType::MODIFY;
        command.geometry = std::move(transformOnly);
        command.id = stored.memoryId;
        command.tabID = myTab->tabID;
        command.containerMemoryId = stored.object->memoryIDContainer;
        commands.push_back(std::move(command));
    }
    TransactionCommit(*myTab); // Automatically drops empty transaction if nothing moved.
    if (commands.empty()) return 0;

    const size_t moved = commands.size();
    {   // One lock for the whole burst so the copy thread drains them as a single batch.
        std::lock_guard<std::mutex> lock(toCopyThreadMutex);
        for (CommandToCopyThread& command : commands) {
            commandToCopyThreadQueue.push(std::move(command));
        }
    }
    toCopyThreadCV.notify_one();
    return moved;
}

// Soft-deletes the selected 3D objects of the active Scene3D sub-tab in one undoable transaction,
// clearing them from selection and shipping batched REMOVE commands to the 3D copy thread
// (undo-redo.md §6.2-6.3). Restoring via Ctrl+Z re-adds them under the identical memoryID.
static void DeleteSelected3DObjects(DATASETTAB* myTab) {
    if (!myTab || !myTab->storageObjectsMutex) return;
    const int viewSlot = InputViewSlot(*myTab);
    if (viewSlot < 0) return;
    if (myTab->subTabs[viewSlot].containerType != VishwakarmaStorage::ObjectType::Scene3D) return;
    if (myTab->subTabs[viewSlot].containerMemoryId == 0) return;

    std::vector<uint64_t> selected;
    {
        std::lock_guard<std::mutex> lock(myTab->selection.selectedMutex);
        selected = myTab->selection.selectedObjectIds;
    }
    if (selected.empty()) return;

    std::vector<CommandToCopyThread> commands;
    std::unordered_set<uint64_t> deletedIds;
    TransactionBegin(*myTab, Commands::EDIT_DELETE, TransactionKind::Delete);
    {
        std::lock_guard<std::mutex> lock(*myTab->storageObjectsMutex);
        for (uint64_t id : selected) {
            ResolvedObject res = FindGeometryObject3D(*myTab, id);
            if (!res || !res.object || res.object->isDeleted) continue;
            if (!SubTabDrawsContainer(*myTab, viewSlot, res.object->memoryIDContainer)) continue;

            RecordObjectChange(*myTab, id, TransactionOpType::SoftDelete, res.objectType);
            res.object->isDeleted = true;
            res.object->dataVersion++;
            deletedIds.insert(id);

            CommandToCopyThread cmd;
            cmd.type = CommandToCopyThreadType::REMOVE;
            cmd.id = id;
            cmd.tabID = myTab->tabID;
            cmd.containerMemoryId = res.object->memoryIDContainer;
            commands.push_back(std::move(cmd));
        }
    }
    TransactionCommit(*myTab);

    if (!deletedIds.empty()) {
        std::lock_guard<std::mutex> lock(myTab->selection.selectedMutex);
        auto& sel = myTab->selection.selectedObjectIds;
        sel.erase(std::remove_if(sel.begin(), sel.end(),
            [&](uint64_t id) { return deletedIds.count(id) != 0; }), sel.end());
    }

    if (!commands.empty()) {
        {
            std::lock_guard<std::mutex> lock(toCopyThreadMutex);
            for (CommandToCopyThread& cmd : commands) {
                commandToCopyThreadQueue.push(std::move(cmd));
            }
        }
        toCopyThreadCV.notify_one();
    }
}

static void DeleteSelectedObjects(DATASETTAB* myTab) {
    if (!myTab) return;
    if (!myTab->sessionEditable.load(std::memory_order_acquire)) return;
    if (Cad2DIsActivePage2D(*myTab)) {
        Cad2DDeleteSelectedObjects(*myTab);
    } else {
        DeleteSelected3DObjects(myTab);
    }
}

// Zoom Window for the 3D scene: the two clicked pixels define a rectangle on the screen. The view
// direction stays fixed; the look target glides to the rectangle center on the focal plane and the
// camera dollies in so the rectangle fills the viewport.
static void ZoomSceneToWindow(DATASETTAB& tab, int x0, int y0, int x1, int y1) {
    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop)) return;
    if (viewportWidth <= 0 || viewportHeight <= 0) return;

    const float rectWidth = static_cast<float>(std::abs(x1 - x0));
    const float rectHeight = static_cast<float>(std::abs(y1 - y0));
    if (rectWidth < 3.0f && rectHeight < 3.0f) return; // Degenerate window; ignore.

    ACTION_DETAILS centerPixel{};
    centerPixel.x = (x0 + x1) / 2;
    centerPixel.y = (y0 + y1) / 2;
    XMFLOAT3 focus{};
    /* The RAW focal-plane mapping, deliberately (snapping.md locked decision 14). This is
    navigation, not construction: recentring the camera onto a work plane far below the objects the
    user just framed would send it flying, and a snapped centre would move the view somewhere the
    rectangle did not point at. */
    if (!Scene3DFocalPointFromInput(tab, centerPixel, focus)) return;

    CameraState& cam = ActiveSceneCamera(tab);
    DirectX::XMVECTOR eye = DirectX::XMLoadFloat3(&cam.position);
    DirectX::XMVECTOR target = DirectX::XMLoadFloat3(&cam.target);
    DirectX::XMVECTOR forward = DirectX::XMVectorSubtract(target, eye);
    const float distance = DirectX::XMVectorGetX(DirectX::XMVector3Length(forward));
    if (distance <= 0.0001f) return;
    forward = DirectX::XMVector3Normalize(forward);

    // Dollying to scale * distance shrinks the visible focal-plane extents by the same factor, so
    // the larger rectangle/viewport ratio keeps the whole clicked window visible.
    const float scale = (std::max)(rectWidth / static_cast<float>(viewportWidth),
        rectHeight / static_cast<float>(viewportHeight));
    const float newDistance = std::clamp(distance * scale, 1.0f, cam.farZ - 10.0f);

    DirectX::XMVECTOR newTarget = DirectX::XMLoadFloat3(&focus);
    DirectX::XMStoreFloat3(&cam.target, newTarget);
    DirectX::XMStoreFloat3(&cam.position,
        DirectX::XMVectorSubtract(newTarget, DirectX::XMVectorScale(forward, newDistance)));
    tab.selection.lastNavInteractionMs.store(GetTickCount64(), std::memory_order_release);
}

static bool CreatePrimitiveGeometryElement(DATASETTAB* targetTab, VishwakarmaStorage::ObjectType objectType,
    const XMFLOAT3& placementPoint) {
    if (!targetTab || !VishwakarmaStorage::IsGeometry3DObjectType(objectType)) return false;

    GeometryData geometry;
    META_DATA* object = nullptr;

    switch (objectType) {
    case VishwakarmaStorage::ObjectType::Pyramid: {
        PYRAMID* shape = new (targetTab->tabNo, ArenaPageType::World3D) PYRAMID();
        shape->Randomize();
        TranslatePoints(shape->vertices, OffsetTo(AveragePoint(shape->vertices), placementPoint));
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Cuboid: {
        CUBOID* shape = new (targetTab->tabNo, ArenaPageType::World3D) CUBOID();
        shape->Randomize();
        shape->center = placementPoint; // The centre IS the stored anchor now - nothing to average.
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Cone: {
        CONE* shape = new (targetTab->tabNo, ArenaPageType::World3D) CONE();
        shape->Randomize();
        const XMFLOAT3 offset = OffsetTo(MidPoint(shape->apex, shape->baseCenter), placementPoint);
        TranslatePoint(shape->apex, offset);
        TranslatePoint(shape->baseCenter, offset);
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Cylinder: {
        CYLINDER* shape = new (targetTab->tabNo, ArenaPageType::World3D) CYLINDER();
        shape->Randomize();
        const XMFLOAT3 offset = OffsetTo(MidPoint(shape->p1, shape->p2), placementPoint);
        TranslatePoint(shape->p1, offset);
        TranslatePoint(shape->p2, offset);
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Parallelepiped: {
        PARALLELEPIPED* shape = new (targetTab->tabNo, ArenaPageType::World3D) PARALLELEPIPED();
        shape->Randomize();
        TranslatePoints(shape->vertices, OffsetTo(AveragePoint(shape->vertices), placementPoint));
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Sphere: {
        SPHERE* shape = new (targetTab->tabNo, ArenaPageType::World3D) SPHERE();
        shape->Randomize();
        shape->center = placementPoint;
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::FrustumOfPyramid: {
        FRUSTUM_OF_PYRAMID* shape = new (targetTab->tabNo, ArenaPageType::World3D) FRUSTUM_OF_PYRAMID();
        shape->Randomize();
        TranslatePoints(shape->vertices, OffsetTo(AveragePoint(shape->vertices), placementPoint));
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::FrustumOfCone: {
        FRUSTUM_OF_CONE* shape = new (targetTab->tabNo, ArenaPageType::World3D) FRUSTUM_OF_CONE();
        shape->Randomize();
        const XMFLOAT3 offset = OffsetTo(MidPoint(shape->bottomCenter, shape->topCenter), placementPoint);
        TranslatePoint(shape->bottomCenter, offset);
        TranslatePoint(shape->topCenter, offset);
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Pipe: {
        PIPE* shape = new (targetTab->tabNo, ArenaPageType::World3D) PIPE();
        shape->Randomize();
        const XMFLOAT3 offset = OffsetTo(MidPoint(shape->center1, shape->center2), placementPoint);
        TranslatePoint(shape->center1, offset);
        TranslatePoint(shape->center2, offset);
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Torus: {
        TORUS* shape = new (targetTab->tabNo, ArenaPageType::World3D) TORUS();
        shape->Randomize();
        shape->center = placementPoint;
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Ellipsoid: {
        ELLIPSOID* shape = new (targetTab->tabNo, ArenaPageType::World3D) ELLIPSOID();
        shape->Randomize();
        shape->center = placementPoint;
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Elbow: {
        ELBOW* shape = new (targetTab->tabNo, ArenaPageType::World3D) ELBOW();
        shape->Randomize();
        shape->center = placementPoint;
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Tee: {
        TEE* shape = new (targetTab->tabNo, ArenaPageType::World3D) TEE();
        shape->Randomize();
        const XMFLOAT3 offset = OffsetTo(MidPoint(shape->center1, shape->center2), placementPoint);
        TranslatePoint(shape->center1, offset);
        TranslatePoint(shape->center2, offset);
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::Flange: {
        FLANGE* shape = new (targetTab->tabNo, ArenaPageType::World3D) FLANGE();
        shape->Randomize();
        const XMFLOAT3 offset = OffsetTo(MidPoint(shape->center1, shape->center2), placementPoint);
        TranslatePoint(shape->center1, offset);
        TranslatePoint(shape->center2, offset);
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    case VishwakarmaStorage::ObjectType::LineMember: {
        LINE_MEMBER* shape = new (targetTab->tabNo, ArenaPageType::World3D) LINE_MEMBER();
        shape->Randomize();
        const XMFLOAT3 offset = OffsetTo(MidPoint(shape->point1, shape->point2), placementPoint);
        TranslatePoint(shape->point1, offset);
        TranslatePoint(shape->point2, offset);
        geometry = shape->GetGeometry();
        object = shape;
        break;
    }
    default:
        return false;
    }

    TransactionBegin(*targetTab, Commands::INVALID, TransactionKind::UserEdit);
    RegisterGeneratedGeometryElement(targetTab, objectType, object, std::move(geometry));
    TransactionCommit(*targetTab);
    return true;
}

// Materializes a validated STAAD import: nodes as spheres, profile-mapped members as
// LINE_MEMBERs, remaining members as placeholder pipes. Runs on the engineering
// thread — the only writer of model data. The IPC and validation live in
// ExtensionCommunications.cpp.
static void ImportSYNCFileIntoTab(DATASETTAB* myTab, uint64_t payloadId) {
    std::string error;
    std::unique_ptr<ExtensionCommunications::ImportedStructuralModel> model(
        ExtensionCommunications::RunQueuedStdImport(payloadId, error));
    if (!model) {
        std::cout << "[std-importer] " << error << "\n";
        MessageBoxA(nullptr, error.c_str(), "STAAD import failed", MB_OK | MB_ICONERROR);
        return;
    }

    const uint64_t sceneMemoryId = EnsureActiveScene3D(myTab);
    if (sceneMemoryId != 0) OpenInternalSubTab(myTab, sceneMemoryId);

    constexpr float kNodeRadius = 0.12f;            // Meters; import coordinates are SI.
    constexpr float kMemberOutsideDiameter = 0.25f; // For members without a mapped profile.
    constexpr float kMemberInsideDiameter = 0.10f;

    // Designation -> catalog row for profile-mapped members. All STAAD-name mapping happens
    // worker-side (profile_mapping.py); this is only an exact lookup into the embedded
    // catalog. Duplicate designations across codes (JIS/KS mirrors) keep the first row —
    // identical geometry by design.
    std::unordered_map<std::string, const SteelProfileRecord*> profileByDesignation;
    profileByDesignation.reserve(kSteelProfileCount);
    for (uint32_t i = 0; i < kSteelProfileCount; ++i) {
        profileByDesignation.emplace(kSteelProfiles[i].designation, &kSteelProfiles[i]);
    }
    const XMHALF4 nodeColor(0.85f, 0.25f, 0.15f, 1.0f);
    const XMHALF4 memberColor(0.35f, 0.55f, 0.85f, 1.0f);

    std::unordered_map<uint32_t, XMFLOAT3> nodePositions;
    nodePositions.reserve(model->nodes.size());

    TransactionBegin(*myTab, Commands::INVALID, TransactionKind::Import);
    for (const auto& node : model->nodes) {
        SPHERE* shape = new (myTab->tabNo, ArenaPageType::World3D) SPHERE();
        shape->center = { node.x, node.y, node.z };
        shape->radius = kNodeRadius;
        shape->color = nodeColor;
        nodePositions.emplace(node.id, shape->center);
        RegisterGeneratedGeometryElement(myTab, SPHERE::storageObjectType, shape, shape->GetGeometry());
    }

    size_t createdLineMembers = 0, createdPipes = 0;
    for (const auto& member : model->members) {
        const auto start = nodePositions.find(member.startNodeId);
        const auto end = nodePositions.find(member.endNodeId);
        if (start == nodePositions.end() || end == nodePositions.end()) continue;
        const float dx = end->second.x - start->second.x;
        const float dy = end->second.y - start->second.y;
        const float dz = end->second.z - start->second.z;
        if (dx * dx + dy * dy + dz * dz < 1e-8f) continue; // Zero-length member: no axis.

        const SteelProfileRecord* profile = nullptr;
        if (!member.profileDesignation.empty()) {
            const auto found = profileByDesignation.find(member.profileDesignation);
            if (found != profileByDesignation.end()) profile = found->second;
        }
        if (profile) {
            LINE_MEMBER* shape = new (myTab->tabNo, ArenaPageType::World3D) LINE_MEMBER();
            shape->point1 = start->second;
            shape->point2 = end->second;
            shape->profileId = profile->id;
            shape->userParameter1 = static_cast<float>(member.userParameter1 * 1000.0); // Wire meters -> stored mm.
            shape->userParameter2 = static_cast<float>(member.userParameter2 * 1000.0);
            shape->colorMain = memberColor;
            shape->colorInner = memberColor;
            shape->colorCap = memberColor;
            RegisterGeneratedGeometryElement(myTab, LINE_MEMBER::storageObjectType, shape, shape->GetGeometry());
            ++createdLineMembers;
            continue;
        }

        PIPE* shape = new (myTab->tabNo, ArenaPageType::World3D) PIPE();
        shape->center1 = start->second;
        shape->center2 = end->second;
        shape->outsideDiameter = kMemberOutsideDiameter;
        shape->insideDiameter = kMemberInsideDiameter;
        shape->colorOuter = memberColor;
        shape->colorInner = memberColor;
        shape->colorCap = memberColor;
        RegisterGeneratedGeometryElement(myTab, PIPE::storageObjectType, shape, shape->GetGeometry());
        ++createdPipes;
    }
    TransactionCommit(*myTab);

    std::cout << "[std-importer] Created " << model->nodes.size() << " node spheres, "
              << createdLineMembers << " profile members and "
              << createdPipes << " placeholder pipes." << std::endl; // Flush: rare event, aids diagnosis.
}

// Materializes a validated DXF import into the currently open Page2D through
// the same copy-thread queue interactive 2D creation uses. Import policy: the
// content goes into the *active* Page2D sub-tab only; abort when none is open
// (the UI pre-checks too, but the state can change while the action is queued).
// Owner for engineering-thread message boxes: with a null owner the box can open BEHIND the
// main window, invisibly blocking this thread (and every queued action after it).
static HWND FirstWindowHandleForEngineeringDialogs() {
    uint16_t* windowList = publishedWindowIndexes.load(std::memory_order_acquire);
    const uint16_t windowCount = publishedWindowCount.load(std::memory_order_acquire);
    return windowCount > 0 ? allWindows[windowList[0]].hWnd : nullptr;
}

static void ImportDxfFileIntoTab(DATASETTAB* myTab, uint64_t payloadId) {
    uint64_t pageMemoryId = 0;
    if (Cad2DIsActivePage2D(*myTab)) {
        // The active sub-tab is a Page2D, so the lookup returns exactly it.
        pageMemoryId = Cad2DFindTargetPage2DMemoryId(*myTab);
    }
    if (pageMemoryId == 0) {
        ExtensionCommunications::ReleaseQueuedImportPath(payloadId);
        const char* message = "DXF import aborted: no Page2D is currently open.";
        std::cout << "[dxf-importer] " << message << std::endl;
        MessageBoxA(FirstWindowHandleForEngineeringDialogs(), message, "DXF import",
            MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
        return;
    }

    std::string error;
    std::unique_ptr<ExtensionCommunications::ImportedPage2DContent> content(
        ExtensionCommunications::RunQueuedDxfImport(payloadId, error));
    if (!content) {
        std::cout << "[dxf-importer] " << error << "\n";
        MessageBoxA(FirstWindowHandleForEngineeringDialogs(), error.c_str(), "DXF import failed",
            MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
        return;
    }

#ifdef _DEBUG
    std::cout << "[dxf-import][dbg] received total="
              << (content->lines.size() + content->texts.size() + content->polygons.size() +
                  content->polylines.size() + content->circles.size() + content->arcs.size() +
                  content->ellipses.size() + content->points.size() + content->leaders.size() +
                  content->hatches.size() + content->nurbs.size() + content->dimensions.size() +
                  content->assetDefinitions.size() + content->assetInserts.size())
              << " (layers=" << content->layers.size()
              << ", lines=" << content->lines.size() << ", texts=" << content->texts.size()
              << ", polygons=" << content->polygons.size()
              << ", polylines=" << content->polylines.size()
              << ", circles=" << content->circles.size()
              << ", arcs=" << content->arcs.size()
              << ", ellipses=" << content->ellipses.size()
              << ", points=" << content->points.size()
              << ", leaders=" << content->leaders.size()
              << ", hatches=" << content->hatches.size()
              << ", nurbs=" << content->nurbs.size()
              << ", dimensions=" << content->dimensions.size()
              << ", assetDefs=" << content->assetDefinitions.size()
              << ", assetInserts=" << content->assetInserts.size()
              << ") -> container " << pageMemoryId << std::endl;
#endif

    const uint64_t approx2DBytes =
        content->layers.size() * sizeof(Cad2DLayerRecordCPU) +
        content->lines.size() * sizeof(Cad2DLineRecordCPU) +
        content->texts.size() * sizeof(Cad2DTextRecordCPU) +
        content->polygons.size() * sizeof(Cad2DPolygonRecordCPU) +
        content->polylines.size() * sizeof(Cad2DPolylineRecordCPU) +
        content->circles.size() * sizeof(Cad2DCircleRecordCPU) +
        content->arcs.size() * sizeof(Cad2DArcRecordCPU) +
        content->ellipses.size() * sizeof(Cad2DEllipseRecordCPU) +
        content->points.size() * sizeof(Cad2DPointRecordCPU) +
        content->leaders.size() * sizeof(Cad2DLeaderRecordCPU) +
        content->hatches.size() * sizeof(Cad2DHatchRecordCPU) +
        content->nurbs.size() * sizeof(Cad2DNurbsRecordCPU) +
        content->dimensions.size() * sizeof(Cad2DDimensionRecordCPU);
    if (approx2DBytes > 0) {
        cpu.PrecommitPages(myTab->tabNo, ArenaPageType::World2D, approx2DBytes);
    }

    TransactionBegin(*myTab, Commands::IMPORT_DXF, TransactionKind::Import);

    // Materialize imported DXF layers FIRST so geometry GPU conversion & asset instantiation
    // resolve ByLayer color/linetype/visibility immediately.
    if (!myTab->storageObjectsMutex) myTab->storageObjectsMutex = std::make_unique<std::mutex>();
    std::unordered_map<uint32_t, uint16_t> layerKeyToIndex;
    layerKeyToIndex.reserve(content->layers.size());
    std::vector<Cad2DLayerRecordCPU*> createdLayers;
    createdLayers.reserve(content->layers.size());
    {
        std::lock_guard<std::mutex> lock(*myTab->storageObjectsMutex);
        uint16_t nextLayerIdx = 0;
        std::unordered_map<std::string, uint16_t> existingByName;
        for (const Cad2DLayerRecordCPU* existing : myTab->layers2D) {
            if (!existing || existing->isDeleted || existing->memoryIDContainer != pageMemoryId) continue;
            existingByName[std::string(existing->name)] = existing->layerIndex;
            if (existing->layerIndex >= nextLayerIdx) {
                nextLayerIdx = static_cast<uint16_t>(existing->layerIndex + 1);
            }
        }
        for (const auto& srcLayer : content->layers) {
            auto exIt = existingByName.find(srcLayer.nameUtf8);
            if (exIt != existingByName.end()) {
                layerKeyToIndex[srcLayer.key] = exIt->second;
                continue;
            }
            if (nextLayerIdx == UINT16_MAX) {
                layerKeyToIndex[srcLayer.key] = 0;
                continue;
            }
            auto* rec = new (myTab->tabNo, ArenaPageType::World2D) Cad2DLayerRecordCPU();
            rec->memoryIDContainer = pageMemoryId;
            rec->layerIndex = nextLayerIdx++;
            std::snprintf(rec->name, sizeof(rec->name), "%s", srcLayer.nameUtf8.c_str());
            rec->colorRGBA12 = Cad2DColorFromABGR8(srcLayer.colorABGR);
            rec->lineType = static_cast<Cad2DLineType>(srcLayer.lineType);
            rec->printThickness = srcLayer.printThickness;
            rec->printThicknessMode = static_cast<Cad2DPrintThicknessMode>(srcLayer.printThicknessMode);
            rec->isVisible = srcLayer.isVisible ? 1u : 0u;
            rec->isLocked = srcLayer.isLocked ? 1u : 0u;
            rec->schemaVersion = VishwakarmaStorage::kLayer2DSchemaVersion;
            myTab->storageObjects2D.push_back({ VishwakarmaStorage::ObjectType::Layer2D, rec->memoryID, rec });
            myTab->layers2D.push_back(rec);
            existingByName[std::string(rec->name)] = rec->layerIndex;
            layerKeyToIndex[srcLayer.key] = rec->layerIndex;
            createdLayers.push_back(rec);
        }
    }
    for (Cad2DLayerRecordCPU* rec : createdLayers) {
        myTab->allIDsInThisTab.push_back(rec->memoryID);
        RecordObjectChange(*myTab, rec->memoryID, TransactionOpType::Insert, VishwakarmaStorage::ObjectType::Layer2D);
    }

    auto resolveLayerIndex = [&](uint32_t layerKey) -> uint16_t {
        if (layerKey == 0) return 0;
        auto it = layerKeyToIndex.find(layerKey);
        return (it != layerKeyToIndex.end()) ? it->second : 0;
    };

    auto applyStrokeStyle = [&](auto* rec, const ExtensionCommunications::ImportedPage2DStyle& st) {
        if (!st.hasStyle) {
            rec->printThickness = 1.0f;
            rec->printThicknessMode = Cad2DPrintThicknessMode::ScreenPixel;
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

    const double dx = content->recenterX;
    const double dy = content->recenterY;

    std::vector<StoredObject2D> importedObjects;
    importedObjects.reserve(content->lines.size() + content->texts.size() +
        content->polygons.size() + content->polylines.size() +
        content->circles.size() + content->arcs.size() + content->ellipses.size() +
        content->points.size() + content->leaders.size() +
        content->hatches.size() + content->nurbs.size() + content->dimensions.size());

    for (const auto& line : content->lines) {
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DLineRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        record->x1 = line.x1 + dx;
        record->y1 = line.y1 + dy;
        record->x2 = line.x2 + dx;
        record->y2 = line.y2 + dy;
        applyStrokeStyle(record, line.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DLineSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Line2D, record->memoryID, record });
    }

    for (const auto& text : content->texts) {
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DTextRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        record->x = text.x + dx;
        record->y = text.y + dy;
        record->textHeightCU = text.heightCU;
        record->rotationRadians = text.rotationRadians;
        record->colorRGBA12 = (text.style.hasStyle && text.style.hasColor)
            ? Cad2DColorFromABGR8(text.style.colorABGR) : kCad2DDefaultColorRGBA12;
        record->layerIndex = text.style.hasStyle ? resolveLayerIndex(text.style.layerKey) : 0;
        record->propertyMode = text.style.hasStyle ? text.style.propertyMode : 0;
        record->font = 0; // Imported text always renders with the embedded MSDF font.
        record->justification = static_cast<Cad2DTextJustification>(text.justification);
        record->setText(text.textUtf8);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DTextSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Text2D, record->memoryID, record });
    }

    for (const auto& polygon : content->polygons) {
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DPolygonRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        record->lineSegmentCount = polygon.segmentCount;
        record->centerX = polygon.centerX + dx;
        record->centerY = polygon.centerY + dy;
        record->radius = polygon.radius;
        record->rotationDegrees = polygon.rotationDegrees;
        applyStrokeStyle(record, polygon.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DPolygonSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Polygon2D, record->memoryID, record });
    }

    for (const auto& polyline : content->polylines) {
        if (polyline.points.size() < 2) continue;
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DPolylineRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        std::vector<Cad2DPoint2D> pts;
        pts.reserve(polyline.points.size());
        for (const auto& pt : polyline.points) pts.push_back({ pt.x + dx, pt.y + dy });
        record->setPoints(pts);
        record->isClosed = (polyline.isClosed && pts.size() >= 3) ? 1u : 0u;
        applyStrokeStyle(record, polyline.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DPolylineSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Polyline2D, record->memoryID, record });
    }

    for (const auto& circle : content->circles) {
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DCircleRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        record->centerX = circle.centerX + dx;
        record->centerY = circle.centerY + dy;
        record->radius = circle.radius;
        applyStrokeStyle(record, circle.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DCircleSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Circle2D, record->memoryID, record });
    }

    for (const auto& arc : content->arcs) {
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DArcRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        record->centerX = arc.centerX + dx;
        record->centerY = arc.centerY + dy;
        record->radiusX = arc.radiusX;
        record->radiusY = arc.radiusY;
        record->rotationRadians = arc.rotationRadians;
        record->startX = arc.startX + dx;
        record->startY = arc.startY + dy;
        record->endX = arc.endX + dx;
        record->endY = arc.endY + dy;
        applyStrokeStyle(record, arc.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DArcSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Arc2D, record->memoryID, record });
    }

    for (const auto& ellipse : content->ellipses) {
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DEllipseRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        record->centerX = ellipse.centerX + dx;
        record->centerY = ellipse.centerY + dy;
        record->radiusX = ellipse.radiusX;
        record->radiusY = ellipse.radiusY;
        record->rotationRadians = ellipse.rotationRadians;
        applyStrokeStyle(record, ellipse.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DEllipseSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Ellipse2D, record->memoryID, record });
    }

    for (const auto& pt : content->points) {
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DPointRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        record->x = pt.x + dx;
        record->y = pt.y + dy;
        record->sizePx = pt.sizePx;
        record->colorRGBA12 = (pt.style.hasStyle && pt.style.hasColor)
            ? Cad2DColorFromABGR8(pt.style.colorABGR) : kCad2DDefaultColorRGBA12;
        record->layerIndex = pt.style.hasStyle ? resolveLayerIndex(pt.style.layerKey) : 0;
        record->propertyMode = pt.style.hasStyle ? pt.style.propertyMode : 0;
        record->schemaVersion = VishwakarmaStorage::kGeometry2DPointSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Point2D, record->memoryID, record });
    }

    for (const auto& leader : content->leaders) {
        if (leader.points.size() < 2) continue;
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DLeaderRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        std::vector<Cad2DPoint2D> pts;
        pts.reserve(leader.points.size());
        for (const auto& p : leader.points) pts.push_back({ p.x + dx, p.y + dy });
        record->setPoints(pts);
        if (!leader.textUtf8.empty()) record->setText(leader.textUtf8);
        record->textHeightCU = leader.textHeightCU;
        record->arrowSizeCU = leader.arrowSizeCU;
        applyStrokeStyle(record, leader.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DLeaderSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Leader2D, record->memoryID, record });
    }

    for (const auto& hatch : content->hatches) {
        if (hatch.loops.empty()) continue;
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DHatchRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        std::vector<std::vector<Cad2DPoint2D>> loops;
        loops.reserve(hatch.loops.size());
        for (const auto& lp : hatch.loops) {
            std::vector<Cad2DPoint2D> pts;
            pts.reserve(lp.size());
            for (const auto& p : lp) pts.push_back({ p.x + dx, p.y + dy });
            loops.push_back(std::move(pts));
        }
        record->setLoops(loops);
        record->originX = hatch.originX + dx;
        record->originY = hatch.originY + dy;
        record->pattern = static_cast<Cad2DHatchPattern>(hatch.pattern <= 7u ? hatch.pattern : 1u);
        record->patternScale = hatch.patternScale;
        record->patternAngleDeg = hatch.patternAngleDeg;
        applyStrokeStyle(record, hatch.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DHatchSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Hatch2D, record->memoryID, record });
    }

    for (const auto& nurbs : content->nurbs) {
        if (nurbs.controlPoints.size() < 2) continue;
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DNurbsRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        std::vector<Cad2DNurbsControlPoint> cps;
        cps.reserve(nurbs.controlPoints.size());
        for (const auto& cp : nurbs.controlPoints) cps.push_back({ cp.x + dx, cp.y + dy, cp.weight });
        record->setControlPoints(cps);
        if (!nurbs.knots.empty()) record->setKnots(nurbs.knots);
        record->degree = nurbs.degree;
        record->isClosed = nurbs.isClosed ? 1u : 0u;
        applyStrokeStyle(record, nurbs.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DNurbsSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Nurbs2D, record->memoryID, record });
    }

    for (const auto& dim : content->dimensions) {
        auto* record = new (myTab->tabNo, ArenaPageType::World2D) Cad2DDimensionRecordCPU();
        record->memoryIDContainer = pageMemoryId;
        record->p1X = dim.p1X + dx;
        record->p1Y = dim.p1Y + dy;
        record->p2X = dim.p2X + dx;
        record->p2Y = dim.p2Y + dy;
        record->dimLineX = dim.dimLineX + dx;
        record->dimLineY = dim.dimLineY + dy;
        record->textHeightCU = dim.textHeightCU;
        record->arrowSizeCU = dim.arrowSizeCU;
        record->kind = static_cast<Cad2DDimensionKind>(dim.kind <= 3u ? dim.kind : 2u);
        if (!dim.textOverrideUtf8.empty()) record->setTextOverride(dim.textOverrideUtf8);
        applyStrokeStyle(record, dim.style);
        record->schemaVersion = VishwakarmaStorage::kGeometry2DDimensionSchemaVersion;
        importedObjects.push_back({ VishwakarmaStorage::ObjectType::Dimension2D, record->memoryID, record });
    }

    if (!importedObjects.empty()) {
        {
            std::lock_guard<std::mutex> lock(*myTab->storageObjectsMutex);
            myTab->storageObjects2D.reserve(myTab->storageObjects2D.size() + importedObjects.size());
            for (const StoredObject2D& entry : importedObjects) {
                myTab->storageObjects2D.push_back(entry);
                if (entry.objectType == VishwakarmaStorage::ObjectType::Text2D) {
                    myTab->textObjects2D.push_back(static_cast<Cad2DTextRecordCPU*>(entry.object));
                }
            }
        }
        myTab->allIDsInThisTab.reserve(myTab->allIDsInThisTab.size() + importedObjects.size());
        for (const StoredObject2D& entry : importedObjects) {
            myTab->allIDsInThisTab.push_back(entry.memoryId);
            RecordObjectChange(*myTab, entry.memoryId, TransactionOpType::Insert, entry.objectType);
        }
        Cad2DEnqueueObjectsBatchForGpu(*myTab, importedObjects);
    }

    // DXF blocks -> Asset2D. Each definition's master geometry (block frame) is stored hidden;
    // each insert stamps an instance onto the page with its scale / rotation baked into the
    // members: Cad2DInstantiateAsset maps member = insert + R(rot) * S(scale) * (master - base).
    std::unordered_map<uint32_t, uint64_t> definitionByKey;
    definitionByKey.reserve(content->assetDefinitions.size());
    for (const auto& definition : content->assetDefinitions) {
        const uint64_t definitionId = Cad2DCreateAssetDefinitionFromImported(*myTab, definition, layerKeyToIndex);
        if (definitionId != 0) definitionByKey[definition.key] = definitionId;
    }

    std::vector<Cad2DAssetInstanceRequest> instanceRequests;
    instanceRequests.reserve(content->assetInserts.size());
    for (const auto& insert : content->assetInserts) {
        auto it = definitionByKey.find(insert.key);
        if (it == definitionByKey.end()) continue;
        instanceRequests.push_back({ it->second, insert.x + dx, insert.y + dy,
            insert.scaleX, insert.scaleY, insert.rotationDegrees });
    }
    const size_t placedInserts = Cad2DInstantiateAssetsBatch(*myTab, pageMemoryId, instanceRequests);

    TransactionCommit(*myTab);

    std::cout << "[dxf-importer] Created " << createdLayers.size() << " layers, "
              << content->lines.size() << " lines, "
              << content->texts.size() << " texts, " << content->polygons.size()
              << " polygons, " << content->polylines.size() << " polylines, "
              << content->circles.size() << " circles, " << content->arcs.size() << " arcs, "
              << content->ellipses.size() << " ellipses, " << content->points.size() << " points, "
              << content->leaders.size() << " leaders, " << content->hatches.size() << " hatches, "
              << content->nurbs.size() << " nurbs, " << content->dimensions.size() << " dimensions, "
              << definitionByKey.size() << " asset definitions and "
              << placedInserts << " inserts in the open Page2D." << std::endl; // Flush: rare event, aids diagnosis.

#ifdef _DEBUG
    // Queued after every element above: the copy thread reports counts + bounding box
    // once the whole import has actually been ingested into the CPU records.
    EnqueueCad2DIngestStatsReport(myTab->tabID, pageMemoryId);
#endif
}

static void BeginPrimitive3DPlacement(DATASETTAB* targetTab, VishwakarmaStorage::ObjectType objectType) {
    if (!targetTab || !VishwakarmaStorage::IsGeometry3DObjectType(objectType)) return;

    Cad2DCancelCreation(*targetTab);
    const uint64_t sceneMemoryId = EnsureActiveScene3D(targetTab);
    if (sceneMemoryId != 0) {
        OpenInternalSubTab(targetTab, sceneMemoryId);
    }
    targetTab->activePrimitive3DPlacementType.store(
        VishwakarmaStorage::ToNumber(objectType), std::memory_order_release);
}

static void CancelPrimitive3DPlacement(DATASETTAB& tab) {
    tab.activePrimitive3DPlacementType.store(
        VishwakarmaStorage::ToNumber(VishwakarmaStorage::ObjectType::Unknown),
        std::memory_order_release);
    // The anchor belongs to the running command, so it dies with it - exactly as
    // ClearLineCreationState drops the 2D tools' private previous points.
    tab.snapHasPlacementAnchor3D = false;
}

static bool HandlePrimitive3DPlacementInput(DATASETTAB& tab, const ACTION_DETAILS& input) {
    const auto objectType = static_cast<VishwakarmaStorage::ObjectType>(
        tab.activePrimitive3DPlacementType.load(std::memory_order_acquire));
    if (objectType == VishwakarmaStorage::ObjectType::Unknown) return false;
    if (!VishwakarmaStorage::IsGeometry3DObjectType(objectType)) {
        CancelPrimitive3DPlacement(tab);
        return false;
    }

    if (input.actionType == ACTION_TYPE::KEYDOWN && input.x == VK_ESCAPE) {
        CancelPrimitive3DPlacement(tab);
        return true;
    }

    if (input.actionType != ACTION_TYPE::LBUTTONDOWN || tab.isAltDown) return false;

    XMFLOAT3 placementPoint{};
    if (Scene3DPlacementPointFromInput(tab, input, placementPoint)) {
        CreatePrimitiveGeometryElement(&tab, objectType, placementPoint);
        // The point just committed becomes the anchor the NEXT placement's ortho constraint is
        // measured from, so a run of primitives can be laid out on an exact axis.
        tab.snapPlacementAnchor3D = placementPoint;
        tab.snapHasPlacementAnchor3D = true;
    }
    return true;
}

// --- Zoom Window mode (Commands::ZOOM_WINDOW) ---------------------------------------------------
// Works like primitive placement: arming the mode makes the render thread trail the command icon
// next to the cursor, then two clicks define the rectangle to zoom onto. ESC cancels. Applies to
// whichever view is active: Scene3D camera or Page2D view.
static void CancelZoomWindowMode(DATASETTAB& tab) {
    tab.zoomWindowMode.store(false, std::memory_order_release);
    tab.zoomWindowHasFirstCorner = false;
}

static void BeginZoomWindowMode(DATASETTAB* targetTab) {
    if (!targetTab) return;
    CancelPrimitive3DPlacement(*targetTab);
    Cad2DCancelCreation(*targetTab);
    targetTab->zoomWindowHasFirstCorner = false;
    targetTab->zoomWindowMode.store(true, std::memory_order_release);
}

static bool HandleZoomWindowInput(DATASETTAB& tab, const ACTION_DETAILS& input) {
    if (!tab.zoomWindowMode.load(std::memory_order_acquire)) return false;

    // A tool started after us wins: primitive placement or any 2D creation mode cancels this mode.
    const bool anyCad2DCreationMode = tab.cad2d &&
        (tab.cad2d->lineCreationMode.load(std::memory_order_acquire) ||
         tab.cad2d->polylineCreationMode.load(std::memory_order_acquire) ||
         tab.cad2d->polygonCreationMode.load(std::memory_order_acquire) ||
         tab.cad2d->rectangleCreationMode.load(std::memory_order_acquire) ||
         tab.cad2d->pointCreationMode.load(std::memory_order_acquire) ||
         tab.cad2d->trimMode.load(std::memory_order_acquire) ||
         tab.cad2d->extendMode.load(std::memory_order_acquire) ||
         tab.cad2d->stretchMode.load(std::memory_order_acquire) ||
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
         tab.cad2d->transform2DKind.load(std::memory_order_acquire) != 0);
    if (anyCad2DCreationMode || static_cast<VishwakarmaStorage::ObjectType>(
            tab.activePrimitive3DPlacementType.load(std::memory_order_acquire)) !=
            VishwakarmaStorage::ObjectType::Unknown) {
        CancelZoomWindowMode(tab);
        return false;
    }

    if (input.actionType == ACTION_TYPE::KEYDOWN && input.x == VK_ESCAPE) {
        CancelZoomWindowMode(tab);
        return true;
    }
    if (input.actionType != ACTION_TYPE::LBUTTONDOWN || tab.isAltDown) return false;
    if (IsOverRightOverlay(tab, input.x)) return false;

    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
    if (!GetVisibleSceneViewportForTab(tab, viewportWidth, viewportHeight, viewportTop)) return true;
    if (input.x < 0 || input.x >= viewportWidth ||
        input.y < viewportTop || input.y >= viewportTop + viewportHeight) {
        return true; // Click outside the scene area; keep waiting for a corner.
    }

    if (!tab.zoomWindowHasFirstCorner) {
        tab.zoomWindowFirstX = input.x;
        tab.zoomWindowFirstY = input.y;
        tab.zoomWindowHasFirstCorner = true;
        return true;
    }

    const int firstX = tab.zoomWindowFirstX, firstY = tab.zoomWindowFirstY;
    CancelZoomWindowMode(tab);
    if (Cad2DIsActivePage2D(tab)) {
        Cad2DZoomToWindow(tab, firstX, firstY, input.x, input.y);
    } else {
        ZoomSceneToWindow(tab, firstX, firstY, input.x, input.y);
    }
    return true;
}

// Pass a batch to defer the hand-over (bulk creation); nullptr registers immediately as before.
inline void addRandomGeometryElement(DATASETTAB* targetTab, GeneratedGeometryBatch* batch = nullptr) {
	if (!targetTab) return; //Safety against NULL pointer dereference.
    GeometryData geometry;// These will hold the data of the randomly created shape.
    META_DATA* object = nullptr;
    VishwakarmaStorage::ObjectType objectType = VishwakarmaStorage::ObjectType::Unknown;

    // Randomly select a shape type (0-14 for the 15 shapes available).
    // We use the GetRNG() helper function already available in "डेटा-सामान्य-3D.h".
    std::uniform_int_distribution<int> shapeDist(0, 14);
    int shapeType = shapeDist(GetRNG());

    // Note: Ensure your shape constructors (new PYRAMID()) use the correct memoryGroupNo if needed.
    // For now, assuming they use default or we will fix memory grouping later. TODO

    switch (shapeType) {// Create and randomize the chosen shape.
        /* Important information, even though we are creating new shapes using "new" keyword,
        The memory allocation is done on our custom memory manager. Which will clean itself,
        when the tab is closed or destroyed. This prevents memory leaks in long-running applications. 
        Currently, it seems to be leaking memory, but it is NOT !*/
    case 0: {
        PYRAMID* shape = new (targetTab->tabNo, ArenaPageType::World3D) PYRAMID();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = PYRAMID::storageObjectType;
        break;
    }
    case 1: {
        CUBOID* shape = new (targetTab->tabNo, ArenaPageType::World3D) CUBOID();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = CUBOID::storageObjectType;
        break;
    }
    case 2: {
        CONE* shape = new (targetTab->tabNo, ArenaPageType::World3D) CONE();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = CONE::storageObjectType;
        break;
    }
    case 3: {
        CYLINDER* shape = new (targetTab->tabNo, ArenaPageType::World3D) CYLINDER();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = CYLINDER::storageObjectType;
        break;
    }
    case 4: {
        PARALLELEPIPED* shape = new (targetTab->tabNo, ArenaPageType::World3D) PARALLELEPIPED();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = PARALLELEPIPED::storageObjectType;
        break;
    }
    case 5: {
        SPHERE* shape = new (targetTab->tabNo, ArenaPageType::World3D) SPHERE();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = SPHERE::storageObjectType;
        break;
    }
    case 6: {
        FRUSTUM_OF_PYRAMID* shape = new (targetTab->tabNo, ArenaPageType::World3D) FRUSTUM_OF_PYRAMID();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = FRUSTUM_OF_PYRAMID::storageObjectType;
        break;
    }
    case 7: {
        FRUSTUM_OF_CONE* shape = new (targetTab->tabNo, ArenaPageType::World3D) FRUSTUM_OF_CONE();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = FRUSTUM_OF_CONE::storageObjectType;
        break;
    }
    case 8: {
        PIPE* shape = new (targetTab->tabNo, ArenaPageType::World3D) PIPE();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = PIPE::storageObjectType;
        break;
    }
    case 9: {
        TORUS* shape = new (targetTab->tabNo, ArenaPageType::World3D) TORUS();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = TORUS::storageObjectType;
        break;
    }
    case 10: {
        ELLIPSOID* shape = new (targetTab->tabNo, ArenaPageType::World3D) ELLIPSOID();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = ELLIPSOID::storageObjectType;
        break;
    }
    case 11: {
        ELBOW* shape = new (targetTab->tabNo, ArenaPageType::World3D) ELBOW();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = ELBOW::storageObjectType;
        break;
    }
    case 12: {
        TEE* shape = new (targetTab->tabNo, ArenaPageType::World3D) TEE();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = TEE::storageObjectType;
        break;
    }
    case 13: {
        FLANGE* shape = new (targetTab->tabNo, ArenaPageType::World3D) FLANGE();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = FLANGE::storageObjectType;
        break;
    }
    case 14: {
        LINE_MEMBER* shape = new (targetTab->tabNo, ArenaPageType::World3D) LINE_MEMBER();
        shape->Randomize();
        geometry = shape->GetGeometry();
        object = shape;
        objectType = LINE_MEMBER::storageObjectType;
        break;
    }
    }
    RegisterGeneratedGeometryElement(targetTab, objectType, object, std::move(geometry), batch);
}

void विश्वकर्मा(uint64_t tabID) { //Main logic/engineering thread. The ringmaster of the application.
    std::cout << "Main Logic Thread विश्वकर्मा started." << std::endl;
    if (tabID >= MV_MAX_TABS) return;

    DATASETTAB* myTab = &allTabs[tabID];
    myTab->engineeringReleased.store(false, std::memory_order_release);
    InitTransactionLogForTab(*myTab);
    std::chrono::steady_clock::time_point lastPyramidAddTime;
    lastPyramidAddTime = std::chrono::steady_clock::now();// Initialize the timer

    if (myTab->autoGenerateRandomGeometry.load(std::memory_order_acquire) || myTab->storageFilePath.empty()) {
        EnsureDefaultLogicalHierarchy(myTab);
        OpenInitialLogicalContainerSubTabs(myTab);
    }

    // Generate initial random geometry only for unsaved/dev tabs. Loaded .bha tabs keep their stored contents.
    if (myTab->autoGenerateRandomGeometry.load(std::memory_order_acquire)) {
        for (int k = 0; k < 10; ++k) addRandomGeometryElement(myTab);
    }

    uint64_t frameCounter = 0;

    while (!shutdownSignal) { // This is our primary application loop.
        auto frameStart = std::chrono::high_resolution_clock::now();
        
        if (myTab->closeRequested.load(std::memory_order_acquire)) break;

		// Automatic camera rotation for troubleshooting. Toggle using "r". To be removed later or made optional in UI.
        if (myTab->autoCameraRotation) {
            UpdateCameraOrbit(myTab->camera); // Fallback camera (content without any sub-tab).
            // Every Viewport onto a Scene3D orbits its own camera independently.
            uint16_t* orbitList = myTab->publishedSubTabIndexes.load(std::memory_order_acquire);
            const uint16_t orbitCount = myTab->publishedSubTabCount.load(std::memory_order_acquire);
            for (uint16_t i = 0; orbitList && i < orbitCount; ++i) {
                const uint16_t slot = orbitList[i];
                if (myTab->subTabs[slot].containerType == VishwakarmaStorage::ObjectType::Scene3D) {
                    UpdateCameraOrbit(myTab->viewports[slot].camera);
                }
            }
        }
        
        // Check timer and add a new pyramid every second.
        auto currentTime = std::chrono::steady_clock::now();
        if (myTab->autoGenerateRandomGeometry.load(std::memory_order_acquire) &&
            std::chrono::duration_cast<std::chrono::seconds>(currentTime - lastPyramidAddTime).count() >= 1) {
            addRandomGeometryElement(myTab);
            ACTION_DETAILS createLine2D{};
            createLine2D.actionType = ACTION_TYPE::CREATE_LINE2D;
            createLine2D.source = INPUT_SOURCE::SYSTEM;
            createLine2D.timestamp = GetTickCount64();
            myTab->todoCPUQueue->push(createLine2D);
            lastPyramidAddTime = currentTime; // Reset the timer
            // Optional: Log to prove background work is happening
            // std::cout << "Tab " << tabIndex << " generated object." << std::endl;
        }

        // Process User Inputs First (Lightweight: Camera, Selection, Throttling)
        ACTION_DETAILS input;
        int inputCount = 0;  // For throttling detection
        auto inputStart = std::chrono::steady_clock::now();
		bool isOrbiting = false, isPanning = false; // Track if we are in orbit/panning based on mouse state and modifiers.
        float distance = 0.0;
        float dx, dy, vx, vy, vz;

        while (myTab->userInputQueue->try_pop(input)) {
            inputCount++;
            // Throttle: Skip intermediate MOUSEMOVE if >200/sec (check timestamp/rate)
            if (input.actionType == ACTION_TYPE::MOUSEMOVE && inputCount > 200) { continue; }  // Simple rate limit

            if (HandleZoomWindowInput(*myTab, input)) { continue; }
            if (Cad2DHandleInput(*myTab, input)) { continue; }
            if (HandlePrimitive3DPlacementInput(*myTab, input)) { continue; }

            // Camera of the view this input targets (per-view for Scene3D sub-tabs).
            CameraState& cam = ActiveSceneCamera(*myTab);

            // Handle based on type
            switch (input.actionType) {
            case ACTION_TYPE::MOUSEMOVE:
                isPanning = myTab->mouseMiddleDown && myTab->isShiftDown;
                // Orbit if Middle Mouse is down, but NOT panning, OR if Alt+Left Click
                isOrbiting = (!isPanning && myTab->mouseMiddleDown) || (myTab->mouseLeftDown && myTab->isAltDown);
                if (isOrbiting || isPanning) {
                    myTab->selection.lastNavInteractionMs.store(GetTickCount64(), std::memory_order_release);
                }

                dx = float(input.x - myTab->lastMouseX);
                dy = float(input.y - myTab->lastMouseY);

                // Calculate Vector from Target to Camera (View Vector)
                vx = cam.position.x - cam.target.x;
                vy = cam.position.y - cam.target.y;
                vz = cam.position.z - cam.target.z;
                distance = std::sqrt(vx * vx + vy * vy + vz * vz);

                if (isPanning) {// PANNING IMPLEMENTATION
                    // Pan Speed should scale with distance (zooming out makes pan faster)
                    float panSpeed = distance * 0.001f;

                    // Calculate Forward View Vector (Normalized). We need the direction looking AT the target
                    float invDist = 1.0f / (distance + 0.0001f); // Avoid div by zero
                    float fx = -vx * invDist;
                    float fy = -vy * invDist;
                    float fz = -vz * invDist;
                    // Calculate Right Vector (Cross Product of Forward and World Up)
                    // Assuming World Up is Z+ (0, 0, 1) based on your Orbit Math
                    float rx = fy;      // (fy * 1) - (fz * 0)
                    float ry = -fx;     // (fz * 0) - (fx * 1)
                    float rz = 0.0f;    // (fx * 0) - (fy * 0)
                    float rLen = std::sqrt(rx * rx + ry * ry);// Normalize Right Vector
                    if (rLen > 0.0001f) { rx /= rLen; ry /= rLen; }

                    // Calculate Camera Up Vector (Cross Product of Right and Forward)
                    // This creates the "Screen Up" vector perpendicular to view
                    float ux = (ry * fz) - (rz * fy);
                    float uy = (rz * fx) - (rx * fz);
                    float uz = (rx * fy) - (ry * fx);

                    // Apply Movement. Move Left/Right: -dx along Right Vector
                    // Move Up/Down: +dy along Camera Up Vector (Screen space Y is usually inverted, check preference)
                    float moveX = (rx * dx * panSpeed) + (ux * dy * panSpeed);
                    float moveY = (ry * dx * panSpeed) + (uy * dy * panSpeed);
                    float moveZ = (rz * dx * panSpeed) + (uz * dy * panSpeed);

                    // Apply to BOTH Position and Target to maintain view direction
                    cam.position.x += moveX;
                    cam.position.y += moveY;
                    cam.position.z += moveZ;

                    cam.target.x += moveX;
                    cam.target.y += moveY;
                    cam.target.z += moveZ;
                }
                else if (isOrbiting) {// Orbit / Rotate around Focal Point (Target)
                    float sensitivity = 0.005f; // Adjust rotation speed here
                    dx = (input.x - myTab->lastMouseX) * sensitivity;
                    dy = (input.y - myTab->lastMouseY) * sensitivity;

                    // Calculate vector from Target to Camera (The Radius vector)
                    vx = cam.position.x - cam.target.x;
                    vy = cam.position.y - cam.target.y;
                    vz = cam.position.z - cam.target.z;

                    // Convert to Spherical Coordinates. radius (distance), theta (azimuth), phi (elevation)
                    float radius = std::sqrt(vx * vx + vy * vy + vz * vz);
                    float theta = std::atan2(vy, vx);     // Angle in XY plane
                    if (radius < 0.0001f) radius = 0.0001f;
                    float phi = std::acos(vz / radius);   // Angle from Z axis (Up)

                    theta -= dx;// Apply Mouse Delta. Note: Sign +/- depends on desired control inversion
                    phi -= dy;

                    // Clamp Phi (Elevation) to prevent camera flipping upside down
                    // Keep it between 1 degree and 179 degrees (0.01 to PI - 0.01)
                    float epsilon = 0.01f;
                    float pi = 3.1415926535f;
                    if (phi < epsilon) phi = epsilon;
                    if (phi > pi - epsilon) phi = pi - epsilon;
                    
                    float nx = radius * std::sin(phi) * std::cos(theta);// Convert back to Cartesian Coordinates
                    float ny = radius * std::sin(phi) * std::sin(theta);
                    float nz = radius * std::cos(phi);

                    // Update Camera Position relative to Target
                    cam.position.x = cam.target.x + nx;
                    cam.position.y = cam.target.y + ny;
                    cam.position.z = cam.target.z + nz;

                    // Flag to Copy Thread that camera changed (if your engine requires explicit dirty flags)
                    // std::lock_guard<std::mutex> lock(toCopyThreadMutex);
                    // commandToCopyThreadQueue.push({ CommandToCopyThreadType::UPDATE_CAMERA, ... });
                }
				// Camera Safety Check to ensure camera and target are not at the same, crashing view matrix calculation.
                vx = cam.position.x - cam.target.x;
                vy = cam.position.y - cam.target.y;
                vz = cam.position.z - cam.target.z;
                if (vx * vx + vy * vy + vz * vz < 0.000001f) {
                    cam.position.z += 0.001f;}// tiny nudge along camera up
                
                // Standard Mouse Update
                if (myTab->mouseLeftDown && !isOrbiting && !isPanning) {
                    // Drag logic (selection box etc.)
                    // Push to commandToCopyThreadQueue if view changes dirty geometry.
                }

                myTab->lastMouseX = input.x;
                myTab->lastMouseY = input.y;
                // Coalesced like the 2D half: the object scan behind this is far too heavy to run
                // once per mouse report (section 8).
                myTab->snapHoverPending = true;
                myTab->snapHoverInput = input;
                // Check if in render area (vs UI): compare input.x/y against the Viewport's rect.
                break;
            case ACTION_TYPE::MOUSEWHEEL:
            {
                // Wheel over the right icon bar / properties pane must not zoom the scene camera.
                if (IsOverRightOverlay(*myTab, input.x)) break;
                float wheelSteps = input.delta / (float)WHEEL_DELTA; // Since new mouse send lots of events ?

                // Calculate the vector from Target to Position
                float dx = cam.position.x - cam.target.x;
                float dy = cam.position.y - cam.target.y;
                float dz = cam.position.z - cam.target.z;
                distance = std::sqrt(dx * dx + dy * dy + dz * dz);// Calculate current distance from target

                // Determine Zoom Factor. Standard mouse wheel delta is 120. 
                // Delta > 0 (Wheel Forward) -> Zoom IN  (Factor < 1.0). Delta < 0 (Wheel Back)    -> Zoom OUT (Factor > 1.0)
				//float zoomFactor = (input.delta > 0) ? 0.9f : 1.1f; // Binary zoom. Not smooth.                
                float zoomFactor = std::pow(0.9f, wheelSteps);// Smooth zoom instead of binary zoom
                float newDistance = distance * zoomFactor;// Apply Zoom

                // Safety Clamping. Prevent getting stuck at 0 (locking the camera) or going too far
                if (newDistance < 1.0f) newDistance = 1.0f;
                if (newDistance > cam.farZ - 10.0f) newDistance = cam.farZ - 10.0f;

                // Keep the point under the cursor visually anchored while changing distance.
                if (distance > 0.002f) {
                    float scale = newDistance / distance;
                    bool appliedCursorZoom = false;
                    int viewportWidth = 0, viewportHeight = 0, viewportTop = 0;
                    if (GetVisibleSceneViewportForTab(*myTab, viewportWidth, viewportHeight, viewportTop)) {
                        const float mouseX = std::clamp((float)input.x, 0.0f, (float)viewportWidth);
                        const float mouseY = std::clamp((float)(input.y - viewportTop), 0.0f, (float)viewportHeight);
                        const float ndcX = mouseX / (float)viewportWidth * 2.0f - 1.0f;
                        const float ndcY = 1.0f - mouseY / (float)viewportHeight * 2.0f;
                        const float aspect = (float)viewportWidth / (float)viewportHeight;
                        const float tanHalfFov = std::tan(cam.fov * 0.5f);

                        DirectX::XMVECTOR eye = DirectX::XMLoadFloat3(&cam.position);
                        DirectX::XMVECTOR target = DirectX::XMLoadFloat3(&cam.target);
                        DirectX::XMVECTOR worldUp = DirectX::XMLoadFloat3(&cam.up);
                        DirectX::XMVECTOR forward = DirectX::XMVector3Normalize(DirectX::XMVectorSubtract(target, eye));
                        DirectX::XMVECTOR right = DirectX::XMVector3Cross(worldUp, forward);
                        if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(right)) > 0.000001f) {
                            right = DirectX::XMVector3Normalize(right);
                            DirectX::XMVECTOR viewUp = DirectX::XMVector3Cross(forward, right);
                            DirectX::XMVECTOR ray = DirectX::XMVectorAdd(forward,
                                DirectX::XMVectorAdd(
                                    DirectX::XMVectorScale(right, ndcX * tanHalfFov * aspect),
                                    DirectX::XMVectorScale(viewUp, ndcY * tanHalfFov)));
                            ray = DirectX::XMVector3Normalize(ray);

                            const float denom = DirectX::XMVectorGetX(DirectX::XMVector3Dot(ray, forward));
                            if (std::abs(denom) > 0.000001f) {
                                DirectX::XMVECTOR focusPoint =
                                    DirectX::XMVectorAdd(eye, DirectX::XMVectorScale(ray, distance / denom));
                                eye = DirectX::XMVectorAdd(focusPoint,
                                    DirectX::XMVectorScale(DirectX::XMVectorSubtract(eye, focusPoint), scale));
                                target = DirectX::XMVectorAdd(focusPoint,
                                    DirectX::XMVectorScale(DirectX::XMVectorSubtract(target, focusPoint), scale));
                                DirectX::XMStoreFloat3(&cam.position, eye);
                                DirectX::XMStoreFloat3(&cam.target, target);
                                appliedCursorZoom = true;
                            }
                        }
                    }
                    if (!appliedCursorZoom) {
                        cam.position.x = cam.target.x + (dx * scale);
                        cam.position.y = cam.target.y + (dy * scale);
                        cam.position.z = cam.target.z + (dz * scale);
                    }
                }

                //std::cout << "Zoom Updated. New Distance: " << newDistance << "\n";// Debug logging (Optional)
                myTab->selection.lastNavInteractionMs.store(GetTickCount64(), std::memory_order_release);
                // Recenter the orbit pivot on the nearest surface under the cursor (async GPU pick).
                RequestScenePick(*myTab, input.x, input.y, PickPurpose::Recenter);
                break;
            }
            case ACTION_TYPE::LBUTTONDOWN:
                myTab->mouseLeftDown = true;
                // Plain left click selects the object under the cursor (Alt+Left is orbit). Clicks over
                // the right icon bar / properties pane never touch the scene (propertiesPane.md §6).
                if (!myTab->isAltDown && !IsOverRightOverlay(*myTab, input.x)) {
                    RequestScenePick(*myTab, input.x, input.y, PickPurpose::Select);
                }
                break;
            case ACTION_TYPE::LBUTTONUP:
                myTab->mouseLeftDown = false;
                break;
            case ACTION_TYPE::MBUTTONDOWN:
                myTab->mouseMiddleDown = true;
                break;
            case ACTION_TYPE::MBUTTONUP:
                myTab->mouseMiddleDown = false;
                break;
            case ACTION_TYPE::KEYDOWN:
                if (myTab->isCtrlDown && input.x == 'Z') {
                    ACTION_DETAILS todo{};
                    todo.actionType = ACTION_TYPE::UNDO;
                    todo.source = INPUT_SOURCE::KEYBOARD;
                    todo.timestamp = GetTickCount64();
                    myTab->todoCPUQueue->push(todo);
                }
                else if (myTab->isCtrlDown && input.x == 'Y') {
                    ACTION_DETAILS todo{};
                    todo.actionType = ACTION_TYPE::REDO;
                    todo.source = INPUT_SOURCE::KEYBOARD;
                    todo.timestamp = GetTickCount64();
                    myTab->todoCPUQueue->push(todo);
                }
                else if (input.x == VK_DELETE && !myTab->isCtrlDown && !myTab->isAltDown) {
                    ACTION_DETAILS todo{};
                    todo.actionType = ACTION_TYPE::DELETE_SELECTED;
                    todo.source = INPUT_SOURCE::KEYBOARD;
                    todo.timestamp = GetTickCount64();
                    myTab->todoCPUQueue->push(todo);
                }
                else if (input.x == 'P') {  // Example mapping
                    ACTION_DETAILS todo;
                    todo.actionType = ACTION_TYPE::CREATEPYRAMID;
                    // Fill other fields...
                    myTab->todoCPUQueue->push(todo);
                }
                else if (input.x == 18) {myTab->isAltDown = true;} // 18 is VK_MENU (ALT)
                else if (input.x == 16) {myTab->isShiftDown = true;} // SHIFT (VK_SHIFT)
                else if (input.x == 17) {myTab->isCtrlDown = true;} // CTRL (VK_CONTROL)
                /* The industry-standard snapping keys, so muscle memory transfers (snapping.md
                section 13). Cad2DHandleInput consumes these first when the view is a Page2D, so
                what reaches here is always the 3D scene's copy of the same two switches. */
                else if (input.x == VK_F3) { ApplySnapToggle(*myTab, true, kSnapTodoMasterSwitch); }
                else if (input.x == VK_F8) { ApplySnapToggle(*myTab, true, kSnapTodoOrtho); }
                else if (input.x == VK_F7) { ApplySnapToggle(*myTab, false, kSnapTodoGrid); }
                break;
            case ACTION_TYPE::KEYUP:
                if (input.x == 18) { myTab->isAltDown = false;}// 18 is VK_MENU (ALT)
                else if (input.x == 16) { myTab->isShiftDown = false; } // SHIFT
                else if (input.x == 17) { myTab->isCtrlDown = false; } // CTRL (VK_CONTROL)
                break;

            case ACTION_TYPE::SYNC_MODIFIERS:
                myTab->isCtrlDown = (input.x & kModifierCtrlBit) != 0;
                myTab->isShiftDown = (input.x & kModifierShiftBit) != 0;
                myTab->isAltDown = (input.x & kModifierAltBit) != 0;
                break;

            case ACTION_TYPE::CHAR:
				if (input.x == 67 || input.x == 99) { cam.Initialize(); } // 'c' & "C". Reset camera.
#ifdef _DEBUG
                /* EVERY KEY BELOW IS A TEMPORARY DEBUG / STRESS KEY, and the whole block is
                Debug-only for one reason: these are unmodified single letters that a Release
                user reaches by simply typing into the viewport. "B" appends 100,000 lines to
                their drawing, "e" modifies every line on it, "m" moves every object in the
                Scene3D and "n" re-meshes it - each of which PERSISTS. Gate the block as a
                block: guarding only some of them leaves the rest looking like an oversight
                rather than a decision. The camera reset above
                stays out of the guard - it is a user convenience, not a stress key.
                Page2D text entry never reaches here: Cad2DHandleInput consumes CHAR while a
                text object is being typed, and `continue`s before this switch. */
				//Temporary Debug Key: Toggle Auto Camera Rotation with "r" key.
                if (input.x == 82 || input.x == 114) // 'r' & "R"
                {
                    myTab->autoCameraRotation = !myTab->autoCameraRotation; 
                }
                // Temporary Debug Key: bulk-generate geometry with "g", to exercise the copy
                // thread's import path at scale (graphics.md, 10M plan). Shift+G goes 10x bigger.
                // Everything lands in ONE queue push burst, so it drives the drain cap, the upload
                // ring and the per-chunk publish exactly the way a real model import does.
                if (input.x == 71 || input.x == 103) { // 'G' & 'g'
                    const int bulkCount = (input.x == 71) ? 100000 : 10000;
                    // Hand the copy thread 100 objects at a time. One-at-a-time registration let
                    // it drain ~5 commands per batch and clone a whole page for each handful:
                    // ~10 GB of clone traffic for 10k objects. At 100 per burst that is one clone
                    // per 100 objects instead of one per 5.
                    constexpr size_t kStressBurst = 100;
                    const auto bulkStart = std::chrono::steady_clock::now();
                    GeneratedGeometryBatch bulkBatch;
                    for (int i = 0; i < bulkCount; ++i) {
                        addRandomGeometryElement(myTab, &bulkBatch);
                        if (bulkBatch.copyCommands.size() >= kStressBurst) {
                            FlushGeneratedGeometryBatch(myTab, bulkBatch);
                        }
                    }
                    FlushGeneratedGeometryBatch(myTab, bulkBatch); // Partial tail burst.
                    const auto bulkMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - bulkStart).count();
                    std::cout << "[gpu][stress] queued " << bulkCount << " objects in "
                              << bulkMs << " ms (bursts of " << kStressBurst << ")" << std::endl;
                }
                /* Temporary Debug Key: "m" moves every object in the active Scene3D, as a
                TRANSFORM-ONLY edit - a world matrix with EMPTY vertex/index vectors, which is
                exactly what IsTransformOnlyEdit detects (graphics.md, 10M plan Step 4). Sibling of
                the "g" stress key above, and kept for the same reason: no shipping producer emits
                these yet (every generator bakes world positions into its vertices), so this is the
                only way to exercise the move fast path. Watch the heartbeat - `moves` must climb
                while `clones` and `cloneMB` stay perfectly flat. It is what caught Pass 1 and the
                append-candidate scan still dragging a page into the clone set. */
                if (input.x == 77 || input.x == 109) { // 'M' & 'm'
                    const uint64_t container = InputViewContainerId(*myTab);
                    std::vector<CommandToCopyThread> moves;
                    // Each press must send a DIFFERENT matrix, else passes 2+ rewrite the same
                    // transform and nothing visibly changes - which would make "clones stayed flat"
                    // indistinguishable from "the move path silently does nothing".
                    static int movePass = 0;
                    ++movePass;
                    if (container != 0) {
                        for (const StoredGeometryObject3D& stored : myTab->storageObjects3D) {
                            if (!stored.object || stored.object->memoryIDContainer != container) continue;
                            GeometryData transformOnly; // No vertices, no indices: THE encoding.
                            transformOnly.id = stored.memoryId;
                            DirectX::XMStoreFloat4x4(&transformOnly.worldMatrix,
                                DirectX::XMMatrixTranslation(0.0f, 0.0f, movePass * 4.0f));
                            CommandToCopyThread command;
                            command.type = CommandToCopyThreadType::MODIFY;
                            command.geometry = std::move(transformOnly);
                            command.id = stored.memoryId;
                            command.tabID = myTab->tabID;
                            command.containerMemoryId = container;
                            moves.push_back(std::move(command));
                        }
                        std::lock_guard<std::mutex> lock(toCopyThreadMutex);
                        for (CommandToCopyThread& command : moves) {
                            commandToCopyThreadQueue.push(std::move(command));
                        }
                    }
                    toCopyThreadCV.notify_one();
                    std::cout << "[gpu][stress] queued " << moves.size()
                              << " transform-only moves" << std::endl;
                }
                /* Temporary Debug Key: "n" re-meshes every object in the active Scene3D - a
                GEOMETRY-CHANGED MODIFY, which soft-deletes the object's placement record and
                appends a fresh one. That is the only thing in the app that manufactures holeBytes,
                so it is how the page-compaction threshold gets exercised (graphics.md,
                "Defragmentation logic"): press once to punch the holes, again to watch `compacted`
                tick while cloneMB grows by far less than a whole page. */
                if (input.x == 78 || input.x == 110) { // 'N' & 'n'
                    const uint64_t container = InputViewContainerId(*myTab);
                    std::vector<CommandToCopyThread> remesh;
                    /* Re-mesh HALF the objects, alternating which half each press. Re-meshing all
                    of them proves nothing: every object leaves its page, the page drains to
                    objectCount 0 and the empty-page GC drops it, so holes never coexist with
                    survivors. Alternating halves leaves each page ~50% holes AND still populated,
                    and the next press touches the survivors - which is what re-clones that page
                    and lets the threshold fire. (Holes are added to the CLONE in Pass 3, while the
                    compaction decision reads the OLD page in Pass 2, so the punch and the compact
                    can never be the same press.) */
                    static int remeshPass = 0;
                    const int phase = remeshPass++ % 2;
                    int objectIndex = 0;
                    if (container != 0) {
                        for (const StoredGeometryObject3D& stored : myTab->storageObjects3D) {
                            if (!stored.object || stored.object->memoryIDContainer != container) continue;
                            if ((objectIndex++ % 2) != phase) continue;
                            GeometryData geo;
                            if (!GeometryForObject(stored.objectType, stored.object, geo)) continue;
                            CommandToCopyThread command;
                            command.type = CommandToCopyThreadType::MODIFY;
                            command.geometry = std::move(geo);
                            command.id = stored.memoryId;
                            command.tabID = myTab->tabID;
                            command.containerMemoryId = container;
                            remesh.push_back(std::move(command));
                        }
                        std::lock_guard<std::mutex> lock(toCopyThreadMutex);
                        for (CommandToCopyThread& command : remesh) {
                            commandToCopyThreadQueue.push(std::move(command));
                        }
                    }
                    toCopyThreadCV.notify_one();
                    std::cout << "[gpu][stress] queued " << remesh.size()
                              << " geometry re-meshes" << std::endl;
                }
                // Temporary Debug Key: "k" toggles the GPU draw-command compaction path
                // (gUseComputeCull) against the legacy direct-ExecuteIndirect path, for A/B parity
                // checking (graphics.md, 10M plan Step 7 slice). Hide a few objects, then flip this
                // and confirm the image is identical - hidden objects are dropped pre-raster now.
                if (input.x == 75 || input.x == 107) { // 'K' & 'k'
                    gUseComputeCull = !gUseComputeCull;
                    std::cout << "[gpu][stress] compute cull "
                              << (gUseComputeCull ? "ON" : "OFF") << std::endl;
                }
                /* Temporary Debug Key: "l" pins every instanced object to the CPU-chosen LOD instead
                of picking one per frame from projected screen size (graphics.md, "Shared geometry
                and the primitive libraries", Step 2). Zoom in and out with this ON and OFF: pinned
                keeps one tessellation at every distance, unpinned should coarsen as objects shrink
                and refine as they grow, with the silhouette staying round throughout. */
                if (input.x == 76 || input.x == 108) { // 'L' & 'l'
                    gLodPinned = !gLodPinned;
                    std::cout << "[gpu][stress] instanced LOD "
                              << (gLodPinned ? "PINNED to CPU level" : "per-frame from screen size")
                              << std::endl;
                }
                /* Temporary Debug Key: "v" translates the SELECTION by +2 in Z through the real
                producer path - it writes each object's placement and emits a transform-only MODIFY
                (graphics.md, 10M plan Step 4). Unlike the older "m" key, which fabricates a raw
                world matrix for every object in the container without touching stored state, this
                goes through TranslateSelectedSceneObjects, so the move PERSISTS and survives a
                save/reload. Acceptance is the heartbeat: `moves` must climb while `clones` and
                `cloneMB` stay perfectly flat, and the selected objects must visibly rise. Repeated
                presses accumulate, which is what proves the delta composes onto the existing
                placement rather than replacing it. */
                /* Temporary Debug Key: "b" appends lines to the active Page2D on a deterministic
                grid. Shift+B is the sheet - ten presses make the million-line drawing - and plain
                "b" is the measured event, five appended lines. Watch the [cad2d][perf] line the
                copy thread prints: `cmds=5` must sit next to `expanded=5`, not `expanded=1000000`.
                Figures: 2Drendering.md, "Measured, before and after". */
                if (input.x == 66 || input.x == 98) { // 'B' & 'b'
                    Cad2DGenerateBulkLines(*myTab, (input.x == 66) ? 100000u : 5u);
                }
                /* Temporary Debug Key: "e" MODIFIES lines already on the active Page2D, which is
                what makes holes - every modify appends a new run and hides the old one.
                Shift+E moves 1,000 of them; plain "e" moves EVERY line, which is the
                only way to take a page to 100% holes in one batch and so the only way to see
                compaction hand a whole page back. Acceptance is two numbers in the [cad2d][perf]
                line: `holes=` must climb and then fall back when `packed=` fires, and `pages=`
                must stay balanced (or retire more than it builds) instead of growing. */
                if (input.x == 69 || input.x == 101) { // 'E' & 'e'
                    Cad2DModifyBulkLines(*myTab, (input.x == 69) ? 1000u : 0u);
                }
                if (input.x == 86 || input.x == 118) { // 'V' & 'v'
                    // Report the COUNT, not the intent: with an empty selection this is a no-op,
                    // and a message that claims otherwise makes a missed selection look like a
                    // broken move path (which is exactly how it read the first time).
                    const size_t moved =
                        TranslateSelectedSceneObjects(myTab, XMFLOAT3{ 0.0f, 0.0f, 2.0f });
                    std::cout << "[gpu][stress] placement move: " << moved
                              << " object(s) translated by +2 Z" << std::endl;
                }
#endif // _DEBUG - end of the temporary debug / stress key block.
                break;

            case ACTION_TYPE::CAPTURECHANGED:
            case ACTION_TYPE::INPUT:  // For device reset Reset all button states
                myTab->mouseLeftDown = myTab->mouseRightDown = myTab->mouseMiddleDown = false;
                myTab->isShiftDown = myTab->isAltDown = myTab->isCtrlDown = false; // Reset modifiers too
                break;
            }
        }
        // After loop: If inputCount high, log or adjust (e.g., sleep if bursty).

        /* Snap hover, resolved ONCE for the whole burst of input just drained (snapping.md
        section 8). The handlers above only recorded the latest cursor position; doing the work
        here is what keeps a 1000 Hz mouse from running a thousand candidate scans for a marker the
        screen redraws sixty times a second. Whichever world the input view is showing answers -
        the 2D publisher no-ops when the view is not a Page2D. On the 2D side the same resolved
        point also publishes the in-progress creation preview, which is why it is the only one of
        the two that says "AndPreview". */
        if (myTab->cad2d && myTab->cad2d->arrayPreviewDirty.exchange(false, std::memory_order_acq_rel)) {
            Cad2DRefreshArrayPreviewIfDirty(*myTab);
        }
        if (myTab->snapHoverPending) {
            myTab->snapHoverPending = false;
            if (Cad2DIsActivePage2D(*myTab)) {
                Cad2DPublishHoverAndPreview(*myTab, myTab->snapHoverInput);
            } else {
                Scene3DUpdateSnapHover(*myTab, myTab->snapHoverInput);
            }
        }

        // Apply any completed GPU pick result (selection highlight set + camera recentering).
        if (myTab->selection.resultReady.load(std::memory_order_acquire)) {
            bool hit; uint64_t objId; uint32_t purpose;
            DirectX::XMFLOAT3 cg, surf;
            {
                std::lock_guard<std::mutex> lock(myTab->selection.resultMutex);
                hit = myTab->selection.resultHit;
                objId = myTab->selection.resultObjectId;
                cg = myTab->selection.resultCG;
                surf = myTab->selection.resultSurface;
                purpose = myTab->selection.resultPurpose;
                myTab->selection.resultReady.store(false, std::memory_order_release);
            }
            ApplyPickResult(*myTab, hit, objId, cg, surf, purpose);
        }

        // Existing todoCPUQueue processing remains (for self-TODOs like CREATEPYRAMID).

        // Input Processing (Specific to this Tab). Previously todoCPUQueue was global. now it is Local. 
        // Process all pending inputs from User, Network, File threads
        ACTION_DETAILS nextWorkTODO;
        while (bool todo = myTab->todoCPUQueue->try_pop(nextWorkTODO)) {
            if (nextWorkTODO.actionType == ACTION_TYPE::CREATEPYRAMID) {
                //addRandomGeometryElement();
            } else if (nextWorkTODO.actionType == ACTION_TYPE::CLOSE_TAB) {
                myTab->closeRequested.store(true, std::memory_order_release);
                break;
            } else if (nextWorkTODO.actionType == ACTION_TYPE::DATA_TREE_TOGGLE_VISIBILITY) {
                DataTreeView::ToggleVisibility(myTab->dataTreeView);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::DATA_TREE_TOGGLE_EVERYTHING) {
                DataTreeView::ToggleEverything(myTab->dataTreeView);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::DATA_TREE_TOGGLE_NODE) {
                ToggleDataTreeNode(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::DATA_TREE_SET_ACTIVE_BRANCH) {
                SetActiveDataTreeBranch(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::OPEN_INTERNAL_SUB_TAB) {
                OpenInternalSubTab(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::ACTIVATE_INTERNAL_SUB_TAB) {
                ActivateInternalSubTab(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::CLOSE_INTERNAL_SUB_TAB) {
                CloseInternalSubTab(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::INTERNAL_SUB_TAB_EXTRACTED) {
                HandleSubTabExtracted(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::ADD_CONTAINER_TO_SUBTAB) {
                AddContainerToActiveSubTab(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::REMOVE_CONTAINER_FROM_SUBTAB) {
                RemoveContainerFromActiveSubTab(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_PRIMITIVE_CREATION3D) {
                BeginPrimitive3DPlacement(myTab, static_cast<VishwakarmaStorage::ObjectType>(nextWorkTODO.x));
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_LINE_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginLineCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_POLYLINE_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginPolylineCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_POLYGON_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                const uint32_t sides = (nextWorkTODO.x >= 3) ? static_cast<uint32_t>(nextWorkTODO.x) : 3u;
                Cad2DBeginPolygonCreation(*myTab, sides);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_RECTANGLE_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginRectangleCreation(*myTab, static_cast<uint8_t>(nextWorkTODO.x == 1 ? 1 : 0));
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_POINT_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginPointCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_CIRCLE_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginCircleCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_ELLIPSE_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginEllipseCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_ARC_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginArcCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_TEXT_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginTextCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_TRANSFORM2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginTransform2D(*myTab, static_cast<Cad2DTransformKind>(nextWorkTODO.x));
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_STRETCH2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginStretch2D(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::EXPLODE_SELECTION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DExplodeSelection(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_TRIM2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginTrim2D(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_EXTEND2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginExtend2D(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_DIMENSION_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginDimensionCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_RADIUS_DIM_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginRadiusDimCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_LEADER_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginLeaderCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_FILLET2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginFillet2D(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_CHAMFER2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginChamfer2D(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_ARRAY2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginArray2D(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::COMMIT_ARRAY2D) {
                Cad2DCommitArray2D(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::CANCEL_ARRAY2D) {
                Cad2DCancelArray2D(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_HATCH_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginHatchCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_NURBS_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginNurbsCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_GRID2D_CREATION) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginGrid2DCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_REVCLOUD_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginRevCloudCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_SPECIALTEXT_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginSpecialTextCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_TABLE_CREATION2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginTableCreation(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::CREATE_LAYER2D) {
                Cad2DCreateNewLayer(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::CREATE_ASSET2D_FROM_SELECTION) {
                Cad2DCreateAssetFromSelection(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::BEGIN_ASSET_INSERT2D) {
                CancelPrimitive3DPlacement(*myTab);
                Cad2DBeginAssetInsert(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::CREATE_LINE2D) {
                Cad2DAutoGenerateDemoContent(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::CREATE_LOGICAL_OBJECT) {
                const auto objectType = static_cast<VishwakarmaStorage::ObjectType>(nextWorkTODO.x);
                if (VishwakarmaStorage::IsLogicalObjectType(objectType)) {
                    Commands logicalCmd = Commands::CREATE_FOLDER;
                    if (objectType == VishwakarmaStorage::ObjectType::Page2D) logicalCmd = Commands::CREATE_PAGE2D;
                    else if (objectType == VishwakarmaStorage::ObjectType::Scene3D) logicalCmd = Commands::CREATE_SCENE3D;
                    TransactionBegin(*myTab, logicalCmd, TransactionKind::UserEdit);
                    if (META_DATA* created = CreateLogicalElement(myTab, objectType, 0)) {
                        RecordObjectChange(*myTab, created->memoryID, TransactionOpType::Insert, objectType);
                        if (objectType == VishwakarmaStorage::ObjectType::Page2D) {
                            Cad2DCreateDefaultLayerForPage(*myTab, created->memoryID);
                        }
                    }
                    TransactionCommit(*myTab);
                }
            } else if (nextWorkTODO.actionType == ACTION_TYPE::IMPORT_STD_FILE) {
                ImportSYNCFileIntoTab(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::IMPORT_DXF_FILE) {
                ImportDxfFileIntoTab(myTab, nextWorkTODO.objectId);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::ZOOM_MAX_EXTENTS ||
                       nextWorkTODO.actionType == ACTION_TYPE::ZOOM_FOCUS_SELECTED) {
                const bool selectedOnly = nextWorkTODO.actionType == ACTION_TYPE::ZOOM_FOCUS_SELECTED;
                if (Cad2DIsActivePage2D(*myTab)) {
                    Cad2DZoomToExtents(*myTab, selectedOnly);
                } else {
                    ZoomSceneToExtents(myTab, selectedOnly);
                }
            } else if (nextWorkTODO.actionType == ACTION_TYPE::ZOOM_WINDOW_BEGIN) {
                BeginZoomWindowMode(myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::TOGGLE_AUTO_RANDOM_GEOMETRY) {
                const bool prev = myTab->autoGenerateRandomGeometry.load(std::memory_order_acquire);
                myTab->autoGenerateRandomGeometry.store(!prev, std::memory_order_release);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::HIDE_SELECTED_OBJECTS) {
                ApplySceneVisibilityAction(myTab, SceneVisibilityAction::HideSelected);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::HIDE_UNSELECTED_OBJECTS) {
                ApplySceneVisibilityAction(myTab, SceneVisibilityAction::HideUnselected);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::HIDE_RESET_OBJECTS) {
                ApplySceneVisibilityAction(myTab, SceneVisibilityAction::ShowAll);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::SNAP_TOGGLE_KIND2D ||
                       nextWorkTODO.actionType == ACTION_TYPE::SNAP_TOGGLE_KIND3D) {
                ApplySnapToggle(*myTab,
                    nextWorkTODO.actionType == ACTION_TYPE::SNAP_TOGGLE_KIND3D, nextWorkTODO.x);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::SNAP_SET_WORKPLANE) {
                ApplySnapWorkPlaneAxis(*myTab, static_cast<uint8_t>(nextWorkTODO.x));
            } else if (nextWorkTODO.actionType == ACTION_TYPE::UNDO) {
                // Cancel active modal tools first (committing any live Polyline2D/Text2D draft so
                // Ctrl+Z cleanly undoes it in one step — undo-redo.md §4 & §9).
                Cad2DCancelCreation(*myTab);
                CancelPrimitive3DPlacement(*myTab);
                CancelZoomWindowMode(*myTab);
                TransactionAbort(*myTab);
                ExecuteUndo(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::REDO) {
                Cad2DCancelCreation(*myTab);
                CancelPrimitive3DPlacement(*myTab);
                CancelZoomWindowMode(*myTab);
                TransactionAbort(*myTab);
                ExecuteRedo(*myTab);
            } else if (nextWorkTODO.actionType == ACTION_TYPE::DELETE_SELECTED) {
                Cad2DCancelCreation(*myTab);
                CancelPrimitive3DPlacement(*myTab);
                CancelZoomWindowMode(*myTab);
                TransactionAbort(*myTab);
                DeleteSelectedObjects(myTab);
            }
        }

        ProcessPropertyEditCommands(myTab);
        RefreshPropertyPaneSnapshotIfNeeded(myTab);
        Cad2DPublishActiveLayerStatus(*myTab);
        CleanupReleasedSubTabs(myTab); // Delayed sub-tab slot release once GPU fences passed.

        std::this_thread::sleep_for(std::chrono::milliseconds(10));// Sleep to yield CPU
        frameCounter++;
    } // End of while (!shutdownSignal), i.e. our primary application loop for this particular tab.

    //g_logicFenceCV.notify_all(); // Wake up threads for shutdown
    myTab->allIDsInThisTab.clear();
    if (myTab->storageObjectsMutex) {
        std::lock_guard<std::mutex> lock(*myTab->storageObjectsMutex);
        myTab->storageLogicalObjects.clear();
        myTab->storageObjects3D.clear();
        myTab->expandedDataTreeNodeIds.clear();
        CloseAllInternalSubTabsLocked(*myTab);
        myTab->defaultScene3DMemoryId = 0;
        myTab->activeScene3DMemoryId = 0;
        CancelPrimitive3DPlacement(*myTab);
        CancelZoomWindowMode(*myTab);
    }
    DataTreeView::ResetScroll(myTab->dataTreeView);
    ClearTransactionLog(*myTab);
    myTab->engineeringReleased.store(true, std::memory_order_release);
    std::cout << "Main Logic Thread shutting down.\n" << std::endl;
}
