---
title: "Update and Release Management"
weight: 100208
---
This chapter describes our software installer and self-update mechanism. Earlier we shipped a single raw binary named Vishwakarma.exe; since July 2026 every release instead produces the following 3 files:

## Configurations
Vishwakarma_UserSetup_win10_win11_x64.exe  (self-contained installer, Vishwakarma.exe and its release json embedded inside)  
Vishwakarma_release_details.json  (the release manifest which installed clients poll for updates)  
Vishwakarma_release_details.json.sig  (Ed448 signature over the manifest bytes)  

The setup filename carries no version suffix: the release URL stays constant so the website Download button is a static link that never breaks. The version number lives only in the manifest `version` field and inside the executable's own version resource (see below).  

In future we will also have: But not now.  
Vishwakarma_UserSetup_win10_win11_ARM64.exe  
Vishwakarma_UserSetup_macXY_x64.exe  
Vishwakarma_UserSetup_ubuntuXY_x64.exe  
Vishwakarma_UserSetup_ubuntuXY_ARM64.exe  

Content of Vishwakarma_release_details.json
{
  "schemaVersion": 1,
  "appId": "MissionVishwakarma",
  "manifestSequence": 20260702-210033-abcdefgh, // YYYMMDD-HHMMSS-8CharCommitHash
  "generatedAt": "2026-07-02T10:30:00Z",
  "validUntil": "2026-08-02T10:30:00Z", //30 days max.
  "signatureScheme": "Ed448",
  "signingKeyId": "release-key-2026-01",
  "releases": [
    {
      "name": "Vishwakarma",
      "channel": "stable",
      "platform": "windows",
      "osMinVersion": "10.0",
      "osMaxVersion": null,
      "instructionSet": "x64",
      "version": 142,
      "minUpdateFromVersion": 1,
      "packageKind": "full-user-setup-exe",
      "fileName": "Vishwakarma_UserSetup_win10_win11_x64.exe",
      "url": "https://updates.example.com/stable/windows/x64/Vishwakarma_UserSetup_win10_win11_x64.exe",
      "size": 18423822,
      "sha256": "abcdefghijklmnopqrstuvwxyz",
      "authenticodeRequired": true
    }
  ],
  "blockedVersions": [],
  "minimumAllowedVersion": 1
}

## Philosophy

Every time an app launches, it will launch an update service thread. Update thread will calculate and update offset delta time between 10 minutes and 4 hours, when that much time passes,  it will:
-Fetch signed manifest
-Decide whether update applies
-Download package from server or peers
-Verify hash + signature
-Install into staging folder
-Switch active version on restart
-Abort if udpate fails

Running app does: Download setup EXE, Verify SHA-256, Verify Ed448 manifest signature. On app restart, launch:
  Vishwakarma_UserSetup_win10_win11_x64.exe --update --no-launch
Then launch new Vishwakarma.exe

version shall be a simple positive integer, carried in the manifest and the executable version resource (not the filename).
Vishwakarma_release_details.json shall be a simple json file kept at root of the repository.

Peer may announce:  appId, channel, platform, instructionSet, version, sha256, size

Peer should not be the normal source of manifest truth. Target peer should fetch the official manifest from update server.

Only if server is unavailable:   peer-provided signed manifest may be considered,  but only if not expired,  sequence is newer than local state,  signature is valid,  and package hash matches.

Best peer message: "I have artifact sha256=XYZ, size=N, version=142.". Not: "Trust me, version 142 is latest."

Peer-to-peer communication happens using simple binary protocol defined by protocol buffer messages. Peer-to-peer is download optimization only, peers aren't authoritative updater.

Peer discovery mechanism:

Type 1: Local office cache. One machine or service caches updates. Clients download from it after verifying signatures. Simplest.

Type 2: LAN peer discovery. Use mDNS/UDP broadcast to announce cached artifacts. Good for engineering offices.

No chunking of Download binary. We are still very small. Content-Range shall be supported by server anyway. We will Build this in phases:

Installation on windows happens by default (double click by user) on followling location. It  doesn't need any administrative privilege. Since admin access is blocked in most mature enterprise.

