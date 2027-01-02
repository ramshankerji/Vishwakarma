// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "ApplicationTab.h"
#include "ImprovementData.h"
#include "SoftwareUpdate.h"
#include "विश्वकर्मा.h"
#include "UserInterface.h"
#include "colors.h"
#include "resource.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#ifdef _DEBUG
#include <iostream>
#endif

extern राम cpu;
extern शंकर gpu; // Monitor count, and the owner of the copy-thread counters below.

namespace ApplicationTab {

namespace {
// One row per AppViewKind, indexed by kind - 1. ASCII throughout: both the sub-tab band and the
// content panel draw through the English MSDF atlas, which has no Devanagari glyphs.
struct AppViewDescriptor {
    const char* bandTitle;   // Button label in the sub-tab band (short - the buttons are narrow).
    const char* panelTitle;  // Heading inside the content panel.
    const char* placeholder; // What will eventually live here. Empty for views with real content.
};

constexpr AppViewDescriptor kAppViews[kAppViewCount] = {
    { "Launcher",  "Launcher",        "Recent local files and online servers will be listed here." },
    { "Profile",   "Profile",         "Login details, badges and achievements will be shown here." },
    { "Settings",  "Settings",        "" }, // Draws interactive application settings (e.g. telemetry consent).
    { "Support",   "Support",         "Direct chat with the support team will run here." },
    { "Peer Chat", "Peer Chat",       "LAN chat with the local office will run here." },
    { "Docs",      "Documentation",   "A local copy of the online documentation will be read here." },
    { "Geometry",  "Common Geometry", "The instanced master geometry will be catalogued here." },
    { "Stats",     "Stats",           "" }, // Draws live counters instead of a placeholder line.
    { "License",   "GNU AGPLv3+ License", "" }, // Draws the full LICENSE.md text.
};

const AppViewDescriptor& DescriptorFor(AppViewKind kind) {
    return kAppViews[static_cast<uint8_t>(kind) - 1];
}
}

void InitializeApplicationTab(DATASETTAB& tab) {
    tab.tabID = kApplicationTabId;
    tab.tabNo = static_cast<uint32_t>(kApplicationTabId); // Also the CPU memory group number.
    // Used by window-title contexts; the tab band draws a word-mark icon instead of this label
    // (the label path is ASCII-filtered and the MSDF atlas cannot shape Devanagari conjuncts).
    tab.fileName = L"जंतर";
    tab.dataTreeView.isVisible.store(false, std::memory_order_release);

    // The 9 views are opened here, once, before any render thread exists - so the published list
    // is immutable for the rest of the run and there is nothing to race on. No lock needed, and
    // list A stays the published buffer forever (nothing ever re-publishes tab 0's views).
    for (uint8_t kind = 1; kind <= kAppViewCount; ++kind) {
        const uint16_t slot = static_cast<uint16_t>(kind - 1);
        InternalSubTab& view = tab.subTabs[slot];
        view.containerMemoryId = ContainerIdForAppView(static_cast<AppViewKind>(kind));
        // Application-tab views hold no geometry, but the set must still be seeded: the compositor
        // resolves what to draw from it, and an empty set would mean "render nothing" rather than
        // "render this container" (10M plan Step 6).
        view.containers.Clear();
        view.containers.Add(view.containerMemoryId);
        view.title = kAppViews[kind - 1].bandTitle;
        tab.subTabStates[slot].store(SUBTAB_OPEN, std::memory_order_release);
        tab.subTabIndexesA[slot] = slot;
    }
    tab.publishedSubTabIndexes.store(tab.subTabIndexesA, std::memory_order_release);
    tab.publishedSubTabCount.store(kAppViewCount, std::memory_order_release);
    tab.activeInternalSubTabMemoryId = ContainerIdForAppView(AppViewKind::Launcher);
}

void ActivateApplicationTabView(uint64_t containerMemoryId) {
    DATASETTAB& tab = allTabs[kApplicationTabId];
    // Validate against the published list rather than the id range: the band can only ever emit
    // one of these, and an unknown id would blank the content area.
    if (FindPublishedSubTabSlot(tab, containerMemoryId) < 0) return;
    // Same lock the engineering thread's ActivateInternalSubTab takes, so the compositor's locked
    // read of activeInternalSubTabMemoryId never races this write.
    std::lock_guard<std::mutex> lock(*tab.storageObjectsMutex);
    tab.activeInternalSubTabMemoryId = containerMemoryId;
}

namespace {
/* Live counters for the Stats view (graphics.md Phase 6: "Wiring them into the ImprovementData
pipeline and the Application Tab stats pane is the remaining work" - this is the second half).

WHAT IS SAFE TO SAMPLE FROM A RENDER THREAD, and it is the whole reason this struct exists rather
than the view reaching into engine state directly:

  - gCopyStats members are atomics, written by the copy thread. Fine.
  - A PUBLISHED GeometryPageSnapshot is immutable, and the pages it names are immutable after
    publish, so every per-page field below can be read without a lock. That is the RCU contract the
    render threads already rely on to draw.
  - registry.committedCount is atomic and only ever grows.

What is deliberately NOT read: the copy thread's plain (non-atomic) per-tab bookkeeping -
instanceCount, the free/pending vectors, TiledInstanceBuffer::capacity. Those are copy-thread-owned
and a std::vector's size can be observed mid-update. The paired pending/free numbers therefore come
from gCopyStats, where the copy thread publishes them - see the caveat on that section's heading. */
struct TabStats {
    uint16_t tabIndex = 0;
    char name[48] = {};          // ASCII-filtered file name; the English MSDF atlas has no others.
    uint32_t scenePages = 0;
    uint32_t page2DPages = 0;
    uint64_t objects = 0;
    uint64_t pageBytes = 0;      // Total VRAM held by this tab's Scene3D pages.
    uint64_t liveBytes = 0;      // Vertex+index bytes still referenced by a live object.
    uint64_t holeBytes = 0;      // Bytes left behind by deleted / relocated objects.
    uint32_t registryCommitted = 0;
};

struct AppStats {
    uint32_t openTabs = 0;      // Including the Application Tab itself.
    uint32_t windows = 0;
    uint32_t monitors = 0;
    uint32_t cpuChunks = 0;     // Committed 4 MB arena chunks held by tabs.
    uint32_t cpuChunksByType[kArenaPageTypeCount]{};
    uint64_t gpuGeometryPages = 0;
    uint64_t gpuGeometryBytes = 0;
    std::vector<TabStats> tabs; // Engineering tabs only - tab 0 holds no geometry.
};

// Copy a wide string into fixed storage, filtering to printable ASCII - the English MSDF atlas has
// no other glyphs. Tab file names are read without a lock, the same way the data tree already reads
// tab.fileName one frame earlier.
void CopyAscii(char (&out)[48], const std::wstring& text) {
    size_t at = 0;
    for (wchar_t wide : text) {
        if (at >= sizeof(out) - 1) break;
        out[at++] = (wide >= 32 && wide < 127) ? static_cast<char>(wide) : '?';
    }
    out[at] = '\0';
}

const char* OrientationName(DWORD orientation) {
    switch (orientation) {
    case DMDO_90:  return "Portrait (90)";
    case DMDO_180: return "Landscape (180)";
    case DMDO_270: return "Portrait (270)";
    default:       return "Landscape";
    }
}

AppStats SampleStats() {
    AppStats stats{};
    uint16_t* tabList = publishedTabIndexes.load(std::memory_order_acquire);
    const uint16_t tabCount = publishedTabCount.load(std::memory_order_acquire);
    stats.openTabs = tabCount;
    stats.windows = publishedWindowCount.load(std::memory_order_acquire);
    stats.monitors = static_cast<uint32_t>(gpu.currentMonitorCount);
    stats.cpuChunks = cpu.liveChunkCount.load(std::memory_order_relaxed);
    for (size_t t = 0; t < kArenaPageTypeCount; ++t) {
        stats.cpuChunksByType[t] = cpu.liveChunkCountByType[t].load(std::memory_order_relaxed);
    }
    stats.tabs.reserve(tabCount);

    for (uint16_t i = 0; tabList && i < tabCount; ++i) {
        const uint16_t tabIndex = tabList[i];
        DATASETTAB& tab = allTabs[tabIndex];

        TabStats perTab{};
        perTab.tabIndex = tabIndex;
        CopyAscii(perTab.name, tab.fileName);
        perTab.registryCommitted =
            tab.dx.registry.committedCount.load(std::memory_order_acquire);

        const GeometryPageSnapshot* snapshot =
            tab.geometry.activeSnapshot.load(std::memory_order_acquire);
        if (snapshot) {
            perTab.scenePages = static_cast<uint32_t>(snapshot->pages.size());
            for (const GeometryPage* page : snapshot->pages) {
                if (!page) continue;
                perTab.objects += page->objectCount;
                perTab.pageBytes += page->pageSize;
                /* Derived, not read from GeometryPage::liveBytes - that field is declared but
                never written by anything, so it would report 0 for every page. The double-ended
                layout makes the real figure exact: vertices occupy [0, vertexHead) and indices
                [indexTail, pageSize), and holeBytes is the part of that no live object still owns. */
                const uint64_t used = static_cast<uint64_t>(page->vertexHead) +
                    (page->pageSize - page->indexTail);
                perTab.holeBytes += page->holeBytes;
                perTab.liveBytes += used - (std::min)(used, static_cast<uint64_t>(page->holeBytes));
            }
        }
        if (tab.cad2d) {
            const Cad2DPageSnapshot* pageSnapshot =
                tab.cad2d->activeSnapshot.load(std::memory_order_acquire);
            if (pageSnapshot) perTab.page2DPages = static_cast<uint32_t>(pageSnapshot->pages.size());
        }

        stats.gpuGeometryPages += perTab.scenePages;
        stats.gpuGeometryBytes += perTab.pageBytes;
        if (!IsApplicationTab(tabIndex)) stats.tabs.push_back(perTab);
    }
    return stats;
}

// Decimal into caller-owned storage. std::to_chars keeps the whole view allocation-free apart from
// the tab vector above; 48 bytes covers two 20-digit numbers and the separator.
void FormatUInt(char (&buffer)[48], uint64_t value) {
    const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer) - 1, value);
    *result.ptr = '\0';
}

