// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Stable C-ABI contract between the frozen launchers (Jantar.exe / Mantar.exe) and
// their dynamically loaded core application libraries (JantarCore.dll / MantarCore.dll).
// Design: website/content/software/release.md

#include <cstdint>

struct HINSTANCE__;

constexpr uint32_t VISHWAKARMA_HOST_API_VERSION = 1;
constexpr uint32_t VW_JANTAR_LAUNCHER_VERSION   = 1;
constexpr uint32_t VW_MANTAR_LAUNCHER_VERSION   = 1;

#ifdef VISHWAKARMA_APP_MANTAR
constexpr uint32_t VW_LAUNCHER_VERSION = VW_MANTAR_LAUNCHER_VERSION;
#else
constexpr uint32_t VW_LAUNCHER_VERSION = VW_JANTAR_LAUNCHER_VERSION;
#endif

constexpr int      VW_EXIT_RESTART_FOR_UPDATE = 42;
constexpr uint32_t VW_HOST_FLAG_DEV_MODE      = 1u << 0; // Debug sibling-DLL load without signed manifest.

struct VishwakarmaHostApi {
    uint32_t structSize;            // sizeof(VishwakarmaHostApi)
    uint32_t apiVersion;            // VISHWAKARMA_HOST_API_VERSION
    uint32_t launcherVersion;       // VW_LAUNCHER_VERSION
    uint32_t flags;                 // VW_HOST_FLAG_*

    const wchar_t* launcherDir;     // Folder containing Jantar.exe / Mantar.exe
    const wchar_t* versionDir;      // Folder containing JantarCore.dll / MantarCore.dll
    const char*    activeChannel;   // "Stable", "BetaTest", or "Debug"
    const char*    folderTag;       // e.g. "20260707.Stable.a1b2c3d4" (empty in dev mode)
    int64_t        installedVersion;// Signed manifest integer version (0 in dev mode)
    const char*    workerExeSha256; // 64 lowercase hex chars from verified manifest (empty when unused/dev)

    // Marks the active version healthy after startup succeeds.
    // Resets the consecutive-failure rollback counter in UpdateState.json.
    void (__cdecl *MarkLaunchHealthy)();

    // True when a newer verified version folder is ready for the next launch.
    bool (__cdecl *IsUpdateStagedForRestart)();

    // Wakes the launcher's background update thread immediately (ribbon button).
    void (__cdecl *RequestImmediateUpdateCheck)();

    // Persists a channel switch ("Stable" or "BetaTest") and wakes the update thread.
    bool (__cdecl *SetActiveChannel)(const char* channel);

    // Returns the persisted active channel name ("Stable" or "BetaTest").
    const char* (__cdecl *GetActiveChannel)();
};

using VishwakarmaMainFn = int (__cdecl *)(
    HINSTANCE__* hInstance,
    wchar_t* lpCmdLine,
    int nCmdShow,
    const VishwakarmaHostApi* hostApi);