"C:\Users\<UserID>\AppData\Local\Programs\Mission Vishwakarma\Vishwakarma.exe"  

However if the installer is provided with a command line option --allUsers than the installation is tried in following folder. If no permission, than installation still happens at above location.

"C:\Program Files\Mission Vishwakarma\Vishwakarma.exe"

A shortcut is always created at the Desktop of the user, and upon completion of installation, application is always launched by default.

Setup has .json file embedded as well, and it overwrites the current installation if current one is older.

We do not support 32bit. All setups or application binaries are 64 bit only.

There is no MSIX installation. It is simply, fully self-contained statically build .exe file. However in future, there will be some CJK fonts, and some .db sqlite database files as well. But not now.

Embedded installer manifest validUntil: 1 year acceptable. root key metadata validUntil: 1 to 3 years acceptable.

The client should persist: lastAcceptedManifestSequence, lastInstalledVersion, lastSuccessfulLaunchVersion, lastRejectedBadVersion

Use named mutexes: Global\MissionVishwakarmaInstallerLock OR Local\MissionVishwakarmaUpdaterLock OR Local\MissionVishwakarmaAppLaunchLock

Rules: Only one installer runs at a time. Only one updater downloads at a time per user. Do not update while another install is in progress. Do not allow two apply-update operations concurrently.

For per-user install, Local\... is enough. For all-users install, use Global\... if permissions allow.

Update module keeps listening on socket connection on any vacant port between 2^14 to 2^14+16. I expect at least 1 port in this range will be free for peer communication & discovery. Event clients will share 8 nearest IPv4 and IPv6 address with each other to facilitate peer discovery.

## Phased Implementation
* Phase 1: Simple secure updater, Signed latest.json, Full ZIP/MSIX installer package, SHA-256 verification , Code-signed binaries, A/B install folder, Manual + automatic check
* Phase 2: Better reliability, Chunked downloads, Resume support, Staged rollout, Rollback after failed launch, Update health telemetry or local logs
* Phase 3: Server-load reduction, LAN cache, Then LAN peer-to-peer, Peers serve chunks by hash only, HTTP fallback ,always available
* Phase 4: Optimization, Delta updates, Component updates, Per-module packages, More TUF-like key rotation

## Implementation Status and Deviations (July 2026)

Phase 1 is implemented in `code-core/SoftwareUpdate.cpp` / `.h` (single file, compiled into both Vishwakarma.exe and VishwakarmaSetup.exe), packaged by `code-miscellaneous/GenerateRelease.ps1` and published by the nightly GitHub Actions workflow. The following deliberate deviations from the design above exist:

**Manifest is fetched from the release URL, not the repository root.** The client downloads `Vishwakarma_release_details.json` (+ `.sig`) from the nightly GitHub release assets. Committing the freshly generated manifest to the repository root from CI would push to `main` and re-trigger the nightly workflow in an infinite loop. The copy at the repository root is a committed snapshot of the last locally packaged release, kept for transparency and as the spec-mandated record.

**Client does not verify Authenticode; SHA-256 + Ed448 are the security anchor.** Our code signing certificate (MV-CodeSigner-02) chains to our own self-signed root, which is not in the Microsoft trust store, so WinVerifyTrust would always fail on user machines. Binaries ARE Authenticode-signed (with RFC 3161 timestamp), but the updater trusts the Ed448 signature over the manifest plus the SHA-256 hash of the downloaded setup. The manifest therefore carries `"authenticodeRequired": false`. This flips to true the day we purchase a certificate chaining to the Microsoft trust store.

**Update apply sequence.** The design said: launch `setup --update --no-launch`, then launch the new Vishwakarma.exe. An exiting application cannot launch the new exe after the install finishes (it would have to outlive the install). Instead the application launches the staged setup with `--update` only and exits; the installer swaps the binary and relaunches the new Vishwakarma.exe itself. The `VishwakarmaUpgrade` scheduled task is the one exception: it passes `--update --no-launch`, because there the update was never requested by the user and a window appearing on its own would be a surprise. `--no-launch` is also available for scripted installs.

