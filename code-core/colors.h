// Copyright (c) 2025-2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

// This file hosts all cross-platform colur defintions and constants.
#pragma once

#include <cstdint>

// Label / icon colour for UI controls whose command is not yet wired to any handler.
// Deliberately dull, so an un-implemented button reads as inert without being invisible.
constexpr uint32_t kUIDisabledTextGray = 0xFF9E9E9E; //rgba(158, 158, 158)

// Sky background, drawn as one gradient quad by ClearSceneSkyGradient (Scene3D only).
constexpr float kSceneSkyTopR = 0.62f;
constexpr float kSceneSkyTopG = 0.82f;
constexpr float kSceneSkyTopB = 1.00f;
constexpr float kSceneSkyHorizonR = 0.94f;
constexpr float kSceneSkyHorizonG = 0.98f;
constexpr float kSceneSkyHorizonB = 1.00f;

// Page2D drawing-area background, and the value baked into every window RTT as its optimized clear
// value. Scene3D paints its sky over this, so matching the 2D case keeps the fast clear on both
// paths (a clear to any other color forfeits it and trips CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE).
constexpr float kCad2DBackgroundR = 230.0f / 255.0f;
constexpr float kCad2DBackgroundG = 230.0f / 255.0f;
constexpr float kCad2DBackgroundB = 230.0f / 255.0f;

/* Stroke colour of the in-progress creation / transform preview - the entity the next click would
commit, drawn every frame while a 2D tool holds an anchor. Amber rather than the geometry black or
the selection blue, because the preview is neither: it is not yet in the drawing and it is not
selected, and a user mid-drag has to be able to tell all three apart at a glance. ABGR, matching
Cad2D*RecordCPU::colorABGR. */
constexpr uint32_t kCad2DPreviewColorABGR = 0xFF1A80FF; // rgb(255, 128, 26)

// Page2D grid line colors in ABGR (ABGR order: 0xAABBGGRR).
// Major lines are darker gray, minor lines are subtle gray against the 230/255 background.
constexpr uint32_t kCad2DGridMinorColorABGR = 0xFFD0D0D0; // rgb(208, 208, 208)
constexpr uint32_t kCad2DGridMajorColorABGR = 0xFFA0A0A0; // rgb(160, 160, 160)
