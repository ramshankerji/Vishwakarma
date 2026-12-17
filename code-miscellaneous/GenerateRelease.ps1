# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
# Release packaging of Vishwakarma (v2 Chrome-style launcher + flat version folders).
# Design: website/content/software/release.md
#
# Common commands:
#   # Weekly Tuesday Stable release (local, CA Authenticode + Ed448 + publish to `stable`):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -Channel Stable -Publish -RequireSigned
#
#   # Quarterly refresh (also rebuilds & publishes Vishwakarma_UserSetup_win10_win11_x64.exe):
#   powershell -NoProfile -ExecutionPolicy Bypass -File code-miscellaneous\GenerateRelease.ps1 `
#       -Channel Stable -BuildOfflineInstaller -Publish -RequireSigned
#
#   # Rare launcher update (also rebuilds, signs, and advertises Vishwakarma.exe in manifest):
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
$buildDir = Join-Path $repoRoot "build\$Configuration"
$releaseTag = if ($Channel -eq "BetaTest") { "nightly" } else { "stable" }
$downloadBase = "https://github.com/ramshankerji/Vishwakarma/releases/download/$releaseTag"

if (-not $PfxPassword)      { $PfxPassword      = $env:RELEASE_SIGN_PASSWORD }
if (-not $CertThumbprint)   { $CertThumbprint   = $env:RELEASE_SIGN_THUMBPRINT }
if (-not $ManifestPassword) { $ManifestPassword = $env:MANIFEST_SIGN_PASSWORD }
if (-not $ManifestKeyPath)  { $ManifestKeyPath  = $env:MANIFEST_SIGN_KEY_PATH }

$tempSecrets = @()
$tempDirs = @()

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
            PayloadZipName  = "Vishwakarma_payload_${folderTag}_win_x64.zip"
            SetupExeName    = "Vishwakarma_UserSetup_win10_win11_x64.exe"
            LauncherExeName = "Vishwakarma_launcher_v${LauncherVersion}_win_x64.exe"
        }
    }
    finally { Pop-Location }
}

