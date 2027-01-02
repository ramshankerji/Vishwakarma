# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
# Release packaging for Mission Vishwakarma applications (Jantar and Mantar).
# v2 Chrome-style frozen launcher + flat version folders + shared launcher-release.json.
# Design: website/content/software/release.md
#
# Jantar and Mantar are always built and published individually (-App Jantar | Mantar).
#
# Git commit cadence per release type:
#   - Weekly Stable & Quarterly Offline Installer (without -BuildLauncher): 1 commit total
#     (commit & push your code BEFORE running -Publish; 0 post-release commits, because
#     launcher-release.json is only read and never modified).
#   - Rare Launcher Update (-BuildLauncher -Publish): 2 commits total:
#       1) Commit & push code (incl. VW_*_LAUNCHER_VERSION bump in LauncherHostApi.h) BEFORE
#          running -Publish, so HEAD and the `stable` tag match the built binary.
#       2) Commit & push code-miscellaneous/launcher-release.json AFTER -Publish succeeds
#          (the post-signing SHA-256 includes VersionGenerated.h + Authenticode timestamp, so
#          it can only be written after signing and upload).
#
# Common commands:
#   # Weekly Tuesday Stable release (0 post-release commits; leaves frozen launcher & offline
#   # setup untouched; embeds current launcher metadata from code-miscellaneous/launcher-release.json):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -App Jantar -Channel Stable -Publish -RequireSigned
#
#   # Quarterly offline installer refresh (0 post-release commits; downloads & verifies the
#   # current frozen launcher from `stable` instead of rebuilding it, embeds latest signed DLL):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -App Jantar -Channel Stable -BuildOfflineInstaller -Publish -RequireSigned
#
#   # Initial v2 release or rare launcher update (2 commits: code before, launcher-release.json
#   # after -Publish succeeds; rebuilds & CA-signs launcher and uploads <App>_launcher_v<N>_win_x64.exe):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -App Jantar -Channel Stable -BuildLauncher -BuildOfflineInstaller -Publish -RequireSigned
#
#   # Mantar initial / quarterly release:
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -App Mantar -Channel Stable -BuildLauncher -BuildOfflineInstaller -Publish -RequireSigned
#
#   # Per-commit BetaTest release (CI, Ed448-only, no CA Authenticode):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -App Jantar -Channel BetaTest -Configuration Release -RequireSigned

