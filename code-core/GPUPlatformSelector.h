// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// GpuPlatform.h — the ONLY file that names a platform header.
#if defined(_WIN32)
#include "MemoryManagerGPU-DirectX12.h"   // defines PlatformTabGpu, PlatformWindowGpu, ...
#elif defined(__linux__) || defined(__ANDROID__)
#include "MemoryManagerGPU-Vulkan1.1.h"
#elif defined(__APPLE__)
#include "MemoryManagerGPU-Metal.h"
#endif
