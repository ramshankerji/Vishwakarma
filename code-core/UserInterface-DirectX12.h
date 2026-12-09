// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX   //
#include <windows.h>   // MUST be before d3d12.h
#include <d3d12.h>
#include <d3dx12.h>
#include <dxgi1_6.h>
#include <wrl.h>
#include <vector>
#include <array>
#include <unordered_map>
#include <iostream>
#include <atomic>

#include "ConstantsApplication.h"
#include "UserInterface.h" // It also includes "UserInterface-TextTranslations.h"

// Do not #include "विश्वकर्मा.h" otherwise it will lead to circular dependency error. Declare this struct exist.
struct SingleUIWindow; // Add this forward declaration:
struct InternalSubTab;

using Microsoft::WRL::ComPtr;

struct DX12ResourcesUI { // GPU resources shared by all windows (read-only during recording).
    // The dynamic vertex/index/ortho buffers live per window (DX12ResourcesPerWindow): all
    // windows of a monitor are recorded into ONE command list and executed together, so a
    // shared upload buffer would be overwritten by the last-recorded window.
    std::array<ComPtr<ID3D12Resource>, UI_MAX_ATLAS_TEXTURES> uiAtlasTextures; // 1024×1024 or 2048×2048 RGBA (or R8 for alpha-only)

    ComPtr<ID3D12PipelineState> uiPSO;
    ComPtr<ID3D12RootSignature> uiRootSignature;
    ComPtr<ID3D12DescriptorHeap> srvHeap;
    ComPtr<ID3D12DescriptorHeap> samplerHeap;

    uint32_t maxVertices = 65536;
    uint32_t maxIndices = 65536 * 3;
};

// DirectX12 Immediate Mode UI System (Phase 4A). Tab Bar Rendering Only
// External interfaces of User Interface sub module of the code. The platform-agnostic pieces
// (UIDrawContext, Push* tessellation, PrecomputeTopRibbonLayout, BuildUIOverlay, atlas bitmap
// builders) are declared in UserInterface.h and implemented in UserInterface.cpp.
void InitUIResources(DX12ResourcesUI& uiRes, ID3D12Device* device);
void CleanupUIResources(DX12ResourcesUI& uiRes);

// Slots 0 and 1 are currently reserved for the mandatory English and Icon atlases.
// Future script atlases can use slots [UI_FIRST_DYNAMIC_SCRIPT_ATLAS_SLOT, UI_MAX_ATLAS_TEXTURES).
bool UploadUIAtlasTexture(DX12ResourcesUI& uiRes, ID3D12Device* device, uint32_t atlasSlot,
    const AtlasBitmap& atlas);

// (Re)builds monitor `monitorId`'s icon atlas at its DPI-floored icon cell size and (re)creates that
// monitor's SRV heap (English@0 shared, icon@1 this monitor). Call from RestartRenderThreads while the
// render threads are joined; the old atlas must already be drained + released (see RestartRenderThreads).
void BuildMonitorIconAtlas(DX12ResourcesUI& uiRes, ID3D12Device* device, int monitorId);

void RenderUIOverlay(SingleUIWindow& window, ID3D12GraphicsCommandList* cmdList,
    DX12ResourcesUI& uiRes, UITopRibbonLayout& topRibbonLayout,
    float monitorDPIX, float monitorDPIY, const UIInput& input,
    uint64_t activeInternalSubTabMemoryId, int monitorId);
