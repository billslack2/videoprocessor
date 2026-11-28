#requires -Version 7.4
[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidatePattern('^[0-9a-f]{40}$')]
    [string]$ExpectedCommit,

    [Parameter(Mandatory)]
    [ValidatePattern('^\d{8}-\d{6}-\d{3}-all\.json$')]
    [string]$BuildReceiptName,

    [string]$VcRedistPath = 'C:\Program Files\Microsoft Visual Studio\18\Professional\VC\Redist\MSVC\14.51.36231\vc_redist.x64.exe',

    [string]$VcReleaseDirectory = 'C:\Program Files\Microsoft Visual Studio\18\Professional\VC\Redist\MSVC\14.44.35112\x64'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$sourceRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$priorRoot = 'E:\codex\videoprocessor\vp0240-sm-attribution-20261126\artifacts\sm-attribution-test'
$activeRoot = 'C:\Videoprocessor\vp'
$priorRuntime = '86505841bf125b7ddccc1e6fe9ca21bdc6660e0f'
$trialBaseline = '7d7bb574fd0e7ade5a7d9f3c2494f32aa5d67225'
$nativeHdrBase = '24635341653800ce78520e51b77741abf4e072f0'
$artifactRoot = Join-Path $sourceRoot 'artifacts'
$finalRoot = Join-Path $artifactRoot 'backed-cue-test'
$buildRoot = Join-Path $sourceRoot 'x64\Release'

function Assert-OrdinaryDirectory([string]$Path) {
    $item = Get-Item -LiteralPath $Path -Force
    if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Expected an ordinary directory: $Path"
    }
}

function Assert-StageAbsent {
    if (Test-Path -LiteralPath $finalRoot) {
        throw "The staging destination already exists: $finalRoot"
    }
}

function Invoke-SourceGit {
    & git -C $sourceRoot @args
    if ($LASTEXITCODE -ne 0) {
        throw "Git failed in the pinned source worktree: $($args -join ' ')"
    }
}

function Assert-CleanSource {
    if ((Invoke-SourceGit rev-parse --verify HEAD) -ne $ExpectedCommit) {
        throw "Source HEAD does not match the requested commit: $ExpectedCommit"
    }
    if (Invoke-SourceGit status --porcelain=v1 --untracked-files=all) {
        throw 'The source worktree must be clean when staging.'
    }
}