function Copy-PayloadTree([string]$stageDir) {
    New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

    $coreDll = Join-Path $buildDir "VishwakarmaCore.dll"
    $workerExe = Join-Path $buildDir "VishwakarmaExtension.exe"
    if (-not (Test-Path $coreDll))   { throw "Missing $coreDll (build Vishwakarma.vcxproj first)." }
    if (-not (Test-Path $workerExe)) { throw "Missing $workerExe (build VishwakarmaExtension.vcxproj first)." }

    Copy-Item $coreDll   (Join-Path $stageDir "VishwakarmaCore.dll") -Force
    Copy-Item $workerExe (Join-Path $stageDir "VishwakarmaExtension.exe") -Force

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
      "name": "Vishwakarma",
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
    # Used by VishwakarmaSetup.vcxproj when building the installer directly from Visual Studio.
    if ($Mode -eq "OfflinePayload") {
        New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
        $stageDir = Join-Path $buildDir "_offline_payload_stage"
        if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
        $tempDirs += $stageDir

        Copy-PayloadTree $stageDir
        $coreDllSha256   = (Get-FileHash (Join-Path $stageDir "VishwakarmaCore.dll") -Algorithm SHA256).Hash.ToLower()
        $workerExeSha256 = (Get-FileHash (Join-Path $stageDir "VishwakarmaExtension.exe") -Algorithm SHA256).Hash.ToLower()

        # Build an initial zip without manifest to compute payload hash/size, then embed manifest (+ .sig if available).
        $tempZip = Join-Path $buildDir "_offline_payload_nosig.zip"
        New-ZipFromDirectory $stageDir $tempZip
        $zipSize = (Get-Item $tempZip).Length
        $zipSha256 = (Get-FileHash $tempZip -Algorithm SHA256).Hash.ToLower()
        Remove-Item -Force $tempZip -ErrorAction SilentlyContinue

        $manifestPath = Join-Path $stageDir "Vishwakarma_release_details.json"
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

    $canSignManifest = [bool]($ManifestPassword -and $ManifestKeyPath -and (Test-Path $ManifestKeyPath))
    if ($RequireSigned -and -not $canSignManifest) {
        throw "No Ed448 manifest key/password (MANIFEST_SIGN_KEY_B64 + MANIFEST_SIGN_PASSWORD); required by -RequireSigned."
    }

    # 1. Build VishwakarmaCore.dll (and deploy extensions via post-build event).
    $coreBuildArgs = @(
        (Join-Path $repoRoot "code-core\Vishwakarma.vcxproj"),
        "/p:Configuration=$Configuration", "/p:Platform=x64", "/m"
    )
    if (Test-Path (Join-Path $buildDir "External\VishwakarmaExternal.lib")) {
        $coreBuildArgs += "/p:BuildProjectReferences=false"
    }
    & $msbuild @coreBuildArgs
    if ($LASTEXITCODE -ne 0) { throw "Vishwakarma.vcxproj (VishwakarmaCore.dll) build failed." }

    $coreDll = Join-Path $buildDir "VishwakarmaCore.dll"
    if ($signtool) { Invoke-AuthenticodeSign $signtool $coreDll }

    # 2. Build VishwakarmaExtension.exe (embedded-CPython worker).
    & $msbuild (Join-Path $repoRoot "code-core\VishwakarmaExtension.vcxproj") "/p:Configuration=$Configuration" "/p:Platform=x64" "/p:BuildProjectReferences=false" "/m"
    if ($LASTEXITCODE -ne 0) { throw "VishwakarmaExtension.vcxproj build failed." }

    $workerExe = Join-Path $buildDir "VishwakarmaExtension.exe"
    if ($signtool) { Invoke-AuthenticodeSign $signtool $workerExe }

    # 3. Optionally build & sign frozen launcher Vishwakarma.exe (rarely updated; also needed
    #    for the quarterly offline installer if not already present in build\<Config>\).
    $launcherExe = Join-Path $buildDir "Vishwakarma.exe"
    $launcherMeta = $null
    $launcherAssetPath = $null
    if ($BuildLauncher -or $IncludeLauncherUpdate -or ($BuildOfflineInstaller -and -not (Test-Path $launcherExe))) {
        & $msbuild (Join-Path $repoRoot "code-core\VishwakarmaLauncher.vcxproj") "/p:Configuration=$Configuration" "/p:Platform=x64" "/p:BuildProjectReferences=false" "/m"
        if ($LASTEXITCODE -ne 0) { throw "VishwakarmaLauncher.vcxproj build failed." }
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

    $coreDllSha256   = (Get-FileHash (Join-Path $stageDir "VishwakarmaCore.dll") -Algorithm SHA256).Hash.ToLower()
    $workerExeSha256 = (Get-FileHash (Join-Path $stageDir "VishwakarmaExtension.exe") -Algorithm SHA256).Hash.ToLower()

    $payloadZipPath = Join-Path $buildDir $info.PayloadZipName
    New-ZipFromDirectory $stageDir $payloadZipPath
    $zipSize = (Get-Item $payloadZipPath).Length
    $zipSha256 = (Get-FileHash $payloadZipPath -Algorithm SHA256).Hash.ToLower()
    Write-Host "Wrote $payloadZipPath ($zipSize bytes)"

    # 5. Write v2 manifest JSON + Ed448 114-byte .sig (ManifestSignTool.exe).
    $manifestPath = Join-Path $buildDir "Vishwakarma_release_details.json"
    $sigPath = "$manifestPath.sig"
    Write-ManifestV2Json $info $zipSize $zipSha256 $coreDllSha256 $workerExeSha256 $manifestPath $launcherMeta

    if ($canSignManifest) {
        Invoke-Ed448Sign $msbuild $manifestPath $sigPath
    } else {
        Write-Warning "No Ed448 manifest key/password; .sig skipped."
    }

    # 6. Optionally build quarterly full-fat offline installer embedding frozen Vishwakarma.exe
    #    + OfflinePayload.zip (payload files + signed manifest + .sig).
    $setupExePath = $null
    if ($BuildOfflineInstaller) {
        if (-not (Test-Path $launcherExe)) { throw "Missing $launcherExe for -BuildOfflineInstaller." }
        Copy-Item $manifestPath (Join-Path $stageDir "Vishwakarma_release_details.json") -Force
        if (Test-Path $sigPath) {
            Copy-Item $sigPath (Join-Path $stageDir "Vishwakarma_release_details.json.sig") -Force
        }
        $offlineZipPath = Join-Path $buildDir "OfflinePayload.zip"
        New-ZipFromDirectory $stageDir $offlineZipPath
        Write-Host "Wrote $offlineZipPath"

        & $msbuild (Join-Path $repoRoot "code-core\VishwakarmaSetup.vcxproj") `
            "/p:Configuration=$Configuration" "/p:Platform=x64" `
            "/p:BuildProjectReferences=false" "/p:SkipOfflinePayloadGen=true" "/m"
        if ($LASTEXITCODE -ne 0) { throw "VishwakarmaSetup.vcxproj build failed." }

        $setupExePath = Join-Path $buildDir $info.SetupExeName
        Copy-Item (Join-Path $buildDir "VishwakarmaSetup.exe") $setupExePath -Force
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

        gh release view $releaseTag *> $null
        if ($LASTEXITCODE -eq 0) {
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
            Where-Object { $_.name -like "Vishwakarma_payload_*.zip" } |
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