// "<a> / <b>", for the paired pending/free counters.
void FormatPair(char (&buffer)[48], uint64_t a, uint64_t b) {
    char* at = std::to_chars(buffer, buffer + sizeof(buffer) - 1, a).ptr;
    *at++ = ' '; *at++ = '/'; *at++ = ' ';
    at = std::to_chars(at, buffer + sizeof(buffer) - 1, b).ptr;
    *at = '\0';
}

// "<a><separator><b>". Signed, because a monitor's desktop origin legitimately goes negative.
// The Hardware rows want " x " for the dimension pairs and ", " for that origin.
void FormatTwoInts(char (&buffer)[48], int64_t a, int64_t b, const char* separator) {
    char* at = std::to_chars(buffer, buffer + sizeof(buffer) - 1, a).ptr;
    for (const char* p = separator; *p; ++p) *at++ = *p;
    at = std::to_chars(at, buffer + sizeof(buffer) - 1, b).ptr;
    *at = '\0';
}

// "<prefix> <index> - <name>". The heading of one per-tab or per-monitor block.
void FormatBlockHeading(char (&buffer)[96], const char* prefix, uint32_t index, const char* name) {
    size_t at = 0;
    for (const char* p = prefix; *p; ++p) buffer[at++] = *p;
    buffer[at++] = ' ';
    at = static_cast<size_t>(std::to_chars(buffer + at, buffer + sizeof(buffer) - 1, index).ptr - buffer);
    if (name[0] != '\0') {
        buffer[at++] = ' '; buffer[at++] = '-'; buffer[at++] = ' ';
        for (const char* p = name; *p && at < sizeof(buffer) - 1; ++p) buffer[at++] = *p;
    }
    buffer[at] = '\0';
}

