[CmdletBinding(DefaultParameterSetName='Payload')]
param(
    [Parameter(Mandatory,ParameterSetName='Payload')][string]$PayloadRoot,
    [Parameter(Mandatory,ParameterSetName='Zip')][string]$ZipPath,
    [string]$BuildRoot = (Join-Path $PSScriptRoot '..\x64\Release')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'runtime_packaging.ps1')
$release = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\packaging\release-manifest.json') -Raw | ConvertFrom-Json
$hashes = Get-VpFilmFiHashes -Manifest $release -BuildRoot $BuildRoot

# Both the setup ownership record and actual portable files must match the
# verified inputs. Additional setup-only files outside filmfi are allowed.
$zip = $null
try {
    if ($PSCmdlet.ParameterSetName -eq 'Zip') {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $ZipPath).Path)
        Assert-VpFilmFiPaths -Paths $zip.Entries.FullName -Hashes $hashes
        $inventory = @($zip.Entries | Where-Object { $_.FullName -ieq 'INSTALL-MANIFEST.json' })
        if ($inventory.Count -ne 1) { throw 'Expected exactly one portable install manifest.' }
        $reader = [IO.StreamReader]::new($inventory[0].Open())
        try { $manifest = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
    } else {
        $root = (Get-Item -LiteralPath $PayloadRoot).FullName.TrimEnd('\')
        $paths = @(Get-ChildItem -LiteralPath $root -Force -Recurse | ForEach-Object {
            $path = $_.FullName.Substring($root.Length + 1)
            if ($_.PSIsContainer) { $path += '/' }
            $path
        })
        Assert-VpFilmFiPaths -Paths $paths -Hashes $hashes
        $manifest = Get-Content -LiteralPath (Join-Path $root 'INSTALL-MANIFEST.json') -Raw | ConvertFrom-Json
    }
    Assert-VpFilmFiOwnership $manifest.files $hashes
    foreach ($path in $hashes.Keys) {
        if ($zip) {
            $stream = $zip.GetEntry($path).Open()
            try { $actual = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash } finally { $stream.Dispose() }
        } else {
            $actual = (Get-FileHash -LiteralPath (Join-Path $root $path)).Hash
        }
        if ($actual -ne $hashes[$path]) { throw "FilmFI content mismatch: $path" }
    }
    Write-Host "PASS FilmFI $($PSCmdlet.ParameterSetName): $($hashes.Count) verified files, no GPU-specific engines or caches."
} finally {
    if ($zip) { $zip.Dispose() }
}
