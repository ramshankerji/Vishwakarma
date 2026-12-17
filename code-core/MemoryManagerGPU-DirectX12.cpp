// Copyright (c) 2025-2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "MemoryManagerGPU-DirectX12.h"
#include "RenderPage2D-DirectX12.h"
#include "UserInterface-DirectX12.h"
#include "RenderScene3D.h"
#include "ShaderSceneVertex_16.h"
#include "ShaderScenePixel.h"
#include <algorithm>
#include <cmath>
#include "विश्वकर्मा.h"
#include <iomanip>
#include <colors.h>

// Global Variables declared in विश्वकर्मा.cpp
extern शंकर gpu;
UploadQueue gUploadQueue;
GpuCopyStats gCopyStats;
GpuRenderStats gRenderStats;
extern std::atomic<uint64_t> atlasFence;

// --- Global upload ring (graphics.md, 10M plan Step 0) ------------------------------------------

void GpuUploadRing::Initialize() {
    if (buffer) return;
    capacity = kCapacity;
    CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
    auto desc = CD3DX12_RESOURCE_DESC::Buffer(capacity);
    ThrowIfFailed(gpu.device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer)));
    buffer->SetName(L"Upload Ring");
    CD3DX12_RANGE readRange(0, 0); // The CPU only ever writes to it.
    ThrowIfFailed(buffer->Map(0, &readRange, reinterpret_cast<void**>(&mapped)));
    head = tail = 0;
}

void GpuUploadRing::Shutdown() {
    if (mapped) {
        buffer->Unmap(0, nullptr);
        mapped = nullptr;
    }
    buffer.Reset();
    inFlight.clear();
    head = tail = capacity = 0;
}

void GpuUploadRing::Reclaim() {
    if (!gpu.copyFence) return;
    const uint64_t completed = gpu.copyFence->GetCompletedValue();
    if (completed == UINT64_MAX) return; // Device lost; leave the ring alone.
    while (!inFlight.empty() && inFlight.front().fence <= completed) {
        tail = inFlight.front().end;
        inFlight.pop_front();
    }
}

bool GpuUploadRing::Allocate(uint64_t bytes, uint8_t*& outCpu, uint64_t& outOffset) {
    if (!mapped || bytes == 0 || bytes > capacity) return false; // Oversize: caller falls back.
    Reclaim();

    uint64_t start = (head + kAlignment - 1) & ~(kAlignment - 1);
    // Keep every region physically contiguous, so one CopyBufferRegion covers it: when an
    // allocation would straddle the wrap point, skip the leftover fragment at the end of the
    // buffer. Those skipped bytes stay accounted for (the cursors are monotonic) and are reclaimed
    // along with the region that follows them.
    const uint64_t offsetInRing = start % capacity;
    if (offsetInRing + bytes > capacity) start += capacity - offsetInRing;

    if (start + bytes - tail > capacity) return false; // No space until more fences complete.

    outOffset = start % capacity;
    outCpu = mapped + outOffset;
    head = start + bytes;
    if (UsedBytes() > highWaterBytes) highWaterBytes = UsedBytes();
    return true;
}

void GpuUploadRing::TagSubmission(uint64_t fenceValue) {
    const uint64_t lastTaggedEnd = inFlight.empty() ? tail : inFlight.back().end;
    if (head > lastTaggedEnd) inFlight.push_back({ head, fenceValue });
}

// --- Reserved-tile instance buffers (graphics.md, 10M plan Steps 2 and 4) -----------------------

void TiledInstanceBuffer::Initialize(uint32_t elementBytesIn, uint32_t maxCapacityIn,
    const wchar_t* debugName) {
    if (resource) return;
    elementBytes = elementBytesIn;
    maxCapacity = maxCapacityIn;
    // Tiles are a fixed 64 KB, and growth is expressed in whole tiles, so an element size that does
    // not divide a tile would leave a record straddling the boundary between a committed and an
    // uncommitted tile.
    if (kInstanceArenaTileBytes % elementBytes != 0) ThrowIfFailed(E_INVALIDARG);

    auto desc = CD3DX12_RESOURCE_DESC::Buffer(
        static_cast<uint64_t>(maxCapacity) * elementBytes);
    ThrowIfFailed(gpu.device->CreateReservedResource(&desc, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(&resource)));
    resource->SetName(debugName);
    va = resource->GetGPUVirtualAddress();
    capacity = 0;
}

void TiledInstanceBuffer::Shutdown() {
    // Releasing the reserved resource drops its tile mappings, after which the backing heaps are
    // free to go. Nothing was ever mapped, so there is nothing to unmap.
    va = 0;
    resource.Reset();
    heaps.clear();
    capacity = 0;
}

bool TiledInstanceBuffer::Grow(uint32_t minimumCapacity) {
    if (minimumCapacity <= capacity) return false;
    if (minimumCapacity > maxCapacity) {
        std::cerr << "Instance buffer exhausted: needs " << minimumCapacity
            << " elements, the reserved range holds " << maxCapacity << "." << std::endl;
        ThrowIfFailed(E_OUTOFMEMORY);
    }
    const uint32_t elementsPerTile = ElementsPerTile();
    const uint32_t oldCapacity = capacity;
    // Double, then round up to a whole tile. A 4-byte element needs 16384 per tile, so the first
    // step for the redirect table is one tile rather than the nominal 4096.
    uint32_t newCapacity = oldCapacity == 0 ? kInstanceInitialCapacity : oldCapacity * 2;
    while (newCapacity < minimumCapacity) newCapacity *= 2;
    newCapacity = ((newCapacity + elementsPerTile - 1) / elementsPerTile) * elementsPerTile;
    if (newCapacity > maxCapacity) newCapacity = maxCapacity;

    const uint32_t firstTile = oldCapacity / elementsPerTile;
    const uint32_t tileCount = newCapacity / elementsPerTile - firstTile;

    D3D12_HEAP_DESC heapDesc = {};
    heapDesc.SizeInBytes = static_cast<uint64_t>(tileCount) * kInstanceArenaTileBytes;
    heapDesc.Properties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    heapDesc.Alignment = 0; // 64 KB default, which is the tile size.
    heapDesc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
    ComPtr<ID3D12Heap> tileHeap;
    ThrowIfFailed(gpu.device->CreateHeap(&heapDesc, IID_PPV_ARGS(&tileHeap)));

    /* Tile mapping is a QUEUE operation, not a command-list one. The copy queue is the right queue:
    the copy thread owns growth, and UpdateTileMappings enqueued here is ordered ahead of the
    ExecuteCommandLists that will write into the new tiles. No fence gating is needed either - the
    tiles being committed back elements past the current high-water mark, which nothing published
    can reference yet. */
    D3D12_TILED_RESOURCE_COORDINATE startCoordinate = {};
    startCoordinate.X = firstTile;
    D3D12_TILE_REGION_SIZE regionSize = {};
    regionSize.NumTiles = tileCount;
    regionSize.UseBox = FALSE;
    const D3D12_TILE_RANGE_FLAGS rangeFlags = D3D12_TILE_RANGE_FLAG_NONE;
    const UINT heapRangeStartOffset = 0;
    const UINT rangeTileCount = tileCount;
    gpu.copyCommandQueue->UpdateTileMappings(resource.Get(), 1, &startCoordinate, &regionSize,
        tileHeap.Get(), 1, &rangeFlags, &heapRangeStartOffset, &rangeTileCount,
        D3D12_TILE_MAPPING_FLAG_NONE);

    heaps.push_back(std::move(tileHeap));
    capacity = newCapacity;

    std::wcout << L"Instance buffer grown: " << oldCapacity << L" -> " << newCapacity
        << L" x " << elementBytes << L" B ("
        << (static_cast<uint64_t>(newCapacity) * elementBytes / 1024) << L" KB committed)."
        << std::endl;
    return true;
}