constexpr uint64_t kBytesPerMB = 1024ull * 1024ull;
constexpr uint64_t kBytesPerKB = 1024ull;

/* Scroll state for scrollable Application Tab views. File-local singletons rather than per-window
state, because tab 0 is itself a singleton and its active view is only ever drawn by the one window
hosting it. Written and read by render threads, hence atomic; nothing here is engine control flow. */
struct ScrollState {
    std::atomic<float> scrollPx{ 0.0f };
    std::atomic<bool> dragging{ false };
    std::atomic<float> grabOffsetPx{ 0.0f };
};

ScrollState gStatsScroll;
ScrollState gLicenseScroll;

// Clamps scrollPx against the measured contentHeightPx, handles wheel + scrollbar interaction, and
// draws the scrollbar track/thumb before the second (drawing) pass runs.
float UpdateScrollAndDrawScrollbar(UIDrawContext& ctx, DX12ResourcesUI& uiRes, const UIInput& input,
    ScrollState& state, float widthPx, float clipTop, float clipBottom, float rowHeightPx,
    float scrollbarWidth, float scrollbarX, float contentHeightPx) {
    float scrollPx = state.scrollPx.load(std::memory_order_relaxed);
    const float viewportHeight = clipBottom - clipTop;
    const float maxScroll = (std::max)(0.0f, contentHeightPx - viewportHeight);
    const float trackHeight = viewportHeight;
    const float thumbHeight = contentHeightPx > 0.0f
        ? std::clamp(trackHeight * (viewportHeight / contentHeightPx),
            (std::min)(rowHeightPx * 2.0f, trackHeight), trackHeight)
        : trackHeight;
    const float thumbTravel = trackHeight - thumbHeight;
    const float thumbY = maxScroll > 0.0f
        ? clipTop + thumbTravel * std::clamp(scrollPx / maxScroll, 0.0f, 1.0f)
        : clipTop;

    bool dragging = state.dragging.load(std::memory_order_acquire);
    if (!input.leftButtonDown || input.leftButtonReleasedThisFrame || maxScroll <= 0.0f) {
        dragging = false;
        state.dragging.store(false, std::memory_order_release);
    }

    const bool overPanel = input.mouseX >= 0.0f && input.mouseX < widthPx &&
        input.mouseY >= clipTop && input.mouseY < clipBottom;
    const bool overTrack = overPanel && input.mouseX >= scrollbarX;
    const bool overThumb = overTrack &&
        input.mouseY >= thumbY && input.mouseY < thumbY + thumbHeight;

    if (overPanel && input.mouseWheelDelta != 0) {
        // Three rows per notch, matching the data tree's feel. Over the track too - a wheel
        // that stops working when the pointer strays onto the scrollbar reads as a bug.
        scrollPx -= (input.mouseWheelDelta / static_cast<float>(WHEEL_DELTA)) * rowHeightPx * 3.0f;
    }
    if (input.leftButtonPressedThisFrame && overTrack && maxScroll > 0.0f) {
        // Grabbing the thumb keeps the pointer where it landed; clicking the bare track
        // centres the thumb under the pointer and jumps there.
        state.grabOffsetPx.store(
            overThumb ? input.mouseY - thumbY : thumbHeight * 0.5f, std::memory_order_release);
        state.dragging.store(true, std::memory_order_release);
        dragging = true;
    }
    if (dragging && thumbTravel > 0.0f) {
        const float grab = state.grabOffsetPx.load(std::memory_order_acquire);
        const float travelled =
            std::clamp(input.mouseY - grab - clipTop, 0.0f, thumbTravel);
        scrollPx = maxScroll * (travelled / thumbTravel);
    }

    scrollPx = std::clamp(scrollPx, 0.0f, maxScroll);
    state.scrollPx.store(scrollPx, std::memory_order_relaxed);

    // Scrollbar, drawn before the rows so a row can never be painted over by the track.
    if (maxScroll > 0.0f) {
        const float drawnThumbY = clipTop + thumbTravel * (scrollPx / maxScroll);
        PushWidgetRect(ctx, uiRes, scrollbarX, clipTop, scrollbarWidth, trackHeight, 0x66333333);
        PushWidgetRect(ctx, uiRes, scrollbarX, drawnThumbY, scrollbarWidth, thumbHeight,
            dragging ? 0xFF3399FF : (overThumb ? 0xFF5CB4FF : 0xCC8A8A8A));
    }
    return scrollPx;
}