function Get-Sha256([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Copy-VerifiedFile([string]$From, [string]$To, [string]$ExpectedHash) {
    if ((Get-Item -LiteralPath $From -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Expected an ordinary file: $From"
    }
    # Shared reads only exclude writers and rename while the source is copied.
    $sourceStream = [IO.File]::Open($From, 'Open', 'Read', 'Read')
    try {
        if ($sourceStream.Length -le 0) { throw "Expected nonempty file: $From" }
        $before = (Get-FileHash -InputStream $sourceStream -Algorithm SHA256).Hash
        if ($ExpectedHash -and $before -ne $ExpectedHash) {
            throw "Input hash differs from its receipt: $From"
        }
        $sourceStream.Position = 0
        $destinationStream = [IO.File]::Open($To, 'CreateNew', 'Write', 'None')
        try {
            $sourceStream.CopyTo($destinationStream)
        }
        finally {
            $destinationStream.Dispose()
        }
        $sourceStream.Position = 0
        if ($before -ne (Get-FileHash -InputStream $sourceStream -Algorithm SHA256).Hash -or
            $before -ne (Get-Sha256 $To)) {
            throw "Source or destination changed during the copy: $From"
        }
        $before
    }
    finally {
        $sourceStream.Dispose()
    }
}

function Write-SourcePatch([string]$FromCommit, [string]$Path) {
    # Native stdout redirection in PowerShell 7.4+ retains binary patches.
    & git -C $sourceRoot diff --binary --full-index --no-ext-diff --no-textconv $FromCommit $ExpectedCommit -- > $Path
    if ($LASTEXITCODE -ne 0 -or (Get-Item -LiteralPath $Path).Length -le 0) {
        throw "Could not record source patch from $FromCommit to $ExpectedCommit."
    }
}

Assert-OrdinaryDirectory $sourceRoot
Assert-OrdinaryDirectory $artifactRoot
Assert-OrdinaryDirectory $buildRoot
Assert-OrdinaryDirectory $priorRoot
Assert-OrdinaryDirectory $activeRoot
Assert-StageAbsent
Assert-CleanSource

$remote = Invoke-SourceGit remote get-url origin
if ($remote -notmatch '^(?:https://github\.com/|git@github\.com:)billslack2/videoprocessor(?:\.git)?/?$') {
    throw 'The source remote must be billslack2/videoprocessor.'
}
$branch = Invoke-SourceGit branch --show-current
$parent = Invoke-SourceGit rev-parse 'HEAD^'
$commitTime = [DateTimeOffset]::Parse((Invoke-SourceGit show -s --format=%cI HEAD))
Invoke-SourceGit merge-base --is-ancestor $nativeHdrBase $ExpectedCommit
Invoke-SourceGit merge-base --is-ancestor $trialBaseline $ExpectedCommit

$receiptRoot = Join-Path $artifactRoot 'release-build'
Assert-OrdinaryDirectory $receiptRoot
$receiptPath = Join-Path $receiptRoot $BuildReceiptName
$receiptHash = Get-Sha256 $receiptPath
$receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
if ($receipt.phase -ne 'all' -or $receipt.exitCode -ne 0 -or
    $receipt.platformToolset -ne 'v143' -or $receipt.vcToolsVersion -ne '14.44.35207' -or
    $receipt.arguments -notcontains '/p:Configuration=Release' -or
    $receipt.arguments -notcontains '/p:Platform=x64' -or
    (Get-Item -LiteralPath $receiptPath).LastWriteTimeUtc -lt $commitTime.UtcDateTime) {
    throw 'Use the successful v143 x64 Release all-phase receipt from the clean, committed build.'
}
$targets = @($receipt.arguments | Where-Object { $_ -like '/t:*' })
if ($targets.Count -ne 1) { throw 'The build receipt must record the all-phase targets.' }
$actualTargets = $targets[0].Substring(3).Split(';') | ForEach-Object { $_ -replace ':Rebuild$', '' }
foreach ($target in @('VideoProcessor-GUI','VideoProcessor-VPRenderer','VideoProcessor-VPRendererBeta',
    'VideoProcessor-ConfigDiscovery','VideoProcessor-Config','VideoProcessor-OutputProbe')) {
    if ($actualTargets -notcontains $target) { throw "Build receipt is missing target $target." }
}
$expectedLog = Join-Path $receiptRoot ([IO.Path]::ChangeExtension($BuildReceiptName, '.log'))
if ([IO.Path]::GetFullPath($receipt.log) -ne $expectedLog) {
    throw 'The build log must be beside the matching phase receipt.'
}
$buildLogHash = Get-Sha256 $expectedLog
$configOwnerSource = Join-Path $sourceRoot 'src\VideoProcessor-GUI\VideoProcessorDlg.cpp'
if (-not (Select-String -LiteralPath $configOwnerSource -SimpleMatch 'L"config\\VideoProcessorConfig.exe"' -Quiet)) {
    throw 'The current player source must resolve the Config action under config\.'
}

$priorIdentityPath = Join-Path $priorRoot 'BUILD-IDENTITY.json'
$priorIdentityHash = Get-Sha256 $priorIdentityPath
$priorIdentity = Get-Content -LiteralPath $priorIdentityPath -Raw | ConvertFrom-Json -AsHashtable
if ($priorIdentity.sourceCommit -ne $priorRuntime -or -not $priorIdentity.testOnly) {
    throw 'The shader seed must be the isolated attribution package at its expected runtime commit.'
}
$priorFiles = @{}
foreach ($entry in $priorIdentity.files) {
    $priorFiles[$entry.path.Replace('/', '\')] = $entry.sha256
}

# The phase receipt has no Git commit field. Use the caller-selected receipt
# from a recorded clean-HEAD build and verify the individual binary sidecars.
$ownedBinaries = [ordered]@{
    'VideoProcessor-GUI.exe' = 'VideoProcessor.exe'
    'vprenderer\VideoProcessorVPRenderer.dll' = 'vprenderer\VideoProcessorVPRenderer.dll'
    'vprenderer-beta\VideoProcessorVPRendererBeta.dll' = 'vprenderer-beta\VideoProcessorVPRendererBeta.dll'
    'VideoProcessorConfig.exe' = 'config\VideoProcessorConfig.exe'
    'VideoProcessorConfigDiscovery.dll' = 'config\VideoProcessorConfigDiscovery.dll'
    'VideoProcessorOutputProbe.exe' = 'VideoProcessorOutputProbe.exe'
}
$releaseBinaries = @(foreach ($relativeSource in $ownedBinaries.Keys) {
    $binary = Join-Path $buildRoot $relativeSource
    $recordPath = "$binary.runtime.json"
    $recordHash = Get-Sha256 $recordPath
    $record = Get-Content -LiteralPath $recordPath -Raw | ConvertFrom-Json
    if ($record.configuration -ne 'Release' -or $record.architecture -ne 'x64' -or
        $record.toolsetVersion -ne '14.44.35207' -or $record.sha256 -ne (Get-Sha256 $binary)) {
        throw "Invalid or stale x64 Release artifact record: $recordPath"
    }
    [ordered]@{
        source = $binary
        target = $ownedBinaries[$relativeSource]
        sha256 = $record.sha256
        receiptPath = $recordPath
        receiptSha256 = $recordHash
    }
})

$runtimeDirectories = @('Microsoft.VC143.CRT','Microsoft.VC143.MFC') | ForEach-Object {
    Join-Path $VcReleaseDirectory $_
}
$dumpbinPath = Join-Path (Split-Path -Parent $receipt.compiler) 'dumpbin.exe'
$pendingRoot = Join-Path $artifactRoot ('.backed-cue-stage-' + [guid]::NewGuid().ToString('N'))
$payload = Join-Path $pendingRoot 'payload'

# Hold the build wrapper's existing lock so no wrapper invocation can change
# its outputs during packaging. No new lock file is created.
$buildLock = [IO.File]::Open((Join-Path $receiptRoot 'build.lock'), 'Open', 'ReadWrite', 'None')
try {
    $null = New-Item -ItemType Directory -Path $pendingRoot
    # The packager may replace its target. Give it only a fresh child of this
    # unique directory. Neither the prior trial nor the deployment is a target.
    & (Join-Path $sourceRoot 'tools\package_release.ps1') -BuildRoot $buildRoot -StageRoot $payload -VcRedistPath $VcRedistPath
    Assert-OrdinaryDirectory $payload

    foreach ($entry in $releaseBinaries) {
        $target = Join-Path $payload $entry.target
        if ($entry.target -eq 'VideoProcessorOutputProbe.exe') {
            $null = Copy-VerifiedFile $entry.source $target $entry.sha256
        }
        if ((Get-Sha256 $target) -ne $entry.sha256) {
            throw "Staged binary differs from its build record: $($entry.target)"
        }
        $null = Copy-VerifiedFile $entry.receiptPath "$target.runtime.json" $entry.receiptSha256
    }
    $appLocalArgs = @{ PayloadRoot = $payload; RuntimeDirectories = $runtimeDirectories; DumpbinPath = $dumpbinPath }
    $appLocalRuntime = & (Join-Path $sourceRoot 'tools\stage_app_local_runtime.ps1') @appLocalArgs
    if (-not @($appLocalRuntime.files | Where-Object { $_.path -like 'config/*' }).Count) {
        throw 'The Config package must include private app-local Microsoft runtime files.'
    }
    foreach ($mustExist in @('config\Qt6Core.dll','config\Qt6Gui.dll','config\Qt6Widgets.dll',
        'config\platforms\qwindows.dll','config\VideoProcessorConfigDiscovery.dll','VideoProcessorOutputProbe.exe')) {
        if (-not (Test-Path -LiteralPath (Join-Path $payload $mustExist) -PathType Leaf)) {
            throw "Required staged payload is missing: $mustExist"
        }
    }

    $manifest = Get-Content -LiteralPath (Join-Path $payload 'RELEASE-MANIFEST.json') -Raw | ConvertFrom-Json
    $families = [ordered]@{ vprenderer = 'libplacebo'; 'vprenderer-beta' = 'libplaceboBeta' }
    $cachePlan = @(foreach ($family in $families.Keys) {
        $cacheRelative = "$family\VideoProcessorShaderCache.bin"
        $previousSeed = @($priorIdentity.cacheSeed | Where-Object { $_.path -eq $cacheRelative })
        if ($previousSeed.Count -ne 1) { throw "Missing runtime-family receipt for $cacheRelative" }
        $expectedFamily = $previousSeed[0].runtimeHashes
        $runtimeHashes = [ordered]@{}
        $runtimeDlls = @($manifest.files | Where-Object {
            $_.sourceRoot -eq $families[$family] -and $_.destination -like "$family/*.dll"
        })
        if ($runtimeDlls.Count -ne 9 -or $runtimeDlls.Count -ne $expectedFamily.Count) {
            throw "Runtime-family membership changed in $family."
        }
        foreach ($dll in $runtimeDlls) {
            $relative = $dll.destination.Replace('/', '\')
            $name = Split-Path -Leaf $relative
            $pin = $expectedFamily[$name]
            if (-not $pin -or $priorFiles[$relative] -ne $pin -or
                (Get-Sha256 (Join-Path $priorRoot $relative)) -ne $pin -or
                (Get-Sha256 (Join-Path $payload $relative)) -ne $pin) {
                throw "Shader cache transfer requires an exact runtime-family hash match: $relative"
            }
            $runtimeHashes[$name] = $pin
        }
        [ordered]@{ path = $cacheRelative; source = (Join-Path $priorRoot $cacheRelative); runtimeHashes = $runtimeHashes }
    })

    # Prior playback may have updated caches. The prior identity pins the
    # runtime DLL families, while the current cache bytes get new hashes.
    $cacheSeeds = @(foreach ($plan in $cachePlan) {
        $destination = Join-Path $payload $plan.path
        $hash = Copy-VerifiedFile $plan.source $destination
        [ordered]@{
            path = $plan.path
            source = $plan.source
            sha256 = $hash
            bytes = (Get-Item -LiteralPath $destination).Length
            runtimeHashes = $plan.runtimeHashes
        }
    })
    $configurationSeeds = @(foreach ($relative in @('VideoProcessor.cfg','VideoProcessor.state')) {
        $from = Join-Path $activeRoot $relative
        $to = Join-Path $payload $relative
        $hash = Copy-VerifiedFile $from "$to.seed"
        $null = Copy-VerifiedFile "$to.seed" $to $hash
        $changed = $false
        if ($relative -eq 'VideoProcessor.cfg') {
            # Latin-1 gives a reversible byte-for-byte mapping, including UTF-8
            # non-ASCII bytes, original BOM, newlines, spacing and comments.
            $codec = [Text.Encoding]::GetEncoding(28591)
            $text = $codec.GetString([IO.File]::ReadAllBytes($to))
            $sections = [regex]::Matches($text, '(?ms)^[ \t]*\[logging\][ \t]*\r?\n(?<body>.*?)(?=^[ \t]*\[|\z)')
            if ($sections.Count -ne 1) { throw 'Expected exactly one [logging] section in the isolated config copy.' }
            $section = $sections[0].Groups['body']
            $entries = [regex]::Matches($section.Value, '(?im)^[ \t]*debug[ \t]*:[ \t]*(?<value>true|false)(?=[ \t]*(?:#[^\r\n]*)?\r?$)')
            if ($entries.Count -ne 1) { throw 'Expected exactly one boolean debug entry in [logging].' }
            $value = $entries[0].Groups['value']
            if ($value.Value -ieq 'false') {
                $offset = $section.Index + $value.Index
                $text = $text.Remove($offset, $value.Length).Insert($offset, 'true')
                [IO.File]::WriteAllBytes($to, $codec.GetBytes($text))
                $changed = $true
            }
        }
        [ordered]@{ path = $relative; source = $from; seedPath = "$relative.seed";
            initialSha256 = $hash; stagedSha256 = (Get-Sha256 $to);
            isolatedChange = if ($changed) { '[logging] debug: false -> true' } else { $null } }
    })

    $stageReceipts = Join-Path $payload 'build-receipts'
    $null = New-Item -ItemType Directory -Path $stageReceipts
    $null = Copy-VerifiedFile $receiptPath (Join-Path $stageReceipts $BuildReceiptName) $receiptHash
    $null = Copy-VerifiedFile $priorIdentityPath (Join-Path $stageReceipts 'cache-source-BUILD-IDENTITY.json') $priorIdentityHash
    $null = Copy-VerifiedFile $PSCommandPath (Join-Path $stageReceipts 'stage_vp0240_backed_trial.ps1')
    Write-SourcePatch $trialBaseline (Join-Path $payload 'source-changes.patch')

    $workerSources = @(Get-ChildItem -LiteralPath (Join-Path $sourceRoot 'src\VideoProcessor-Lib') -Recurse -File |
        Where-Object { $_.Extension -in '.h','.cpp' } |
        Select-String -SimpleMatch 'VP_SUBTITLE_BACKED_SHADOW')
    if (-not $workerSources.Count) { throw 'Shadow switch is not present in the current production source.' }
    $topologySources = @(Get-ChildItem -LiteralPath (Join-Path $sourceRoot 'src\VideoProcessor-Lib') -Recurse -File |
        Where-Object { $_.Extension -in '.h','.cpp' } |
        Select-String -SimpleMatch 'VP_SUBTITLE_TOPOLOGY_REUSE')
    if (-not $topologySources.Count) { throw 'Topology trial switch is not present in the current production source.' }

    $launcher = @'
@echo off
setlocal
cd /d "%~dp0" || exit /b 1
set "VP_DIAG_PEAK_SWEEP="
set "VP_DIAG_PEAK_OFF_WITH_SUBTITLE_PANELS="
set "VP_DIAG_GPU_TIMERS="
set "VP_ACTIVE_WORK_TRACE="
set "VP_SUBTITLE_CAPTURE_PATH="
set "VP_SUBTITLE_CAPTURE_ALLOW_DARK="
set "VP_SM_CUE_BOUNDARY_TRIAL=1"
set "VP_SM_ACTIVE_TRACE=1"
set "VP_OUTPUT_STALL_TRACE=1"
set "VP_INCIDENT_TRACE=1"
set "VP_CRITICAL_PATH=1"
set "VP_SUBTITLE_BACKED_SHADOW=__SHADOW_ENABLED__"
set "VP_SUBTITLE_TOPOLOGY_REUSE=__TOPOLOGY_ENABLED__"
start "" "%~dp0VideoProcessor.exe"
'@
    $launcherOn = 'Start Topology TRIAL.cmd'
    $launcherOff = 'Start REFERENCE.cmd'
    $launcherShadow = 'Start Glyph SHADOW.cmd'
    $batchText = ($launcher -replace '\r?\n', [Environment]::NewLine) + [Environment]::NewLine
    [IO.File]::WriteAllText((Join-Path $payload $launcherOn), $batchText.Replace('__TOPOLOGY_ENABLED__','1').Replace('__SHADOW_ENABLED__','0'), [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText((Join-Path $payload $launcherOff), $batchText.Replace('__TOPOLOGY_ENABLED__','0').Replace('__SHADOW_ENABLED__','0'), [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText((Join-Path $payload $launcherShadow), $batchText.Replace('__TOPOLOGY_ENABLED__','0').Replace('__SHADOW_ENABLED__','1'), [Text.Encoding]::ASCII)

    $readme = @'
# VideoProcessor VP-0240 backed-cue trial

This isolated x64 Release test uses copies of your current configuration and
state. Close any other VideoProcessor player before launching. REFERENCE uses
the original detector. TOPOLOGY TRIAL enables the experimental exact-mask
component traversal cache; all other settings match REFERENCE. GLYPH SHADOW
enables experimental comparison and telemetry but does not skip grouping; it
is diagnostic and is not itself a speed optimization. All three use the same
binaries, native HDR peak analysis and shared diagnostics. Exit between runs
and save logs\vp.log before the next run. Compare the same settled scene and
profiles; exclude transitions and pauses.

Configuration and state may change during playback; .seed files preserve the
exact original copies. The isolated config enables [logging] debug: true for
diagnostics when needed; it changes no other config value. The live config is not
modified. Copied configuration can invoke its configured external actions.
Shader caches are seeded only after exact matching of each runtime-family DLL;
driver or shader changes may still require compilation. Both modes enable the
same previously tested cue-boundary trial and active attribution trace.

The player Config action resolves to the included config\VideoProcessorConfig.exe;
its private Qt/plugins, discovery DLL, VC runtime and output probe are included.
BUILD-IDENTITY.json records hashes and source. Live HDMI, physical scanout and
Config startup require separate verification; staging itself does not prove them.
'@
    Set-Content -LiteralPath (Join-Path $payload 'BACKED-CUE-README.md') -Value $readme -Encoding utf8NoBOM

    foreach ($seed in $cacheSeeds) {
        if ((Get-Sha256 $seed.source) -ne $seed.sha256 -or
            (Get-Sha256 (Join-Path $payload $seed.path)) -ne $seed.sha256) {
            throw "Shader cache changed while staging: $($seed.path)"
        }
    }
    foreach ($seed in $configurationSeeds) {
        if ((Get-Sha256 $seed.source) -ne $seed.initialSha256 -or
            (Get-Sha256 (Join-Path $payload $seed.path)) -ne $seed.stagedSha256 -or
            (Get-Sha256 (Join-Path $payload $seed.seedPath)) -ne $seed.initialSha256) {
            throw "Input settings or staged seed changed while staging: $($seed.path)"
        }
    }
    if ((Get-Sha256 $receiptPath) -ne $receiptHash -or (Get-Sha256 $expectedLog) -ne $buildLogHash) {
        throw 'The selected completed build receipt or its log changed while staging.'
    }

    $mutableFiles = @($cacheSeeds.path) + @($configurationSeeds.path)
    $files = @(Get-ChildItem -LiteralPath $payload -Recurse -File -Force | Sort-Object FullName | ForEach-Object {
        $relative = [IO.Path]::GetRelativePath($payload, $_.FullName)
        [ordered]@{
            path = $relative
            bytes = $_.Length
            sha256 = (Get-Sha256 $_.FullName)
            mutable = $mutableFiles -contains $relative
        }
    })
    $identity = [ordered]@{
        schemaVersion = 1
        sourceCommit = $ExpectedCommit
        parentCommit = $parent
        sourceBranch = $branch
        sourceRemote = $remote
        baselineCommit = $trialBaseline
        cacheSourceCommit = $priorRuntime
        nativeHdrBaseCommit = $nativeHdrBase
        configuration = 'x64 Release'
        toolset = 'v143 / 14.44.35207'
        testOnly = $true
        trialLauncher = $launcherOn
        referenceLauncher = $launcherOff
        shadowLauncher = $launcherShadow
        bundledLibplacebo = $priorIdentity.bundledLibplacebo
        sourcePatches = @([ordered]@{ path = 'source-changes.patch'; from = $trialBaseline; to = $ExpectedCommit })
        buildReceipts = @([ordered]@{
            path = "build-receipts\$BuildReceiptName"
            sourcePath = $receiptPath
            phase = $receipt.phase
            sha256 = $receiptHash
            logPath = $expectedLog
            logSha256 = $buildLogHash
            gitCommitEmbeddedInBuildReceipt = $false
            sourcePinBasis = 'Caller-selected completed clean-HEAD build; staging checks HEAD, phase receipt and per-binary runtime records.'
        })
        releaseBinaries = $releaseBinaries
        privateMicrosoftRuntime = $appLocalRuntime
        configurationSeed = $configurationSeeds
        cacheSeed = $cacheSeeds
        priorIdentityPath = 'build-receipts\cache-source-BUILD-IDENTITY.json'
        priorIdentitySha256 = $priorIdentityHash
        mutable = @($mutableFiles) + 'logs\'
        verification = [ordered]@{
            hashesAtStaging = $true
            configMenuTarget = 'config\VideoProcessorConfig.exe'
            configMenuTargetFoundInPlayerSource = $true
            configLaunchVerifiedByStager = $false
            playerLaunchVerifiedByStager = $false
            liveHdmiAndPhysicalScanoutVerifiedByStager = $false
        }
        identityExcludesItself = $true
        files = $files
    }
    $identity | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath (Join-Path $payload 'BUILD-IDENTITY.json') -Encoding utf8NoBOM

    Assert-CleanSource
    Assert-OrdinaryDirectory $artifactRoot
    Assert-OrdinaryDirectory $pendingRoot
    Assert-OrdinaryDirectory $payload
    Assert-StageAbsent
    if ([IO.Path]::GetFullPath($payload) -ne (Join-Path $artifactRoot ((Split-Path -Leaf $pendingRoot) + '\payload')) -or
        [IO.Path]::GetFullPath($finalRoot) -ne (Join-Path $artifactRoot 'backed-cue-test')) {
        throw 'The pending and final paths must remain inside the expected worktree artifacts directory.'
    }
    # Directory.Move fails if the destination already exists.
    [IO.Directory]::Move($payload, $finalRoot)
    [IO.Directory]::Delete($pendingRoot, $false)
    Write-Host "Staged $($files.Count) payload files at $finalRoot"
}
catch {
    Write-Warning "Staging failed. Any pending files are isolated under $pendingRoot."
    throw
}
finally {
    $buildLock.Dispose()
}