// --- Per-tab identity registry (graphics.md, 10M plan Step 3) -----------------------------------

void InstanceRegistry::Initialize(uint32_t maxInstances) {
    if (entries) return;
    reservedBytes = static_cast<uint64_t>(maxInstances) * sizeof(InstanceRegistryEntry);
    entries = static_cast<InstanceRegistryEntry*>(
        VirtualMemory::reserve_address_space(reservedBytes));
    if (!entries) {
        reservedBytes = 0;
        ThrowIfFailed(E_OUTOFMEMORY);
    }
    committedBytes = 0;
    committedCount.store(0, std::memory_order_release);
}

void InstanceRegistry::Shutdown() {
    if (entries) VirtualMemory::release_address_space(entries, reservedBytes);
    entries = nullptr;
    reservedBytes = committedBytes = 0;
    committedCount.store(0, std::memory_order_release);
    indexOfMemoryId.clear();
}

void InstanceRegistry::Commit(uint32_t count) {
    if (!entries) return;
    const uint64_t needed = static_cast<uint64_t>(count) * sizeof(InstanceRegistryEntry);
    if (needed <= committedBytes) return;
    uint64_t target = ((needed + kCommitBlockBytes - 1) / kCommitBlockBytes) * kCommitBlockBytes;
    if (target > reservedBytes) target = reservedBytes;
    if (!VirtualMemory::commit_memory(reinterpret_cast<uint8_t*>(entries) + committedBytes,
        target - committedBytes)) {
        ThrowIfFailed(E_OUTOFMEMORY);
    }
    committedBytes = target;
    // Publish last: a render thread that sees the new count is guaranteed to see committed pages.
    committedCount.store(static_cast<uint32_t>(committedBytes / sizeof(InstanceRegistryEntry)),
        std::memory_order_release);
}

void InstanceRegistry::Clear() {
    indexOfMemoryId.clear();
    // Zero the live range so no render-thread read can follow a page pointer into a destroyed page.
    if (entries && committedBytes) memset(entries, 0, static_cast<size_t>(committedBytes));
}

void शंकर::InitD3DDeviceOnly() {
    UINT dxgiFactoryFlags = 0;
#if defined(_DEBUG)
    // Enable debug layer in debug mode
    ComPtr<ID3D12Debug> debugController;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController)))) {
        debugController->EnableDebugLayer();
        dxgiFactoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    
    //Modern Adapter Selection. Prerequisite : Windows 10 1803+ / Windows 11
    ThrowIfFailed(CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(&factory6)));// Create DXGI factory
    ComPtr<IDXGIAdapter4> hardwareAdapter;
    SIZE_T maxDedicatedVideoMemory = 0, maxSharedMemory = 0;
    bool foundHardware = false;

    for (UINT adapterIndex = 0;; ++adapterIndex) {
        ComPtr<IDXGIAdapter4> adapter;
        // Prefer high performance GPUs (Discrete over Integrated)
        if (FAILED(factory6->EnumAdapterByGpuPreference(adapterIndex,
            DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)))) { break; }// No more adapters
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue; // Skip software adapters (WARP)
		// Check if adapter supports D3D12. Continue if Not D3D12 capable.
        if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, _uuidof(ID3D12Device), nullptr))) continue;
        foundHardware = true;
        if (desc.DedicatedVideoMemory > maxDedicatedVideoMemory) { // Pick adapter with highest Dedicated VRAM
            maxDedicatedVideoMemory = desc.DedicatedVideoMemory;
            maxSharedMemory = desc.SharedSystemMemory;
            hardwareAdapter = adapter;
        }
        else if (maxDedicatedVideoMemory == 0 && desc.SharedSystemMemory > maxSharedMemory) {
            maxSharedMemory = desc.SharedSystemMemory; // UMA system case (all dedicated memory = 0)
            hardwareAdapter = adapter;
        }
    }

    if (hardwareAdapter) {
        DXGI_ADAPTER_DESC1 desc;
        hardwareAdapter->GetDesc1(&desc);
        std::wcout << L"Selected GPU: " << desc.Description << std::endl;
        std::wcout << L"Dedicated VRAM: " << (desc.DedicatedVideoMemory / (1024 * 1024)) << L" MB" << std::endl;
        std::wcout << L"Shared Memory:  " << (desc.SharedSystemMemory / (1024 * 1024))   << L" MB" << std::endl;
        ThrowIfFailed(D3D12CreateDevice(hardwareAdapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    }
    else {
        std::wcout << L"No suitable hardware adapter found. Falling back to WARP." << std::endl;
        ComPtr<IDXGIAdapter> warpAdapter;
        ThrowIfFailed(factory6->EnumWarpAdapter(IID_PPV_ARGS(&warpAdapter)));
        ThrowIfFailed(D3D12CreateDevice(warpAdapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    }

    // TODO: Upgrade for detection of Highest Feature level supported by the adapter in future.
    // D3D_FEATURE_LEVEL_12_0 should be available on all Windows 10+ GPUs.
    // We will require 12_0 as minimum in future when we use more advanced features.
    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_0 };

    gpu.rtvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    gpu.cbvSrvUavDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // Tiled-resource tier. The per-tab instance arena is a reserved buffer, so Tier 1 is a hard
    // requirement; the installer is where the check belongs, this is the startup backstop.
    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))) {
        tiledResourcesTier = options.TiledResourcesTier;
    }
    std::wcout << L"Tiled Resources Tier: " << static_cast<int>(tiledResourcesTier) << std::endl;
    if (tiledResourcesTier < D3D12_TILED_RESOURCES_TIER_1) {
        std::wcerr << L"FATAL: this GPU reports no tiled-resource support. Vishwakarma requires "
                      L"Tiled Resources Tier 1 (reserved buffers) for the per-tab instance arena."
                   << std::endl;
    }

    //Copy thread is global. Hence it's variables are initialized here.
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_COPY; // Distinct Copy Queue!
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&copyCommandQueue));
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copyFence));
    copyFenceValue = 1;
    copyFenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);

    // The single staging buffer for every copy-thread upload. Created after copyFence, which
    // GpuUploadRing::Reclaim reads. Render threads have not started yet.
    uploadRing.Initialize();

    // Shared geometry for every tab. Needs the copy queue and fence above; runs before any thread
    // starts, so the library is resident before anything can reference it.
    InitPrimitiveLibrary(device.Get());

    rttFormat = DXGI_FORMAT_R8G8B8A8_UNORM; //Initially. Latter upgrade during HDR implementation.
    //When implementing HDR, check if hardware support this.
}

