# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
# Release packaging of Vishwakarma. Design: website/content/software/release.md
#
# Mode EmbeddedJson : writes build\<Configuration>\EmbeddedReleaseDetails.json and
#                     build\<Configuration>\OpenSourceLicenses.zip which get embedded into
#                     VishwakarmaSetup.exe as resources. Runs as the pre-build event of
#                     VishwakarmaSetup.vcxproj.
# Mode Package      : full release pipeline (default configuration Release):
#                     1. msbuild Vishwakarma.vcxproj
#                     2. Authenticode-sign Vishwakarma.exe        (MV-CodeSigner-02.pfx)
#                     3. generate EmbeddedReleaseDetails.json
#                     4. msbuild VishwakarmaSetup.vcxproj
#                     5. Authenticode-sign + rename the setup exe (stable name)
#                     6. write Vishwakarma_release_details.json + Ed448 .sig into build\<Config>\
#                        via native ManifestSignTool.exe (wolfSSL, zero Perl/OpenSSL CLI).
#
# Credentials (kept separate and NEVER committed to git):
#   Authenticode: -PfxPath / RELEASE_SIGN_PFX_B64 + -PfxPassword / RELEASE_SIGN_PASSWORD
#   Ed448 .sig  : -ManifestKeyPath / MANIFEST_SIGN_KEY_B64 + -ManifestPassword / MANIFEST_SIGN_PASSWORD

