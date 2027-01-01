# Build the FilmFI player runtime locally. No GPU access or system installation.
# VP_FILMFI_DOWNLOADS points to a read-only mirror of the pinned downloads
# (FilmFI-0.9.6.zip, sdk/* and sdk/cuda-archives/*). VP_FILMFI_SOURCE can point
# to an existing clean checkout of the pinned FilmFI commit.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$BuildRoot)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
if (![IO.Path]::IsPathFullyQualified($BuildRoot)) {throw 'BuildRoot must be an absolute path.'}
$root=[IO.Path]::GetFullPath($BuildRoot)
$null=New-Item -ItemType Directory -Force -Path $root
$source=$env:VP_FILMFI_SOURCE
if (!$source) {
    $source=Join-Path $root 'filmfi-source'
    $commit='9fb8556ab66f8b7520217175a7447c7361b8c300'
    if (!(Test-Path -LiteralPath (Join-Path $source '.git'))) {
        git init --quiet $source
        if ($LASTEXITCODE) {throw 'Cannot create private FilmFI source checkout.'}
    }
    git -C $source cat-file -e "$commit^{commit}" 2>$null
    if ($LASTEXITCODE) {
        git -C $source fetch --no-tags --depth=1 https://github.com/FoLLgoTT/FilmFI.git $commit
        if ($LASTEXITCODE) {throw 'Cannot download the pinned FilmFI source.'}
    }
    git -C $source checkout --quiet --detach $commit
    if ($LASTEXITCODE) {throw 'Cannot check out the pinned FilmFI source.'}
}
$source=(Resolve-Path -LiteralPath $source).Path
$name='FilmFI-0.9.6.zip'
$package=Join-Path $root $name
if (!(Test-Path -LiteralPath $package)) {
    if ($env:VP_FILMFI_DOWNLOADS -and (Test-Path -LiteralPath (Join-Path $env:VP_FILMFI_DOWNLOADS $name) -PathType Leaf)) {
        Copy-Item -LiteralPath (Join-Path $env:VP_FILMFI_DOWNLOADS $name) -Destination $package
    } else {
        curl.exe --fail --silent --show-error --location "https://github.com/FoLLgoTT/FilmFI/releases/download/v0.9.6/$name" --output $package
        if ($LASTEXITCODE) {throw "Download failed for $name"}
    }
}
# Each helper verifies its inputs before extracting or compiling them.
& "$PSScriptRoot\Prepare-Cuda.ps1" -BuildRoot $root
& "$PSScriptRoot\Build-Provider.ps1" -BuildRoot $root -FilmFiSource $source
Copy-Item -LiteralPath (Join-Path $root 'sdk\cuda-13.5\LICENSE') -Destination (Join-Path $root 'filmfi\licenses\CUDA.txt') -Force
# MSBuild may have recorded the previous provider's toolset and binary hash.
# Its build-only metadata is refreshed after compilation and never shipped.
$runtimeRecord=Join-Path $root 'filmfi\VpFilmFi.dll.runtime.json'
$files=@(Get-ChildItem -LiteralPath (Join-Path $root 'filmfi') -File -Recurse -Force |
    Where-Object { $_.FullName -ne $runtimeRecord })
if ($files.Count -ne 17 -or ($files | Where-Object {$_.Length -eq 0 -or $_.Extension -in '.cache','.engine','.exp','.lib','.obj','.pdb'})) {
    throw 'Unexpected files in FilmFI release staging. Use a separate, clean BuildRoot.'
}
Write-Host "FilmFI release runtime prepared under $root\filmfi"