// Implementation
void शंकर::InitD3DPerTab(DX12ResourcesPerTab& tabRes) {

    // Geometry staging is NOT per tab: every upload goes through the global gpu.uploadRing.

    /* Instance arena + redirect table + visibility mask: three RESERVED (tiled) buffers covering
    MV_MAX_INSTANCES_PER_TAB elements each. No physical memory is committed here - tiles are mapped
    behind them as objects arrive, so a freshly opened tab costs nothing but virtual address space.
    All three are device-local, so unlike the old world-matrix table they are not CPU-mappable:
    records, redirect flips and mask writes reach them through the upload ring like every other
    copy-thread write. (10M plan Steps 2, 4 and 5.) */
    tabRes.instanceArena.Initialize(kInstanceRecordBytes, MV_MAX_INSTANCES_PER_TAB,
        L"Instance Arena");
    tabRes.instanceSlotOf.Initialize(kInstanceSlotBytes, MV_MAX_INSTANCES_PER_TAB,
        L"Instance Redirect");
    tabRes.visibilityMask.Initialize(kVisibilityMaskBytes, MV_MAX_INSTANCES_PER_TAB,
        L"Visibility Mask");

    // SRV on per-tab shader-visible heap (already declared in struct). Unused by today's root-SRV
    // draw paths; it is the descriptor the Step 7 cull dispatch will need.
    D3D12_DESCRIPTOR_HEAP_DESC srvDesc = {};
    srvDesc.NumDescriptors = 1;
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ThrowIfFailed(gpu.device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&tabRes.srvHeap)));

    tabRes.instanceCount = 0;
    tabRes.instanceSlotCount = 0;
    tabRes.freeInstanceIndexes.clear();
    tabRes.freeInstanceSlots.clear();
    tabRes.pendingFreeInstanceIndexes.clear();
    tabRes.pendingFreeInstanceSlots.clear();
    tabRes.hiddenInstanceMasks.clear();
    tabRes.registry.Initialize(MV_MAX_INSTANCES_PER_TAB);
    GrowInstanceArena(tabRes, kInstanceInitialCapacity); // First tiles + the matching SRV.
    tabRes.instanceSlotOf.Grow(kInstanceInitialCapacity);
    tabRes.visibilityMask.Grow(kInstanceInitialCapacity);

    // Create root signature with constant buffer
    D3D12_FEATURE_DATA_ROOT_SIGNATURE featureData = {};
    featureData.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_1;
    //Check if the GPU supports Root Signature version 1.1 (newer, more efficient) or fall back to 1.0.
    if (FAILED(gpu.device->CheckFeatureSupport(D3D12_FEATURE_ROOT_SIGNATURE, &featureData, sizeof(featureData)))) {
        featureData.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_0;
    }

    CD3DX12_DESCRIPTOR_RANGE1 ranges[2] = {}; // Not used now. Kept for reference/future use. Do not remove.
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_CBV,
        1, // There will be total 1 Nos. of Constant Buffer Descriptors passed to shaders.
        0, // Base shader register i.e register(b0) in HLSL
        0, // Register space 0. Since we are greenfield project, we don't need separate space 1
        //D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC); //Optimization hint - data doesn't change often
        D3D12_DESCRIPTOR_RANGE_FLAG_NONE); //Now it does change every frame, so no static flag.
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);

    CD3DX12_ROOT_PARAMETER1 rootParameters[6] = {}; // 10 DWORDs total, well under the 64 limit.

    // No descriptor ranges needed!
    // b0 : ViewProj Constant Buffer (Root Descriptor)
    rootParameters[0].InitAsConstantBufferView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_VERTEX);
    // t0 : Instance arena Structured Buffer (Root Descriptor)
    rootParameters[1].InitAsShaderResourceView(0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_VERTEX);
    // b1 : gpuInstanceIndex (Root Constant - 1 uint) (32-bit constant)
    rootParameters[2].InitAsConstants(1, 1, 0, D3D12_SHADER_VISIBILITY_VERTEX);
    // t1 : InstanceSlotOf redirect table (Root Descriptor). The vertex shader loads
    // InstanceSlotOf[gpuInstanceIndex] first, then the record at that slot - the two-load form
    // that makes a transform edit a 4-byte flip instead of a 64-byte overwrite (10M plan Step 4).
    rootParameters[3].InitAsShaderResourceView(1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_VERTEX);
    // t2 : VisibilityMask, 8 bytes per gpuInstanceIndex (10M plan Step 5).
    rootParameters[4].InitAsShaderResourceView(2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, D3D12_SHADER_VISIBILITY_VERTEX);
    /* b2 : the drawing Viewport's SubTab bit index. Deliberately a SEPARATE root constant range
    from b1 rather than a second value inside it: b1 is written per command by the command signature
    (D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT, Num32BitValuesToSet = 1), and mixing a render-thread-set
    value into the range ExecuteIndirect overwrites is a trap waiting to be sprung. Adding
    parameters here is safe for the command signature below because it addresses index 2, unchanged. */
    rootParameters[5].InitAsConstants(1, 2, 0, D3D12_SHADER_VISIBILITY_VERTEX);

    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC rootSignatureDesc;
    rootSignatureDesc.Init_1_1(_countof(rootParameters), rootParameters,
        0, nullptr, // Static samplers (none used here)
        D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT); //allows vertex input

    //Root Signatures ( basically a data-structure storing constant buffer, descriptor table ranges etc.
    //are required to be serialized, i.e. to be converted into a binary data GPU can understand.
    //Root signatures are immutable once created and optimized for the GPU's command processor. 
    ComPtr<ID3DBlob> signature;
    ComPtr<ID3DBlob> error;
    D3DX12SerializeVersionedRootSignature(&rootSignatureDesc, featureData.HighestVersion, &signature, &error);
    gpu.device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
        IID_PPV_ARGS(&tabRes.rootSignature));
    if (tabRes.rootSignature) tabRes.rootSignature->SetName(L"Scene3D");

    /* Note that The root signature is like a function declaration. It defines the interface but doesn't
    contain actual data. Now that we have declared the data layout, time to prepare for movement
    of the data from CPU RAM to GPU RAM. This way we update the constant every frame without
    changing the root signature. */

    // Shaders are compiled to DXIL during the build and embedded into the executable.

    /* The lean 16-byte vertex input layout - must match struct Vertex in डेटा.h and the input
    signature of ShaderSceneVertex_16.hlsl. Selection3D::kSceneInputLayout is the second copy of
    this, shared by the pick and highlight PSOs; change both together.

    There is no COLOR element any more: color is one RGBA8 per OBJECT, read by the vertex shader
    from InstanceRecord::packedColor. See struct Vertex for what that cost and why. */
    D3D12_INPUT_ELEMENT_DESC inputElementDescs[] = {
        // Position: 3 Floats (12 bytes)
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        // Normal: 4 Bytes Packed (Packed into 1 element, Offset 12)
        // DXGI_FORMAT_R8G8B8A8_SNORM automatically unpacks 0..255 to -1.0..1.0 float in shader
        { "NORMAL"  , 0, DXGI_FORMAT_R8G8B8A8_SNORM,  0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }// Offset 12
    };

    // Create the pipeline state object with depth testing enabled
    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.InputLayout = { inputElementDescs, _countof(inputElementDescs) };
    psoDesc.pRootSignature = tabRes.rootSignature.Get();
    psoDesc.VS = CD3DX12_SHADER_BYTECODE(g_sceneVertexShader16, sizeof(g_sceneVertexShader16));
    psoDesc.PS = CD3DX12_SHADER_BYTECODE(g_scenePixelShader, sizeof(g_scenePixelShader));
    psoDesc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    psoDesc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT); //(default = replace)
    psoDesc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT); // Enable depth testing
    psoDesc.SampleMask = UINT_MAX;
    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    psoDesc.NumRenderTargets = 1;
    psoDesc.RTVFormats[0] = gpu.rttFormat;
    psoDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT; // Set depth stencil format
    psoDesc.SampleDesc.Count = 1;
    gpu.device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&tabRes.pipelineState));
    signature.Reset();
    if (error) error.Reset();

    // Following part of the code is to facilitate Indirect Drawing.
    // Command Signature
    D3D12_INDIRECT_ARGUMENT_DESC args[2] = {};
    args[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    args[0].Constant.RootParameterIndex = 2;   // b1 gpuInstanceIndex
    args[0].Constant.Num32BitValuesToSet = 1;
    args[0].Constant.DestOffsetIn32BitValues = 0;
    args[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC sigDesc = {};
    sigDesc.pArgumentDescs = args;
    sigDesc.NumArgumentDescs = _countof(args);
    sigDesc.ByteStride = sizeof(IndirectCommand);
    ThrowIfFailed(gpu.device->CreateCommandSignature(// root signature NOT required (already bound)
        &sigDesc, tabRes.rootSignature.Get(), IID_PPV_ARGS(&tabRes.commandSignature)));

    /* Second signature: the ONE ExecuteIndirect per Viewport that the GPU compaction pass feeds
    (graphics.md, 10M plan Step 7). It differs from the signature above only by carrying the vertex
    and index buffer views per command, which is precisely what lets commands from DIFFERENT pages
    share one buffer - the draw loop then binds no IA state at all and issues one call for the whole
    Viewport instead of one per page.

    Both signatures coexist on purpose. The per-page one above still drives the legacy draw path, the
    GPU pick pass and the print path, all of which read a page's 24-byte templates directly.

    Argument ORDER must match VisibleIndirectCommand field for field: D3D12 packs the arguments
    tightly in this order, and views-first is what keeps the two GPU virtual addresses 8-byte
    aligned. The draw must be last, which D3D12 requires anyway. */
    D3D12_INDIRECT_ARGUMENT_DESC visibleArgs[4] = {};
    visibleArgs[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
    visibleArgs[0].VertexBuffer.Slot = 0;
    visibleArgs[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW;
    visibleArgs[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    visibleArgs[2].Constant.RootParameterIndex = 2;   // b1 gpuInstanceIndex
    visibleArgs[2].Constant.Num32BitValuesToSet = 1;
    visibleArgs[2].Constant.DestOffsetIn32BitValues = 0;
    visibleArgs[3].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC visibleSigDesc = {};
    visibleSigDesc.pArgumentDescs = visibleArgs;
    visibleSigDesc.NumArgumentDescs = _countof(visibleArgs);
    visibleSigDesc.ByteStride = sizeof(VisibleIndirectCommand);
    ThrowIfFailed(gpu.device->CreateCommandSignature(&visibleSigDesc, tabRes.rootSignature.Get(),
        IID_PPV_ARGS(&tabRes.visibleCommandSignature)));

    // 3D click-selection GPU resources (pick / highlight PSOs, rotation-cube pipeline).
    // Requires tabRes.rootSignature (created above), so initialize it here.
    InitSelection3DResources(tabRes);

    // Note: No Fence or Wait here. Resource creation is immediate.
    // Data upload sync happens in Copy Thread.
    std::wcout << "Initialized Resources for Tab." << std::endl;
}

void शंकर::WaitForPreviousFrame(const DX12ResourcesPerRenderThread& dx) {
    // Signal and increment the fence value
    const UINT64 currentFenceValue = gpu.renderFenceValue.fetch_add(1);
    //Tells the GPU command queue to "signal" (mark) the fence with the current fence value when it 
    //finishes executing all previously submitted commands.
    dx.commandQueue->Signal(dx.fence.Get(), currentFenceValue);

    // Wait until the previous frame is finished
    if (dx.fence->GetCompletedValue() < currentFenceValue) {
        dx.fence->SetEventOnCompletion(currentFenceValue, dx.fenceEvent);
        //This is the one halting CPU thread till fence completes.
        WaitForSingleObject(dx.fenceEvent, INFINITE);
    }

    // Update the frame index. Now done by render thead itself.
    // dx.frameIndex = dx.swapChain->GetCurrentBackBufferIndex();
}

void शंकर::CleanupTabResources(DX12ResourcesPerTab& tabRes) {
    // Release the GPU Resources
    tabRes.srvHeap.Reset();

    tabRes.instanceArena.Shutdown();
    tabRes.instanceSlotOf.Shutdown();
    tabRes.visibilityMask.Shutdown();
    tabRes.instanceCount = 0;
    tabRes.instanceSlotCount = 0;
    tabRes.freeInstanceIndexes.clear();
    tabRes.freeInstanceSlots.clear();
    tabRes.pendingFreeInstanceIndexes.clear();
    tabRes.pendingFreeInstanceSlots.clear();
    tabRes.hiddenInstanceMasks.clear();
    tabRes.registry.Shutdown();

    CleanupSelection3DResources(tabRes);
    CleanupPickPassContext(tabRes.pickCtx);

    tabRes.rootSignature.Reset();
    tabRes.pipelineState.Reset();
    tabRes.commandSignature.Reset();
    tabRes.visibleCommandSignature.Reset();

    std::wcout << "Cleaned up Tab Geometry Resources." << std::endl;
}

void शंकर::CleanupD3DGlobal() {
    // 0. Per-monitor resources. gpu.screens[] outlives the render threads (queues deliberately
    // survive thread restarts), so nothing else ever releases these. Safe here because every render
    // thread has already exited; the icon atlas / SRV heap are otherwise only released by the
    // RestartRenderThreads rebuild path, which shutdown does not go through.
    for (OneMonitorController& screen : screens) {
        screen.uiSrvHeap.Reset();
        screen.uiIconAtlasTexture.Reset();
        screen.renderFence.Reset();
        if (screen.renderFenceEvent) {
            CloseHandle(screen.renderFenceEvent);
            screen.renderFenceEvent = nullptr;
        }
        screen.commandQueue.Reset();
    }

    // 1. Sync and Cleanup Copy Engine
    if (copyCommandQueue && copyFence) {
        // Simple wait: Signal and wait for it
        uint64_t flushValue = copyFenceValue.fetch_add(1);
        copyCommandQueue->Signal(copyFence.Get(), flushValue);
        if (copyFence->GetCompletedValue() < flushValue) {
            copyFence->SetEventOnCompletion(flushValue, copyFenceEvent);
            WaitForSingleObject(copyFenceEvent, INFINITE);
        }
    }

    // Release the staging ring only after the copy queue is idle (flushed just above): its mapped
    // memory is still the source of any copy the GPU has not finished.
    uploadRing.Shutdown();

    if (copyFenceEvent) {
        CloseHandle(copyFenceEvent);
        copyFenceEvent = nullptr;
    }

    copyCommandQueue.Reset();
    copyFence.Reset();

    // Release Device & Factory. Note: If any other ComPtrs (like buffers) are still alive elsewhere, 
    // the Device won't truly be destroyed here, triggering Debug Layer warnings.
    // Ensure CleanupWindowResources/CleanupTabResources are called first!
    device.Reset();
    factory6.Reset();
    hardwareAdapter.Reset();

#if defined(_DEBUG)
    // Optional: Report Live Objects
    ComPtr<IDXGIDebug1> dxgiDebug;
    if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgiDebug)))) {
        // DETAIL (not SUMMARY): prints each survivor's address and debug name instead of a bare
        // per-type count, so a leak points at the object that caused it. Names come from SetName().
        dxgiDebug->ReportLiveObjects(DXGI_DEBUG_ALL,
            DXGI_DEBUG_RLO_FLAGS(DXGI_DEBUG_RLO_DETAIL | DXGI_DEBUG_RLO_IGNORE_INTERNAL));
    }
#endif

    std::wcout << "Global D3D Shutdown Complete." << std::endl;
}