// Loads Appropriate Legal Notices (GNU AGPLv3+ §5(d)) followed by the embedded LICENSE.md
// RCDATA resource once into printable ASCII lines.
const std::vector<std::string>& LicenseLines() {
    static std::vector<std::string> lines;
    static std::once_flag once;
    std::call_once(once, []() {
        lines.emplace_back("Jantar by Mission Vishwakarma");
        lines.emplace_back("Copyright (C) 2024-2027 Ram Shanker & contributors.");
        lines.emplace_back("Licensed under the GNU Affero General Public License v3 or later (GNU AGPLv3+).");
        lines.emplace_back("This program comes with ABSOLUTELY NO WARRANTY; see Sections 15 and 16 below.");
        lines.emplace_back("Source code: https://github.com/ramshankerji/Vishwakarma");
        lines.emplace_back("Portions of this software are copyright (C) 2026 The FreeType Project (www.freetype.org). All rights reserved.");
        lines.emplace_back("Third-party notices: see the OpenSourceLicenses folder in the installation directory.");
        lines.emplace_back("----------------------------------------------------------------------");
        lines.emplace_back("");

        HMODULE coreMod = CoreModuleHandle();
        HRSRC res = FindResourceW(coreMod, MAKEINTRESOURCEW(IDR_LICENSE_MD), RT_RCDATA);
        HGLOBAL loaded = res ? LoadResource(coreMod, res) : nullptr;
        const char* data = loaded ? static_cast<const char*>(LockResource(loaded)) : nullptr;
        const DWORD size = res ? SizeofResource(coreMod, res) : 0;
        if (!data || size == 0) {
            lines.emplace_back("License resource (LICENSE.md) could not be loaded.");
            return;
        }
        std::string current;
        for (DWORD i = 0; i < size; ++i) {
            const unsigned char ch = static_cast<unsigned char>(data[i]);
            if (ch == '\r') continue;
            if (ch == '\n') {
                lines.push_back(std::move(current));
                current.clear();
            } else {
                current.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : '?');
            }
        }
        if (!current.empty()) lines.push_back(std::move(current));
    });
    return lines;
}

float CharAdvancePx(unsigned char ch, float textScale) {
    auto it = glyphLookup.find(static_cast<char32_t>(ch));
    if (it == glyphLookup.end()) return 0.0f;
    return static_cast<float>(it->second.advanceX) * textScale;
}
} // namespace