param(
    [ValidateSet("Jantar", "Mantar")]
    [string]$App = "Jantar",

    [ValidateSet("OfflinePayload", "Package")]
    [string]$Mode = "Package",

    [ValidateSet("Stable", "BetaTest")]
    [string]$Channel = "Stable",

    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",

    [string]$PfxPath = "",
    [string]$PfxPassword = "",
    [string]$CertThumbprint = "",

    [string]$ManifestKeyPath = "",
    [string]$ManifestPassword = "",

    [int]$LauncherVersion = 0,
    [int]$MinLauncherVersion = 0,

    [switch]$BuildLauncher,
    [switch]$IncludeLauncherUpdate, # Legacy alias for -BuildLauncher (kept for CLI compatibility)
    [switch]$BuildOfflineInstaller,
    [switch]$Publish,
    [switch]$RequireSigned
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression.FileSystem

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$launcherReleaseJsonPath = Join-Path $repoRoot "code-miscellaneous\launcher-release.json"
$stableDownloadBase = "https://github.com/ramshankerji/Vishwakarma/releases/download/stable"
$tempSecrets = @()
$tempDirs = @()

function Get-AppConfig([string]$appName) {
    if ($appName -eq "Mantar") {
        return [pscustomobject]@{
            Name               = "Mantar"
            CoreProject        = "code-core\MantarCore.vcxproj"
            CoreDllName        = "MantarCore.dll"
            WorkerProject      = $null
            WorkerExeName      = $null
            HasExtensions      = $false
            LauncherProject    = "code-core\MantarLauncher.vcxproj"
            LauncherExeName    = "Mantar.exe"
            SetupProject       = "code-core\MantarSetup.vcxproj"
            SetupBuildExeName  = "MantarSetup.exe"
            SetupOutExeName    = "Mantar_UserSetup_win10_win11_x64.exe"
            OfflineZipName     = "MantarOfflinePayload.zip"
            ManifestName       = "Mantar_release_details.json"
            PayloadPrefix      = "Mantar_payload_"
            LauncherPrefix     = "Mantar_launcher_v"
            HeaderVersionMacro = "VW_MANTAR_LAUNCHER_VERSION"
        }
    }
    return [pscustomobject]@{
        Name               = "Jantar"
        CoreProject        = "code-core\JantarCore.vcxproj"
        CoreDllName        = "JantarCore.dll"
        WorkerProject      = "code-core\JantarExtension.vcxproj"
        WorkerExeName      = "JantarExtension.exe"
        HasExtensions      = $true
        LauncherProject    = "code-core\JantarLauncher.vcxproj"
        LauncherExeName    = "Jantar.exe"
        SetupProject       = "code-core\JantarSetup.vcxproj"
        SetupBuildExeName  = "JantarSetup.exe"
        SetupOutExeName    = "Jantar_UserSetup_win10_win11_x64.exe"
        OfflineZipName     = "OfflinePayload.zip"
        ManifestName       = "Jantar_release_details.json"
        PayloadPrefix      = "Jantar_payload_"
        LauncherPrefix     = "Jantar_launcher_v"
        HeaderVersionMacro = "VW_JANTAR_LAUNCHER_VERSION"
    }
}

function Get-CompiledLauncherVersion([string]$macroName) {
    $hdr = Join-Path $repoRoot "code-core\LauncherHostApi.h"
    if (-not (Test-Path -LiteralPath $hdr -PathType Leaf)) { return 1 }
    $content = [System.IO.File]::ReadAllText($hdr)
    $m = [regex]::Match($content, "$macroName\s*=\s*(\d+)\s*;")
    if ($m.Success) { return [int]$m.Groups[1].Value }
    return 1
}

function Read-LauncherReleaseDb {
    if (-not (Test-Path -LiteralPath $launcherReleaseJsonPath -PathType Leaf)) {
        return $null
    }
    return (Get-Content -LiteralPath $launcherReleaseJsonPath -Raw | ConvertFrom-Json)
}

function Get-RecordedLauncherMeta([string]$appName) {
    $db = Read-LauncherReleaseDb
    if (-not $db -or -not $db.launchers) { return $null }
    $entry = $db.launchers.PSObject.Properties[$appName]
    if (-not $entry -or -not $entry.Value) { return $null }
    $v = $entry.Value
    if (-not $v.sha256 -or $v.sha256.Length -ne 64 -or [long]$v.size -le 0 -or [int]$v.version -le 0) {
        return $null
    }
    return [pscustomobject]@{
        Version            = [int]$v.version
        MinLauncherVersion = if ($v.minLauncherVersion) { [int]$v.minLauncherVersion } else { 1 }
        FileName           = [string]$v.fileName
        Url                = [string]$v.url
        Size               = [long]$v.size
        Sha256             = ([string]$v.sha256).ToLowerInvariant()
    }
}

function Save-RecordedLauncherMeta([string]$appName, [object]$meta) {
    $db = Read-LauncherReleaseDb
    $jantarObj = $null
    $mantarObj = $null
    if ($db -and $db.launchers) {
        if ($db.launchers.PSObject.Properties["Jantar"]) { $jantarObj = $db.launchers.Jantar }
        if ($db.launchers.PSObject.Properties["Mantar"]) { $mantarObj = $db.launchers.Mantar }
    }
    $emptyJantar = [ordered]@{
        version = 1; minLauncherVersion = 1
        fileName = "Jantar_launcher_v1_win_x64.exe"
        url = "$stableDownloadBase/Jantar_launcher_v1_win_x64.exe"
        size = 0; sha256 = ""
    }
    $emptyMantar = [ordered]@{
        version = 1; minLauncherVersion = 1
        fileName = "Mantar_launcher_v1_win_x64.exe"
        url = "$stableDownloadBase/Mantar_launcher_v1_win_x64.exe"
        size = 0; sha256 = ""
    }
    $newEntry = [ordered]@{
        version            = [int]$meta.Version
        minLauncherVersion = [int]$meta.MinLauncherVersion
        fileName           = [string]$meta.FileName
        url                = [string]$meta.Url
        size               = [long]$meta.Size
        sha256             = ([string]$meta.Sha256).ToLowerInvariant()
    }
    $toOrdered = {
        param($src, $fallback)
        if (-not $src) { return $fallback }
        return [ordered]@{
            version            = [int]$src.version
            minLauncherVersion = if ($src.minLauncherVersion) { [int]$src.minLauncherVersion } else { 1 }
            fileName           = [string]$src.fileName
            url                = [string]$src.url
            size               = [long]$src.size
            sha256             = [string]$src.sha256
        }
    }
    $jantarOut = if ($appName -eq "Jantar") { $newEntry } else { & $toOrdered $jantarObj $emptyJantar }
    $mantarOut = if ($appName -eq "Mantar") { $newEntry } else { & $toOrdered $mantarObj $emptyMantar }

    $outObj = [ordered]@{
        schemaVersion = 1
        launchers     = [ordered]@{
            Jantar = $jantarOut
            Mantar = $mantarOut
        }
    }
    $json = ($outObj | ConvertTo-Json -Depth 5).Replace("`r`n", "`n")
    if (-not $json.EndsWith("`n")) { $json += "`n" }
    [System.IO.File]::WriteAllText($launcherReleaseJsonPath, $json, (New-Object System.Text.UTF8Encoding $false))
    Write-Host "Updated $launcherReleaseJsonPath ($appName launcher v$($meta.Version))"
}

function Show-Capabilities {
    Write-Host ""
    Write-Host "================================================================"
    Write-Host "  Mission Vishwakarma Release Tool  (Jantar / Mantar)"
    Write-Host "================================================================"
    Write-Host "Capabilities:"
    Write-Host "  - Apps     : Jantar | Mantar (built & uploaded individually)"
    Write-Host "  - Modes    : Package (full release) | OfflinePayload (VS stage)"
    Write-Host "  - Channels : Stable (Authenticode + Ed448 -> 'stable')"
    Write-Host "               BetaTest (Ed448-only -> 'nightly' prerelease)"
    Write-Host "  - Launcher : Frozen metadata tracked in launcher-release.json;"
    Write-Host "               -BuildOfflineInstaller downloads & verifies latest"
    Write-Host "               published launcher unless -BuildLauncher is set"
    Write-Host "  - Publish  : Uploads zip/exes -> .sig -> manifest (keeps last 3)"
    Write-Host "  - Usage    : Pass CLI flags for CI, or run with no args for menu"
    Write-Host "================================================================"
    Write-Host ""
}

function Read-YesNo([string]$prompt, [bool]$default = $true) {
    $suffix = if ($default) { "[Y/n]" } else { "[y/N]" }
    while ($true) {
        $ans = (Read-Host "$prompt $suffix").Trim()
        if ($ans -eq "") { return $default }
        if ($ans -match '^(y|yes)$') { return $true }
        if ($ans -match '^(n|no)$')  { return $false }
        Write-Host "Please answer y or n."
    }
}

function Read-IntDefault([string]$prompt, [int]$default) {
    while ($true) {
        $ans = (Read-Host "$prompt [$default]").Trim()
        if ($ans -eq "") { return $default }
        $parsed = 0
        if ([int]::TryParse($ans, [ref]$parsed) -and $parsed -ge 1) { return $parsed }
        Write-Host "Please enter a positive integer."
    }
}

function Read-SecretPlainText([string]$prompt) {
    $secure = Read-Host $prompt -AsSecureString
    $bstr = [System.Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
    try {
        return [System.Runtime.InteropServices.Marshal]::PtrToStringAuto($bstr)
    }
    finally {
        if ($bstr -ne [IntPtr]::Zero) {
            [System.Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr)
        }
    }
}

function Resolve-CredentialInputs {
    if (-not $script:PfxPassword)      { $script:PfxPassword      = $env:RELEASE_SIGN_PASSWORD }
    if (-not $script:CertThumbprint)   { $script:CertThumbprint   = $env:RELEASE_SIGN_THUMBPRINT }
    if (-not $script:ManifestPassword) { $script:ManifestPassword = $env:MANIFEST_SIGN_PASSWORD }
    if (-not $script:ManifestKeyPath)  { $script:ManifestKeyPath  = $env:MANIFEST_SIGN_KEY_PATH }

    $rootKeysDir = Join-Path (Split-Path -Parent $repoRoot) "RootKeys"

    if (-not $script:PfxPath) {
        $defaultPfx = Join-Path $rootKeysDir "MV-CodeSigner-02.pfx"
        $localPfx = Join-Path $repoRoot "code-miscellaneous\MV-CodeSigner-02.pfx"
        if (Test-Path -LiteralPath $defaultPfx -PathType Leaf) {
            $script:PfxPath = $defaultPfx
        } elseif (Test-Path -LiteralPath $localPfx -PathType Leaf) {
            $script:PfxPath = $localPfx
        }
    }
    if ((-not $script:PfxPath -or -not (Test-Path -LiteralPath $script:PfxPath -PathType Leaf)) -and $env:RELEASE_SIGN_PFX_B64) {
        $script:PfxPath = Join-Path $repoRoot "build\MV-CodeSigner-02.pfx"
        New-Item -ItemType Directory -Force -Path (Split-Path $script:PfxPath) | Out-Null
        [System.IO.File]::WriteAllBytes($script:PfxPath, [Convert]::FromBase64String($env:RELEASE_SIGN_PFX_B64))
        $script:tempSecrets += $script:PfxPath
    }

    if (-not $script:ManifestKeyPath) {
        $defaultKey = Join-Path $rootKeysDir "ManifestSigner-02.key"
        if (Test-Path -LiteralPath $defaultKey -PathType Leaf) {
            $script:ManifestKeyPath = $defaultKey
        }
    }
    if ((-not $script:ManifestKeyPath -or -not (Test-Path -LiteralPath $script:ManifestKeyPath -PathType Leaf)) -and $env:MANIFEST_SIGN_KEY_B64) {
        $script:ManifestKeyPath = Join-Path $repoRoot "build\ManifestSigner-02.key"
        New-Item -ItemType Directory -Force -Path (Split-Path $script:ManifestKeyPath) | Out-Null
        [System.IO.File]::WriteAllBytes($script:ManifestKeyPath, [Convert]::FromBase64String($env:MANIFEST_SIGN_KEY_B64))
        $script:tempSecrets += $script:ManifestKeyPath
    }
}

function Invoke-InteractiveSetup {
    Write-Host "No command-line parameters provided. Starting interactive mode."
    Write-Host ""
    Write-Host "Select application to build & release:"
    Write-Host "  1) Jantar (CAD / CAM / Engineering)"
    Write-Host "  2) Mantar (Mission Vishwakarma companion)"
    Write-Host "  0) Cancel"
    Write-Host ""

    $appChoice = ""
    while ($true) {
        $appChoice = (Read-Host "Enter application [1-2, default 1, or 0 to cancel]").Trim()
        if ($appChoice -eq "") { $appChoice = "1"; break }
        if ($appChoice -match '^[0-2]$') { break }
    }
    if ($appChoice -eq "0") { Write-Host "Cancelled."; exit 0 }
    $script:App = if ($appChoice -eq "2") { "Mantar" } else { "Jantar" }

    $cfgPreview = Get-AppConfig $script:App
    $compiledLVer = Get-CompiledLauncherVersion $cfgPreview.HeaderVersionMacro
    $recordedL = Get-RecordedLauncherMeta $script:App
    $recordedDesc = if ($recordedL) { "v$($recordedL.Version) ($($recordedL.FileName))" } else { "none published yet" }

    Write-Host ""
    Write-Host "Selected app: $($script:App)  (compiled launcher v$compiledLVer, recorded: $recordedDesc)"
    Write-Host "Select a release preset:"
    Write-Host "  1) Weekly Stable release             (Stable, Release, Publish, RequireSigned)"
    Write-Host "  2) Quarterly Offline Setup exe       (reuses published launcher from release page + latest DLL)"
    Write-Host "  3) Rare Launcher + Offline Installer (includes option 2; rebuilds & uploads launcher + setup + payload, updates launcher-release.json)"
    Write-Host "  4) BetaTest / Nightly payload        (BetaTest, Release, RequireSigned)"
    Write-Host "  5) OfflinePayload only               (stage $($cfgPreview.OfflineZipName) for Visual Studio)"
    Write-Host "  6) Custom"
    Write-Host "  0) Cancel"
    Write-Host ""

    $choice = ""
    while ($choice -notmatch '^[0-6]$') {
        $choice = (Read-Host "Enter choice [1-6, or 0 to cancel]").Trim()
    }
    if ($choice -eq "0") { Write-Host "Cancelled."; exit 0 }

    switch ($choice) {
        "1" {
            $script:Mode = "Package"
            $script:Channel = "Stable"
            $script:Configuration = "Release"
            $script:BuildLauncher = $false
            $script:BuildOfflineInstaller = $false
            $script:Publish = $true
            $script:RequireSigned = $true
        }
        "2" {
            $script:Mode = "Package"
            $script:Channel = "Stable"
            $script:Configuration = "Release"
            $script:BuildLauncher = $false
            $script:BuildOfflineInstaller = $true
            $script:Publish = $true
            $script:RequireSigned = $true
        }
        "3" {
            $script:Mode = "Package"
            $script:Channel = "Stable"
            $script:Configuration = "Release"
            $script:BuildLauncher = $true
            $script:BuildOfflineInstaller = $true
            $script:Publish = $true
            $script:RequireSigned = $true
            $script:LauncherVersion = $compiledLVer
            $defaultMin = if ($recordedL) { [Math]::Min($recordedL.MinLauncherVersion, $compiledLVer) } else { 1 }
            while ($true) {
                $script:MinLauncherVersion = Read-IntDefault "MinLauncherVersion required by payload (1-$compiledLVer)" $defaultMin
                if ($script:MinLauncherVersion -le $compiledLVer) { break }
                Write-Host "MinLauncherVersion ($($script:MinLauncherVersion)) cannot exceed compiled $($cfgPreview.HeaderVersionMacro) ($compiledLVer). Bump code-core\LauncherHostApi.h first to raise launcher version."
            }
        }
        "4" {
            $script:Mode = "Package"
            $script:Channel = "BetaTest"
            $script:Configuration = "Release"
            $script:BuildLauncher = $false
            $script:BuildOfflineInstaller = $false
            $script:RequireSigned = $true
            $script:Publish = Read-YesNo "Publish to GitHub 'nightly' prerelease?" $false
        }
        "5" {
            $script:Mode = "OfflinePayload"
            $script:Channel = "Stable"
            $cfgAns = (Read-Host "Configuration [Release/Debug] (default Release)").Trim()
            if ($cfgAns -match '^(?i)debug$') { $script:Configuration = "Debug" } else { $script:Configuration = "Release" }
            $script:BuildLauncher = $false
            $script:BuildOfflineInstaller = $false
            $script:Publish = $false
            $script:RequireSigned = $false
        }
        "6" {
            $modeAns = (Read-Host "Mode [Package/OfflinePayload] (default Package)").Trim()
            $script:Mode = if ($modeAns -match '^(?i)offlinepayload$') { "OfflinePayload" } else { "Package" }

            $chAns = (Read-Host "Channel [Stable/BetaTest] (default Stable)").Trim()
            $script:Channel = if ($chAns -match '^(?i)betatest$') { "BetaTest" } else { "Stable" }

            $cfgAns = (Read-Host "Configuration [Release/Debug] (default Release)").Trim()
            $script:Configuration = if ($cfgAns -match '^(?i)debug$') { "Debug" } else { "Release" }

            if ($script:Mode -eq "Package") {
                $script:BuildLauncher = Read-YesNo "Rebuild & publish $($cfgPreview.LauncherExeName) launcher (-BuildLauncher)?" $false
                $script:BuildOfflineInstaller = Read-YesNo "Build $($cfgPreview.SetupOutExeName) (-BuildOfflineInstaller)?" $false
                if ($script:BuildLauncher) {
                    $defaultMin = if ($recordedL) { [Math]::Min($recordedL.MinLauncherVersion, $compiledLVer) } else { 1 }
                    while ($true) {
                        $script:MinLauncherVersion = Read-IntDefault "MinLauncherVersion (1-$compiledLVer)" $defaultMin
                        if ($script:MinLauncherVersion -le $compiledLVer) { break }
                        Write-Host "MinLauncherVersion ($($script:MinLauncherVersion)) cannot exceed compiled $($cfgPreview.HeaderVersionMacro) ($compiledLVer). Bump code-core\LauncherHostApi.h first."
                    }
                }
                $script:RequireSigned = Read-YesNo "Require valid signatures (-RequireSigned)?" $true
                $script:Publish = Read-YesNo "Publish to GitHub Releases (-Publish)?" $false
            } else {
                $script:BuildLauncher = $false
                $script:BuildOfflineInstaller = $false
                $script:Publish = $false
                $script:RequireSigned = $false
            }
        }
    }

    Resolve-CredentialInputs

    if ($script:Mode -eq "Package") {
        if (-not $script:ManifestKeyPath -or -not (Test-Path -LiteralPath $script:ManifestKeyPath -PathType Leaf)) {
            $keyPrompt = Read-Host "Ed448 manifest key path (.key) [leave empty to skip]"
            if ($keyPrompt -and $keyPrompt.Trim() -ne "") {
                $script:ManifestKeyPath = $keyPrompt.Trim().Trim('"')
            }
        }
        if ($script:ManifestKeyPath -and (Test-Path -LiteralPath $script:ManifestKeyPath -PathType Leaf) -and -not $script:ManifestPassword) {
            $script:ManifestPassword = Read-SecretPlainText "Enter Ed448 manifest key password"
        }

        if ($script:Channel -eq "Stable") {
            if (-not $script:CertThumbprint -and (-not $script:PfxPath -or -not (Test-Path -LiteralPath $script:PfxPath -PathType Leaf))) {
                $authAns = (Read-Host "Authenticode source: [1] PFX file, [2] Cert thumbprint, [Enter] skip").Trim()
                if ($authAns -eq "1") {
                    $p = (Read-Host "PFX file path").Trim().Trim('"')
                    if ($p) { $script:PfxPath = $p }
                } elseif ($authAns -eq "2") {
                    $t = (Read-Host "Certificate SHA-1 thumbprint").Trim()
                    if ($t) { $script:CertThumbprint = $t }
                }
            }
            if (-not $script:CertThumbprint -and $script:PfxPath -and (Test-Path -LiteralPath $script:PfxPath -PathType Leaf) -and -not $script:PfxPassword) {
                $script:PfxPassword = Read-SecretPlainText "Enter Authenticode PFX password"
            }
        }
    }

    $authDesc = if ($script:Channel -ne "Stable") {
        "N/A (BetaTest is Ed448-only)"
    } elseif ($script:CertThumbprint) {
        "Cert thumbprint ($($script:CertThumbprint))"
    } elseif ($script:PfxPath -and (Test-Path $script:PfxPath)) {
        "PFX ($($script:PfxPath))" + $(if ($script:PfxPassword) { " [password set]" } else { " [NO password]" })
    } else {
        "Not configured"
    }
    $ed448Desc = if ($script:ManifestKeyPath -and (Test-Path $script:ManifestKeyPath)) {
        "$($script:ManifestKeyPath)" + $(if ($script:ManifestPassword) { " [password set]" } else { " [NO password]" })
    } else {
        "Not configured"
    }

    Write-Host ""
    Write-Host "--- Release Summary ---"
    Write-Host "  App                   : $($script:App)"
    Write-Host "  Mode                  : $($script:Mode)"
    Write-Host "  Channel               : $($script:Channel)"
    Write-Host "  Configuration         : $($script:Configuration)"
    Write-Host "  BuildLauncher         : $($script:BuildLauncher)"
    Write-Host "  BuildOfflineInstaller : $($script:BuildOfflineInstaller)"
    Write-Host "  RequireSigned         : $($script:RequireSigned)"
    Write-Host "  Publish               : $($script:Publish)"
    Write-Host "  Authenticode          : $authDesc"
    Write-Host "  Ed448 Manifest Key    : $ed448Desc"
    Write-Host "-----------------------"

    $equiv = "code-miscellaneous\GenerateRelease.ps1 -App $($script:App) -Mode $($script:Mode) -Channel $($script:Channel) -Configuration $($script:Configuration)"
    if ($script:BuildLauncher)          { $equiv += " -BuildLauncher" }
    if ($script:MinLauncherVersion -gt 1) { $equiv += " -MinLauncherVersion $($script:MinLauncherVersion)" }
    if ($script:BuildOfflineInstaller)  { $equiv += " -BuildOfflineInstaller" }
    if ($script:Publish)                { $equiv += " -Publish" }
    if ($script:RequireSigned)          { $equiv += " -RequireSigned" }
    Write-Host "Equivalent CLI: $equiv"
    Write-Host ""

    if (-not (Read-YesNo "Proceed with these settings?" $true)) {
        Write-Host "Cancelled."
        exit 0
    }
}

Show-Capabilities

if ($PSBoundParameters.Count -eq 0) {
    Invoke-InteractiveSetup
} else {
    Resolve-CredentialInputs
}

if ($IncludeLauncherUpdate) { $BuildLauncher = $true }

$appCfg = Get-AppConfig $App
$compiledLauncherVersion = Get-CompiledLauncherVersion $appCfg.HeaderVersionMacro
if ($LauncherVersion -le 0) {
    $LauncherVersion = $compiledLauncherVersion
} elseif ($BuildLauncher -and $LauncherVersion -ne $compiledLauncherVersion) {
    throw "Requested -LauncherVersion $LauncherVersion does not match $($appCfg.HeaderVersionMacro)=$compiledLauncherVersion in code-core\LauncherHostApi.h. Bump the header constant first so the binary and manifest agree."
}

$recordedLauncher = Get-RecordedLauncherMeta $App
if ($MinLauncherVersion -le 0) {
    $MinLauncherVersion = if ($recordedLauncher) { $recordedLauncher.MinLauncherVersion } else { 1 }
}
$effectiveMaxLauncherVersion = if ($BuildLauncher -or -not $recordedLauncher) { $LauncherVersion } else { $recordedLauncher.Version }
if ($MinLauncherVersion -gt $effectiveMaxLauncherVersion) {
    throw "MinLauncherVersion ($MinLauncherVersion) cannot exceed the active launcher version ($effectiveMaxLauncherVersion). Bump $($appCfg.HeaderVersionMacro) in code-core\LauncherHostApi.h and publish a new launcher with -BuildLauncher first."
}

$buildDir = Join-Path $repoRoot "build\$Configuration"
$releaseTag = if ($Channel -eq "BetaTest") { "nightly" } else { "stable" }
$downloadBase = "https://github.com/ramshankerji/Vishwakarma/releases/download/$releaseTag"

function Find-MSBuild {
    $cmd = Get-Command "msbuild" -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $candidates = @(
        "C:\ProgramFiles2\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe",
        "${env:ProgramFiles}\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe",
        "${env:ProgramFiles}\Microsoft Visual Studio\2022\Professional\MSBuild\Current\Bin\MSBuild.exe",
        "${env:ProgramFiles}\Microsoft Visual Studio\2022\Enterprise\MSBuild\Current\Bin\MSBuild.exe"
    )
    foreach ($c in $candidates) {
        if (Test-Path $c) { return $c }
    }
    throw "MSBuild.exe not found on PATH or standard Visual Studio locations."
}

function Find-SignTool {
    $kits = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
    $candidates = Get-ChildItem -Path $kits -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending |
        ForEach-Object { Join-Path $_.FullName "x64\signtool.exe" } |
        Where-Object { Test-Path $_ }
    if ($candidates) { return $candidates | Select-Object -First 1 }
    return $null
}

function Test-AuthenticodeCredentials {
    if ($CertThumbprint) {
        $thumb = $CertThumbprint.Replace(" ", "").ToUpperInvariant()
        $cert = Get-ChildItem Cert:\CurrentUser\My, Cert:\LocalMachine\My -ErrorAction SilentlyContinue |
            Where-Object { $_.Thumbprint -eq $thumb } | Select-Object -First 1
        if (-not $cert) {
            throw "Authenticode pre-flight failed: certificate thumbprint '$CertThumbprint' not found in CurrentUser\My or LocalMachine\My."
        }
        if (-not $cert.HasPrivateKey) {
            throw "Authenticode pre-flight failed: certificate '$CertThumbprint' has no private key."
        }
        if ($cert.NotAfter -lt (Get-Date)) {
            throw "Authenticode pre-flight failed: certificate '$CertThumbprint' expired on $($cert.NotAfter)."
        }
        Write-Host "Pre-flight OK: Authenticode cert '$($cert.Subject)' (expires $($cert.NotAfter.ToString('yyyy-MM-dd')))."
        return
    }

    if (-not (Test-Path -LiteralPath $PfxPath -PathType Leaf)) {
        throw "Authenticode pre-flight failed: PFX path '$PfxPath' does not exist or is not a file."
    }

    try {
        $bytes = [System.IO.File]::ReadAllBytes($PfxPath)
    } catch {
        throw "Authenticode pre-flight failed: cannot read PFX file '$PfxPath' ($($_.Exception.Message))."
    }

    $certObj = $null
    try {
        $certObj = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2(
            $bytes,
            $PfxPassword,
            [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::EphemeralKeySet
        )
    } catch [System.Security.Cryptography.CryptographicException] {
        throw "Authenticode pre-flight failed: could not open PFX '$PfxPath' ($($_.Exception.Message)). Verify the PFX password."
    }
    try {
        if (-not $certObj.HasPrivateKey) {
            throw "Authenticode pre-flight failed: PFX '$PfxPath' does not contain a private key."
        }
        if ($certObj.NotAfter -lt (Get-Date)) {
            throw "Authenticode pre-flight failed: PFX certificate expired on $($certObj.NotAfter)."
        }
        Write-Host "Pre-flight OK: Authenticode PFX '$($certObj.Subject)' (expires $($certObj.NotAfter.ToString('yyyy-MM-dd')))."
    } finally {
        if ($certObj) { $certObj.Dispose() }
    }
}

function Test-Ed448Credentials([string]$msbuild) {
    if (-not (Test-Path -LiteralPath $ManifestKeyPath -PathType Leaf)) {
        throw "Ed448 pre-flight failed: manifest key path '$ManifestKeyPath' does not exist or is not a file."
    }
    $probeDir = Join-Path $buildDir "_ed448_preflight"
    New-Item -ItemType Directory -Force -Path $probeDir | Out-Null
    $script:tempDirs += $probeDir
    $probeIn = Join-Path $probeDir "probe.txt"
    $probeSig = Join-Path $probeDir "probe.sig"
    [System.IO.File]::WriteAllText($probeIn, "preflight", (New-Object System.Text.UTF8Encoding $false))
    try {
        Invoke-Ed448Sign $msbuild $probeIn $probeSig
        Write-Host "Pre-flight OK: Ed448 manifest key and password verified."
    } catch {
        throw "Ed448 pre-flight failed: could not sign test payload with '$ManifestKeyPath' ($($_.Exception.Message))."
    } finally {
        Remove-Item -Recurse -Force $probeDir -ErrorAction SilentlyContinue
    }
}

function Invoke-AuthenticodeSign([string]$signtool, [string]$file) {
    $authArgs = if ($CertThumbprint) { @("/sha1", $CertThumbprint) } else { @("/f", $PfxPath, "/p", $PfxPassword) }
    & $signtool sign @authArgs /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 $file
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "Timestamped signing failed for $file, retrying without timestamp."
        & $signtool sign @authArgs /fd SHA256 $file
        if ($LASTEXITCODE -ne 0) { throw "signtool failed for $file" }
    }
    Write-Host "Authenticode-signed $file"
}

function Get-VersionInfo {
    Push-Location $repoRoot
    try {
        $version = 0
        $hash = "00000000"
        try {
            $version = [int](git rev-list --count HEAD 2>$null)
            $hash = (git rev-parse --short=8 HEAD 2>$null).Trim().ToLower()
        } catch {}
        if ($hash.Length -lt 8) { $hash = $hash.PadRight(8, '0') }
        $utcNow = [DateTime]::UtcNow
        $dateStamp = $utcNow.ToString("yyyyMMdd")
        $folderTag = "$dateStamp.$Channel.$hash"
        return [pscustomobject]@{
            Version         = $version
            Hash            = $hash
            UtcNow          = $utcNow
            Sequence        = $utcNow.ToString("yyyyMMdd-HHmmss") + "-" + $hash
            FolderTag       = $folderTag
            PayloadZipName  = "$($appCfg.PayloadPrefix)${folderTag}_win_x64.zip"
            SetupExeName    = $appCfg.SetupOutExeName
            LauncherExeName = "$($appCfg.LauncherPrefix)${LauncherVersion}_win_x64.exe"
        }
    }
    finally { Pop-Location }
}

function Copy-PayloadTree([string]$stageDir) {
    New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

    $coreDll = Join-Path $buildDir $appCfg.CoreDllName
    if (-not (Test-Path $coreDll)) { throw "Missing $coreDll (build $($appCfg.CoreProject) first)." }
    Copy-Item $coreDll (Join-Path $stageDir $appCfg.CoreDllName) -Force

    if ($appCfg.WorkerExeName) {
        $workerExe = Join-Path $buildDir $appCfg.WorkerExeName
        if (-not (Test-Path $workerExe)) { throw "Missing $workerExe (build $($appCfg.WorkerProject) first)." }
        Copy-Item $workerExe (Join-Path $stageDir $appCfg.WorkerExeName) -Force
    }

    if ($appCfg.HasExtensions) {
        foreach ($extName in @("Interoperability-DXF")) {
            $srcExt = Join-Path $buildDir "extensions\$extName"
            if (-not (Test-Path $srcExt)) { throw "Missing deployed extension folder $srcExt." }
            $dstExt = Join-Path $stageDir "extensions\$extName"
            New-Item -ItemType Directory -Force -Path $dstExt | Out-Null
            Get-ChildItem -Path $srcExt -File -Filter "*.py" | ForEach-Object {
                Copy-Item $_.FullName (Join-Path $dstExt $_.Name) -Force
            }
        }
    }

    $dstLic = Join-Path $stageDir "OpenSourceLicenses"
    New-Item -ItemType Directory -Force -Path $dstLic | Out-Null
    Copy-Item (Join-Path $repoRoot "OpenSourceLicenses\*") $dstLic -Recurse -Force
    Copy-Item (Join-Path $repoRoot "LICENSE.md") $dstLic -Force
    Copy-Item (Join-Path $repoRoot "Fonts\OFL.txt") $dstLic -Force
    Copy-Item (Join-Path $repoRoot "Fonts\NotoSans-README.txt") $dstLic -Force
}

function New-ZipFromDirectory([string]$sourceDir, [string]$zipPath) {
    if (Test-Path $zipPath) { Remove-Item -Force $zipPath }
    [System.IO.Compression.ZipFile]::CreateFromDirectory(
        $sourceDir, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $false)
}

function Write-ManifestV2Json(
    [object]$info,
    [long]$zipSize,
    [string]$zipSha256,
    [string]$coreDllSha256,
    [string]$workerExeSha256,
    [string]$outPath,
    [object]$launcherMeta = $null
) {
    $generatedAt = $info.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")
    $validUntil = $info.UtcNow.AddDays(30).ToString("yyyy-MM-ddTHH:mm:ssZ")
    $authRequired = if ($Channel -eq "Stable") { "true" } else { "false" }

    $launcherBlock = ""
    if ($launcherMeta -and $launcherMeta.Sha256 -and $launcherMeta.Size -gt 0) {
        $launcherBlock = @"
  "launcher": {
    "version": $($launcherMeta.Version),
    "fileName": "$($launcherMeta.FileName)",
    "url": "$($launcherMeta.Url)",
    "size": $($launcherMeta.Size),
    "sha256": "$($launcherMeta.Sha256)"
  },
"@
    }

    $manifest = @"
{
  "schemaVersion": 2,
  "appId": "MissionVishwakarma",
  "manifestSequence": "$($info.Sequence)",
  "generatedAt": "$generatedAt",
  "validUntil": "$validUntil",
  "signatureScheme": "Ed448",
  "signingKeyId": "ManifestSigner-02",
  "releases": [
    {
      "name": "$($appCfg.Name)",
      "channel": "$Channel",
      "platform": "windows",
      "osMinVersion": "10.0",
      "osMaxVersion": null,
      "instructionSet": "x64",
      "version": $($info.Version),
      "folderTag": "$($info.FolderTag)",
      "minUpdateFromVersion": 1,
      "minLauncherVersion": $MinLauncherVersion,
      "packageKind": "version-payload-zip",
      "fileName": "$($info.PayloadZipName)",
      "url": "$downloadBase/$($info.PayloadZipName)",
      "size": $zipSize,
      "sha256": "$zipSha256",
      "coreDllSha256": "$coreDllSha256",
      "workerExeSha256": "$workerExeSha256",
      "authenticodeRequired": $authRequired
    }
  ],
${launcherBlock}  "blockedVersions": [],
  "minimumAllowedVersion": 1
}
"@
    $manifestLf = $manifest.Replace("`r`n", "`n")
    if (-not $manifestLf.EndsWith("`n")) { $manifestLf += "`n" }
    [System.IO.File]::WriteAllText($outPath, $manifestLf, (New-Object System.Text.UTF8Encoding $false))
    Write-Host "Wrote $outPath"
}

function Invoke-Ed448Sign([string]$msbuild, [string]$manifestPath, [string]$sigPath) {
    $signToolExe = Join-Path $buildDir "ManifestSignTool.exe"
    if (-not (Test-Path $signToolExe)) {
        & $msbuild (Join-Path $repoRoot "code-core\ManifestSignTool.vcxproj") "/p:Configuration=$Configuration" "/p:Platform=x64" "/p:BuildProjectReferences=false" "/m"
        if ($LASTEXITCODE -ne 0) { throw "ManifestSignTool.vcxproj build failed." }
    }
    $env:VW_MANIFEST_PW = $ManifestPassword
    try {
        & $signToolExe sign --key $ManifestKeyPath --pass-env VW_MANIFEST_PW --in $manifestPath --out $sigPath
        if ($LASTEXITCODE -ne 0) { throw "ManifestSignTool Ed448 signing failed." }
    }
    finally { Remove-Item Env:VW_MANIFEST_PW -ErrorAction SilentlyContinue }

    if (-not (Test-Path $sigPath) -or (Get-Item $sigPath).Length -ne 114) {
        throw "Expected 114-byte Ed448 signature at $sigPath."
    }
    Write-Host "Wrote $sigPath (114 bytes)"
}

# Ensures $destLauncherExe contains the exact frozen signed launcher recorded in launcher-release.json.
# Reuses a local copy if its SHA-256 already matches; otherwise downloads it from the release page
# and verifies size + SHA-256 strictly before embedding into the offline installer.
function Resolve-PublishedLauncherForOfflineInstaller([object]$meta, [string]$destLauncherExe) {
    if (-not $meta) {
        throw "No published launcher is recorded for $App in code-miscellaneous\launcher-release.json. Run once with -BuildLauncher to build, sign, and publish $($appCfg.LauncherExeName) v$LauncherVersion first."
    }

    if ((Test-Path -LiteralPath $destLauncherExe -PathType Leaf) -and
        (Get-Item $destLauncherExe).Length -eq $meta.Size -and
        (Get-FileHash $destLauncherExe -Algorithm SHA256).Hash.ToLower() -eq $meta.Sha256) {
        Write-Host "Reusing verified frozen launcher already at $destLauncherExe (v$($meta.Version))"
        return
    }

    $cachedAsset = Join-Path $buildDir $meta.FileName
    if ((Test-Path -LiteralPath $cachedAsset -PathType Leaf) -and
        (Get-Item $cachedAsset).Length -eq $meta.Size -and
        (Get-FileHash $cachedAsset -Algorithm SHA256).Hash.ToLower() -eq $meta.Sha256) {
        Copy-Item $cachedAsset $destLauncherExe -Force
        Write-Host "Reusing verified frozen launcher from $cachedAsset (v$($meta.Version))"
        return
    }

    Write-Host "Downloading frozen published launcher $($meta.FileName) (v$($meta.Version)) from $($meta.Url)..."
    $tmpDownload = Join-Path $buildDir ($meta.FileName + ".download")
    if (Test-Path $tmpDownload) { Remove-Item -Force $tmpDownload }
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $meta.Url -OutFile $tmpDownload -UseBasicParsing
    } catch {
        throw "Failed downloading published launcher from $($meta.Url): $($_.Exception.Message). If this is the initial launcher release, pass -BuildLauncher."
    }

    $actualSize = (Get-Item $tmpDownload).Length
    $actualSha256 = (Get-FileHash $tmpDownload -Algorithm SHA256).Hash.ToLower()
    if ($actualSize -ne $meta.Size -or $actualSha256 -ne $meta.Sha256) {
        Remove-Item -Force $tmpDownload -ErrorAction SilentlyContinue
        throw "Downloaded $($meta.FileName) failed integrity check against launcher-release.json (expected size=$($meta.Size) sha256=$($meta.Sha256), got size=$actualSize sha256=$actualSha256)."
    }

    Move-Item -Force $tmpDownload $cachedAsset
    Copy-Item $cachedAsset $destLauncherExe -Force
    Write-Host "Verified downloaded frozen launcher v$($meta.Version) -> $destLauncherExe"
}

try {
    $info = Get-VersionInfo
    if ($info.Version -le 0) { $info.Version = 1 }

    # ------------------------------------------------------------------ Mode OfflinePayload
    # Used by JantarSetup.vcxproj / MantarSetup.vcxproj when building directly from Visual Studio.
    if ($Mode -eq "OfflinePayload") {
        New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
        $stageDir = Join-Path $buildDir "_offline_payload_stage_$($appCfg.Name)"
        if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
        $tempDirs += $stageDir

        Copy-PayloadTree $stageDir
        $coreDllSha256 = (Get-FileHash (Join-Path $stageDir $appCfg.CoreDllName) -Algorithm SHA256).Hash.ToLower()
        $workerExeSha256 = if ($appCfg.WorkerExeName) {
            (Get-FileHash (Join-Path $stageDir $appCfg.WorkerExeName) -Algorithm SHA256).Hash.ToLower()
        } else { "" }

        $tempZip = Join-Path $buildDir "_offline_payload_nosig_$($appCfg.Name).zip"
        New-ZipFromDirectory $stageDir $tempZip
        $zipSize = (Get-Item $tempZip).Length
        $zipSha256 = (Get-FileHash $tempZip -Algorithm SHA256).Hash.ToLower()
        Remove-Item -Force $tempZip -ErrorAction SilentlyContinue

        $manifestPath = Join-Path $stageDir $appCfg.ManifestName
        Write-ManifestV2Json $info $zipSize $zipSha256 $coreDllSha256 $workerExeSha256 $manifestPath $recordedLauncher

        $canSignManifest = [bool]($ManifestPassword -and $ManifestKeyPath -and (Test-Path -LiteralPath $ManifestKeyPath -PathType Leaf))
        if ($canSignManifest) {
            $msbuild = Find-MSBuild
            Invoke-Ed448Sign $msbuild $manifestPath "$manifestPath.sig"
        }

        $offlineZipPath = Join-Path $buildDir $appCfg.OfflineZipName
        New-ZipFromDirectory $stageDir $offlineZipPath
        Write-Host "Wrote $offlineZipPath (app=$($appCfg.Name), folderTag=$($info.FolderTag))"
        exit 0
    }

    # ------------------------------------------------------------------ Mode Package
    $msbuild = Find-MSBuild

    $wantAuthenticode = ($Channel -eq "Stable")
    $signtool = $null
    if ($wantAuthenticode) {
        $hasCreds = [bool]($CertThumbprint -or ($PfxPassword -and $PfxPath -and (Test-Path -LiteralPath $PfxPath -PathType Leaf)))
        if ($hasCreds) {
            $signtool = Find-SignTool
            if (-not $signtool) {
                if ($RequireSigned) { throw "signtool.exe not found under Windows Kits." }
                Write-Warning "signtool.exe not found; Stable binaries will be UNSIGNED."
            }
        } else {
            if ($RequireSigned) {
                throw "Stable release requires Authenticode credentials (-CertThumbprint or -PfxPath + -PfxPassword)."
            }
            Write-Warning "No Authenticode credentials provided; Stable binaries will be UNSIGNED."
        }
    }

    $canSignManifest = [bool]($ManifestPassword -and $ManifestKeyPath -and (Test-Path -LiteralPath $ManifestKeyPath -PathType Leaf))
    if ($RequireSigned -and -not $canSignManifest) {
        throw "No Ed448 manifest key/password (MANIFEST_SIGN_KEY_B64 + MANIFEST_SIGN_PASSWORD); required by -RequireSigned."
    }

    if ($signtool)        { Test-AuthenticodeCredentials }
    if ($canSignManifest) { Test-Ed448Credentials $msbuild }

    # 1. Build core DLL (JantarCore.dll or MantarCore.dll).
    $coreBuildArgs = @(
        (Join-Path $repoRoot $appCfg.CoreProject),
        "/p:Configuration=$Configuration", "/p:Platform=x64", "/m"
    )
    if (Test-Path (Join-Path $buildDir "External\VishwakarmaExternal.lib")) {
        $coreBuildArgs += "/p:BuildProjectReferences=false"
    }
    & $msbuild @coreBuildArgs
    if ($LASTEXITCODE -ne 0) { throw "$($appCfg.CoreProject) build failed." }

    $coreDll = Join-Path $buildDir $appCfg.CoreDllName
    if ($signtool) { Invoke-AuthenticodeSign $signtool $coreDll }

    # 2. Build extension worker if this app has one (JantarExtension.exe).
    if ($appCfg.WorkerProject) {
        & $msbuild (Join-Path $repoRoot $appCfg.WorkerProject) "/p:Configuration=$Configuration" "/p:Platform=x64" "/p:BuildProjectReferences=false" "/m"
        if ($LASTEXITCODE -ne 0) { throw "$($appCfg.WorkerProject) build failed." }
        $workerExe = Join-Path $buildDir $appCfg.WorkerExeName
        if ($signtool) { Invoke-AuthenticodeSign $signtool $workerExe }
    }

    # 3. Launcher handling:
    #    - If -BuildLauncher: rebuild, CA-sign, stage <App>_launcher_v<N>_win_x64.exe, and update launcher-release.json.
    #    - Otherwise: do NOT rebuild launcher! Always advertise recorded launcher-release.json metadata
    #      in the manifest, and if -BuildOfflineInstaller is set, download & verify that exact frozen
    #      launcher from the `stable` release page to embed into Setup.
    $launcherExe = Join-Path $buildDir $appCfg.LauncherExeName
    $launcherMeta = $recordedLauncher
    $launcherAssetPath = $null

    if ($BuildLauncher) {
        & $msbuild (Join-Path $repoRoot $appCfg.LauncherProject) "/p:Configuration=$Configuration" "/p:Platform=x64" "/p:BuildProjectReferences=false" "/m"
        if ($LASTEXITCODE -ne 0) { throw "$($appCfg.LauncherProject) build failed." }
        if ($signtool) { Invoke-AuthenticodeSign $signtool $launcherExe }

        $launcherAssetPath = Join-Path $buildDir $info.LauncherExeName
        Copy-Item $launcherExe $launcherAssetPath -Force
        $launcherMeta = [pscustomobject]@{
            Version            = $LauncherVersion
            MinLauncherVersion = $MinLauncherVersion
            FileName           = $info.LauncherExeName
            Url                = "$stableDownloadBase/$($info.LauncherExeName)"
            Size               = (Get-Item $launcherAssetPath).Length
            Sha256             = (Get-FileHash $launcherAssetPath -Algorithm SHA256).Hash.ToLower()
        }
        if ($Channel -eq "Stable" -and $Configuration -eq "Release" -and -not $Publish) {
            Write-Host "NOTE: -Publish not set; leaving code-miscellaneous\launcher-release.json unchanged until this launcher is uploaded to 'stable'."
        }
    } elseif ($BuildOfflineInstaller) {
        Resolve-PublishedLauncherForOfflineInstaller $recordedLauncher $launcherExe
    }

    # 4. Stage version folder contents and create the online payload zip.
    $stageDir = Join-Path $buildDir "_payload_stage_$($appCfg.Name)_$($info.FolderTag)"
    if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
    $tempDirs += $stageDir
    Copy-PayloadTree $stageDir

    $coreDllSha256 = (Get-FileHash (Join-Path $stageDir $appCfg.CoreDllName) -Algorithm SHA256).Hash.ToLower()
    $workerExeSha256 = if ($appCfg.WorkerExeName) {
        (Get-FileHash (Join-Path $stageDir $appCfg.WorkerExeName) -Algorithm SHA256).Hash.ToLower()
    } else { "" }

    $payloadZipPath = Join-Path $buildDir $info.PayloadZipName
    New-ZipFromDirectory $stageDir $payloadZipPath
    $zipSize = (Get-Item $payloadZipPath).Length
    $zipSha256 = (Get-FileHash $payloadZipPath -Algorithm SHA256).Hash.ToLower()
    Write-Host "Wrote $payloadZipPath ($zipSize bytes)"

    # 5. Write v2 manifest JSON (with persistent launcher block from launcher-release.json) + Ed448 .sig.
    $manifestPath = Join-Path $buildDir $appCfg.ManifestName
    $sigPath = "$manifestPath.sig"
    Write-ManifestV2Json $info $zipSize $zipSha256 $coreDllSha256 $workerExeSha256 $manifestPath $launcherMeta

    if ($canSignManifest) {
        Invoke-Ed448Sign $msbuild $manifestPath $sigPath
    } else {
        Write-Warning "No Ed448 manifest key/password; .sig skipped."
    }

    # 6. Optionally build quarterly full-fat offline installer embedding the frozen launcher
    #    + signed offline payload zip.
    $setupExePath = $null
    if ($BuildOfflineInstaller) {
        if (-not (Test-Path $launcherExe)) { throw "Missing $launcherExe for -BuildOfflineInstaller." }
        Copy-Item $manifestPath (Join-Path $stageDir $appCfg.ManifestName) -Force
        if (Test-Path $sigPath) {
            Copy-Item $sigPath (Join-Path $stageDir "$($appCfg.ManifestName).sig") -Force
        }
        $offlineZipPath = Join-Path $buildDir $appCfg.OfflineZipName
        New-ZipFromDirectory $stageDir $offlineZipPath
        Write-Host "Wrote $offlineZipPath"

        & $msbuild (Join-Path $repoRoot $appCfg.SetupProject) `
            "/p:Configuration=$Configuration" "/p:Platform=x64" `
            "/p:BuildProjectReferences=false" "/p:SkipOfflinePayloadGen=true" "/m"
        if ($LASTEXITCODE -ne 0) { throw "$($appCfg.SetupProject) build failed." }

        $setupExePath = Join-Path $buildDir $info.SetupExeName
        Copy-Item (Join-Path $buildDir $appCfg.SetupBuildExeName) $setupExePath -Force
        if ($signtool) { Invoke-AuthenticodeSign $signtool $setupExePath }
        Write-Host "Wrote $setupExePath"
    }

    # 7. Optionally publish to GitHub Releases (`stable` or `nightly`) in safe upload order:
    #    binaries/zips first -> .sig -> manifest .json last, then prune old payload zips > 3 for THIS app only.
    $launcherJsonUpdated = $false
    if ($Publish) {
        if (-not (Test-Path $sigPath)) { throw "Refusing to publish without 114-byte Ed448 .sig." }

        $savedEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        gh auth status *> $null
        $ghAuthed = ($LASTEXITCODE -eq 0)
        $ErrorActionPreference = $savedEap
        if (-not $ghAuthed) {
            throw "GitHub CLI (gh) is not authenticated. Run 'gh auth login' to publish (signed artifacts remain in $buildDir)."
        }

        # Upload in two strict phases because `gh release upload` uploads multiple files in parallel:
        #   Phase 1: heavy binaries/zips first (wait until 100% live on GitHub).
        #   Phase 2: tiny .sig + manifest .json AFTER binaries are live (so clients never see a
        #            manifest pointing at a not-yet-uploaded .zip / .exe).
        #   Phase 3: prune older payload zips (> 3) LAST.
        $binaryAssets = @($payloadZipPath)
        if ($launcherAssetPath -and (Test-Path $launcherAssetPath)) { $binaryAssets += $launcherAssetPath }
        if ($setupExePath -and (Test-Path $setupExePath))           { $binaryAssets += $setupExePath }
        $manifestAssets = @($sigPath, $manifestPath)

        $releaseTitle = if ($Channel -eq "BetaTest") { "Nightly BetaTest" } else { "Stable Release" }
        $releaseNotes = "Latest $Channel builds for Jantar and Mantar by Mission Vishwakarma (last updated: $($appCfg.Name) $($info.FolderTag), v$($info.Version))." + @'

### Pre-Alpha Notice & Caveats
- **Early Pre-Alpha Software:** Provided as-is under GNU AGPLv3+ for evaluation and feedback.
- **Corresponding Source & Licenses:** Full source code (including all git submodules and build scripts, covering GNU AGPLv3+ and third-party components such as wolfSSL under GNU GPLv3) is available at https://github.com/ramshankerji/Vishwakarma (`git clone --recursive https://github.com/ramshankerji/Vishwakarma.git` and check out the commit hash in the release filename). Full license texts are in `LICENSE.md` and `OpenSourceLicenses/` inside each release package and the repository.
- **Do NOT open untrusted `.dxf` or `.bha` files:** `JantarExtension.exe` does not yet have Windows AppContainer + Job Object OS sandboxing, and native file parsers are not yet fuzz-tested.
- **Steel Profile Catalog — DRAFT / UNVERIFIED — NOT FOR PRODUCTION DESIGN:** Dimensions in `Catalog/profiles_hot_*.csv` (`Line Member`) have not yet been proof-checked against IS/EN/AISC standards.
- **Windows SmartScreen:** Until commercial/MSIX code signing is in place, Windows SmartScreen will show an *"Unknown publisher"* warning. Click **More Info -> Run Anyway** (see https://mv.ramshanker.in/start/installation/).
'@

        $savedEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        gh release view $releaseTag *> $null
        $releaseExists = ($LASTEXITCODE -eq 0)
        $ErrorActionPreference = $savedEap

        $releaseNotesFile = Join-Path $buildDir "release_notes_$releaseTag.md"
        [System.IO.File]::WriteAllText($releaseNotesFile, $releaseNotes, (New-Object System.Text.UTF8Encoding $false))
        try {
            if ($releaseExists) {
                git push origin "HEAD:refs/tags/$releaseTag" --force
                if ($LASTEXITCODE -ne 0) { throw "Failed updating git tag $releaseTag." }
                gh release upload $releaseTag @binaryAssets --clobber
                if ($LASTEXITCODE -ne 0) { throw "Failed uploading binary/payload assets to $releaseTag." }
                gh release upload $releaseTag @manifestAssets --clobber
                if ($LASTEXITCODE -ne 0) { throw "Failed uploading manifest/signature to $releaseTag." }
                $editArgs = @("release", "edit", $releaseTag, "--title", $releaseTitle, "--notes-file", $releaseNotesFile)
                if ($Channel -eq "BetaTest") { $editArgs += "--prerelease" }
                gh @editArgs
                if ($LASTEXITCODE -ne 0) { throw "Failed updating release metadata for $releaseTag." }
            } else {
                $createArgs = @("release", "create", $releaseTag) + $binaryAssets + @(
                    "--title", $releaseTitle, "--notes-file", $releaseNotesFile
                )
                if ($Channel -eq "BetaTest") { $createArgs += "--prerelease" }
                gh @createArgs
                if ($LASTEXITCODE -ne 0) { throw "Failed creating GitHub Release $releaseTag." }
                gh release upload $releaseTag @manifestAssets --clobber
                if ($LASTEXITCODE -ne 0) { throw "Failed uploading manifest/signature to $releaseTag." }
            }
        } finally {
            Remove-Item $releaseNotesFile -Force -ErrorAction SilentlyContinue
        }

        if ($BuildLauncher -and $Channel -eq "Stable" -and $Configuration -eq "Release") {
            Save-RecordedLauncherMeta $App $launcherMeta
            $launcherJsonUpdated = $true
        }

        # Prune older versioned payload zips for THIS app only (never touches the other app or launchers).
        $zipPattern = "$($appCfg.PayloadPrefix)*.zip"
        $existingAssets = (gh release view $releaseTag --json assets | ConvertFrom-Json).assets |
            Where-Object { $_.name -like $zipPattern } |
            Sort-Object createdAt -Descending
        $toDelete = $existingAssets | Select-Object -Skip 3
        foreach ($old in $toDelete) {
            Write-Host "Pruning old release asset $($old.name) from $releaseTag"
            gh release delete-asset $releaseTag $old.name --yes
        }
    }

    Write-Host "Release packaging complete: app=$($appCfg.Name), channel=$Channel, folderTag=$($info.FolderTag), version=$($info.Version)"

    if ($launcherJsonUpdated) {
        $otherApp = if ($appCfg.Name -eq "Jantar") { "Mantar" } else { "Jantar" }
        Write-Host ""
        Write-Host "================================================================"
        Write-Host "  ACTION REQUIRED: Commit updated launcher-release.json"
        Write-Host "================================================================"
        Write-Host "  $($appCfg.Name) launcher v$LauncherVersion has been uploaded and recorded in:"
        Write-Host "    code-miscellaneous/launcher-release.json"
        Write-Host "  Future Stable and BetaTest manifests need this committed file."
        Write-Host "  (If you are also updating $otherApp, run option 3 for $otherApp"
        Write-Host "   first, then commit once for both.)"
        Write-Host ""
        Write-Host "  git add code-miscellaneous/launcher-release.json"
        Write-Host "  git commit -m `"Update launcher-release.json ($($appCfg.Name) v$LauncherVersion)`""
        Write-Host "  git push"
        Write-Host "================================================================"
        Write-Host ""
    }
}
finally {
    foreach ($d in $tempDirs) {
        if (Test-Path $d) { Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue }
    }
    foreach ($tmp in $tempSecrets) {
        if (Test-Path $tmp) { Remove-Item -Force $tmp -ErrorAction SilentlyContinue }
    }
}