// Free memory that is guaranteed to be no longer in use by any rendering frame.
void शंकर::ProcessDeferredFrees(uint64_t lastCompletedRenderFrame) {
    // A real implementation would be more robust. This is a simple version.
    // Free any resource that became obsolete >= 2 frames ago.
    auto it = deferredFreeQueue.begin();
    while (it != deferredFreeQueue.end()) {
        if (it->frameNumber <= lastCompletedRenderFrame) {
            //std::wcout << "VRAM MANAGER: Reclaiming " << it->resource.size << " bytes." << std::endl;
            // In a real allocator, this space would be added to a free list.
            // In our simple bump allocator, we can't easily reuse it without compaction.
            it = deferredFreeQueue.erase(it);
        }
        else {
            ++it;
        }
    }
}

void ProcessTextureUpload(UploadRequest& req){
    auto& desc = req.texture;
    //std::wcout << "Debugging Process Texture Upload.";
    
    // Create DEFAULT heap texture
    auto texDesc = CD3DX12_RESOURCE_DESC::Tex2D(desc.format, desc.width, desc.height);
    ComPtr<ID3D12Resource> texture;
    CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
    // Note that we create the texture in COMMON state. Copy Queue automatically transitions it to COPY_DEST when we copy,
	// Similarly, Render Queue will transition it to PIXEL_SHADER_RESOURCE when binding to shader.
	// This allows us to avoid explicit resource barriers. COMMON is the recommended state for resoure across multiple queues.
    ThrowIfFailed(gpu.device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE,
        &texDesc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture)));
    
    UINT64 uploadSize; //Create upload buffer
    gpu.device->GetCopyableFootprints(&texDesc, 0, 1, 0, nullptr, nullptr, nullptr, &uploadSize);
    
    ComPtr<ID3D12Resource> uploadBuffer;
    auto bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(uploadSize);
    CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
    ThrowIfFailed(gpu.device->CreateCommittedResource( &uploadHeap, D3D12_HEAP_FLAG_NONE,
        &bufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploadBuffer) ));
    
    // Create command list (copy queue)
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> cmd;
    gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&allocator));
    gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, allocator.Get(), nullptr, IID_PPV_ARGS(&cmd));
    // Copy data
    D3D12_SUBRESOURCE_DATA data = {};
    data.pData = desc.pixels;
    data.RowPitch = desc.rowPitch;
    data.SlicePitch = desc.rowPitch * desc.height;
    UpdateSubresources(cmd.Get(), texture.Get(), uploadBuffer.Get(), 0, 0, 1, &data);
    
    cmd->Close();
    ID3D12CommandList* lists[] = { cmd.Get() }; // Now execute on copy queue.
    gpu.copyCommandQueue->ExecuteCommandLists(1, lists);
    
    // Use the pre-reserved fence value from InitUIResources
    uint64_t fenceValueToSignal = 0;
    if (req.completionFence) {
        // This is the value we reserved in InitUIResources with fetch_add(1)
        fenceValueToSignal = req.completionFence->load(std::memory_order_acquire);
    } else {
        // Fallback for any future non-UI uploads
        fenceValueToSignal = gpu.copyFenceValue.fetch_add(1, std::memory_order_relaxed);
    }
    // Publish the final texture BEFORE signaling the fence so any waiter waking on the fence
    // immediately observes the valid ComPtr.
    *req.outResource = texture;   // Give caller the final texture

    // Signal the exact fence value that the UI thread is waiting for
    gpu.copyCommandQueue->Signal(gpu.copyFence.Get(), fenceValueToSignal);
    if (req.completionFence) { // Write back the final value (render thread reads it)
        req.completionFence->store(fenceValueToSignal, std::memory_order_release);
    }

    // uploadBuffer is kept alive until this function returns (safe)

    // Force the CPU to wait here until the GPU has finished executing the commands.
    // This ensures 'uploadBuffer', 'allocator', and 'cmd' are not destroyed while in use.
    if (gpu.copyFence->GetCompletedValue() < fenceValueToSignal) {
        gpu.copyFence->SetEventOnCompletion(fenceValueToSignal, gpu.copyFenceEvent);
        WaitForSingleObject(gpu.copyFenceEvent, INFINITE);
    }

    if (req.completionFence) { // Write back the final value (render thread reads it)
        req.completionFence->store(fenceValueToSignal, std::memory_order_release);
    }
}

