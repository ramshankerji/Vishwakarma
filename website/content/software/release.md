---
title: "Update and Release Management"
weight: 100208
---
This chapter specifies Vishwakarma's installer, launcher, release channels, and self-update architecture.

> **Status:** The codebase currently ships **v1** (monolithic `Vishwakarma.exe` embedded inside a per-commit setup exe; see *Current Implementation Status (v1)* below). The sections immediately following specify the approved **v2 Chrome-style Launcher + Versioned Payload** architecture awaiting implementation.

## v2 Architecture: Frozen Launcher + Flat Version Folders

To let the website installer and main `Vishwakarma.exe` accumulate long-term Windows SmartScreen / publisher reputation while shipping weekly Tuesday updates safely (and per-commit builds for testers), v2 splits the binary into three layers:

1. **Full-Fat Offline Installer (`Vishwakarma_UserSetup_win10_win11_x64.exe`) — refreshed quarterly:**
   - Constant, version-free filename so the website Download link never breaks and its SHA-256 hash accumulates SmartScreen reputation across months.
   - Completely **offline-capable**: embeds the CA-signed `Vishwakarma.exe` launcher, a snapshot `Stable` payload `.zip` (including its Ed448-signed manifest + `.sig`), and the EULA/Privacy texts.
   - Offline users get a complete, verified installation with zero internet access; online users automatically fast-forward to the latest Tuesday build on their next update check.
2. **Frozen Launcher & Updater (`Vishwakarma.exe`, ~500 KB) — updated rarely:**
   - CA Authenticode-signed once and rebuilt only when the launcher, updater, Ed448 public key, or C host ABI changes.
   - Owns `--background-update`, `--uninstall`, `--channel`, Ed448 manifest verification, DLL SHA-256 verification, version selection, crash rollback, and `LoadLibraryExW` of `VishwakarmaCore.dll`.
   - Keeps a permanent single-process identity in Task Manager, Windows Firewall, GPU driver profiles, shortcuts, and taskbar pins.
3. **Versioned App Payload (`Vishwakarma_payload_<FolderTag>_win_x64.zip`) — updated weekly (`Stable`) or per-commit (`BetaTest`):**
   - Plain `.zip` extracted side-by-side into its own flat folder beside `Vishwakarma.exe`.
   - Contains `VishwakarmaCore.dll` (the full CAD/DirectX 12 application), `VishwakarmaExtension.exe` (embedded CPython worker), `extensions\`, `OpenSourceLicenses\`, and the release's own server-signed `Vishwakarma_release_details.json` + `Vishwakarma_release_details.json.sig`.
   - Using versioned payload filenames eliminates the `--clobber` upload race during GitHub Release updates and allows HTTP/LAN caches to cache payloads immutably by URL and SHA-256.

In future (not now), additional platform builds will follow the same naming convention:
- `Vishwakarma_UserSetup_win10_win11_ARM64.exe`
- `Vishwakarma_UserSetup_macXY_x64.exe` / `ARM64`
- `Vishwakarma_UserSetup_ubuntuXY_x64` / `ARM64`

### Release Channels

| Channel | Cadence | Folder Tag Format | Build Type | Signing | Target Audience |
| --- | --- | --- | --- | --- | --- |
| **`Stable`** *(default)* | Weekly (every Tuesday) | `YYYYMMDD.Stable.<8charHash>` | Release | CA Authenticode + Ed448 manifest | All users (installed by default) |
| **`BetaTest`** *(opt-in)* | Per-commit on `main` (CI) | `YYYYMMDD.BetaTest.<8charHash>` | Release | Ed448 manifest only (no CA Authenticode) | Users/testers who opt in to nightly updates |
| **Local Dev** | Local F5 | `build\Debug\` | Debug | Unsigned | Developers only (`#ifdef _DEBUG`) |

- Because `BetaTest` binaries are built automatically on ephemeral GitHub Actions runners without a commercial CA hardware/cloud token, they are **Ed448-verified** (cryptographic supply-chain integrity) but **not CA Authenticode-signed**. On Windows 11 systems with Smart App Control in Enforcement mode, `Stable` is recommended.
- Users may switch between `Stable` and `BetaTest` (default: `Stable`). The active channel is persisted in `%LOCALAPPDATA%\MissionVishwakarma\UpdateState.json`.

### Flat On-Disk Directory Layout