void BuildApplicationTabOverlay(UIDrawContext& ctx, DX12ResourcesUI& uiRes, const UIInput& input,
    uint64_t activeViewContainerId, uint16_t hostWindowSlot, float contentTopPx, float widthPx,
    float heightPx, float rowHeightPx, float textScale) {
    // One opaque panel over the whole content area. This is why the compositor needs no changes:
    // whatever it drew there (empty scene + sky gradient) is completely covered.
    const float panelHeight = heightPx - contentTopPx;
    if (panelHeight <= 0.0f || widthPx <= 0.0f) return;
    PushWidgetRect(ctx, uiRes, 0.0f, contentTopPx, widthPx, panelHeight,
        uiActiveColors.actionGroupBackground);

    if (!IsAppViewContainerId(activeViewContainerId)) return; // No view active: bare panel.
    const AppViewKind kind = AppViewKindForContainerId(activeViewContainerId);
    const AppViewDescriptor& view = DescriptorFor(kind);

    const float marginX = rowHeightPx;
    const float textWidth = widthPx - 2.0f * marginX;
    if (textWidth <= 0.0f) return;

    float rowY = contentTopPx + rowHeightPx;
    const float headingScale = textScale * 1.6f;
    PushWidgetText(ctx, uiRes, marginX, WidgetTextBaselineY(rowY, rowHeightPx, headingScale),
        view.panelTitle, textWidth, uiActiveColors.actionText, headingScale);
    rowY += rowHeightPx * 1.8f;

    if (kind == AppViewKind::Launcher) {
        // Quick-action bar: New Project, Open .bha, Import DXF, Import STD.
        constexpr uint32_t kActionEngineeringCreate = 0xE0000002u;
        struct QuickAction {
            const char* label;
            uint32_t actionId;
            bool primary;
        };
        static constexpr QuickAction kActions[] = {
            { "New Project", kActionEngineeringCreate, true },
            { "Open .bha",   static_cast<uint32_t>(Commands::PROJECT_OPEN), false },
            { "Import DXF",  kLauncherImportDxfUIAction, false },
            { "Import STD",  kLauncherImportStdUIAction, false },
        };

        const float btnH = rowHeightPx * 1.6f;
        const float btnGap = rowHeightPx * 0.6f;
        const float padX = rowHeightPx * 0.9f;
        float btnX = marginX;

        for (const QuickAction& qa : kActions) {
            float labelW = 0.0f;
            for (const char* p = qa.label; *p; ++p) {
                labelW += CharAdvancePx(static_cast<unsigned char>(*p), textScale);
            }
            const float btnW = (std::max)(rowHeightPx * 5.0f, labelW + 2.0f * padX);
            if (btnX + btnW > widthPx - marginX && btnX > marginX) {
                btnX = marginX;
                rowY += btnH + btnGap;
            }
            const bool hovered = input.mouseX >= btnX && input.mouseX < btnX + btnW &&
                input.mouseY >= rowY && input.mouseY < rowY + btnH;
            const bool pressed = hovered && input.leftButtonDown;

            uint32_t borderCol = qa.primary ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionGroupSeperator;
            uint32_t fillCol = qa.primary ? uiActiveColors.actionLatchedPillBackground : uiActiveColors.internalTabBackground;
            if (pressed) {
                fillCol = uiActiveColors.tabBackgroundHover;
            } else if (hovered) {
                fillCol = qa.primary ? uiActiveColors.actionLatchedBackground : uiActiveColors.internalTabHover;
                borderCol = uiActiveColors.actionLatchedPillBorder;
            }
            const uint32_t txtCol = (qa.primary && hovered && !pressed)
                ? 0xFFFFFFFFu : uiActiveColors.actionText;

            PushWidgetRect(ctx, uiRes, btnX, rowY, btnW, btnH, borderCol);
            if (btnW > 2.0f && btnH > 2.0f) {
                PushWidgetRect(ctx, uiRes, btnX + 1.0f, rowY + 1.0f, btnW - 2.0f, btnH - 2.0f, fillCol);
            }
            const float txtX = btnX + (btnW - labelW) * 0.5f;
            PushWidgetText(ctx, uiRes, txtX, WidgetTextBaselineY(rowY, btnH, textScale),
                qa.label, btnW - 4.0f, txtCol, textScale);

            if (hovered && input.leftButtonPressedThisFrame) {
                PushUIAction(qa.actionId, static_cast<uint64_t>(hostWindowSlot), 0);
            }
            btnX += btnW + btnGap;
        }
        rowY += btnH + rowHeightPx * 1.1f;

        PushWidgetText(ctx, uiRes, marginX, WidgetTextBaselineY(rowY, rowHeightPx, textScale),
            view.placeholder, textWidth, kUIDisabledTextGray, textScale);
        return;
    }

    if (kind == AppViewKind::Settings) {
        const bool telemetryOn = ImprovementData::IsTelemetryEnabled();

        PushWidgetText(ctx, uiRes, marginX, WidgetTextBaselineY(rowY, rowHeightPx, textScale),
            "PRIVACY & TELEMETRY", textWidth, uiActiveColors.tabBackgroundText, textScale);
        rowY += rowHeightPx * 1.4f;

        const char* toggleLabel = "Help improve this software by sending telemetry";
        const char* stateLabel = telemetryOn ? "ON" : "OFF";
        float labelW = 0.0f;
        for (const char* p = toggleLabel; *p; ++p) {
            labelW += CharAdvancePx(static_cast<unsigned char>(*p), textScale);
        }
        float stateW = 0.0f;
        for (const char* p = stateLabel; *p; ++p) {
            stateW += CharAdvancePx(static_cast<unsigned char>(*p), textScale);
        }

        const float btnH = rowHeightPx * 1.7f;
        const float boxSz = rowHeightPx * 0.85f;
        const float padX = rowHeightPx * 0.7f;
        const float gap = rowHeightPx * 0.6f;
        const float badgePadX = rowHeightPx * 0.55f;
        const float badgeW = stateW + 2.0f * badgePadX;
        const float btnW = (std::min)(textWidth,
            padX + boxSz + gap + labelW + gap * 1.5f + badgeW + padX);

        const bool hovered = input.mouseX >= marginX && input.mouseX < marginX + btnW &&
            input.mouseY >= rowY && input.mouseY < rowY + btnH;
        const bool pressed = hovered && input.leftButtonDown;

        uint32_t borderCol = telemetryOn
            ? uiActiveColors.actionLatchedPillBorder
            : uiActiveColors.actionGroupSeperator;
        uint32_t fillCol = uiActiveColors.internalTabBackground;
        if (pressed) {
            fillCol = uiActiveColors.tabBackgroundHover;
        } else if (hovered) {
            fillCol = uiActiveColors.internalTabHover;
            borderCol = uiActiveColors.actionLatchedPillBorder;
        }

        PushWidgetRect(ctx, uiRes, marginX, rowY, btnW, btnH, borderCol);
        if (btnW > 2.0f && btnH > 2.0f) {
            PushWidgetRect(ctx, uiRes, marginX + 1.0f, rowY + 1.0f, btnW - 2.0f, btnH - 2.0f, fillCol);
        }

        // Checkbox square on the left.
        const float boxX = marginX + padX;
        const float boxY = rowY + (btnH - boxSz) * 0.5f;
        PushWidgetRect(ctx, uiRes, boxX, boxY, boxSz, boxSz,
            telemetryOn ? uiActiveColors.actionLatchedPillBorder : uiActiveColors.actionText);
        if (boxSz > 4.0f) {
            PushWidgetRect(ctx, uiRes, boxX + 2.0f, boxY + 2.0f, boxSz - 4.0f, boxSz - 4.0f,
                telemetryOn ? uiActiveColors.actionLatchedPillBackground : fillCol);
        }
        if (telemetryOn && boxSz > 8.0f) {
            PushWidgetRect(ctx, uiRes, boxX + 4.0f, boxY + 4.0f, boxSz - 8.0f, boxSz - 8.0f,
                0xFFFFFFFFu);
        }

        // Setting text label.
        const float labelX = boxX + boxSz + gap;
        const float labelMaxW = (std::max)(0.0f, btnW - (labelX - marginX) - badgeW - gap - padX);
        PushWidgetText(ctx, uiRes, labelX, WidgetTextBaselineY(rowY, btnH, textScale),
            toggleLabel, labelMaxW, uiActiveColors.actionText, textScale);

        // Status pill ("ON" / "OFF") on the right.
        const float badgeH = rowHeightPx * 1.1f;
        const float badgeX = marginX + btnW - padX - badgeW;
        const float badgeY = rowY + (btnH - badgeH) * 0.5f;
        PushWidgetRect(ctx, uiRes, badgeX, badgeY, badgeW, badgeH,
            telemetryOn ? 0xFF138808u : uiActiveColors.actionGroupSeperator);
        PushWidgetText(ctx, uiRes, badgeX + badgePadX, WidgetTextBaselineY(badgeY, badgeH, textScale),
            stateLabel, badgeW, telemetryOn ? 0xFFFFFFFFu : kUIDisabledTextGray, textScale);

        if (hovered && input.leftButtonPressedThisFrame) {
            PushUIAction(kSettingsToggleTelemetryUIAction, telemetryOn ? 0u : 1u, 0);
        }

        rowY += btnH + rowHeightPx * 0.8f;
        PushWidgetText(ctx, uiRes, marginX, WidgetTextBaselineY(rowY, rowHeightPx, textScale),
            "When ON, anonymous hardware specs and aggregate usage counts are sent to mv-server.ramshanker.in.",
            textWidth, kUIDisabledTextGray, textScale);
        rowY += rowHeightPx * 1.1f;
        PushWidgetText(ctx, uiRes, marginX, WidgetTextBaselineY(rowY, rowHeightPx, textScale),
            "When OFF, no telemetry data is stored on disk or transmitted (key: CurrentTelemetryConsent).",
            textWidth, kUIDisabledTextGray, textScale);
        return;
    }

    if (kind != AppViewKind::Stats && kind != AppViewKind::License) {
        PushWidgetText(ctx, uiRes, marginX, WidgetTextBaselineY(rowY, rowHeightPx, textScale),
            view.placeholder, textWidth, kUIDisabledTextGray, textScale);
        return;
    }

    const float clipTop = rowY;
    const float clipBottom = contentTopPx + panelHeight;
    const float viewportHeight = clipBottom - clipTop;
    if (viewportHeight <= 0.0f) return;

    const float scrollbarWidth = (std::max)(6.0f, rowHeightPx * 0.35f);
    const float scrollbarX = widthPx - scrollbarWidth;

    if (kind == AppViewKind::License) {
        const auto& lines = LicenseLines();
        const float wrapWidth = (std::max)(rowHeightPx * 4.0f, scrollbarX - marginX - rowHeightPx * 0.5f);
        const uint32_t textColor = uiActiveColors.actionText;
        float scrollPx = gLicenseScroll.scrollPx.load(std::memory_order_relaxed);

        for (int pass = 0; pass < 2; ++pass) {
            const bool measuring = (pass == 0);
            float contentY = 0.0f;

            auto EmitLine = [&](std::string_view slice) {
                const float y = clipTop + contentY - scrollPx;
                contentY += rowHeightPx;
                if (measuring || slice.empty() || y < clipTop || y + rowHeightPx > clipBottom) return;
                char buf[256];
                const size_t len = (std::min)(slice.size(), sizeof(buf) - 1);
                std::memcpy(buf, slice.data(), len);
                buf[len] = '\0';
                PushWidgetText(ctx, uiRes, marginX, WidgetTextBaselineY(y, rowHeightPx, textScale),
                    buf, wrapWidth, textColor, textScale);
            };

            for (const std::string& rawLine : lines) {
                const std::string_view sv(rawLine);
                if (sv.empty()) {
                    EmitLine({});
                    continue;
                }
                size_t start = 0;
                while (start < sv.size()) {
                    float lineWidth = 0.0f;
                    size_t lastSpace = std::string_view::npos;
                    size_t idx = start;
                    while (idx < sv.size() && (idx - start) < 255) {
                        const unsigned char ch = static_cast<unsigned char>(sv[idx]);
                        const float adv = CharAdvancePx(ch, textScale);
                        if (idx > start && lineWidth + adv > wrapWidth) break;
                        lineWidth += adv;
                        if (ch == ' ') lastSpace = idx;
                        ++idx;
                    }
                    if (idx < sv.size() && lastSpace != std::string_view::npos && lastSpace > start) {
                        EmitLine(sv.substr(start, lastSpace - start));
                        start = lastSpace + 1;
                    } else {
                        EmitLine(sv.substr(start, idx - start));
                        start = idx;
                    }
                }
            }

            if (!measuring) break;
            scrollPx = UpdateScrollAndDrawScrollbar(ctx, uiRes, input, gLicenseScroll,
                widthPx, clipTop, clipBottom, rowHeightPx, scrollbarWidth, scrollbarX, contentY);
        }
        return;
    }

    /* The Stats view: every engine counter, global block first, then one block per engineering
    tab, scrolled as one list. Two passes over the same emitter - the first measures total content
    height (drawing suppressed), the second draws. Measuring first is what lets the scroll offset
    be clamped and the scrollbar thumb sized correctly on the SAME frame the content changes;
    carrying last frame's height instead would lag by a frame every time a tab opens. */
    const AppStats stats = SampleStats();

    // Two columns: labels left, numbers at a fixed offset. A fixed column beats right-alignment
    // here because the value strings are short and this keeps the whole view measurement-free.
    const float valueX = marginX + (std::min)(textWidth * 0.62f, rowHeightPx * 18.0f);
    const float labelWidth = (std::max)(0.0f, valueX - marginX - rowHeightPx * 0.4f);
    const float valueWidth = (std::max)(0.0f, scrollbarX - valueX - rowHeightPx * 0.4f);

    const uint32_t headingColor = uiActiveColors.tabBackgroundText;
    const uint32_t labelColor = kUIDisabledTextGray;
    const uint32_t valueColor = uiActiveColors.actionText;

    float scrollPx = gStatsScroll.scrollPx.load(std::memory_order_relaxed);
    float contentY = 0.0f;
    bool measuring = true;

    // One row of the list. Rows are drawn only when they fit ENTIRELY inside the band, so a
    // partially scrolled row can never bleed over the "Stats" heading above clipTop. At full
    // scroll the last row's bottom lands exactly on clipBottom, so nothing is unreachable.
    auto Row = [&](const char* label, const char* value) {
        const float y = clipTop + contentY - scrollPx;
        contentY += rowHeightPx;
        if (measuring || y < clipTop || y + rowHeightPx > clipBottom) return;
        const float baseline = WidgetTextBaselineY(y, rowHeightPx, textScale);
        PushWidgetText(ctx, uiRes, marginX, baseline, label, labelWidth, labelColor, textScale);
        if (value) {
            PushWidgetText(ctx, uiRes, valueX, baseline, value, valueWidth, valueColor, textScale);
        }
    };

    char value[48];
    auto RowValue = [&](const char* label, uint64_t number) {
        FormatUInt(value, number);
        Row(label, value);
    };
    auto RowPair = [&](const char* label, uint64_t a, uint64_t b) {
        FormatPair(value, a, b);
        Row(label, value);
    };
    auto RowSize = [&](const char* label, int64_t a, int64_t b) {
        FormatTwoInts(value, a, b, " x ");
        Row(label, value);
    };
    auto Heading = [&](const char* text) {
        contentY += rowHeightPx * 0.6f; // Breathing room above a section.
        const float y = clipTop + contentY - scrollPx;
        contentY += rowHeightPx;
        if (measuring || y < clipTop || y + rowHeightPx > clipBottom) return;
        PushWidgetText(ctx, uiRes, marginX, WidgetTextBaselineY(y, rowHeightPx, textScale),
            text, textWidth, headingColor, textScale);
    };

    for (int pass = 0; pass < 2; ++pass) {
        measuring = (pass == 0);
        contentY = 0.0f;

        Heading("APPLICATION");
        RowValue("Open tabs (Application Tab included)", stats.openTabs);
        RowValue("Windows", stats.windows);
        RowValue("Monitors", stats.monitors);
        RowValue("CPU arena chunks (4 MB each)", stats.cpuChunks);
        RowValue("CPU arena committed (MB)",
            static_cast<uint64_t>(stats.cpuChunks) * (SMALL_ALLOCATOR_CHUNK_SIZE / kBytesPerMB));
        RowValue("  Logical chunks (4 MB)", stats.cpuChunksByType[static_cast<size_t>(ArenaPageType::Logical)]);
        RowValue("  World3D chunks (4 MB)", stats.cpuChunksByType[static_cast<size_t>(ArenaPageType::World3D)]);
        RowValue("  World2D chunks (4 MB)", stats.cpuChunksByType[static_cast<size_t>(ArenaPageType::World2D)]);
        RowValue("  DynamicBlob chunks (4 MB)", stats.cpuChunksByType[static_cast<size_t>(ArenaPageType::DynamicBlob)]);
        RowValue("  General chunks (4 MB)", stats.cpuChunksByType[static_cast<size_t>(ArenaPageType::General)]);
        RowValue("Scene3D geometry pages (all tabs)", stats.gpuGeometryPages);
        RowValue("Scene3D page VRAM (MB)", stats.gpuGeometryBytes / kBytesPerMB);

        /* One block per attached monitor, straight out of gpu.screens[] - the global monitor table
        every other subsystem reads. No snapshot is taken: these fields are written only by
        MonitorEnumProc, and re-enumeration (FetchAllMonitorDetails / RestartRenderThreads) runs with
        the render threads JOINED, so a frame can never see the table change under it. That is the
        same guarantee RenderUIOverlay already relies on to read this monitor's SRV heap.

        The index is the one the rest of the engine uses (SingleUIWindow::currentMonitorIndex, one
        render thread per index), so this is what to read a "Monitor 1" in a log against. A headless
        run shows the single virtual display instead; a count of 0 draws nothing, and cannot be seen
        anyway - no monitors means no render threads, and no render thread means nobody draws this. */
        Heading("HARDWARE");
        char monitorHeading[96];
        char monitorName[48];
        for (int i = 0; i < gpu.currentMonitorCount; ++i) {
            const OneMonitorController& screen = gpu.screens[i];
            // Both names are std::wstring; the English MSDF atlas needs printable ASCII.
            CopyAscii(monitorName, screen.friendlyName);
            FormatBlockHeading(monitorHeading, "Monitor", static_cast<uint32_t>(i), monitorName);
            Heading(monitorHeading);
            CopyAscii(monitorName, screen.monitorName);
            Row("Device", monitorName);
            Row("Primary", screen.isPrimary ? "Yes" : "No");
            Row("Virtual display (headless)", screen.isVirtualMonitor ? "Yes" : "No");
            RowSize("Resolution (px)", screen.screenPixelWidth, screen.screenPixelHeight);
            // Top-left in virtual-desktop coords. Negative is normal - a monitor placed above or
            // to the left of the primary one starts there.
            FormatTwoInts(value, screen.monitorRect.left, screen.monitorRect.top, ", ");
            Row("Desktop origin (px)", value);
            RowSize("Work area (px)", screen.workAreaRect.right - screen.workAreaRect.left,
                screen.workAreaRect.bottom - screen.workAreaRect.top);
            RowSize("Physical size (mm)", screen.screenPhysicalWidth, screen.screenPhysicalHeight);
            RowSize("Effective DPI", screen.dpiX, screen.dpiY);      // What Windows scales by.
            RowSize("Raw DPI", screen.rawDpiX, screen.rawDpiY);      // Native hardware DPI.
            RowSize("Physical DPI", screen.physicalDpiX, screen.physicalDpiY); // From size in mm.
            RowValue("Scale (%)", static_cast<uint32_t>(screen.scaleFactor * 100.0 + 0.5));
            RowValue("Refresh rate (Hz)", static_cast<uint32_t>(screen.refreshRate));
            RowValue("Color depth (bits)", static_cast<uint32_t>(screen.colorDepth));
            Row("Orientation", OrientationName(screen.orientation));
        }

        // Cumulative since launch. These only ever climb, so a rate has to be read by watching
        // them change - they answer "how much work has this session done", not "how busy is it now".
        Heading("COPY THREAD - CUMULATIVE");
        RowValue("Batches drained", gCopyStats.batches.load(std::memory_order_relaxed));
        RowValue("Chunks published", gCopyStats.chunks.load(std::memory_order_relaxed));
        RowValue("Commands applied", gCopyStats.commands.load(std::memory_order_relaxed));
        RowValue("Pages cloned", gCopyStats.pagesCloned.load(std::memory_order_relaxed));
        RowValue("Pages compacted", gCopyStats.pagesCompacted.load(std::memory_order_relaxed));
        RowValue("Clone traffic (MB)",
            gCopyStats.clonedBytes.load(std::memory_order_relaxed) / kBytesPerMB);
        RowValue("Staged through upload ring (MB)",
            gCopyStats.ringBytes.load(std::memory_order_relaxed) / kBytesPerMB);
        RowValue("Oversize staging fallbacks",
            gCopyStats.oversizeStaging.load(std::memory_order_relaxed));
        RowValue("Transform-only moves (zero clones)",
            gCopyStats.transformOnlyEdits.load(std::memory_order_relaxed));
        RowValue("Visibility mask writes", gCopyStats.maskWrites.load(std::memory_order_relaxed));

        // Gauges: what is true right now. Sustained growth in the retire backlog is the
        // frozen-monitor failure mode that ends in VRAM exhaustion.
        Heading("COPY THREAD - LIVE");
        RowValue("Commands still queued", gCopyStats.queueDeferred.load(std::memory_order_relaxed));
        RowValue("Objects hidden in some SubTab",
            gCopyStats.hiddenInstances.load(std::memory_order_relaxed));
        RowValue("Retire backlog (pages + snapshots)",
            gCopyStats.liveRetireBacklog.load(std::memory_order_relaxed));

        // High-water marks. A peak reads like a stuck value when it is only recording a stall that
        // has since cleared - compare against the live gauges above before concluding anything.
        Heading("COPY THREAD - PEAK");
        RowValue("Upload ring high water (KB)",
            gCopyStats.ringHighWater.load(std::memory_order_relaxed) / kBytesPerKB);
        RowValue("Retire backlog peak",
            gCopyStats.peakRetireBacklog.load(std::memory_order_relaxed));
        RowValue("Max active pages in one tab",
            gCopyStats.maxActivePages.load(std::memory_order_relaxed));

        /* These four are per-tab quantities that the copy thread publishes into GLOBAL atomics
        from inside its per-tab sweep loop, so what survives is whichever tab it swept last. Shown
        here rather than in the per-tab blocks below because that is what the numbers actually are;
        making them genuinely per-tab means giving each tab its own counters. */
        Heading("COPY THREAD - LAST SWEPT TAB");
        RowPair("Instance indexes (pending / free)",
            gCopyStats.pendingIndexes.load(std::memory_order_relaxed),
            gCopyStats.freeIndexes.load(std::memory_order_relaxed));
        RowPair("Arena slots (pending / free)",
            gCopyStats.pendingSlots.load(std::memory_order_relaxed),
            gCopyStats.freeSlots.load(std::memory_order_relaxed));

        // One block per engineering tab. Tab 0 is skipped by SampleStats - it holds no geometry.
        char tabHeading[96];
        for (const TabStats& perTab : stats.tabs) {
            FormatBlockHeading(tabHeading, "Tab", perTab.tabIndex, perTab.name);
            Heading(tabHeading);
            RowValue("Scene3D pages", perTab.scenePages);
            RowValue("Page2D pages", perTab.page2DPages);
            RowValue("Objects resident", perTab.objects);
            RowValue("Page VRAM (KB)", perTab.pageBytes / kBytesPerKB);
            RowValue("Live geometry (KB)", perTab.liveBytes / kBytesPerKB);
            RowValue("Holes (KB)", perTab.holeBytes / kBytesPerKB);
            // Against USED bytes, not page capacity: that is the ratio page compaction triggers on.
            const uint64_t used = perTab.liveBytes + perTab.holeBytes;
            RowValue("Fragmentation (%)", used == 0 ? 0 : perTab.holeBytes * 100 / used);
            RowValue("Instance registry committed", perTab.registryCommitted);
        }
        if (stats.tabs.empty()) {
            Heading("ENGINEERING TABS");
            Row("None open.", nullptr);
        }

        if (!measuring) break;

        scrollPx = UpdateScrollAndDrawScrollbar(ctx, uiRes, input, gStatsScroll,
            widthPx, clipTop, clipBottom, rowHeightPx, scrollbarWidth, scrollbarX, contentY);
    }
}

#ifdef _DEBUG
void DebugVerifyQueuesEmpty() {
    DATASETTAB& tab = allTabs[kApplicationTabId];
    ACTION_DETAILS leaked{};
    while (tab.userInputQueue->try_pop(leaked)) {
        std::cerr << "[apptab][bug] userInputQueue received action "
                  << static_cast<int>(leaked.actionType) << std::endl;
    }
    while (tab.todoCPUQueue->try_pop(leaked)) {
        std::cerr << "[apptab][bug] todoCPUQueue received action "
                  << static_cast<int>(leaked.actionType) << std::endl;
    }
}
#endif

} // namespace ApplicationTab
