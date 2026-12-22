# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
# Release packaging of Jantar by Mission Vishwakarma (v2 Chrome-style launcher + flat version folders).
# Design: website/content/software/release.md
#
# Common commands:
#   # Weekly Tuesday Stable release (local, CA Authenticode + Ed448 + publish to `stable`):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -Channel Stable -Publish -RequireSigned
#
#   # Quarterly refresh (also rebuilds & publishes Jantar_UserSetup_win10_win11_x64.exe):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -Channel Stable -BuildOfflineInstaller -Publish -RequireSigned
#
#   # Rare launcher update (also rebuilds, signs, and advertises Jantar.exe in manifest):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -Channel Stable -BuildLauncher -IncludeLauncherUpdate -BuildOfflineInstaller -Publish -RequireSigned
#
#   # Per-commit BetaTest release (CI, Ed448-only, no CA Authenticode):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -Channel BetaTest -Configuration Release -RequireSigned
#
# Credentials (NEVER committed to git):
#   Authenticode (Stable only):
#     -PfxPath / RELEASE_SIGN_PFX_B64 + -PfxPassword / RELEASE_SIGN_PASSWORD
#     OR hardware token / cert store: -CertThumbprint / RELEASE_SIGN_THUMBPRINT
#   Ed448 manifest .sig (Stable and BetaTest):
#     -ManifestKeyPath / MANIFEST_SIGN_KEY_PATH / MANIFEST_SIGN_KEY_B64
#     + -ManifestPassword / MANIFEST_SIGN_PASSWORD