**Desktop shortcut is created at install time only.** The philosophy section above says a shortcut is always created. `--update` runs skip it: the shortcut already exists from the first install, and re-creating it on every update would silently resurrect one the user deliberately deleted.

**No A/B install folder.** A running exe on Windows cannot be overwritten but can be renamed. The installer parks the old binary as `Vishwakarma.exe.old`, writes the new one, and removes the leftover opportunistically. This gives the same safety as A/B folders (the old file is restored if activation fails) with half the disk footprint and no folder-switching logic.

**versionNo = git commit count.** `git rev-list --count HEAD` gives the simple, monotonically increasing positive integer the spec asks for, with zero bookkeeping. Version 0 (json missing next to the exe) marks a developer build and disables the updater entirely.

**Version-free setup filename.** The setup exe ships as `Vishwakarma_UserSetup_win10_win11_x64.exe` with no version suffix, so the nightly release URL (and the website Download button that links to it) never changes. The manifest's `version` field and the executable's own version resource carry the build number; the filename does not. Earlier we uploaded both a `_v<N>` file and this stable alias — the versioned copy has been dropped.

**Version resource in the executable.** `Vishwakarma.exe` and the setup exe both embed a `VS_VERSION_INFO` resource so that Right-click -> Properties -> Details shows the build metadata: the version number (`git rev-list --count HEAD`) in *File version* / *Product version*, and the 8-char commit hash plus the UTC build date in *Product version* and *Comments*. `code-miscellaneous/GenerateVersionHeader.ps1` writes `VersionGenerated.h` into the project `IntDir` during each project's pre-build event; both `.rc` files include it. The header is only rewritten when its contents change, so unchanged same-day builds don't force a resource recompile.

**Signing keys (two-set split).**
1. **Binary Authenticode signing (RSA-4096):** Windows Authenticode (`signtool.exe` / WinVerifyTrust) does not support Ed448 certificates, so executable signing uses an offline RSA-4096 Root CA (`RootCA-MV-02`) signing an RSA-4096 code-signing certificate (`MV-CodeSigner-02.pfx`, SHA-256 + RFC 3161 timestamp). Never committed (`.gitignore` excludes `*.pfx` and `*.key`); CI receives it via `RELEASE_SIGN_PFX_B64` and `RELEASE_SIGN_PASSWORD`.
2. **Release manifest & transport/identity signing (Ed448):** Manifest signing uses Ed448 key `ManifestSigner-02` via separate secrets `MANIFEST_SIGN_KEY_B64` and `MANIFEST_SIGN_PASSWORD`, signed with the native wolfSSL-linked `ManifestSignTool.exe` (zero Perl/OpenSSL CLI dependency); its public key is pinned in `code-core/SoftwareUpdate.cpp`. Server↔Client, Client↔Client, and local Installation/Session identities (`AccountManager.cpp` + backend) all use pure RFC 8032 Ed448. Unsigned CI builds (secrets absent) produce no `.sig`, and clients correctly refuse to update from them.

Not yet implemented (later phases as planned): peer-to-peer discovery and the 2^14 port listener, chunked/resumable downloads, rollback after failed launch (`lastRejectedBadVersion` is persisted but nothing sets it yet), delta updates, and key rotation.

## Update Triggers, Scheduled Task and Command-Line Flags

There are two independent update triggers, both of which ultimately run the same download / verify / stage logic in `code-core/SoftwareUpdate.cpp`:

**1. In-app update thread (while the app is running).** Every launch of `Vishwakarma.exe` starts a background thread (`StartSoftwareUpdateThread`) that sleeps a random offset — spec says 10 minutes to 4 hours; the implementation picks a fresh random 10–240 minute delay (intentional jitter/spread) each cycle — then fetches the signed manifest, decides whether an update applies, and stages it. The Check Update ribbon button (last ribbon group) skips the remaining wait and runs the cycle immediately. This covers users who leave the application open for long sessions. The thread is disabled for developer / unpackaged builds (version 0). Once a cycle leaves a verified newer setup staged, the app shows a "Restart to Update" toast in the bottom-right corner of every window.

