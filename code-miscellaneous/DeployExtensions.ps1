# Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
# SPDX-License-Identifier: AGPL-3.0-or-later
# Post-build step: deploy the bundled extensions next to the executable
# ($(OutDir)extensions\...).

param(
    [Parameter(Mandatory = $true)][string]$OutDir,
    [string]$ProtocPath = ""
)

$ErrorActionPreference = "Stop"

# MSBuild passes $(OutDir) with a trailing backslash that can escape the
# closing quote of the argument; strip any stray quote characters.
$OutDir = $OutDir.Trim('"')
$null = $ProtocPath

$repoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
$extensionNames = @("Interoperability-DXF")

foreach ($extensionName in $extensionNames) {
    $targetDir = Join-Path $OutDir "extensions\$extensionName"
    New-Item -ItemType Directory -Force -Path $targetDir | Out-Null

    Copy-Item (Join-Path $repoRoot "extensions\$extensionName\*.py") $targetDir -Force

    # Interoperability-DXF speaks packed binary POD IPC directly (no protobuf runtime).
    $stalePb2 = Join-Path $targetDir "ExtensionIPC_pb2.py"
    if (Test-Path -LiteralPath $stalePb2) {
        Remove-Item -LiteralPath $stalePb2 -Force
    }
}