param(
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

    [int]$LauncherVersion = 1,
    [int]$MinLauncherVersion = 1,

    [switch]$BuildLauncher,
    [switch]$IncludeLauncherUpdate,
    [switch]$BuildOfflineInstaller,
    [switch]$Publish,
    [switch]$RequireSigned
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression.FileSystem

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$tempSecrets = @()
$tempDirs = @()

function Show-Capabilities {
    Write-Host ""
    Write-Host "================================================================"
    Write-Host "  Jantar Release Tool  (Mission Vishwakarma)"
    Write-Host "================================================================"
    Write-Host "Capabilities:"
    Write-Host "  - Modes    : Package (full release) | OfflinePayload (VS stage)"
    Write-Host "  - Channels : Stable (Authenticode + Ed448 -> 'stable')"
    Write-Host "               BetaTest (Ed448-only -> 'nightly' prerelease)"
    Write-Host "  - Builds   : JantarCore.dll, JantarExtension.exe, optional"
    Write-Host "               Jantar.exe launcher & JantarSetup.exe installer"
    Write-Host "  - Outputs  : Jantar_payload_<tag>_win_x64.zip,"
    Write-Host "               Jantar_release_details.json (.sig),"
    Write-Host "               optional Jantar_UserSetup_win10_win11_x64.exe"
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
    Write-Host "Select a release preset:"
    Write-Host "  1) Weekly Stable release        (Stable, Release, Publish, RequireSigned)"
    Write-Host "  2) Quarterly Stable + Setup exe (Stable, Release, BuildOfflineInstaller, Publish, RequireSigned)"
    Write-Host "  3) Rare Launcher Update + Setup (Stable, Release, BuildLauncher, IncludeLauncherUpdate, Setup, Publish)"
    Write-Host "  4) BetaTest / Nightly payload   (BetaTest, Release, RequireSigned)"
    Write-Host "  5) OfflinePayload only          (stage OfflinePayload.zip for Visual Studio)"
    Write-Host "  6) Custom"
    Write-Host "  0) Cancel"
    Write-Host ""

    $choice = ""
    while ($choice -notmatch '^[0-6]$') {
        $choice = (Read-Host "Enter choice [1-6, or 0 to cancel]").Trim()
    }
    if ($choice -eq "0") {
        Write-Host "Cancelled."
        exit 0
    }

    switch ($choice) {
        "1" {
            $script:Mode = "Package"
            $script:Channel = "Stable"
            $script:Configuration = "Release"
            $script:BuildLauncher = $false
            $script:IncludeLauncherUpdate = $false
            $script:BuildOfflineInstaller = $false
            $script:Publish = $true
            $script:RequireSigned = $true
        }
        "2" {
            $script:Mode = "Package"
            $script:Channel = "Stable"
            $script:Configuration = "Release"
            $script:BuildLauncher = $false
            $script:IncludeLauncherUpdate = $false
            $script:BuildOfflineInstaller = $true
            $script:Publish = $true
            $script:RequireSigned = $true
        }
        "3" {
            $script:Mode = "Package"
            $script:Channel = "Stable"
            $script:Configuration = "Release"
            $script:BuildLauncher = $true
            $script:IncludeLauncherUpdate = $true
            $script:BuildOfflineInstaller = $true
            $script:Publish = $true
            $script:RequireSigned = $true
            $script:LauncherVersion = Read-IntDefault "New LauncherVersion" $script:LauncherVersion
            $script:MinLauncherVersion = Read-IntDefault "MinLauncherVersion required by payload" $script:MinLauncherVersion
        }
        "4" {
            $script:Mode = "Package"
            $script:Channel = "BetaTest"
            $script:Configuration = "Release"
            $script:BuildLauncher = $false
            $script:IncludeLauncherUpdate = $false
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
            $script:IncludeLauncherUpdate = $false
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
                $script:BuildLauncher = Read-YesNo "Rebuild Jantar.exe launcher?" $false
                $script:IncludeLauncherUpdate = Read-YesNo "Advertise launcher update in manifest (-IncludeLauncherUpdate)?" $false
                $script:BuildOfflineInstaller = Read-YesNo "Build Jantar_UserSetup_win10_win11_x64.exe (-BuildOfflineInstaller)?" $false
                if ($script:IncludeLauncherUpdate) {
                    $script:LauncherVersion = Read-IntDefault "LauncherVersion" $script:LauncherVersion
                }
                $script:MinLauncherVersion = Read-IntDefault "MinLauncherVersion" $script:MinLauncherVersion
                $script:RequireSigned = Read-YesNo "Require valid signatures (-RequireSigned)?" $true
                $script:Publish = Read-YesNo "Publish to GitHub Releases (-Publish)?" $false
            } else {
                $script:BuildLauncher = $false
                $script:IncludeLauncherUpdate = $false
                $script:BuildOfflineInstaller = $false
                $script:Publish = $false
                $script:RequireSigned = $false
            }
        }
    }

    # Resolve env vars / auto-detected files first, then prompt securely only for missing items.
    Resolve-CredentialInputs

    if ($script:Mode -eq "Package") {
        # Ed448 manifest signing (Stable & BetaTest).
        if (-not $script:ManifestKeyPath -or -not (Test-Path -LiteralPath $script:ManifestKeyPath -PathType Leaf)) {
            $keyPrompt = Read-Host "Ed448 manifest key path (.key) [leave empty to skip]"
            if ($keyPrompt -and $keyPrompt.Trim() -ne "") {
                $script:ManifestKeyPath = $keyPrompt.Trim().Trim('"')
            }
        }
        if ($script:ManifestKeyPath -and (Test-Path -LiteralPath $script:ManifestKeyPath -PathType Leaf) -and -not $script:ManifestPassword) {
            $script:ManifestPassword = Read-SecretPlainText "Enter Ed448 manifest key password"
        }

        # Authenticode signing (Stable only).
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

    # Summary & confirmation (never prints passwords).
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
    Write-Host "  Mode                  : $($script:Mode)"
    Write-Host "  Channel               : $($script:Channel)"
    Write-Host "  Configuration         : $($script:Configuration)"
    Write-Host "  BuildLauncher         : $($script:BuildLauncher)"
    Write-Host "  IncludeLauncherUpdate : $($script:IncludeLauncherUpdate)"
    Write-Host "  BuildOfflineInstaller : $($script:BuildOfflineInstaller)"
    Write-Host "  LauncherVersion       : $($script:LauncherVersion) (min: $($script:MinLauncherVersion))"
    Write-Host "  RequireSigned         : $($script:RequireSigned)"
    Write-Host "  Publish               : $($script:Publish)"
    Write-Host "  Authenticode          : $authDesc"
    Write-Host "  Ed448 Manifest Key    : $ed448Desc"
    Write-Host "-----------------------"

    $equiv = "code-miscellaneous\GenerateRelease.ps1 -Mode $($script:Mode) -Channel $($script:Channel) -Configuration $($script:Configuration)"
    if ($script:BuildLauncher)         { $equiv += " -BuildLauncher" }
    if ($script:IncludeLauncherUpdate) { $equiv += " -IncludeLauncherUpdate -LauncherVersion $($script:LauncherVersion)" }
    if ($script:MinLauncherVersion -gt 1) { $equiv += " -MinLauncherVersion $($script:MinLauncherVersion)" }
    if ($script:BuildOfflineInstaller) { $equiv += " -BuildOfflineInstaller" }
    if ($script:Publish)               { $equiv += " -Publish" }
    if ($script:RequireSigned)         { $equiv += " -RequireSigned" }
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

    # Verify the PFX file is readable and the password unlocks its private key BEFORE building.
    try {
        $bytes = [System.IO.File]::ReadAllBytes($PfxPath)
    } catch {
        throw "Authenticode pre-flight failed: cannot read PFX file '$PfxPath' ($($_.Exception.Message)). Check file permissions / antivirus."
    }

    $certObj = $null
    try {
        $certObj = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2(
            $bytes,
            $PfxPassword,
            [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::EphemeralKeySet
        )
    } catch [System.Security.Cryptography.CryptographicException] {
        throw "Authenticode pre-flight failed: could not open PFX '$PfxPath' ($($_.Exception.Message)). Verify the PFX password and file integrity."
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
        throw "Ed448 pre-flight failed: could not sign test payload with '$ManifestKeyPath' ($($_.Exception.Message)). Check the key file and password."
    } finally {
        Remove-Item -Recurse -Force $probeDir -ErrorAction SilentlyContinue
    }
}

function Invoke-AuthenticodeSign([string]$signtool, [string]$file) {
    $authArgs = @()
    if ($CertThumbprint) {
        $authArgs = @("/sha1", $CertThumbprint)
    } else {
        $authArgs = @("/f", $PfxPath, "/p", $PfxPassword)
    }
    & $signtool sign @authArgs /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 $file
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "Timestamped signing failed for $file, retrying without timestamp."
        & $signtool sign @authArgs /fd SHA256 $file
        if ($LASTEXITCODE -ne 0) {
            throw "signtool failed for $file (hint: 0x80070005 / Store IsDiskFile() means access denied reading the PFX or writing the target binary — check permissions, lock, or antivirus)."
        }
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
            PayloadZipName  = "Jantar_payload_${folderTag}_win_x64.zip"
            SetupExeName    = "Jantar_UserSetup_win10_win11_x64.exe"
            LauncherExeName = "Jantar_launcher_v${LauncherVersion}_win_x64.exe"
        }
    }
    finally { Pop-Location }
}

