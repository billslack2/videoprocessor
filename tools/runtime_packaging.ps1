function Get-VpPeLinkerVersion {
    param([Parameter(Mandatory = $true)][string]$FilePath)
    $stream = [IO.File]::OpenRead($FilePath)
    $reader = [IO.BinaryReader]::new($stream)
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Not a PE file: $FilePath" }
        $stream.Position = 0x3c
        $offset = $reader.ReadInt32()
        if ($offset -lt 0 -or $offset + 28 -gt $stream.Length) { throw "Invalid PE header: $FilePath" }
        $stream.Position = $offset
        if ($reader.ReadUInt32() -ne 0x4550) { throw "Invalid PE signature: $FilePath" }
        if ($reader.ReadUInt16() -ne 0x8664) { throw "Release binary is not x64: $FilePath" }
        $stream.Position = $offset + 26
        return [version]::new($reader.ReadByte(), $reader.ReadByte(), 0, 0)
    } finally { $reader.Dispose() }
}

function Get-VpPackageRuntimeRequirement {
    param($CopyPlan, $Policy, [string]$InstallerPath)
    $minimum = [version]$Policy.minimumVersion
    $buildRecords = @()
    foreach ($destination in $Policy.buildArtifacts) {
        $entry = @($CopyPlan | Where-Object { $_.RelativeDestination -eq $destination.Replace('/', '\') })
        if ($entry.Count -ne 1) { throw "Missing/duplicate runtime build artifact: $destination" }
        $recordPath = $entry[0].Source + '.runtime.json'
        if (-not (Test-Path -LiteralPath $recordPath -PathType Leaf)) {
            throw "Missing build runtime record: $recordPath. Rebuild x64 Release with Directory.Build.targets before packaging."
        }
        $record = Get-Content -LiteralPath $recordPath -Raw | ConvertFrom-Json
        if ($record.schemaVersion -ne 1 -or $record.configuration -ne 'Release' -or
            $record.architecture -ne 'x64' -or
            $record.sha256 -ne (Get-FileHash -LiteralPath $entry[0].Source -Algorithm SHA256).Hash) {
            throw "Stale or invalid runtime build record: $recordPath"
        }
        $toolset = [version]$record.toolsetVersion
        if ($toolset -gt $minimum) { $minimum = $toolset }
        $buildRecords += [ordered]@{ file = $destination; toolsetVersion = $toolset.ToString(); sha256 = $record.sha256 }
    }
    # Include shipped third-party DLLs (especially Qt), not just VP's host toolset.
    # The policy floor records the tested full runtime version for binary dependencies;
    # PE headers additionally prevent silently accepting a newer linker family.
    foreach ($entry in $CopyPlan) {
        if ($entry.RelativeDestination -eq 'prerequisites\vc_redist.x64.exe' -or
            [IO.Path]::GetExtension($entry.Source) -notin @('.exe', '.dll', '.pyd')) { continue }
        $linker = Get-VpPeLinkerVersion $entry.Source
        if ($linker.Major -ge 14 -and $linker -gt $minimum) { $minimum = $linker }
    }
    $installerVersion = Assert-VpRedistributable -FilePath $InstallerPath -MinimumVersion $minimum
    return [ordered]@{
        schemaVersion = 1
        architecture = 'x64'
        minimumVersion = $minimum.ToString()
        installerVersion = $installerVersion.ToString()
        installerSha256 = (Get-FileHash -LiteralPath $InstallerPath -Algorithm SHA256).Hash
        runtimeFiles = $Policy.runtimeFiles
        buildArtifacts = $buildRecords
    }
}

# FilmFI's deployable files come from three places: the recorded Release
# provider, two repository files and the pinned upstream redistributables.
# Engine plans and their caches belong to the first machine that runs VP.
function Get-VpFilmFiHashes {
    param($Manifest, [string]$BuildRoot)
    $provider = 'filmfi/VpFilmFi.dll'
    $files = @($Manifest.files | Where-Object { $_.destination -like 'filmfi/*' })
    if ($files.Count -ne 18 -or $Manifest.vcRuntime.buildArtifacts -cnotcontains $provider) {
        throw 'The FilmFI release requires 18 files and the provider build record.'
    }
    $hashes = @{}
    foreach ($entry in $files) {
        $path = $entry.destination
        if ($entry.sourceRoot -ne 'build' -or $entry.source -cne $path -or $hashes.ContainsKey($path) -or
            $path -match '\\|:|(^|/)\.\.?(/|$)|/engines(/|$)|\.(engine|cache)$') {
            throw "Invalid FilmFI release path: $path"
        }
        $file = Join-Path $BuildRoot $path
        if ($path -eq $provider) {
            $record = Get-Content -LiteralPath ($file + '.runtime.json') -Raw | ConvertFrom-Json
            if ($record.architecture -ne 'x64' -or $record.configuration -ne 'Release') {
                throw 'The FilmFI provider requires an x64 Release build.'
            }
            $hash = $record.sha256
        } elseif ($path -in 'filmfi/README.txt', 'filmfi/python/vp_filmfi_engine.py') {
            $hash = (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot ('filmfi/' + [IO.Path]::GetFileName($path)))).Hash
        } else {
            $hash = $entry.sha256
        }
        if ($hash -notmatch '^[a-f0-9]{64}$' -or (Get-FileHash -LiteralPath $file).Hash -ne $hash) {
            throw "FilmFI release hash mismatch: $path"
        }
        $hashes[$path] = $hash
    }
    if (!$hashes.ContainsKey($provider)) { throw 'The FilmFI provider is missing.' }
    return $hashes
}

function Assert-VpFilmFiPaths {
    param([string[]]$Paths, [hashtable]$Hashes)
    $seen = @{}
    foreach ($path in $Paths) {
        $key = $path.Replace('\','/')
        if ($key -match '(^|/)engines(/|$)|\.(engine|cache)$|(^|/)VideoProcessorShaderCache\.bin$') {
            throw "Machine-specific cache in package: $path"
        }
        if ($key -notlike 'filmfi/*') { continue }
        if ($key.EndsWith('/') -and $key -in 'filmfi/','filmfi/models/','filmfi/licenses/','filmfi/python/') { continue }
        if (!$Hashes.ContainsKey($key) -or $seen.ContainsKey($key)) {
            throw "Unexpected or duplicate FilmFI file: $path"
        }
        $seen[$key] = $true
    }
    foreach ($path in $Hashes.Keys) {
        if (!$seen.ContainsKey($path)) { throw "Missing FilmFI file: $path" }
    }
}

function Assert-VpFilmFiOwnership {
    param($Entries, [hashtable]$Hashes)
    Assert-VpFilmFiPaths -Paths $Entries.path -Hashes $Hashes
    foreach ($entry in $Entries | Where-Object { $_.path -match '^filmfi[\\/]' }) {
        if ($entry.policy -ne 'managed' -or !$Hashes.ContainsKey($entry.path) -or $entry.sha256 -ne $Hashes[$entry.path]) {
            throw "FilmFI install manifest mismatch: $($entry.path)"
        }
    }
}