/* Copy-thread-only. Frees everything whose retire fence every live monitor has passed, and hands
fence-cleared matrix slots back to the free list.

Called from two places: once per copy-thread iteration (the classic sweep), and once per PUBLISHED
CHUNK inside ProcessScene3DCopyBatch. The second caller is not an optimisation - it is required.
Per-chunk publish retires the append-target page on every chunk, so a batch that produces many
chunks would otherwise pile up hundreds of ~4.25 MB pages with no reclaim until the whole batch
returned, and exhaust VRAM. (Observed: E_OUTOFMEMORY partway through a bulk import.)

Returns the largest per-tab retire backlog still outstanding, or SIZE_MAX when no monitor fence
could be read at all (nothing is safe to free then, and the caller must not act on the fence). */
std::atomic<uint64_t> gSafeRetireFence{ 0 };

bool QuerySafeRenderRetireFence(uint64_t& outSafeRetireFence) {
    bool foundAny = false;
    uint64_t minCompleted = UINT64_MAX;

    for (int i = 0; i < gpu.currentMonitorCount; ++i) {
        // Skip monitors whose render thread never started or has already exited and torn down its fence.
        if (!gpu.screens[i].renderFence) continue; // fence not created yet
        // renderFenceValue starts with 1 at the time of monitor creation.
        if (gpu.screens[i].renderFenceValue < 2) continue; // thread never signalled
        if (!gpu.screens[i].isScreenInitalized)  continue; // Skip inactive monitors

        // GetCompletedValue() is safe to call from any thread at any time;
        // it reads a value the GPU writes atomically.
        uint64_t completed = gpu.screens[i].renderFence->GetCompletedValue();
        // GetCompletedValue returns UINT64_MAX on device-lost.
        if (completed == UINT64_MAX) continue; // Treat completed.
        //Treat that monitor as if it has retired everything (it's already dead).
        if (completed < minCompleted) minCompleted = completed;
        foundAny = true;
    }
    if (!foundAny) return false;

    outSafeRetireFence = minCompleted;
    gSafeRetireFence.store(minCompleted, std::memory_order_release);
    return true;
}