param(
    [ValidateSet("EmbeddedJson", "Package")]
    [string]$Mode = "Package",

    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",

    [string]$PfxPath = "",
    [string]$PfxPassword = "",

    [string]$ManifestKeyPath = "",
    [string]$ManifestPassword = "",

    [switch]$RequireSigned
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$buildDir = Join-Path $repoRoot "build\$Configuration"
$downloadBase = "https://github.com/ramshankerji/Vishwakarma/releases/download/nightly"

if (-not $PfxPassword)      { $PfxPassword      = $env:RELEASE_SIGN_PASSWORD }
if (-not $ManifestPassword) { $ManifestPassword = $env:MANIFEST_SIGN_PASSWORD }
if (-not $ManifestKeyPath)  { $ManifestKeyPath  = $env:MANIFEST_SIGN_KEY_PATH }

$tempSecrets = @()

# .gitignore excludes *.pfx and *.key. Locally pass paths outside the repo (or place gitignored
# files under code-miscellaneous\); on CI they arrive via base64 secrets into build\.
if (-not $PfxPath) {
    $localPfx = Join-Path $repoRoot "code-miscellaneous\MV-CodeSigner-02.pfx"
    if (Test-Path $localPfx) { $PfxPath = $localPfx }
}
if ((-not $PfxPath -or -not (Test-Path $PfxPath)) -and $env:RELEASE_SIGN_PFX_B64) {
    $PfxPath = Join-Path $repoRoot "build\MV-CodeSigner-02.pfx"
    New-Item -ItemType Directory -Force -Path (Split-Path $PfxPath) | Out-Null
    [System.IO.File]::WriteAllBytes($PfxPath, [Convert]::FromBase64String($env:RELEASE_SIGN_PFX_B64))
    $tempSecrets += $PfxPath
}

if ((-not $ManifestKeyPath -or -not (Test-Path $ManifestKeyPath)) -and $env:MANIFEST_SIGN_KEY_B64) {
    $ManifestKeyPath = Join-Path $repoRoot "build\ManifestSigner-02.key"
    New-Item -ItemType Directory -Force -Path (Split-Path $ManifestKeyPath) | Out-Null
    [System.IO.File]::WriteAllBytes($ManifestKeyPath, [Convert]::FromBase64String($env:MANIFEST_SIGN_KEY_B64))
    $tempSecrets += $ManifestKeyPath
}

# ------------------------------------------------------------------ Shared values
function Get-VersionInfo {
    Push-Location $repoRoot
    try {
        $version = 0
        $hash = "00000000"
        try {
            $version = [int](git rev-list --count HEAD 2>$null)
            $hash = (git rev-parse --short=8 HEAD 2>$null).Trim()
        } catch {}
        $utcNow = [DateTime]::UtcNow
        return [pscustomobject]@{
            Version   = $version
            Hash      = $hash
            UtcNow    = $utcNow
            Sequence  = $utcNow.ToString("yyyyMMdd-HHmmss") + "-" + $hash
            FileName  = "Vishwakarma_UserSetup_win10_win11_x64.exe"
        }
    }
    finally { Pop-Location }
}

# The json embedded inside the setup exe. validUntil: 1 year is acceptable for the embedded
# installer manifest (release.md).
function Write-EmbeddedJson([object]$info) {
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    $generatedAt = $info.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")
    $validUntil = $info.UtcNow.AddYears(1).ToString("yyyy-MM-ddTHH:mm:ssZ")
    $json = @"
{
  "schemaVersion": 1,
  "appId": "MissionVishwakarma",
  "manifestSequence": "$($info.Sequence)",
  "generatedAt": "$generatedAt",
  "validUntil": "$validUntil",
  "name": "Vishwakarma",
  "channel": "stable",
  "platform": "windows",
  "osMinVersion": "10.0",
  "instructionSet": "x64",
  "version": $($info.Version),
  "fileName": "$($info.FileName)"
}
"@
    $path = Join-Path $buildDir "EmbeddedReleaseDetails.json"
    [System.IO.File]::WriteAllText($path, $json, (New-Object System.Text.UTF8Encoding $false))
    Write-Host "Wrote $path (version $($info.Version))"
}

# Third-party license texts (OpenSourceLicenses folder + LICENSE.md + Fonts SIL OFL notices),
# embedded into the setup exe as one zip and extracted beside Vishwakarma.exe at install time.
function Write-LicensesZip {
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    $zipPath = Join-Path $buildDir "OpenSourceLicenses.zip"
    Compress-Archive -Path `
        (Join-Path $repoRoot "OpenSourceLicenses\*"), `
        (Join-Path $repoRoot "LICENSE.md"), `
        (Join-Path $repoRoot "Fonts\OFL.txt"), `
        (Join-Path $repoRoot "Fonts\NotoSans-README.txt") `
        -DestinationPath $zipPath -Force
    Write-Host "Wrote $zipPath"
}

$info = Get-VersionInfo

if ($Mode -eq "EmbeddedJson") {
    Write-EmbeddedJson $info
    Write-LicensesZip
    exit 0
}

# ------------------------------------------------------------------ Mode Package
function Find-SignTool {
    $kits = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
    $candidates = Get-ChildItem -Path $kits -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending |
        ForEach-Object { Join-Path $_.FullName "x64\signtool.exe" } |
        Where-Object { Test-Path $_ }
    if ($candidates) { return $candidates | Select-Object -First 1 }
    return $null
}

function Invoke-Sign([string]$signtool, [string]$file) {
    # Timestamping keeps signatures valid past certificate expiry; retry without it when the
    # timestamp server is unreachable.
    & $signtool sign /f $PfxPath /p $PfxPassword /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 $file
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "Timestamped signing failed for $file, retrying without timestamp."
        & $signtool sign /f $PfxPath /p $PfxPassword /fd SHA256 $file
        if ($LASTEXITCODE -ne 0) { throw "signtool failed for $file" }
    }
    Write-Host "Signed $file"
}

try {
    if ($info.Version -le 0) { throw "Could not determine version from git (git rev-list --count HEAD)." }

    $signtool = $null
    if ($PfxPassword -and (-not $PfxPath -or -not (Test-Path $PfxPath))) {
        if ($RequireSigned) { throw "MV-CodeSigner-02.pfx not found (-PfxPath or RELEASE_SIGN_PFX_B64)." }
        Write-Warning "MV-CodeSigner-02.pfx not found (-PfxPath or RELEASE_SIGN_PFX_B64); exes will be UNSIGNED."
    } elseif ($PfxPassword) {
        $signtool = Find-SignTool
        if (-not $signtool) {
            if ($RequireSigned) { throw "signtool.exe not found under Windows Kits." }
            Write-Warning "signtool.exe not found under Windows Kits; exes will be UNSIGNED."
        }
    } else {
        if ($RequireSigned) { throw "No Authenticode password (RELEASE_SIGN_PASSWORD / -PfxPassword)." }
        Write-Warning "No Authenticode password (RELEASE_SIGN_PASSWORD / -PfxPassword); exes will be UNSIGNED."
    }

    $canSignManifest = [bool]($ManifestPassword -and $ManifestKeyPath -and (Test-Path $ManifestKeyPath))
    if ($RequireSigned -and -not $canSignManifest) {
        throw "No Ed448 manifest key/password (MANIFEST_SIGN_KEY_B64 + MANIFEST_SIGN_PASSWORD); required by -RequireSigned."
    }

    # 1. Build the application first, so the setup exe embeds the final (signed) binary.
    # When VishwakarmaExternal.lib already exists (local incremental build, or restored from
    # the CI cache), BuildProjectReferences=false keeps MSBuild out of VishwakarmaExternal
    # entirely - otherwise its BuildWolfSSL timestamp check rebuilds wolfSSL on CI, where
    # freshly checked-out submodule sources are always newer than the cached libraries.
    $appBuildArgs = @((Join-Path $repoRoot "code-core\Vishwakarma.vcxproj"), "/p:Configuration=$Configuration", "/p:Platform=x64", "/m")
    if (Test-Path (Join-Path $buildDir "External\VishwakarmaExternal.lib")) {
        $appBuildArgs += "/p:BuildProjectReferences=false"
    }
    msbuild @appBuildArgs
    if ($LASTEXITCODE -ne 0) { throw "Vishwakarma.vcxproj build failed." }

    $appExe = Join-Path $buildDir "Vishwakarma.exe"
    if ($PfxPassword -and $signtool) { Invoke-Sign $signtool $appExe }

    # 1b. Extension worker (embedded CPython; its static python313.lib comes from
    # BuildCPython.ps1, invoked automatically by the project when missing). Signed and then
    # embedded into the setup exe alongside the application.
    msbuild (Join-Path $repoRoot "code-core\VishwakarmaExtension.vcxproj") /p:Configuration=$Configuration /p:Platform=x64 /m
    if ($LASTEXITCODE -ne 0) { throw "VishwakarmaExtension.vcxproj build failed." }

    $workerExe = Join-Path $buildDir "VishwakarmaExtension.exe"
    if ($PfxPassword -and $signtool) { Invoke-Sign $signtool $workerExe }

    # 2. Setup exe: embeds the app exe + json written above. BuildProjectReferences=false, else
    # the app project relinks (its pre-build events always regenerate protobuf sources) and the
    # Authenticode signature applied in step 1 is lost.
    Write-EmbeddedJson $info
    Write-LicensesZip
    msbuild (Join-Path $repoRoot "code-core\VishwakarmaSetup.vcxproj") /p:Configuration=$Configuration /p:Platform=x64 /p:BuildProjectReferences=false /m
    if ($LASTEXITCODE -ne 0) { throw "VishwakarmaSetup.vcxproj build failed." }

    $setupExe = Join-Path $buildDir $info.FileName
    Copy-Item (Join-Path $buildDir "VishwakarmaSetup.exe") $setupExe -Force
    if ($PfxPassword -and $signtool) { Invoke-Sign $signtool $setupExe }

    # 3. Server manifest: 30 days validity maximum (release.md).
    $sha256 = (Get-FileHash $setupExe -Algorithm SHA256).Hash.ToLower()
    $size = (Get-Item $setupExe).Length
    $generatedAt = $info.UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")
    $validUntil = $info.UtcNow.AddDays(30).ToString("yyyy-MM-ddTHH:mm:ssZ")
    $manifest = @"
{
  "schemaVersion": 1,
  "appId": "MissionVishwakarma",
  "manifestSequence": "$($info.Sequence)",
  "generatedAt": "$generatedAt",
  "validUntil": "$validUntil",
  "signatureScheme": "Ed448",
  "signingKeyId": "ManifestSigner-02",
  "releases": [
    {
      "name": "Vishwakarma",
      "channel": "stable",
      "platform": "windows",
      "osMinVersion": "10.0",
      "osMaxVersion": null,
      "instructionSet": "x64",
      "version": $($info.Version),
      "minUpdateFromVersion": 1,
      "packageKind": "full-user-setup-exe",
      "fileName": "$($info.FileName)",
      "url": "$downloadBase/$($info.FileName)",
      "size": $size,
      "sha256": "$sha256",
      "authenticodeRequired": false
    }
  ],
  "blockedVersions": [],
  "minimumAllowedVersion": 1
}
"@
    $manifestPath = Join-Path $buildDir "Vishwakarma_release_details.json"
    [System.IO.File]::WriteAllText($manifestPath, $manifest, (New-Object System.Text.UTF8Encoding $false))
    Write-Host "Wrote $manifestPath"

    # 4. Ed448 signature over the manifest bytes (raw 114-byte .sig) via native ManifestSignTool.exe.
    if ($canSignManifest) {
        msbuild (Join-Path $repoRoot "code-core\ManifestSignTool.vcxproj") /p:Configuration=$Configuration /p:Platform=x64 /m
        if ($LASTEXITCODE -ne 0) { throw "ManifestSignTool.vcxproj build failed." }

        $signToolExe = Join-Path $buildDir "ManifestSignTool.exe"
        $sigPath = "$manifestPath.sig"
        $env:VW_MANIFEST_PW = $ManifestPassword
        try {
            & $signToolExe sign --key $ManifestKeyPath --pass-env VW_MANIFEST_PW --in $manifestPath --out $sigPath
            if ($LASTEXITCODE -ne 0) { throw "ManifestSignTool Ed448 signing failed." }
        }
        finally { Remove-Item Env:VW_MANIFEST_PW -ErrorAction SilentlyContinue }
        if (-not (Test-Path $sigPath) -or (Get-Item $sigPath).Length -ne 114) {
            throw "Expected 114-byte Ed448 signature at $sigPath."
        }
        Write-Host "Wrote $sigPath"
    } else {
        Write-Warning "No Ed448 manifest key/password (MANIFEST_SIGN_KEY_B64 + MANIFEST_SIGN_PASSWORD); .sig skipped."
    }

    Write-Host "Release packaging complete: version $($info.Version), $($info.FileName)"
}
finally {
    foreach ($tmp in $tempSecrets) {
        if (Test-Path $tmp) { Remove-Item -Force $tmp -ErrorAction SilentlyContinue }
    }
}
