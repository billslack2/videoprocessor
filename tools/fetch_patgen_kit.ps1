<#
.SYNOPSIS
Fetches the pinned PatGen kit and installs it beside VideoProcessor.exe.

.DESCRIPTION
PatGen, VP's pattern generator input, is a source plugin
(plugins\sources\patgen.dll) that is not built by this solution, so it ships as
a kit published as a release asset: the plugin, the licence of the font its
charts use, and its user manual as a PDF. This script downloads that kit,
checks its SHA-256 against the value pinned below, verifies every file against
the kit's own manifest, and copies the plugin and its patgen\ folder into the
destination. A patgen.ini beside the plugin is left as it is.

Moving to a newer kit is a change to the two pinned values below.

.PARAMETER Destination
The folder holding VideoProcessor.exe. Defaults to x64\Release beside this
repository (the x64 Release build output).

.PARAMETER ZipPath
Use an already downloaded kit zip instead of fetching it. The same SHA-256
check applies.

.EXAMPLE
powershell -File tools\fetch_patgen_kit.ps1
.EXAMPLE
powershell -File tools\fetch_patgen_kit.ps1 -Destination C:\VideoProcessor
#>
[CmdletBinding()]
param(
    [string]$Destination = (Join-Path (Split-Path -Parent $PSScriptRoot) 'x64\Release'),
    [string]$ZipPath
)

$ErrorActionPreference = 'Stop'

# The pinned kit. Both values change together when a new kit is published.
$KitUrl = 'https://github.com/anevard/videoprocessor/releases/download/patgen-kit-2026-12-06/patgen-kit-x64.zip'
$KitSha256 = '858459B5FD205535F88D60061D346E4FF0C7F5EC5B1B8B41D38C7EEBAAB7737E'

function Get-Sha256([string]$path) {
    (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToUpperInvariant()
}

$Destination = [IO.Path]::GetFullPath($Destination)
if (-not (Test-Path -LiteralPath (Join-Path $Destination 'VideoProcessor.exe'))) {
    throw "No VideoProcessor.exe in '$Destination'. Pass -Destination <folder holding VideoProcessor.exe>."
}

$work = Join-Path ([IO.Path]::GetTempPath()) ("patgen-kit-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
try {
    if ($ZipPath) {
        $zip = [IO.Path]::GetFullPath($ZipPath)
        Write-Host "Using $zip"
    } else {
        $zip = Join-Path $work 'patgen-kit-x64.zip'
        Write-Host "Downloading $KitUrl"
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $KitUrl -OutFile $zip -UseBasicParsing
    }

    $actual = Get-Sha256 $zip
    if ($actual -ne $KitSha256) {
        throw "SHA-256 mismatch for the kit zip: expected $KitSha256, got $actual. Nothing was installed."
    }
    Write-Host "SHA-256 OK: $actual"

    $unpacked = Join-Path $work 'unpacked'
    Expand-Archive -LiteralPath $zip -DestinationPath $unpacked
    $sources = Join-Path $unpacked 'plugins\sources'
    foreach ($required in @('patgen.dll', 'patgen\MANIFEST.txt', 'patgen\OFL.txt', 'patgen\PatGen-Manual.pdf')) {
        if (-not (Test-Path -LiteralPath (Join-Path $sources $required))) {
            throw "The kit zip has no plugins\sources\$required. Nothing was installed."
        }
    }

    # Every file in the kit against the kit's own manifest (lines "  <sha256> *./path").
    $listed = 0
    foreach ($line in Get-Content -LiteralPath (Join-Path $sources 'patgen\MANIFEST.txt')) {
        if ($line -notmatch '^\s+([0-9a-f]{64}) \*\./(.+)$') { continue }
        $listed++
        $file = Join-Path $sources ($Matches[2] -replace '/', '\')
        if (-not (Test-Path -LiteralPath $file)) { throw "Manifest names a missing file: $($Matches[2])" }
        if ((Get-Sha256 $file) -ne $Matches[1].ToUpperInvariant()) { throw "Manifest hash mismatch: $($Matches[2])" }
    }
    $present = @(Get-ChildItem -LiteralPath $sources -Recurse -File | Where-Object { $_.Name -ne 'MANIFEST.txt' }).Count
    if ($listed -ne $present) { throw "Manifest lists $listed files, the kit holds $present. Nothing was installed." }
    Write-Host "Manifest OK: $listed files"

    # The plugin first: a running VP holds it open, which stops the install before anything changes.
    $target = Join-Path $Destination 'plugins\sources'
    New-Item -ItemType Directory -Path $target -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $sources 'patgen.dll') -Destination (Join-Path $target 'patgen.dll') -Force
    $oldFolder = Join-Path $target 'patgen'
    if (Test-Path -LiteralPath $oldFolder) { Remove-Item -LiteralPath $oldFolder -Recurse -Force }
    Copy-Item -LiteralPath (Join-Path $sources 'patgen') -Destination $oldFolder -Recurse

    Write-Host "Installed into $target"
    Get-Content -LiteralPath (Join-Path $oldFolder 'MANIFEST.txt') |
        Where-Object { $_ -match '^(patgen\.dll|font|manual):' } |
        ForEach-Object { Write-Host "  $_" }
    Write-Host "The manual: $(Join-Path $oldFolder 'PatGen-Manual.pdf')"
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