size_t PruneRetiredGpuResources(uint64_t* outSafeRetireFence) {
    uint64_t safeRetireFence = 0;
    if (!QuerySafeRenderRetireFence(safeRetireFence)) return SIZE_MAX;
    if (outSafeRetireFence) *outSafeRetireFence = safeRetireFence;

    size_t worstBacklog = 0;
    uint16_t* tabList = publishedTabIndexes.load(std::memory_order_acquire);
    uint16_t tabCount = publishedTabCount.load(std::memory_order_acquire);
    for (uint16_t i = 0; i < tabCount; ++i) {
        TabGeometryStorage& storage = allTabs[tabList[i]].geometry;
        // Retire old RCU snapshots:
        // The snapshot struct itself is heap-allocated (via `new` in PublishPages).
        // It is safe to delete once no render thread can still be iterating its pages vector.
        storage.retiredSnapshots.erase( std::remove_if(
            storage.retiredSnapshots.begin(), storage.retiredSnapshots.end(),
            [&](const auto& rs) {
                if (rs.retireFence <= safeRetireFence) {
                    delete rs.snapshot; // The GeometryPageSnapshot* itself
                    return true;        // Remove from the retirement list
                }
                return false;
            }), storage.retiredSnapshots.end()
        );

        // Retire old geometry pages:
        // unique_ptr<GeometryPage> releases the GPU resource (ComPtr members) when it goes out of scope here.
        storage.retiredPages.erase(std::remove_if(
            storage.retiredPages.begin(), storage.retiredPages.end(),
            [&](const auto& rp){
                // Strict <= : the fence value tagged at publish time is the frame during
                // which the old page was still live. Once all monitors have
                // completed that frame, it is safe to free.
                return rp.retireFence <= safeRetireFence;
                // unique_ptr destructs automatically on removal
            }), storage.retiredPages.end()
        );

        /* End the zombie interval of instance indices freed by REMOVE and of arena slots freed by
        REMOVE / MODIFY, under the same fence rule as the pages (10M plan Steps 1, 3 and 4). Until
        this point no later edit can reuse either: an index is still named by the pre-publish
        snapshot's indirect buffer, and a slot is still reachable through the pre-flip value of a
        redirect entry an in-flight frame may already have read. */
        DX12ResourcesPerTab& sweepTabRes = allTabs[tabList[i]].dx;
        auto reclaim = [&](std::vector<DX12ResourcesPerTab::PendingInstanceIndex>& pending,
            std::vector<uint32_t>& freeList) {
                pending.erase(std::remove_if(pending.begin(), pending.end(),
                    [&](const DX12ResourcesPerTab::PendingInstanceIndex& entry) {
                        if (entry.retireFence <= safeRetireFence) {
                            freeList.push_back(entry.index);
                            return true;
                        }
                        return false;
                    }), pending.end());
            };
        reclaim(sweepTabRes.pendingFreeInstanceIndexes, sweepTabRes.freeInstanceIndexes);
        reclaim(sweepTabRes.pendingFreeInstanceSlots, sweepTabRes.freeInstanceSlots);
        gCopyStats.pendingIndexes.store(sweepTabRes.pendingFreeInstanceIndexes.size(),
            std::memory_order_relaxed);
        gCopyStats.freeIndexes.store(sweepTabRes.freeInstanceIndexes.size(),
            std::memory_order_relaxed);
        gCopyStats.pendingSlots.store(sweepTabRes.pendingFreeInstanceSlots.size(),
            std::memory_order_relaxed);
        gCopyStats.freeSlots.store(sweepTabRes.freeInstanceSlots.size(),
            std::memory_order_relaxed);
        gCopyStats.hiddenInstances.store(sweepTabRes.hiddenInstanceMasks.size(),
            std::memory_order_relaxed);

        if (allTabs[tabList[i]].cad2d) {
            PruneCad2DRetiredResources(*allTabs[tabList[i]].cad2d, safeRetireFence);
        }

        // Retire-backlog counter: with healthy pruning this stays in single digits.
        // Sustained growth means some monitor's fence stopped advancing again - the
        // frozen-monitor failure mode that ends in unbounded retention and VRAM
        // exhaustion. Promoted out of _DEBUG so release builds can see it too.
        const size_t retireBacklog =
            storage.retiredPages.size() + storage.retiredSnapshots.size();
        if (retireBacklog > worstBacklog) worstBacklog = retireBacklog;
        if (retireBacklog > gCopyStats.peakRetireBacklog.load(std::memory_order_relaxed)) {
            gCopyStats.peakRetireBacklog.store(retireBacklog, std::memory_order_relaxed);
        }
        if (storage.activePages.size() >
            gCopyStats.maxActivePages.load(std::memory_order_relaxed)) {
            gCopyStats.maxActivePages.store(storage.activePages.size(),
                std::memory_order_relaxed);
        }
#ifdef _DEBUG
        if (retireBacklog > 128 && retireBacklog % 128 == 0) {
            std::cout << "[gpu][warn] tab " << tabList[i] << " retire backlog="
                      << retireBacklog << " safeRetireFence=" << safeRetireFence << std::endl;
        }
#endif
    }
    // Live gauge: what is still held back as of THIS sweep, across all published tabs. Set even
    // when it is 0, unlike the peak - that is the whole point of having both.
    gCopyStats.liveRetireBacklog.store(worstBacklog, std::memory_order_relaxed);
    return worstBacklog;
}

