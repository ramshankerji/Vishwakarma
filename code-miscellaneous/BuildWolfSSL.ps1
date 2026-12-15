# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds the static wolfSSL library (wolfssl.lib) and generated wolfssl\options.h consumed
# by VishwakarmaExternal, Vishwakarma, VishwakarmaSetup, and ManifestSignTool.
# Uses CMake + MSVC only (zero Perl dependency). Mirrors BuildProtobuf.ps1.
#
# Products land under <BuildDir>:
#   <BuildDir>\<Configuration>\wolfssl.lib
#   <BuildDir>\wolfssl\options.h
#
# Skipped when wolfssl.lib + options.h already exist; pass -Force to rebuild.

param(
    [Parameter(Mandatory = $true)]
    [string]$SourceDir,

    [Parameter(Mandatory = $true)]
    [string]$BuildDir,

    [Parameter(Mandatory = $true)]
    [ValidateSet("Debug", "Release")]
    [string]$Configuration,

    [ValidateSet("x64")]
    [string]$Platform = "x64",

    [switch]$Force
)

$ErrorActionPreference = "Stop"

$sourcePath = (Resolve-Path -LiteralPath $SourceDir).Path
$buildPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir)

if (!(Test-Path -LiteralPath (Join-Path $sourcePath "CMakeLists.txt"))) {
    throw "wolfSSL CMakeLists.txt was not found under '$sourcePath'."
}

$outputDir = Join-Path $buildPath $Configuration
$libPath = Join-Path $outputDir "wolfssl.lib"
$optionsHeader = Join-Path $buildPath "wolfssl\options.h"

if (!$Force -and (Test-Path -LiteralPath $libPath) -and (Test-Path -LiteralPath $optionsHeader)) {
    Write-Host "wolfSSL $Configuration already present at $outputDir (use -Force to rebuild)."
    exit 0
}

# ------------------------------------------------------------------ Tool discovery
function Resolve-CMake {
    $cmd = Get-Command cmake.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vsRoot = & $vswhere -latest -products * -prerelease -property installationPath | Select-Object -First 1
        if ($vsRoot) {
            $cmakeExe = Join-Path $vsRoot "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
            if (Test-Path $cmakeExe) { return $cmakeExe }
        }
    }
    throw "cmake not found (neither on PATH nor in the Visual Studio install)."
}

$cmake = Resolve-CMake

# Explicitly pass -G + CMAKE_GENERATOR_INSTANCE from vswhere when available so CMake finds
# non-default Visual Studio install paths (and never falls back to NMake Makefiles).
$generatorArgs = @()
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    $vsRoot = (& $vswhere -latest -products * -prerelease -property installationPath 2>$null | Select-Object -First 1)
    $vsVer  = (& $vswhere -latest -products * -prerelease -property installationVersion 2>$null | Select-Object -First 1)
    if ($vsRoot -and $vsVer) {
        $major = ($vsVer -split '\.')[0]
        $vsGen = switch ($major) {
            "18" { "Visual Studio 18 2026" }
            "17" { "Visual Studio 17 2022" }
            "16" { "Visual Studio 16 2019" }
            default { $null }
        }
        if ($vsGen) {
            $vsRootFwd = $vsRoot.Replace('\', '/')
            $generatorArgs = @("-G", $vsGen, "-DCMAKE_GENERATOR_INSTANCE=$vsRootFwd,version=$vsVer")
        }
    }
}

# /MTd for Debug, /MT for Release - keeps the static runtime identical to
# VishwakarmaExternal and the app across the link.
$runtime = if ($Configuration -eq "Debug") { "MultiThreadedDebug" } else { "MultiThreaded" }

# ------------------------------------------------------------------ 1. Configure
# Ed448 + SHA-256/SHA-3/SHAKE256 + PKCS#8 encrypted PEM + Base64 + TLS 1.3/1.2.
# WOLFSSL_ASM=no avoids external assembler requirements (portable C on MSVC x64).
$configureArgs = @(
    "-S", $sourcePath,
    "-B", $buildPath
) + $generatorArgs + @(
    "-A", $Platform,
    "-DBUILD_SHARED_LIBS=OFF",
    "-DCMAKE_POLICY_DEFAULT_CMP0091=NEW",
    "-DCMAKE_MSVC_RUNTIME_LIBRARY=$runtime",
    "-DWOLFSSL_ED448=yes",
    "-DWOLFSSL_SHA256=yes",
    "-DWOLFSSL_SHA512=yes",
    "-DWOLFSSL_SHA3=yes",
    "-DWOLFSSL_KEYGEN=yes",
    "-DWOLFSSL_CERTEXT=yes",
    "-DWOLFSSL_PKCS8=yes",
    "-DWOLFSSL_ENCKEYS=yes",
    "-DWOLFSSL_PWDBASED=yes",
    "-DWOLFSSL_BASE64_ENCODE=yes",
    "-DWOLFSSL_ASM=no",
    "-DWOLFSSL_EXAMPLES=no",
    "-DWOLFSSL_CRYPT_TESTS=no"
)
& $cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw "wolfSSL $Configuration CMake configure failed with exit code $LASTEXITCODE." }

# ------------------------------------------------------------------ 2. Build
& $cmake --build $buildPath --config $Configuration --target wolfssl -- /m /v:q /clp:ErrorsOnly
if ($LASTEXITCODE -ne 0) { throw "wolfSSL $Configuration build failed with exit code $LASTEXITCODE." }

# ------------------------------------------------------------------ 3. Verify products
foreach ($product in @($libPath, $optionsHeader)) {
    if (!(Test-Path -LiteralPath $product)) {
        throw "wolfSSL $Configuration build completed, but '$product' was not produced."
    }
}

Write-Host "wolfSSL $Configuration build complete: $libPath"