Version folders sit directly beside `Vishwakarma.exe` (no intermediate `versions\` directory, matching Chrome's layout):

```text
%LocalAppData%\Programs\MissionVishwakarma\      (or C:\Program Files\MissionVishwakarma\ with --allUsers)
  Vishwakarma.exe                                <-- frozen launcher + updater
  20261215.Stable.a1b2c3d4\                      <-- previous healthy Stable build (rollback)
    Vishwakarma_release_details.json             <-- Ed448-signed manifest for this build
    Vishwakarma_release_details.json.sig         <-- 114-byte Ed448 signature
    VishwakarmaCore.dll
    VishwakarmaExtension.exe
    extensions\
    OpenSourceLicenses\
  20261222.Stable.e5f60718\                      <-- active Stable build
    ...
  20261223.BetaTest.90ab12cd\                    <-- present only if user subscribes to BetaTest
    ...
```

- **Disk retention:** Keep at most **2 verified version folders per channel** (the active build + 1 previous healthy rollback build). Once a newly activated build completes a healthy launch, older folders of that same channel are removed opportunistically. Cleanup only deletes folders matching `YYYYMMDD.(Stable|BetaTest).<8hex>` and never touches unrelated files.
- **Staging & updater state:** Continues to live outside the install folder under `%LOCALAPPDATA%\MissionVishwakarma\UpdateState.json` and `%LOCALAPPDATA%\MissionVishwakarma\Updates\`.

### Launch-Time Verification, Host ABI & Crash Rollback

There is no locally-trusted `active.json` pointer file. Every version folder carries its own server-signed manifest + `.sig`, and `Vishwakarma.exe` verifies both the manifest and the DLL on **every launch**:

1. **Read preferences & state:** Load `%LOCALAPPDATA%\MissionVishwakarma\UpdateState.json` to read `activeChannel` (`"Stable"` or `"BetaTest"`, defaulting to `"Stable"`) and that channel's tracking state.
2. **Discover & verify candidates:** Enumerate sibling folders matching `YYYYMMDD.<activeChannel>.<8hex>`. For each candidate folder:
   - Read `<folder>\Vishwakarma_release_details.json` and `<folder>\Vishwakarma_release_details.json.sig`.
   - Verify the **Ed448 signature** using the public key pinned inside `Vishwakarma.exe`.
   - Verify `appId == "MissionVishwakarma"`, `channel == activeChannel`, `folderTag == <folder name>`, and `minLauncherVersion <= kBuiltInLauncherVersion`.
   - **Do NOT reject expired `validUntil` at local launch:** `validUntil` (30 days) is a network-freshness guard enforced only when accepting updates over HTTP/peers. Offline users must always be able to launch an already-installed build past 30 days.
   - Skip versions present in that channel's `lastRejectedBadVersion` or `blockedVersions`.
   - Enforce per-channel anti-downgrade: require `version >= channelState.lastSuccessfulLaunchVersion` unless actively rolling back from a crashed `lastRejectedBadVersion` (keeping the floor per-channel allows users to switch cleanly from `BetaTest` back to `Stable`).
   - If the active channel has no verified folder on disk yet (e.g., immediately after opting into `BetaTest` before its first download completes), fall back to the highest verified `Stable` folder.
3. **Rank candidates deterministically:** Sort valid candidates by their manifest's integer `version` (`git rev-list --count HEAD`) descending, tie-broken by `manifestSequence` descending. (This handles multiple same-day commits whose 8-char hashes do not sort chronologically.)
4. **TOCTOU-safe DLL verification & load:**
   - Open `<folder>\VishwakarmaCore.dll` with `CreateFileW(..., GENERIC_READ, FILE_SHARE_READ, ...)` (denying `FILE_SHARE_WRITE` so no other process can modify the file between hashing and loading).
   - Compute SHA-256 through that handle and verify it matches `coreDllSha256` from the Ed448-signed manifest.
   - Persist `pendingLaunchVersion = version` and increment `pendingLaunchAttempts` in `UpdateState.json` for this channel.
   - Call `LoadLibraryExW(fullDllPath, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)`, then close the read-lock handle.
   - Resolve `VishwakarmaMain` and invoke it, passing a plain-C `VishwakarmaHostApi` struct (no C++ STL types across the `/MT` DLL boundary).
   - Similarly, before spawning `<folder>\VishwakarmaExtension.exe`, verify its SHA-256 against `workerExeSha256` from the signed manifest.
5. **Release vs. Debug invariant:**
   - **`Release` builds:** **Never** fall back to loading an unsigned or unverified DLL. If no verified version folder exists, show an error dialog and exit.
   - **`Debug` builds (`#ifdef _DEBUG`):** For developer F5 convenience, if no version folders exist in `build\Debug\`, `Vishwakarma.exe` loads sibling `build\Debug\VishwakarmaCore.dll` directly with the updater disabled (`installedVersion == 0`).
6. **Crash rollback (both `Stable` and `BetaTest`):**
   - Once `VishwakarmaCore.dll` initializes DirectX 12 and creates the main window cleanly, it invokes `hostApi->MarkLaunchHealthy()`, which clears `pendingLaunchVersion = 0`, `pendingLaunchAttempts = 0`, records `lastSuccessfulLaunchVersion = version`, and triggers cleanup of older version folders (retaining at most 2 per channel).
   - If the app crashes before `MarkLaunchHealthy()`, `pendingLaunchVersion` remains set. After **2 consecutive failed launches** (`pendingLaunchAttempts >= 2`), `Vishwakarma.exe` records `lastRejectedBadVersion = pendingLaunchVersion`, clears the pending counter, and immediately boots the next-highest verified folder (the previous healthy version).
7. **Clean restart-to-update:** When the user activates "Restart to Update", `VishwakarmaCore.dll` performs a normal clean shutdown and returns a dedicated exit code (`VW_EXIT_RESTART_FOR_UPDATE`). `Vishwakarma.exe` then spawns a fresh `Vishwakarma.exe` process and exits (avoiding fragile in-process DX12 / static-CRT DLL unloading).
8. **Rare launcher self-update:** When a verified network manifest includes a `"launcher"` block whose `"version"` is greater than the running launcher's built-in `VW_LAUNCHER_VERSION`, `TrySelfUpdateLauncher()` downloads the new CA-signed `Vishwakarma.exe`, verifies its size and SHA-256 against the Ed448-signed manifest, and swaps it into place via the atomic `.new`/`.old` rename (the running process keeps executing the old image until next launch). That update happens *before* the `minLauncherVersion` check, so a payload requiring the new launcher (`minLauncherVersion > VW_LAUNCHER_VERSION`) can be installed in the same update cycle. If the manifest has no `"launcher"` block, or the download/verification fails, payloads requiring `minLauncherVersion > VW_LAUNCHER_VERSION` are skipped until a refreshed offline installer installs the new launcher.

#### `VishwakarmaHostApi` (Plain-C Boundary)

```c
struct VishwakarmaHostApi {
    uint32_t abiVersion;                  // Starts at 1
    uint32_t launcherVersion;             // Built-in version of Vishwakarma.exe
    int64_t  installedVersion;            // git rev-list --count HEAD (0 in Debug dev builds)
    const char*    activeChannel;         // "Stable" or "BetaTest"
    const wchar_t* versionDir;            // e.g. "...\MissionVishwakarma\20261222.Stable.e5f60718"
    const wchar_t* launcherDir;           // e.g. "...\MissionVishwakarma"
    const char*    workerExeSha256;       // Verified SHA-256 of VishwakarmaExtension.exe (or "")

    void (*MarkLaunchHealthy)(void);
    bool (*IsUpdateStagedForRestart)(void);
    void (*RequestImmediateUpdateCheck)(void);
    bool (*SetActiveChannel)(const char* channel); // "Stable" or "BetaTest"
};
// Exported by VishwakarmaCore.dll:
// extern "C" __declspec(dllexport) int VishwakarmaMain(
//     const VishwakarmaHostApi* host, HINSTANCE exeInstance, PWSTR cmdLine, int cmdShow);
```

### Manifest Schema (`schemaVersion: 2`)

Published as `Vishwakarma_release_details.json` + `Vishwakarma_release_details.json.sig` (114-byte raw RFC 8032 Ed448 signature) on the `stable` GitHub Release (for `Stable`) and the `nightly` GitHub Release (for `BetaTest`), and also bundled verbatim inside each payload `.zip`:

```json
{
  "schemaVersion": 2,
  "appId": "MissionVishwakarma",
  "manifestSequence": "20261222-143000-e5f60718",
  "generatedAt": "2026-12-22T14:30:00Z",
  "validUntil": "2027-01-21T14:30:00Z",
  "signatureScheme": "Ed448",
  "signingKeyId": "ManifestSigner-02",
  "releases": [
    {
      "name": "Vishwakarma",
      "channel": "Stable",
      "platform": "windows",
      "osMinVersion": "10.0",
      "osMaxVersion": null,
      "instructionSet": "x64",
      "version": 842,
      "folderTag": "20261222.Stable.e5f60718",
      "minLauncherVersion": 1,
      "minUpdateFromVersion": 1,
      "packageKind": "version-payload-zip",
      "fileName": "Vishwakarma_payload_20261222.Stable.e5f60718_win_x64.zip",
      "url": "https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Vishwakarma_payload_20261222.Stable.e5f60718_win_x64.zip",
      "size": 18423822,
      "sha256": "<sha256-of-payload-zip>",
      "coreDll": "VishwakarmaCore.dll",
      "coreDllSha256": "<sha256-of-VishwakarmaCore.dll>",
      "workerExe": "VishwakarmaExtension.exe",
      "workerExeSha256": "<sha256-of-VishwakarmaExtension.exe>",
      "authenticodeRequired": false
    }
  ],
  "launcher": {
    "version": 1,
    "fileName": "Vishwakarma_launcher_v1_win_x64.exe",
    "url": "https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Vishwakarma_launcher_v1_win_x64.exe",
    "size": 524288,
    "sha256": "<sha256-of-Vishwakarma.exe>"
  },
  "blockedVersions": [],
  "minimumAllowedVersion": 1
}
```

*(Note: `"authenticodeRequired"` stays `false` for `BetaTest` always, and flips to `true` for `Stable` once a commercial Microsoft-trusted CA certificate replaces the self-signed `MV-CodeSigner-02` certificate.)*

*(Note: the `"launcher"` block is optional and appears only when a launcher update is being published with `-IncludeLauncherUpdate`. Regular weekly and quarterly runs omit it, and clients then treat the manifest as carrying no launcher update.)*

#### Persisted Client State (`%LOCALAPPDATA%\MissionVishwakarma\UpdateState.json`)

```json
{
  "activeChannel": "Stable",
  "channels": {
    "Stable": {
      "lastAcceptedManifestSequence": "20261222-143000-e5f60718",
      "lastInstalledVersion": 842,
      "lastSuccessfulLaunchVersion": 842,
      "lastRejectedBadVersion": 0,
      "pendingLaunchVersion": 0,
      "pendingLaunchAttempts": 0
    },
    "BetaTest": {
      "lastAcceptedManifestSequence": "",
      "lastInstalledVersion": 0,
      "lastSuccessfulLaunchVersion": 0,
      "lastRejectedBadVersion": 0,
      "pendingLaunchVersion": 0,
      "pendingLaunchAttempts": 0
    }
  }
}
```

### Build, Signing & Release Workflows (Split `BetaTest` CI vs. Tuesday `Stable`)

1. **Automated Per-Commit `BetaTest` Channel (`.github/workflows/nightly.yml`):**
   - Triggers on `push` to `main` (with `cancel-in-progress: true`).
   - Builds `Release` `VishwakarmaCore.dll` and `VishwakarmaExtension.exe`, runs validation checks, updates the LOC badge on the `ci` branch.
   - Packages `Vishwakarma_payload_<YYYYMMDD.BetaTest.hash8>_win_x64.zip` (containing `VishwakarmaCore.dll`, `VishwakarmaExtension.exe`, `extensions\`, and `OpenSourceLicenses\`).
   - Signs `Vishwakarma_release_details.json` with Ed448 via `ManifestSignTool.exe` (`MANIFEST_SIGN_KEY_B64`). **No CA Authenticode signing** in CI.
   - Publishes the versioned zip + `.sig` + `.json` to the `nightly` GitHub Release (retaining the latest 3 versioned zips so in-flight client downloads never hit 404). Never touches `Stable` users.
2. **Weekly Tuesday `Stable` Release & Quarterly Offline Installer (Local PowerShell Commands — Flow 1):**
   - Run locally on the developer workstation (where the physical YubiKey / SimplySign token or PFX and `ManifestSigner-02.key` are available, and `gh auth login` is active):
   - **Command 1 — One-time local `Release` protobuf prerequisite** (run once on a dev machine before the first local `Release` build; `build\protobuf-x64-release` is reused thereafter):
     ```powershell
     cmake -S code-external/protobuf -B build/protobuf-x64-release -Dprotobuf_BUILD_TESTS=OFF `
       -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DCMAKE_BUILD_TYPE=Release `
       -Dprotobuf_MSVC_STATIC_RUNTIME=ON -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded `
       -DCMAKE_CXX_STANDARD=20 -DCMAKE_CXX_FLAGS="/std:c++20"
     cmake --build build/protobuf-x64-release --config Release -- /m /v:q /clp:ErrorsOnly
     ```
   - **Command 2 — First v2 release / Quarterly offline installer refresh** (builds & CA-signs frozen `Vishwakarma.exe`, `VishwakarmaCore.dll`, `VishwakarmaExtension.exe`, and `Vishwakarma_UserSetup_win10_win11_x64.exe`, Ed448-signs `Vishwakarma_release_details.json`, and publishes to the `stable` GitHub Release):
     ```powershell
     # Using a PFX file:
     powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
       -Channel Stable -BuildLauncher -BuildOfflineInstaller -Publish -RequireSigned `
       -PfxPath "<path-to-pfx>" -PfxPassword "<pfx-pass>" `
       -ManifestKeyPath "<path-to-ManifestSigner-02.key>" -ManifestPassword "<manifest-pass>"

     # Or using a CA hardware token / Windows certificate store (YubiKey / SimplySign):
     powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
       -Channel Stable -BuildLauncher -BuildOfflineInstaller -Publish -RequireSigned `
       -CertThumbprint "<YOUR_CERT_SHA1_THUMBPRINT>" `
       -ManifestKeyPath "<path-to-ManifestSigner-02.key>" -ManifestPassword "<manifest-pass>"
     ```
     *(When `Vishwakarma.exe` itself changes, bump `VW_LAUNCHER_VERSION` in `code-core/LauncherHostApi.h` and add `-IncludeLauncherUpdate -LauncherVersion <N>` to this command: `GenerateRelease.ps1` rebuilds and CA-signs the launcher, publishes it as `Vishwakarma_launcher_v<N>_win_x64.exe`, and adds the `"launcher"` block to the signed manifest so existing installs self-update their launcher automatically on the next update check. `-BuildLauncher` is implied by `-IncludeLauncherUpdate`.)*
   - **Command 3 — Regular weekly Tuesday `Stable` release** (leaves the frozen `Vishwakarma.exe` launcher and quarterly offline setup untouched — only builds, CA-signs, packages, Ed448-signs, and publishes the new Tuesday payload zip + manifest to `stable`):
     ```powershell
     powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
       -Channel Stable -Publish -RequireSigned `
       -CertThumbprint "<YOUR_CERT_SHA1_THUMBPRINT>" `
       -ManifestKeyPath "<path-to-ManifestSigner-02.key>" -ManifestPassword "<manifest-pass>"
     ```
     *(Replace `-CertThumbprint` with `-PfxPath "<path-to-pfx>" -PfxPassword "<pfx-pass>"` if signing with a PFX; credentials can also be supplied via `RELEASE_SIGN_THUMBPRINT` / `RELEASE_SIGN_PFX_B64` / `RELEASE_SIGN_PASSWORD` / `MANIFEST_SIGN_KEY_PATH` / `MANIFEST_SIGN_PASSWORD` environment variables.)*
   - Because Command 2 runs only quarterly (or on launcher/EULA updates), the website Download button (`https://github.com/ramshankerji/Vishwakarma/releases/download/stable/Vishwakarma_UserSetup_win10_win11_x64.exe`) keeps a constant URL and a long-lived SHA-256 hash.
3. **Future Goal — Reproducible Builds (Local `Stable` ↔ CI `BetaTest` Hash Match):**
   - Goal: verify that Tuesday's locally-built `Stable` binary matches the exact binary built by GitHub Actions CI for the same commit before signing.
   - Planned MSVC/MSBuild switches when enabling reproducibility: `/Brepro` (linker) + `/experimental:deterministic` (compiler), `/PDBALTPATH:%_PDB%`, normalized `__FILE__` / path maps, and pinning identical Visual Studio toolset & Windows SDK versions between local and CI.
   - Because Authenticode embeds a signature inside the PE certificate table, reproducibility comparison compares the **pre-signing binary SHA-256** (or the PE Authenticode image digest) between the local `Stable` build and the `BetaTest` CI artifact of that commit.

### Published Release Assets

A GitHub Release holds payload zips, the signed manifest, the offline installer on quarterly refreshes, and — rarely — a launcher asset.

| Asset | `stable` release | `nightly` release |
| --- | --- | --- |
| `Vishwakarma_payload_<FolderTag>_win_x64.zip` | New versioned zip each Tuesday; newest 3 retained | New versioned zip per commit; newest 3 retained |
| `Vishwakarma_release_details.json` + `.sig` | Overwritten in place each run | Overwritten in place each run |
| `Vishwakarma_UserSetup_win10_win11_x64.exe` | Only when `-BuildOfflineInstaller` is passed (quarterly) | Never |
| `Vishwakarma_launcher_v<N>_win_x64.exe` | Only when `-IncludeLauncherUpdate` is passed (rare) | Never |

**The launcher ships inside the installer, and is published as a standalone asset only when it changes.** Normally `Vishwakarma.exe` reaches a machine only through `Vishwakarma_UserSetup_win10_win11_x64.exe`, which embeds it together with the snapshot payload zip (carrying its own manifest + `.sig`), the EULA and the Privacy texts. The payload zip never contains the launcher, so a launcher change cannot ride a Tuesday payload upload. Instead, a launcher update is its own rare release step: bump `VW_LAUNCHER_VERSION` in `code-core/LauncherHostApi.h`, then run with `-BuildLauncher -IncludeLauncherUpdate -LauncherVersion <N>`. `GenerateRelease.ps1` publishes the CA-signed `Vishwakarma_launcher_v<N>_win_x64.exe` (versioned name, never pruned) and writes the manifest `"launcher"` block with its URL, size and SHA-256. Existing launchers whose built-in `VW_LAUNCHER_VERSION` is lower pick that asset up on their next update check, verify it against the Ed448-signed manifest, and swap `Vishwakarma.exe` via `.new`/`.old` (see item 8 above). A refreshed offline installer built from the same commit embeds the new launcher too.

**Weekly runs leave the installer and launcher untouched.** Command 3 passes neither `-BuildOfflineInstaller` nor `-IncludeLauncherUpdate`, so neither the setup exe nor the launcher is added to the upload set, and the prune step only matches `Vishwakarma_payload_*.zip` (newest 3 kept). The published installer therefore survives Tuesday uploads byte-for-byte, and keeps working after the release-level manifest has moved on to newer payloads, because it carries its own copy of the payload zip, manifest and `.sig` inside the exe (`RCDATA` resource `202` in `VishwakarmaSetup.rc`). The one thing that changes the installer is a later run *with* `-BuildOfflineInstaller`: same filename, `--clobber`, no version suffix and no archive of the previous build.

## Philosophy

Every time an app launches, it will launch an update service thread. Update thread will calculate and update offset delta time between 10 minutes and 4 hours, when that much time passes,  it will:
-Fetch signed manifest for the active channel (`Stable` or `BetaTest`)
-Decide whether update applies
-Download versioned payload zip from server or peers
-Verify Ed448 manifest signature + payload SHA-256 (and Authenticode when required)
-Extract into flat `<YYYYMMDD>.<Channel>.<8charHash>\` folder alongside `Vishwakarma.exe` (zero file locks)
-Verify `VishwakarmaCore.dll` + `VishwakarmaExtension.exe` hashes against the signed manifest
-Switch active version on restart (and roll back automatically after 2 consecutive startup failures)
-Abort if update fails

version shall be a simple positive integer (`git rev-list --count HEAD`), carried in the manifest and the executable/DLL version resource (not the setup filename). Human-readable build folders use `YYYYMMDD.<Channel>.<8charHash>`.

Peer may announce:  appId, channel, platform, instructionSet, version, sha256, size

Peer should not be the normal source of manifest truth. Target peer should fetch the official manifest from update server.

Only if server is unavailable:   peer-provided signed manifest may be considered,  but only if not expired,  sequence is newer than local state,  signature is valid,  and package hash matches.

Best peer message: "I have artifact sha256=XYZ, size=N, version=142.". Not: "Trust me, version 142 is latest."

Peer-to-peer communication happens using simple binary protocol defined by protocol buffer messages. Peer-to-peer is download optimization only, peers aren't authoritative updater.

Peer discovery mechanism:

Type 1: Local office cache. One machine or service caches updates. Clients download from it after verifying signatures. Simplest.

Type 2: LAN peer discovery. Use mDNS/UDP broadcast to announce cached artifacts. Good for engineering offices.

No chunking of Download binary. We are still very small. Content-Range shall be supported by server anyway. We will Build this in phases:

Installation on windows happens by default (double click by user) on following location. It doesn't need any administrative privilege. Since admin access is blocked in most mature enterprise.

"C:\Users\<UserID>\AppData\Local\Programs\MissionVishwakarma\Vishwakarma.exe"  

However if the installer is provided with a command line option --allUsers then the installation is tried in following folder. If no permission, then installation still happens at above location.

"C:\Program Files\MissionVishwakarma\Vishwakarma.exe"

A shortcut is always created at the Desktop of the user at first install, and upon completion of installation, application is always launched by default.

Setup embeds the full offline payload zip (including its Ed448-signed manifest + `.sig`), and installs it if no newer version is already present.

We do not support 32bit. All setups or application binaries are 64 bit only.

There is no MSIX requirement for direct website distribution (MSIX is an optional parallel Microsoft Store channel; see below). Standalone distribution is a self-contained statically built installer + flat version folders. In future, additional CJK fonts and SQLite `.db` catalogs will also sit inside the versioned payload zip.

Root key metadata validUntil: 1 to 3 years acceptable. Network release manifest validUntil: 30 days max (not enforced against already-installed local folders so offline users are never locked out).

The client should persist `activeChannel` and per-channel `lastAcceptedManifestSequence`, `lastInstalledVersion`, `lastSuccessfulLaunchVersion`, `lastRejectedBadVersion`, `pendingLaunchVersion`, `pendingLaunchAttempts`.

Use named mutexes: `Global\MissionVishwakarmaInstallerLock` OR `Local\MissionVishwakarmaUpdaterLock` OR `Local\MissionVishwakarmaAppLaunchLock`

Rules: Only one installer runs at a time. Only one updater downloads at a time per user. Do not update while another install is in progress. Do not allow two apply-update operations concurrently.

For per-user install, `Local\...` is enough. For all-users install, use `Global\...` if permissions allow.

Update module keeps listening on socket connection on any vacant port between 2^14 to 2^14+16. I expect at least 1 port in this range will be free for peer communication & discovery. Even clients will share 8 nearest IPv4 and IPv6 address with each other to facilitate peer discovery.

## Phased Implementation
* Phase 1 (Shipped — v1): Simple secure updater, Ed448-signed manifest, full self-contained setup exe, SHA-256 verification, self-signed Authenticode, manual + automatic check, 6-day scheduled task
* Phase 2 (Spec Ready — v2): Chrome-style frozen `Vishwakarma.exe` launcher + flat `YYYYMMDD.<Channel>.<hash8>\VishwakarmaCore.dll` folders, launch-time Ed448 + DLL SHA-256 verification, 2-failure auto-rollback, 2-version-per-channel retention, `Stable` (Tuesday) vs `BetaTest` (per-commit) channel split, quarterly offline installer, launcher self-update
* Phase 3: Better reliability & supply chain — commercial CA certificate, reproducible builds (local `Stable` ↔ CI `BetaTest`), chunked/resumable downloads, staged rollout, update health logs
* Phase 4: Server-load reduction — LAN cache, then LAN peer-to-peer (peers serve artifacts/chunks by hash only, HTTP fallback always available)
* Phase 5: Optimization — delta updates, component updates, per-module packages, TUF-like key rotation

## Current Implementation Status (v1 — July 2026)

Phase 1 (v1) is currently implemented in `code-core/SoftwareUpdate.cpp` / `.h` (single file, compiled into both `Vishwakarma.exe` and `VishwakarmaSetup.exe`), packaged by `code-miscellaneous/GenerateRelease.ps1` and published by `.github/workflows/nightly.yml`. These notes document the current v1 codebase before the v2 migration:

**Manifest is fetched from the release URL, not the repository root.** The client downloads `Vishwakarma_release_details.json` (+ `.sig`) from the GitHub release assets. Committing freshly generated manifests to `main` from CI would trigger an infinite workflow loop, so `GenerateRelease.ps1` writes release files only under `build\<Configuration>\`.

**Client does not verify Authenticode yet; SHA-256 + Ed448 are the security anchor.** Our current code signing certificate (`MV-CodeSigner-02`) chains to our own self-signed root, which is not in the Microsoft trust store, so `WinVerifyTrust` would fail on user machines. Binaries are Authenticode-signed (with RFC 3161 timestamp), while the updater trusts the Ed448 signature over the manifest plus SHA-256 hashes. `authenticodeRequired` is therefore `false` until a commercial Microsoft-trusted CA certificate is purchased (for `Stable`).

**v1 update apply sequence (replaced in v2 by side-by-side folders).** In v1, the app stages a full setup exe and launches it with `--update` on restart, parking the running exe as `Vishwakarma.exe.old`. In v2, updates extract a plain `.zip` into `<YYYYMMDD>.<Channel>.<hash8>\` while the app runs; `--update` is no longer needed for normal updates, and the `.new`/`.old` swap is kept only for rare `Vishwakarma.exe` launcher self-updates.

**Desktop shortcut is created at install time only.** Updates never recreate a shortcut the user deliberately deleted.

**`version` = git commit count.** `git rev-list --count HEAD` gives the monotonically increasing positive integer for ordering, `VS_VERSION_INFO`, and MSIX version mapping.

**Version-free setup filename.** The website setup exe always ships as `Vishwakarma_UserSetup_win10_win11_x64.exe` with no version suffix.

**Version resource in executables / DLL.** `Vishwakarma.exe`, `VishwakarmaCore.dll` (v2), and `VishwakarmaSetup.exe` embed a `VS_VERSION_INFO` resource generated by `code-miscellaneous/GenerateVersionHeader.ps1` (`VersionGenerated.h` in `IntDir`) exposing commit count, 8-char hash, and UTC build date.

**Signing keys (two-set split).**
1. **Binary Authenticode signing (RSA-4096):** Windows Authenticode (`signtool.exe` / `WinVerifyTrust`) does not support Ed448 certificates, so executable signing currently uses offline RSA-4096 `MV-CodeSigner-02.pfx` (SHA-256 + RFC 3161 timestamp), moving to a commercial CA token (Certum SimplySign / SSL.com + YubiKey 5 FIPS) for Tuesday `Stable` builds. Never committed (`.gitignore` excludes `*.pfx` and `*.key`).
2. **Release manifest & transport/identity signing (Ed448):** Manifest signing uses Ed448 key `ManifestSigner-02` (`MANIFEST_SIGN_KEY_B64` + `MANIFEST_SIGN_PASSWORD`), signed with native wolfSSL-linked `ManifestSignTool.exe` (zero Perl/OpenSSL CLI dependency); its public key is pinned in `code-core/SoftwareUpdate.cpp`. Server↔Client, Client↔Client, and local Installation/Session identities (`AccountManager.cpp` + backend) all use pure RFC 8032 Ed448. Unsigned CI builds (secrets absent) produce no `.sig`, and clients refuse to update from them.

Not yet implemented: v2 launcher + `VishwakarmaCore.dll` split, channel split (`Stable` vs `BetaTest`), 2-failure rollback, reproducible builds, P2P discovery / 2^14 port listener, chunked/resumable downloads, delta updates, and key rotation.

## Update Triggers, Scheduled Task and Command-Line Flags

There are two independent update triggers, both running the same download / verify / extract logic in `code-core/SoftwareUpdate.cpp` (compiled into the frozen `Vishwakarma.exe` launcher in v2):

**1. In-app update thread (while the app is running).** Every launch of `Vishwakarma.exe` starts a background thread (`StartSoftwareUpdateThread`) that sleeps a random 10–240 minute offset each cycle, then fetches the signed manifest for the active channel and stages any newer version. The Check Update ribbon button skips the remaining wait and runs immediately. Disabled for Debug developer builds (`version == 0`). Once a verified newer build is ready, the app shows a "Restart to Update" toast in the bottom-right corner of every window.

**2. `VishwakarmaUpgrade` scheduled task (while the app is closed).** Registered per-user by the installer (`CreateUpgradeScheduledTask`) and removed on uninstall (`DeleteUpgradeScheduledTask`):

```
schtasks /Create /F /TN VishwakarmaUpgrade /SC DAILY /MO 6 /IT /RL LIMITED /TR "\"...\Vishwakarma.exe\" --background-update"
```

- `/SC DAILY /MO 6` — fires **every 6 days** so the weekday rotates across the fleet.
- `/F` — idempotently repairs the task on reinstall.
- `/IT` — runs only while the user is logged on.
- `/RL LIMITED` — non-elevated user token; no admin rights required.

### Command-line flags

Launcher / Application executable — `Vishwakarma.exe`:

| Flag | Launched by | Effect |
| --- | --- | --- |
| `--background-update` | `VishwakarmaUpgrade` scheduled task | Headless: run one update check for the active channel, extract any verified newer payload folder (never opening a window), and exit. |
| `--channel Stable` / `--channel BetaTest` | User / shortcut / script *(v2)* | Persist `activeChannel` in `UpdateState.json` before launching (or checking updates). |
| `--uninstall` | Windows "Apps & features" entry | Headless: remove the install folder (including all version folders), desktop shortcut, scheduled task, and registry entry, then exit. |

Setup executable — `Vishwakarma_UserSetup_win10_win11_x64.exe`:

| Flag | Effect |
| --- | --- |
| *(none)* | Interactive per-user offline install into `%LocalAppData%\Programs\MissionVishwakarma`; shows the license prompt, drops `Vishwakarma.exe` + embedded `Stable` version folder, creates desktop shortcut & scheduled task, and launches the app. |
| `--allUsers` | Try to install into `C:\Program Files\MissionVishwakarma`; silently falls back to per-user if permission is denied. |
| `--update` | Silent in-place refresh (used in v1; in v2 only needed if invoking the offline installer to repair/upgrade an installation silently without prompts or recreating shortcuts). |
| `--no-launch` | Do not launch the application after install finishes (for scripted/enterprise installs). |

Only one installer runs at a time (named mutex `Global\MissionVishwakarmaInstallerLock`, falling back to `Local\`).

## Microsoft Store (MSIX) Distribution Plan

Distributing Vishwakarma through the Microsoft Store as an **MSIX** package provides a zero-cost way to eliminate Windows SmartScreen warnings before purchasing a commercial code-signing certificate:

* **MSIX vs. Win32 `.exe` on the Store:** Submitting a raw Win32 `.exe` installer to the Microsoft Store still requires your own commercial CA-signed Authenticode certificate (Microsoft does not re-sign it). For an **MSIX** submission, Microsoft strips any local test signature and **re-signs the package with Microsoft's own trusted Store certificate for free**, removing SmartScreen prompts from day one.
* **Dual-track release:** The standalone `Vishwakarma_UserSetup_win10_win11_x64.exe` + Ed448 self-updater track stays unchanged for direct GitHub / website downloads; MSIX adds a parallel Store channel (packaging `Vishwakarma.exe` + the signed `<YYYYMMDD.Stable.hash8>\` folder inside the MSIX with network self-updates gated off via `GetCurrentPackageFullName`).

### 1. Signup and Store Onboarding (Manual Steps)

1. **Register a Microsoft Store Individual Developer Account:** Sign up at [storedeveloper.microsoft.com](https://storedeveloper.microsoft.com) (`$0` registration fee; identity is verified with a government-issued photo ID and selfie — no company registration required).
2. **Reserve the App Name in Partner Center:** Create a new app and reserve `"Mission Vishwakarma"` (or `"Vishwakarma"`). Partner Center generates the exact `Identity/@Name`, `Publisher` (`CN=<GUID>`), and `PublisherDisplayName` values required in `AppxManifest.xml`.
3. **Prepare Store Listing & Compliance Metadata:**
   * Privacy policy URL (link to the website Privacy Policy page), age rating questionnaire, description, and screenshots.
   * **Restricted capability justification:** Because desktop Win32 / DirectX 12 apps packaged as MSIX declare `runFullTrust`, Partner Center shows a validation notice and requires a brief explanation in *Submission options* -> *Restricted capabilities* (e.g., *"Desktop C++/DirectX 12 CAD application packaged as MSIX requiring standard Win32 desktop APIs"*).

### 2. Codebase Readiness and Required Packaging Changes (Analysis Only)

#### Already MSIX-compatible

* **Zero external runtime dependencies:** Both `code-core/Vishwakarma.vcxproj` and `code-core/VishwakarmaExtension.vcxproj` link the static `/MT` CRT (`MultiThreaded`) and static libraries (`VishwakarmaExternal.lib`, `python313.lib`, protobuf), so no VC++ Redistributable framework packages are needed.
* **Read-only install folder safe for extensions:** `code-core/VishwakarmaExtension.cpp` already sets `config.write_bytecode = 0`, preventing CPython from writing `__pycache__` into the read-only `WindowsApps` install directory.
* **Writable state outside the install folder:** `AccountManager.cpp`, `ImprovementData.cpp`, and `SoftwareUpdate.cpp` write under `%LOCALAPPDATA%\MissionVishwakarma` (and Debug importer logs go to `%TEMP%`), not beside `Vishwakarma.exe`. *(When testing the packaged build, verify how Desktop Bridge `%LOCALAPPDATA%` redirection affects sharing or isolating state with standalone installs.)*

#### Changes needed when implementing MSIX

1. **Gate off the self-updater in packaged builds:** Microsoft Store prohibits MSIX apps from downloading or executing binary self-updates, and `WindowsApps` is read-only. In `code-core/SoftwareUpdate.cpp` (and `code-core/Main.cpp`), detect packaged execution via `GetCurrentPackageFullName` (`ERROR_SUCCESS` = MSIX/Store; `APPMODEL_ERROR_NO_PACKAGE` = standalone). When packaged:
   * Skip `SoftwareUpdateOnAppLaunch()` and `StartSoftwareUpdateThread()`.
   * Return early from `RunBackgroundUpdate()` and `RequestImmediateSoftwareUpdateCheck()`, and make the Check Update ribbon action a no-op (or inform the user that updates are managed by Microsoft Store).
   * Never invoke `VishwakarmaSetup.exe`, `CreateUpgradeScheduledTask`, or `RunUninstall()` (the Store handles install, Start Menu integration, updates, and uninstall).
2. **Stage the MSIX payload directory:** Mirror what `VishwakarmaSetup.exe` extracts on disk (without `VishwakarmaSetup.exe` itself):
   * `Vishwakarma.exe`
   * `VishwakarmaExtension.exe`
   * `extensions\Interoperability-STD\*.py` (including generated `ExtensionIPC_pb2.py`)
   * `extensions\Interoperability-DXF\*.py`
   * `OpenSourceLicenses\*` (third-party notices, `Fonts\OFL.txt`, `Fonts\NotoSans-README.txt`, plus `LICENSE.md`)
   * `Vishwakarma_release_details.json` (generated from `EmbeddedReleaseDetails.json`) so `ImprovementData.cpp` (`InstalledAppVersion()`) continues reporting the real build number instead of `0` while the updater itself remains disabled by package detection.
   * `Assets\` Store PNG tiles/icons (`Square44x44Logo`, `Square150x150Logo`, `StoreLogo`, etc.) exported from `code-core/logo.svg` / `code-core/logo.ico`.
3. **Add `AppxManifest.xml`:**
   * Target `Windows.Desktop` (`ProcessorArchitecture="x64"`), declare `<rescap:Capability Name="runFullTrust"/>`, and match `Identity/@Name` and `Publisher` to Partner Center.
   * Map the monotonic `git rev-list --count HEAD` integer into MSIX's 4-part `Major.Minor.Build.Revision` format (each part `0`–`65535`, with `Revision` kept `0` for Store submissions — e.g., `0.1.<commitCount>.0`).
4. **Package and validate:**
   * Add an MSIX packaging step in `code-miscellaneous/GenerateRelease.ps1` (using Windows SDK `makeappx.exe pack`) to produce `Vishwakarma_x64.msix` (or `.msixupload`), and add `*.msix` / `*.msixupload` to `.gitignore`.
   * For local sideload testing, sign with a self-signed certificate matching the manifest `Publisher`; for Store upload, submit the `.msix` / `.msixupload` to Partner Center so Microsoft signs it.
   * Run the **Windows App Certification Kit (WACK)** locally before submitting to verify launch, `VishwakarmaExtension.exe` import workflows, and Store compliance.

## Code Signing Certificate Options (Individual Developer, India)

For the standalone `Vishwakarma_UserSetup_win10_win11_x64.exe` installer distributed outside the Microsoft Store, the lowest-cost options for an individual developer in India split into **Cloud HSM** (no physical shipping, relies on cloud/2FA login) and **Offline Hardware Token (Physical HSM)** (private key lives on a physical USB token/smartcard you plug directly into your build machine):

### Cloud HSM Options (SimplySign)

| Option | Provider | 1-Year | 2-Year / 3-Year | Token / Shipping | Eligibility & Key Restriction |
| --- | --- | --- | --- | --- | --- |
| **Cheapest Individual Option** (valid now) | **My-SSL** (`my-ssl.com`) — Certum Standard Code Signing (SimplySign) | **$99.00 USD** | **2yr:** $149.00 ($74.50/yr)<br>**3yr:** $229.00 ($76.33/yr) | **$0** (Cloud HSM included) | Verified individual person in India (government ID + webcam check or notarized/photo ID + utility bill). Valid for commercial and source-available software. |
| **Cheaper Open-Source Option** (eligible under GNU AGPLv3) | **Certum Open Source Code Signing** (`shop.certum.eu` / `certum.store` / `sslcertshop.com`) | **€49.00 EUR** (`shop.certum.eu`) / **$58.00 USD** (`certum.store`) / **$49.99 USD** (`sslcertshop.com`) | 1-year annual term | **$0** (SimplySign Cloud HSM) | **Non-commercial open-source software only** (subject displays `"Open Source Developer"`, requires public OSS repository URL + ID/utility bill; revoked if used commercially). |

### Offline Hardware Token (Physical HSM) Options

| Option | Provider & Hardware | 1-Year | 2-Year / 3-Year | Hardware / Shipping to India | Notes & Eligibility |
| --- | --- | --- | --- | --- | --- |
| **Cheapest Offline HSM Overall** (valid now) | **SSL.com IV Code Signing** (`ssl.com`) + **Bring Your Own YubiKey 5 FIPS** | **$129.00 USD** (cert only) | **2yr:** $232.20 ($116.10/yr)<br>**3yr:** $328.95 ($109.65/yr) | **$0** SSL.com attestation fee; buy **YubiKey 5 NFC/5C FIPS** once locally in India (~₹6,400–₹8,900 INR / ~$75–$105) | Verified individual worldwide (gov ID + phone). Avoids SSL.com's `+$379` pre-loaded YubiKey and international CA courier/customs. Requires RSA-3072 (YubiKey firmware 5.7.4+) or ECC P-384, attested via `ykman`. |
| **All-in-One CA Token Set** (runner-up, valid now) | **Certum Standard Code Signing — Set** (`shop.certum.eu` EUR) | **€199.00** (Set)<br>**from €139.00** (Renewal code) | **Set:** €319 (2yr) / €439 (3yr)<br>**Code renewal:** €239 (2yr) / €319 (3yr) | **+€94.00 EUR** courier to India on initial Set (+ import customs duty); **€0** on future code-only renewals | Includes cryptoCertum card + USB reader (`certum.store` USD is pricier: `$219` + `$110` shipping). `my-ssl.com` and `sslcertshop.com` sell SimplySign Cloud only, not physical sets. |
| **Cheaper Open-Source Offline HSM** (eligible under GNU AGPLv3) | **Certum Open Source Code Signing — Set** (`shop.certum.eu` EUR) | **€69.00** (Set)<br>**€25.00** (Renewal code) | 1-year annual term | **+€94.00 EUR** courier to India on initial Set (+ import customs duty); **€0** on future `€25/yr` code renewals | **Non-commercial open-source software only** (`certum.store` USD: `$89` + `$110` shipping; `$29/yr` code renewal). Eligible now that `LICENSE.md` uses GNU AGPLv3 (requires public repository URL). |

### Operational Notes

* **Open-source eligibility:** `LICENSE.md` now uses **GNU AGPLv3** (`AGPL-3.0-or-later`), so Mission Vishwakarma satisfies the OSS license requirement for Certum Open Source signing (cloud or physical) once the repository is public and non-commercial use conditions are met. If commercial distribution is required, **My-SSL (SimplySign Cloud)** remains cheapest overall and **SSL.com IV + local YubiKey 5 FIPS** remains cheapest for offline hardware-token signing.
* **Local DSC tokens:** Budget ₹350–₹550 Indian DSC USB tokens (ProxKey, mToken, ePass) are not accepted for BYO attestation by global Microsoft-trusted CAs (SSL.com requires YubiKey FIPS / enterprise HSM attestation; Certum requires its cryptoCertum card).
* **Multi-year re-issuance:** CA/B Forum validity caps (~459 days) mean 2-year and 3-year plans are fulfilled via included certificate re-issuances over the subscription term.
* **CI signing workflow:** Certum SimplySign authenticates through **SimplySign Desktop** + mobile TOTP 2FA, while an offline YubiKey / cryptoCertum card requires the token plugged into the signing machine (with its PIN). Neither runs unattended on ephemeral GitHub-hosted `windows-latest` runners; signing happens locally or on a self-hosted Windows runner.
* **SmartScreen expectations:** Paid Standard/IV (and EV) certificates immediately replace *"Unknown publisher"* with your verified legal name, though new `.exe` hashes still build SmartScreen reputation across downloads (Microsoft removed automatic day-1 EV SmartScreen bypass). Shipping the MSIX build through the Microsoft Store remains the fastest way to remove SmartScreen prompts immediately.