void GpuCopyThread() {
    /* Different monitors have their own render threads, running at different refresh rates.
    The Copy thread must never ask : What frame is rendering?.
    Instead it must guarantee : I will only write to a buffer that NO render thread can currently read.
    */

    std::wcout << "GPU Copy Thread started." << std::endl;
    uint64_t lastProcessedFrame = 0;

    // Setup Thread-Local Copy Resources. Must use COPY type to match the Copy Command Queue
    ComPtr<ID3D12CommandAllocator> commandAllocator;
    ComPtr<ID3D12GraphicsCommandList> commandList;
    HRESULT hr;
    
    hr = gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&commandAllocator));
    if (FAILED(hr)) std::cerr << "Failed to create Copy Allocator" << std::endl;
    hr = gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, commandAllocator.Get(),
        nullptr, IID_PPV_ARGS(&commandList));
    if (FAILED(hr)) std::cerr << "Failed to create Copy List" << std::endl;
    commandList->Close(); // Close initially so we can Reset in the loop

    int counter = 0;
    while (!shutdownSignal) { // Texture uploads are processed sequentially, Geometry updates are processed in batches.
		// TEXTURE UPLOADS (Processed immediately as they come in, to minimize latency for textures)
        uint32_t read = gUploadQueue.readIndex.load(std::memory_order_relaxed);
        uint32_t write = gUploadQueue.writeIndex.load(std::memory_order_acquire);
        while (read < write)  {
            UploadRequest& req = gUploadQueue.requests[read % MAX_UPLOAD_REQUESTS];
            if (req.type == UploadType::Texture2D) {
                try { ProcessTextureUpload(req); }
                catch (const HrException& e) {
                    std::cerr << "Copy thread: texture upload failed, hr=0x"
                        << std::hex << e.Error() << std::dec << std::endl;
                    // Unblock any CPU thread waiting on this upload's reserved fence value
                    // (UploadUIAtlasTexture / BuildMonitorIconAtlas wait INFINITE on it).
                    if (req.completionFence) {
                        gpu.copyFence->Signal(req.completionFence->load(std::memory_order_acquire));
                    }
                }
            }
            read++;
            gUploadQueue.readIndex.store(read, std::memory_order_release);
        }

		// GEOMETRY UPDATE BATCH PROCESSING
        CommandToCopyThread cmd;
        gpu.copyFenceValue.fetch_add(1); // Move forward wrt previous completed fence value.
        // Intentionally +1 here to decouple current iteration of while loop from previous iteration.

        // Make a local copy of all commands to process in this iteration, to minimize lock holding time.
        // The drain is CAPPED (graphics.md, 10M plan Step 0): every command carries a GeometryData
        // holding two heap vectors, so draining an import of lakhs of objects in one go would
        // materialise hundreds of megabytes and millions of small allocations before a single byte
        // reached the GPU. The ring bounds GPU staging; this bounds the CPU side. Whatever does not
        // fit stays queued, and that queue IS the back-pressure on the producing threads.
        constexpr uint64_t kMaxDrainBytes = 4ull * GpuUploadRing::kCapacity; // 256 MB of geometry.
        std::vector<CommandToCopyThread> batch;
        {
            std::unique_lock<std::mutex> lock(toCopyThreadMutex);

            // Wake up if there is Geometry OR Texture Uploads OR a Tab release OR Shutdown
            toCopyThreadCV.wait(lock, [&] {
                bool hasGeometry = !commandToCopyThreadQueue.empty();
                bool hasTextures = gUploadQueue.readIndex.load(std::memory_order_relaxed)
                    < gUploadQueue.writeIndex.load(std::memory_order_acquire);
                bool hasCad2D = HasPendingCad2DCopyCommands();
                bool hasTabRelease = gPendingTabGpuReleases.load(std::memory_order_relaxed) > 0;
                return hasGeometry || hasTextures || hasCad2D || hasTabRelease || shutdownSignal;
                });

            uint64_t drainedBytes = 0;
            while (!commandToCopyThreadQueue.empty() && drainedBytes < kMaxDrainBytes) {
                drainedBytes += EstimateStagingBytes(commandToCopyThreadQueue.front());
                batch.push_back(std::move(commandToCopyThreadQueue.front()));
                commandToCopyThreadQueue.pop();
            }
            // Leftovers keep the CV predicate true, so the next iteration picks them up without
            // blocking; no notify is needed and none is lost.
            if (!commandToCopyThreadQueue.empty()) {
                gCopyStats.queueDeferred.store(commandToCopyThreadQueue.size(),
                    std::memory_order_relaxed);
            } else {
                gCopyStats.queueDeferred.store(0, std::memory_order_relaxed);
            }
        } // lock released here. We have a local batch of commands to process without holding the lock.
        if (shutdownSignal) break; // Exit if shutdown was signaled while waiting.

        // A fence-gated tab release keeps the CV predicate true while render fences catch up to
        // the tag; pace the loop so those 1-2 frames don't spin this thread at 100% CPU.
        if (batch.empty() && gPendingTabGpuReleases.load(std::memory_order_acquire) > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }

        std::vector<CommandToCopyThread2D> cad2DBatch;
        PopAllCad2DCopyCommands(cad2DBatch);
        // An allocation failure (e.g. VRAM exhaustion) inside a batch must not abort the process:
        // this thread has no other exception handler, so an uncaught HrException == std::terminate.
        // The failed batch is dropped (logged); rendering continues from the last published snapshot.
        try {
            if (!cad2DBatch.empty()) {
                // Shares this thread's allocator/list and the global ring. Runs before the 3D
                // batch and leaves the list closed, so the 3D path's per-chunk Reset is legal.
                ProcessCad2DCopyBatch(cad2DBatch, commandAllocator, commandList);
            }
            // 3D geometry batch: RCU page cloning/building/publish moved to RenderScene3D-DirectX12.cpp.
            if (!batch.empty()) gCopyStats.batches.fetch_add(1, std::memory_order_relaxed);
            ProcessScene3DCopyBatch(batch, commandAllocator, commandList);
        }
        catch (const HrException& e) {
            std::cerr << "Copy thread: geometry batch failed, hr=0x" << std::hex << e.Error()
                << std::dec << ". Batch dropped (" << batch.size() << " 3D / "
                << cad2DBatch.size() << " 2D commands)." << std::endl;
            commandList->Close(); // May be left open by the throw; Close so the next Reset is legal.
        }
        gCopyStats.ringHighWater.store(gpu.uploadRing.highWaterBytes, std::memory_order_relaxed);

        /* UpdateSubresources may introduce ResourceBarriers internally ! Which is not allowed on Copy Queues.
        with the raw copy command, which is safe because our buffers are already created
        in a valid state for copying (COMMON or GENERIC_READ).
        DirectX 12 has a feature called "Implicit State Promotion".
        If a Buffer is in COMMON state, and you bind it as a Vertex Buffer (Read-Only),
        the driver automatically promotes it to the correct state without you issuing a barrier.
        ResourceBarriers are REMOVED here. Copy Queues cannot execute barriers.
        The Render Thread will handle the transition from COPY_DEST/COMMON to VERTEX_BUFFER when it draws.*/

        // TODO: Throttle this to run at max once every 100ms or so. Or maybe every 1 second.
        // Retire stale snapshots and pages
        uint64_t safeRetireFence = 0;
        const bool foundAny = PruneRetiredGpuResources(&safeRetireFence) != SIZE_MAX;
        if (foundAny) { //TODO : Fix if all monitors have exited and no render thead is running !
            // Fence-gated teardown of closed tabs (requested by CleanupReleasedTabs on the UI
            // thread). Runs here because this thread owns all per-tab GPU state; safeRetireFence
            // guarantees no monitor still executes a frame referencing the tab's resources.
            // Closed tabs are unpublished, so the per-tab loop above never visits them.
            if (gPendingTabGpuReleases.load(std::memory_order_acquire) > 0) {
                for (uint16_t t = 0; t < MV_MAX_TABS; ++t) {
                    DATASETTAB& closingTab = allTabs[t];
                    const uint8_t releaseState =
                        closingTab.gpuReleaseState.load(std::memory_order_acquire);
                    if (releaseState == 1) {
                        // Tag with the current global fence; every monitor must complete past
                        // this before the tab's GPU resources can be destroyed.
                        closingTab.gpuReleaseFence =
                            gpu.renderFenceValue.load(std::memory_order_acquire);
                        closingTab.gpuReleaseState.store(2, std::memory_order_release);
                    }
                    else if (releaseState == 2 && closingTab.gpuReleaseFence <= safeRetireFence) {
                        ReleaseTabGpuGeometry(closingTab);          // Pages + snapshots (VRAM)
                        if (closingTab.cad2d) CleanupCad2DTabResources(*closingTab.cad2d);
                        gpu.CleanupTabResources(closingTab.dx);     // Upload heaps, matrix buffer, PSOs
                        cpu.notifyTabClosed(closingTab.tabNo); // CPU arena chunks
                        closingTab.gpuReleaseState.store(0, std::memory_order_release);
                        gPendingTabGpuReleases.fetch_sub(1, std::memory_order_release);
                        std::wcout << L"Closed tab " << t << L": GPU + arena memory released." << std::endl;
                    }
                }
            }
        } // End of cleanup section.
    } // End of while (!shutdownSignal)

    // Application is about to exit anyway.
    // Still we release as much memory ourselves as possible to reduce debug warnings.
    auto tabList = publishedTabIndexes.load(std::memory_order_acquire);
    auto tabCount = publishedTabCount.load(std::memory_order_acquire);
    for (uint16_t i = 0; i < tabCount; ++i) {
        // Render threads are joined before shutdownSignal is set, so releasing the ACTIVE pages
        // (not just retired ones) is safe here and keeps the debug-layer live-object report clean.
        ReleaseTabGpuGeometry(allTabs[tabList[i]]);
        if (allTabs[tabList[i]].cad2d) {
            ReleaseCad2DRetiredResources(*allTabs[tabList[i]].cad2d);
        }
    }
    std::wcout << "GPU Copy Thread shutting down." << std::endl;
}