**2. `VishwakarmaUpgrade` scheduled task (while the app is closed).** So that users who rarely leave the app open still receive updates, the installer registers a per-user Windows scheduled task that launches the app headless to perform one update check and exit. It is created (and idempotently repaired) on every per-user install/update — only for the default `%LocalAppData%\Programs\Mission Vishwakarma` location — by `CreateUpgradeScheduledTask`, and removed on uninstall by `DeleteUpgradeScheduledTask`.

The task is registered with `schtasks.exe`:

```
schtasks /Create /F /TN VishwakarmaUpgrade /SC DAILY /MO 6 /IT /RL LIMITED /TR "\"...\Vishwakarma.exe\" --background-update"
```

- `/SC DAILY /MO 6` — fires **every 6 days**, not weekly. A 7-day cadence would always land on the same weekday; 6 days makes the weekday rotate through the week, spreading the fleet's update checks (and the resulting server load) across all seven days.
- `/F` — overwrite an existing task in place, so re-running on each update self-heals rather than duplicating.
- `/IT` — run only while the user is logged on (interactive).
- `/RL LIMITED` — run with the user's own non-elevated token; no admin rights required.

### Command-line flags

Application executable — `Vishwakarma.exe` (handled in `code-core/Main.cpp` `wWinMain`, before any window or graphics thread starts):

| Flag | Launched by | Effect |
| --- | --- | --- |
| `--background-update` | the `VishwakarmaUpgrade` scheduled task | Headless: run one update check (`RunBackgroundUpdate`) and exit. Stays headless end to end — if it applies a staged update it invokes the setup with `--no-launch`, so no window ever opens. |
| `--uninstall` | the Windows "Apps & features" uninstall entry | Headless: remove the install, desktop shortcut, scheduled task and registry entry (`RunUninstall`) and exit. |

Setup executable — `Vishwakarma_UserSetup_win10_win11_x64.exe` (handled in `code-core/SoftwareUpdate.cpp` `wWinMain`):

| Flag | Effect |
| --- | --- |
| *(none)* | Interactive per-user install into `%LocalAppData%\Programs\Mission Vishwakarma`; shows the license prompt and launches the app on completion. |
| `--allUsers` | Try to install into `C:\Program Files\Mission Vishwakarma`; silently falls back to the per-user location if permission is denied. |
| `--update` | Silent in-place update: skip the license prompt and the desktop shortcut, swap the running binary and relaunch the new `Vishwakarma.exe`. This is how a staged update is applied on restart. |
| `--no-launch` | Do not launch the application after the install finishes. Combined with `--update` by the scheduled task so a background upgrade never opens a window; also intended for scripted installs. |

Only one installer runs at a time (named mutex `Global\MissionVishwakarmaInstallerLock`, falling back to the `Local\` namespace).

## Microsoft Store (MSIX) Distribution Plan

Distributing Vishwakarma through the Microsoft Store as an **MSIX** package provides a zero-cost way to eliminate Windows SmartScreen warnings before purchasing a commercial code-signing certificate:

* **MSIX vs. Win32 `.exe` on the Store:** Submitting a raw Win32 `.exe` installer to the Microsoft Store still requires your own commercial CA-signed Authenticode certificate (Microsoft does not re-sign it). For an **MSIX** submission, Microsoft strips any local test signature and **re-signs the package with Microsoft's own trusted Store certificate for free**, removing SmartScreen prompts from day one.
* **Dual-track release:** The existing `Vishwakarma_UserSetup_win10_win11_x64.exe` + Ed25519 self-updater track stays unchanged for direct GitHub / website downloads; MSIX adds a parallel Store channel.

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
* **Writable state outside the install folder:** `AccountManager.cpp`, `ImprovementData.cpp`, and `SoftwareUpdate.cpp` write under `%LOCALAPPDATA%\Mission Vishwakarma` (and importer logs go to `%TEMP%`), not beside `Vishwakarma.exe`. *(When testing the packaged build, verify how Desktop Bridge `%LOCALAPPDATA%` redirection affects sharing or isolating state with standalone installs.)*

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