function Copy-PayloadTree([string]$stageDir) {
    New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

    $coreDll = Join-Path $buildDir "JantarCore.dll"
    $workerExe = Join-Path $buildDir "JantarExtension.exe"
    if (-not (Test-Path $coreDll))   { throw "Missing $coreDll (build Jantar.vcxproj first)." }
    if (-not (Test-Path $workerExe)) { throw "Missing $workerExe (build JantarExtension.vcxproj first)." }

    Copy-Item $coreDll   (Join-Path $stageDir "JantarCore.dll") -Force
    Copy-Item $workerExe (Join-Path $stageDir "JantarExtension.exe") -Force

    foreach ($extName in @("Interoperability-STD", "Interoperability-DXF")) {
        $srcExt = Join-Path $buildDir "extensions\$extName"
        if (-not (Test-Path $srcExt)) { throw "Missing deployed extension folder $srcExt." }
        $dstExt = Join-Path $stageDir "extensions\$extName"
        New-Item -ItemType Directory -Force -Path $dstExt | Out-Null
        Get-ChildItem -Path $srcExt -File -Filter "*.py" | ForEach-Object {
            Copy-Item $_.FullName (Join-Path $dstExt $_.Name) -Force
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
    if ($launcherMeta) {
        $launcherBlock = @"
  "launcher": {
    "version": $($launcherMeta.Version),
    "fileName": "$($launcherMeta.FileName)",
    "url": "$downloadBase/$($launcherMeta.FileName)",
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
      "name": "Jantar",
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
    # Normalize to LF + UTF-8 without BOM so Ed448 signatures are deterministic.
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

try {
    $info = Get-VersionInfo
    if ($info.Version -le 0) { $info.Version = 1 }

    # ------------------------------------------------------------------ Mode OfflinePayload
    # Used by JantarSetup.vcxproj when building the installer directly from Visual Studio.
    if ($Mode -eq "OfflinePayload") {
        New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
        $stageDir = Join-Path $buildDir "_offline_payload_stage"
        if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
        $tempDirs += $stageDir

        Copy-PayloadTree $stageDir
        $coreDllSha256   = (Get-FileHash (Join-Path $stageDir "JantarCore.dll") -Algorithm SHA256).Hash.ToLower()
        $workerExeSha256 = (Get-FileHash (Join-Path $stageDir "JantarExtension.exe") -Algorithm SHA256).Hash.ToLower()

        # Build an initial zip without manifest to compute payload hash/size, then embed manifest (+ .sig if available).
        $tempZip = Join-Path $buildDir "_offline_payload_nosig.zip"
        New-ZipFromDirectory $stageDir $tempZip
        $zipSize = (Get-Item $tempZip).Length
        $zipSha256 = (Get-FileHash $tempZip -Algorithm SHA256).Hash.ToLower()
        Remove-Item -Force $tempZip -ErrorAction SilentlyContinue

        $manifestPath = Join-Path $stageDir "Jantar_release_details.json"
        Write-ManifestV2Json $info $zipSize $zipSha256 $coreDllSha256 $workerExeSha256 $manifestPath

        $canSignManifest = [bool]($ManifestPassword -and $ManifestKeyPath -and (Test-Path $ManifestKeyPath))
        if ($canSignManifest) {
            $msbuild = Find-MSBuild
            Invoke-Ed448Sign $msbuild $manifestPath "$manifestPath.sig"
        }

        $offlineZipPath = Join-Path $buildDir "OfflinePayload.zip"
        New-ZipFromDirectory $stageDir $offlineZipPath
        Write-Host "Wrote $offlineZipPath (folderTag $($info.FolderTag))"
        exit 0
    }

    # ------------------------------------------------------------------ Mode Package
    $msbuild = Find-MSBuild

    # BetaTest channel is intentionally Ed448-only (no CA Authenticode signing).
    $wantAuthenticode = ($Channel -eq "Stable")
    $signtool = $null
    if ($wantAuthenticode) {
        $hasCreds = [bool]($CertThumbprint -or ($PfxPassword -and $PfxPath -and (Test-Path $PfxPath)))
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

    # Pre-flight credential verification BEFORE running slow builds (fails fast in seconds).
    if ($signtool) {
        Test-AuthenticodeCredentials
    }
    if ($canSignManifest) {
        Test-Ed448Credentials $msbuild
    }

    # 1. Build JantarCore.dll (and deploy extensions via post-build event).
    $coreBuildArgs = @(
        (Join-Path $repoRoot "code-core\Jantar.vcxproj"),
        "/p:Configuration=$Configuration", "/p:Platform=x64", "/m"
    )
    if (Test-Path (Join-Path $buildDir "External\VishwakarmaExternal.lib")) {
        $coreBuildArgs += "/p:BuildProjectReferences=false"
    }
    & $msbuild @coreBuildArgs
    if ($LASTEXITCODE -ne 0) { throw "Jantar.vcxproj (JantarCore.dll) build failed." }

    $coreDll = Join-Path $buildDir "JantarCore.dll"
    if ($signtool) { Invoke-AuthenticodeSign $signtool $coreDll }

    # 2. Build JantarExtension.exe (embedded-CPython worker).
    & $msbuild (Join-Path $repoRoot "code-core\JantarExtension.vcxproj") "/p:Configuration=$Configuration" "/p:Platform=x64" "/p:BuildProjectReferences=false" "/m"
    if ($LASTEXITCODE -ne 0) { throw "JantarExtension.vcxproj build failed." }

    $workerExe = Join-Path $buildDir "JantarExtension.exe"
    if ($signtool) { Invoke-AuthenticodeSign $signtool $workerExe }

    # 3. Optionally build & sign frozen launcher Jantar.exe (rarely updated; also needed
    #    for the quarterly offline installer if not already present in build\<Config>\).
    $launcherExe = Join-Path $buildDir "Jantar.exe"
    $launcherMeta = $null
    $launcherAssetPath = $null
    if ($BuildLauncher -or $IncludeLauncherUpdate -or ($BuildOfflineInstaller -and -not (Test-Path $launcherExe))) {
        & $msbuild (Join-Path $repoRoot "code-core\JantarLauncher.vcxproj") "/p:Configuration=$Configuration" "/p:Platform=x64" "/p:BuildProjectReferences=false" "/m"
        if ($LASTEXITCODE -ne 0) { throw "JantarLauncher.vcxproj build failed." }
        if ($signtool) { Invoke-AuthenticodeSign $signtool $launcherExe }
    }
    if ($IncludeLauncherUpdate) {
        if (-not (Test-Path $launcherExe)) { throw "Missing $launcherExe for -IncludeLauncherUpdate." }
        $launcherAssetPath = Join-Path $buildDir $info.LauncherExeName
        Copy-Item $launcherExe $launcherAssetPath -Force
        $launcherMeta = [pscustomobject]@{
            Version  = $LauncherVersion
            FileName = $info.LauncherExeName
            Size     = (Get-Item $launcherAssetPath).Length
            Sha256   = (Get-FileHash $launcherAssetPath -Algorithm SHA256).Hash.ToLower()
        }
    }

    # 4. Stage version folder contents and create the online payload zip (versioned filename).
    $stageDir = Join-Path $buildDir "_payload_stage_$($info.FolderTag)"
    if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
    $tempDirs += $stageDir
    Copy-PayloadTree $stageDir

    $coreDllSha256   = (Get-FileHash (Join-Path $stageDir "JantarCore.dll") -Algorithm SHA256).Hash.ToLower()
    $workerExeSha256 = (Get-FileHash (Join-Path $stageDir "JantarExtension.exe") -Algorithm SHA256).Hash.ToLower()

    $payloadZipPath = Join-Path $buildDir $info.PayloadZipName
    New-ZipFromDirectory $stageDir $payloadZipPath
    $zipSize = (Get-Item $payloadZipPath).Length
    $zipSha256 = (Get-FileHash $payloadZipPath -Algorithm SHA256).Hash.ToLower()
    Write-Host "Wrote $payloadZipPath ($zipSize bytes)"

    # 5. Write v2 manifest JSON + Ed448 114-byte .sig (ManifestSignTool.exe).
    $manifestPath = Join-Path $buildDir "Jantar_release_details.json"
    $sigPath = "$manifestPath.sig"
    Write-ManifestV2Json $info $zipSize $zipSha256 $coreDllSha256 $workerExeSha256 $manifestPath $launcherMeta

    if ($canSignManifest) {
        Invoke-Ed448Sign $msbuild $manifestPath $sigPath
    } else {
        Write-Warning "No Ed448 manifest key/password; .sig skipped."
    }

    # 6. Optionally build quarterly full-fat offline installer embedding frozen Jantar.exe
    #    + OfflinePayload.zip (payload files + signed manifest + .sig).
    $setupExePath = $null
    if ($BuildOfflineInstaller) {
        if (-not (Test-Path $launcherExe)) { throw "Missing $launcherExe for -BuildOfflineInstaller." }
        Copy-Item $manifestPath (Join-Path $stageDir "Jantar_release_details.json") -Force
        if (Test-Path $sigPath) {
            Copy-Item $sigPath (Join-Path $stageDir "Jantar_release_details.json.sig") -Force
        }
        $offlineZipPath = Join-Path $buildDir "OfflinePayload.zip"
        New-ZipFromDirectory $stageDir $offlineZipPath
        Write-Host "Wrote $offlineZipPath"

        & $msbuild (Join-Path $repoRoot "code-core\JantarSetup.vcxproj") `
            "/p:Configuration=$Configuration" "/p:Platform=x64" `
            "/p:BuildProjectReferences=false" "/p:SkipOfflinePayloadGen=true" "/m"
        if ($LASTEXITCODE -ne 0) { throw "JantarSetup.vcxproj build failed." }

        $setupExePath = Join-Path $buildDir $info.SetupExeName
        Copy-Item (Join-Path $buildDir "JantarSetup.exe") $setupExePath -Force
        if ($signtool) { Invoke-AuthenticodeSign $signtool $setupExePath }
        Write-Host "Wrote $setupExePath"
    }

    # 7. Optionally publish to GitHub Releases (`stable` or `nightly`) in safe upload order:
    #    binaries/zips first -> .sig -> manifest .json last, then prune old payload zips > 3.
    if ($Publish) {
        if (-not (Test-Path $sigPath)) { throw "Refusing to publish without 114-byte Ed448 .sig." }

        $assets = @($payloadZipPath)
        if ($launcherAssetPath -and (Test-Path $launcherAssetPath)) { $assets += $launcherAssetPath }
        if ($setupExePath -and (Test-Path $setupExePath))           { $assets += $setupExePath }
        $assets += @($sigPath, $manifestPath)

        $releaseTitle = if ($Channel -eq "BetaTest") { "Nightly BetaTest" } else { "Stable Release" }
        $releaseNotes = if ($Channel -eq "BetaTest") {
            "Latest BetaTest build ($($info.FolderTag), v$($info.Version))."
        } else {
            "Latest Stable release ($($info.FolderTag), v$($info.Version))."
        }

        # "release not found" is written to stderr, which Windows PowerShell 5.1 turns into a
        # terminating NativeCommandError under $ErrorActionPreference = "Stop" even with *> $null.
        $savedEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        gh release view $releaseTag *> $null
        $releaseExists = ($LASTEXITCODE -eq 0)
        $ErrorActionPreference = $savedEap

        if ($releaseExists) {
            git push origin "HEAD:refs/tags/$releaseTag" --force
            if ($LASTEXITCODE -ne 0) { throw "Failed updating git tag $releaseTag." }
            gh release upload $releaseTag @assets --clobber
            if ($LASTEXITCODE -ne 0) { throw "Failed uploading assets to $releaseTag." }
            $editArgs = @("release", "edit", $releaseTag, "--title", $releaseTitle, "--notes", $releaseNotes)
            if ($Channel -eq "BetaTest") { $editArgs += "--prerelease" }
            gh @editArgs
            if ($LASTEXITCODE -ne 0) { throw "Failed updating release metadata for $releaseTag." }
        } else {
            $createArgs = @("release", "create", $releaseTag) + $assets + @(
                "--title", $releaseTitle, "--notes", $releaseNotes
            )
            if ($Channel -eq "BetaTest") { $createArgs += "--prerelease" }
            gh @createArgs
            if ($LASTEXITCODE -ne 0) { throw "Failed creating GitHub Release $releaseTag." }
        }

        # Prune older versioned payload zips on the release, keeping the latest 3 so in-flight
        # downloads never hit a 404.
        $existingAssets = (gh release view $releaseTag --json assets | ConvertFrom-Json).assets |
            Where-Object { $_.name -like "Jantar_payload_*.zip" } |
            Sort-Object createdAt -Descending
        $toDelete = $existingAssets | Select-Object -Skip 3
        foreach ($old in $toDelete) {
            Write-Host "Pruning old release asset $($old.name) from $releaseTag"
            gh release delete-asset $releaseTag $old.name --yes
        }
    }

    Write-Host "Release packaging complete: channel=$Channel, folderTag=$($info.FolderTag), version=$($info.Version)"
}
finally {
    foreach ($d in $tempDirs) {
        if (Test-Path $d) { Remove-Item -Recurse -Force $d -ErrorAction SilentlyContinue }
    }
    foreach ($tmp in $tempSecrets) {
        if (Test-Path $tmp) { Remove-Item -Force $tmp -ErrorAction SilentlyContinue }
    }
}
