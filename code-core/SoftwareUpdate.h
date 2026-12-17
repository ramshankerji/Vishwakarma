// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Core-side runtime helpers bridging VishwakarmaCore.dll to the host launcher
// (Vishwakarma.exe) via VishwakarmaHostApi. Design: website/content/software/release.md

#include <cstdint>
#include <string>

struct HINSTANCE__;

// Module handle of VishwakarmaCore.dll (saved in DllMain). Use this instead of
// nullptr for FindResource / LoadResource / LoadIcon on resources embedded in the DLL.
HINSTANCE__* CoreModuleHandle();

// Directory containing VishwakarmaCore.dll (the active YYYYMMDD.<Channel>.<hash8> folder
// in installed builds, or build\Debug in local development). Holds VishwakarmaExtension.exe,
// extensions\, OpenSourceLicenses\, and Vishwakarma_release_details.json.
std::wstring CoreVersionDir();

// Directory containing the frozen Vishwakarma.exe launcher.
std::wstring CoreLauncherDir();

// Signed manifest integer version of the active core (0 in Debug sibling dev mode).
int64_t CoreInstalledVersion();

// Expected SHA-256 (64 lowercase hex chars) of VishwakarmaExtension.exe from the
// verified manifest (empty in Debug sibling dev mode).
std::string CoreWorkerExeSha256();

// True when loaded in Debug sibling-DLL developer mode (never true in Release).
bool CoreIsDevMode();

// True when the launcher has installed a newer verified version folder ready for restart.
bool SoftwareUpdateIsStagedForRestart();

// Wakes the launcher's update thread immediately (SOFTWARE_UPDATE_CHECK ribbon button).
void RequestImmediateSoftwareUpdateCheck();

// Persists a channel switch ("Stable" or "BetaTest") and triggers an immediate update check.
bool SoftwareUpdateSetActiveChannel(const char* channel);

// Active update channel ("Stable", "BetaTest", or "Debug").
std::string SoftwareUpdateGetActiveChannel();
