# This target is part of the player build. Never create engines or start CUDA here.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDirectory,
      [Parameter(Mandatory)][string]$BuildRoot)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$work = [IO.Path]::GetFullPath($BuildRoot)
$output = [IO.Path]::GetFullPath($OutputDirectory)
$manifest = Get-Content -Raw -LiteralPath (Join-Path $repo 'packaging\release-manifest.json') | ConvertFrom-Json
$payload = @($manifest.files | Where-Object { $_.destination -like 'filmfi/*' })
$provider = 'filmfi/VpFilmFi.dll'
if ($payload.destination -notcontains $provider -or $manifest.vcRuntime.buildArtifacts -notcontains $provider) {
    throw 'Missing FilmFI provider in the player build manifest.'
}
$null = New-Item -ItemType Directory -Force -Path $work
$lock = [IO.File]::Open((Join-Path $work 'provider.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
try {
    # The source commit and all external SDK hashes live in the preparation
    # scripts. Reuse only an identical build recipe and verified provider.
    $inputs = @('tools/filmfi/Provider.cpp','tools/filmfi/Rgb.cu','tools/filmfi/PythonEngine.cpp',
                'src/VideoProcessor-Lib/vprenderer/FilmFiApi.h','tools/filmfi/Prepare-Release.ps1',
                'tools/filmfi/Prepare-Cuda.ps1','tools/filmfi/Build-Provider.ps1',
                'tools/filmfi/Prepare-PythonEngine.ps1','tools/filmfi/Stage-Player.ps1')
    $keys = foreach ($file in $inputs) { (Get-FileHash -LiteralPath (Join-Path $repo $file)).Hash }
    $recipe = $keys -join '-'
    $receipt = Join-Path $work 'provider-build.json'
    $dll = Join-Path $work $provider
    $cached = $false
    if ((Test-Path -LiteralPath $receipt) -and (Test-Path -LiteralPath $dll) -and (Test-Path -LiteralPath "$dll.runtime.json")) {
        $prior = Get-Content -Raw -LiteralPath $receipt | ConvertFrom-Json
        $cached = $prior.recipe -eq $recipe -and $prior.sha256 -eq (Get-FileHash -LiteralPath $dll).Hash
    }
    $files = foreach ($item in $payload) {
        $path = [string]$item.destination
        if ($item.sourceRoot -ne 'build' -or $item.source -cne $path -or
            $path -notmatch '^filmfi/(?:[\w .-]+/)*[\w .-]+$' -or $path.Contains('..') -or $path -like 'filmfi/engines/*') {
            throw "Invalid FilmFI payload path $path"
        }
        $src = Join-Path $work $path
        if ($path -eq $provider) {
            $expected = $null
        } elseif ($path -in 'filmfi/python/vp_filmfi_engine.py','filmfi/README.txt') {
            $src = Join-Path $PSScriptRoot (Split-Path -Leaf $path)
            $expected = (Get-FileHash -LiteralPath $src).Hash
        } else {
            $expected = $item.sha256
            if ($expected -notmatch '^[0-9a-f]{64}$') { throw "Missing FilmFI hash for $path" }
            if ($cached -and (!(Test-Path -LiteralPath $src) -or (Get-FileHash -LiteralPath $src).Hash -ne $expected)) {
                $cached = $false
            }
        }
        [pscustomobject]@{ path=$path; source=$src; destination=(Join-Path $output $path); hash=$expected }
    }
    if (!$cached) {
        & (Join-Path $PSScriptRoot 'Prepare-Release.ps1') -BuildRoot $work
        if (!(Test-Path -LiteralPath $dll -PathType Leaf)) { throw 'FilmFI compilation produced no provider.' }
        & (Join-Path $PSScriptRoot '..\record_runtime_requirement.ps1') -BinaryPath $dll -ToolsetVersion '14.44.35207'
        $prior = [ordered]@{ recipe=$recipe; sha256=(Get-FileHash -LiteralPath $dll).Hash }
    }
    foreach ($file in $files) {
        if ($file.path -eq $provider) { $file.hash = $prior.sha256 }
        if ((Get-FileHash -LiteralPath $file.source).Hash -ne $file.hash) { throw "Bad FilmFI input $($file.path)" }
        if (!(Test-Path -LiteralPath $file.destination) -or (Get-FileHash -LiteralPath $file.destination).Hash -ne $file.hash) {
            $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $file.destination)
            Copy-Item -LiteralPath $file.source -Destination $file.destination -Force
            if ((Get-FileHash -LiteralPath $file.destination).Hash -ne $file.hash) { throw "Bad FilmFI copy $($file.path)" }
        }
    }
    $runtime = Get-Content -Raw -LiteralPath "$dll.runtime.json" | ConvertFrom-Json
    if ($runtime.sha256 -ne $prior.sha256 -or $runtime.toolsetVersion -ne '14.44.35207') {
        throw 'FilmFI provider build record mismatch.'
    }
    Copy-Item -LiteralPath "$dll.runtime.json" -Destination (Join-Path $output "$provider.runtime.json") -Force
    if (!$cached) { $prior | ConvertTo-Json | Set-Content -LiteralPath $receipt -Encoding ASCII }
    Write-Host "FilmFI V5 verified $($files.Count) files. Reused provider build = $cached"
} finally {
    $lock.Dispose()
}
