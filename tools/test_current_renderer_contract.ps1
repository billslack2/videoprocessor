[CmdletBinding()]
param([string]$RepositoryRoot = (Split-Path -Parent $PSScriptRoot))
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Require([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}
function Read-RepoText([string]$RelativePath) {
    $path = Join-Path $RepositoryRoot $RelativePath
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Required contract input is missing: $RelativePath"
    }
    Get-Content -LiteralPath $path -Raw
}

Require (-not (Test-Path -LiteralPath (Join-Path $RepositoryRoot 'tools/stage_subtitle_trial.ps1'))) 'Retired API-360 prototype stager must remain removed.'
Require (-not (Test-Path -LiteralPath (Join-Path $RepositoryRoot '3rdparty/libplacebo'))) 'Retired API-360 dependency tree must remain removed.'

$solution = Read-RepoText 'VideoProcessor.sln'
Require ($solution -match '(?m)^Project\([^\r\n]+\) = "VideoProcessor-VPRendererBeta",') `
    'The current 388 renderer project is missing from the solution.'
Require ($solution -notmatch '(?m)^Project\([^\r\n]+\) = "VideoProcessor-VPRenderer",') `
    'The retired API 360 renderer project remains in the solution.'

$build = Read-RepoText 'tools/build_release.ps1'
Require ($build -match "'VideoProcessor-VPRendererBeta'") `
    'The 388 renderer is not a standard Release target.'
Require ($build -notmatch "'VideoProcessor-VPRenderer'") `
    'The retired API 360 renderer is still a standard Release target.'

$manifest = Get-Content -LiteralPath (Join-Path $RepositoryRoot 'packaging/release-manifest.json') -Raw |
    ConvertFrom-Json
Require ($manifest.canonicalPluginDirectory -eq 'vprenderer-beta') `
    'The release manifest does not identify the 388 plugin directory as canonical.'
$destinations = @($manifest.files | ForEach-Object { $_.destination })
Require ($destinations -contains 'vprenderer-beta/VideoProcessorVPRendererBeta.dll') `
    'The 388 plugin is missing from the release manifest.'
Require ($destinations -contains 'vprenderer-beta/libplacebo-388.dll') `
    'The API 388 runtime is missing from the release manifest.'
Require (-not @($destinations | Where-Object { $_ -match '^vprenderer/' }).Count) `
    'The release manifest still ships the retired vprenderer family.'
Require (-not @($destinations | Where-Object { $_ -match 'libplacebo-360\.dll$' }).Count) `
    'The release manifest still ships libplacebo API 360.'
Require (-not @($manifest.files | Where-Object { $_.sourceRoot -eq 'libplacebo' }).Count) `
    'The release manifest still sources files from the API 360 dependency tree.'
$buildArtifacts = @($manifest.vcRuntime.buildArtifacts)
Require ($buildArtifacts -contains 'vprenderer-beta/VideoProcessorVPRendererBeta.dll') `
    'The x64 Release identity does not hash the 388 plugin.'
Require (-not @($buildArtifacts | Where-Object { $_ -eq 'vprenderer/VideoProcessorVPRenderer.dll' }).Count) `
    'The x64 Release identity still hashes the retired plugin.'
$observerFiles = @('VideoProcessorDisplayObserver.exe', 'VideoProcessorVPRendererScene.dll', 'VideoProcessorSceneObserver.exe')
foreach ($file in $observerFiles) {
    $relative = "vprenderer-beta/$file"
    Require ($destinations -contains $relative -and $buildArtifacts -contains $relative) "Missing renderer runtime or build identity for $file"
}
Require ($destinations -contains 'vprenderer-beta/third_party_licenses/PresentMon-LICENSE.txt') 'Missing PresentMon license.'
$cachePaths = @($manifest.mutableArtifacts | Where-Object { $_.path -match 'VideoProcessorShaderCache\.bin$' } |
    ForEach-Object { $_.path })
Require ($cachePaths.Count -eq 1 -and $cachePaths[0] -eq 'vprenderer-beta/VideoProcessorShaderCache.bin') `
    'The manifest must identify only the API 388 shader cache.'

$package = Read-RepoText 'tools/package_release.ps1'
Require ($package -notmatch 'libplacebo-360|sourceRoots\s*=\s*@\{[^}]*libplacebo\s*=') `
    'Release packaging still consumes the API 360 runtime tree.'
$installer = Read-RepoText 'tools/build_installer.ps1'
Require ($installer -notmatch 'vprenderer/VideoProcessorVPRenderer\.dll') `
    'The installer receipt still includes the retired plugin.'
Require ($installer -match 'Get-VpInstallerBuildPaths') `
    'The installer receipt must use the packaged source-built binaries.'
. (Join-Path $RepositoryRoot 'tools/installer_build_identity.ps1')
$receiptPaths = @(Get-VpInstallerBuildPaths $manifest)
Require ($receiptPaths -contains 'vprenderer-beta/VideoProcessorVPRendererBeta.dll') `
    'The installer receipt omits the 388 plugin.'
Require ($receiptPaths -contains 'VideoProcessorOutputProbe.exe' -and $destinations -contains 'VideoProcessorOutputProbe.exe') `
    'The installer and portable payload must contain the matching root output probe.'
foreach ($relative in @('tools/stage_vp0240_ar_trial.ps1',
        'tools/stage_vp0240_backed_trial.ps1')) {
    $stager = Read-RepoText $relative
    Require ($stager -notmatch "vprenderer\\VideoProcessorVPRenderer\.dll|vprenderer\s*=\s*libplacebo") `
        "$relative still stages the retired renderer family."
    Require ($stager -match 'vprenderer-beta') `
        "$relative does not stage the 388 plugin family."
}

$layout = Read-RepoText 'src/VideoProcessor-Lib/vprenderer/OptionalRendererLayout.h'
Require ($layout -notmatch 'libplacebo-360|bool\s+beta') `
    'OptionalRendererLayout still exposes API 360 or a family selector.'
Require ($layout -match 'libplacebo-388\.dll' -and $layout -match 'VideoProcessorVPRendererBeta\.dll' -and
    $layout -match 'vprenderer-beta') 'OptionalRendererLayout does not resolve only the 388 runtime.'
$rendererId = Read-RepoText 'src/VideoProcessor-Lib/RendererId.h'
Require ($rendererId -notmatch 'libplaceboBeta|Libplacebo\(bool|IsLibplaceboAvailable\(bool') `
    'RendererId still exposes a legacy renderer-family selector.'
$rendererSource = Read-RepoText 'src/VideoProcessor-Lib/vprenderer/LibplaceboVideoRenderer.cpp'
$rendererParameters = Read-RepoText 'src/VideoProcessor-Lib/vprenderer/LibplaceboRenderParameters.cpp'
Require (($rendererSource + $rendererParameters) -notmatch 'libplacebo-360\.dll') `
    'A production runtime lookup still references API 360.'
$proxyHeader = Read-RepoText 'src/VideoProcessor-Lib/vprenderer/LibplaceboPluginVideoRenderer.h'
$proxySource = Read-RepoText 'src/VideoProcessor-Lib/vprenderer/LibplaceboPluginVideoRenderer.cpp'
Require (($proxyHeader + $proxySource) -notmatch 'bool\s+beta|GetPlugin\(\s*false\s*\)|libplacebo-360\.dll') `
    'The renderer proxy still exposes a legacy-family fallback.'
Require ($rendererSource -match 'vprenderer-beta\\\\VideoProcessorShaderCache\.bin' -and
    $rendererSource -notmatch 'vprenderer\\\\VideoProcessorShaderCache\.bin') `
    'The renderer cache path is not exclusively the 388 family.'
$configSource = Read-RepoText 'src/VideoProcessor-Config/ConfigEditorWindow.cpp'
Require ($configSource -match 'vprenderer-beta' -and
    $configSource -notmatch '(?:absoluteDir\(\)|cacheDirectory|rendererDirectory)\.filePath\(\s*QStringLiteral\("vprenderer"\)') `
    'Config shader-cache actions still target a retired family.'

$configTests = Read-RepoText 'src/VideoProcessor-ConfigTests/ConfigEditorWindowTests.cpp'
Require ($configTests -match 'findData\("VP Renderer \(Legacy\)"\)\s*<\s*0' -and
    $configTests -match 'findData\("VP Renderer \(Beta\)"\)\s*<\s*0') `
    'Config tests do not prove old aliases migrate without offering old renderer choices.'
Require ($configTests -match 'selectedCache\(directory\.filePath\(promoted\s*\?\s*"vprenderer-beta"') `
    'Config cache-clear tests do not target the 388 cache as the selected renderer.'

Write-Host 'Current renderer contract: only libplacebo API 388 is built, packaged, staged, offered, cached and resolved.'
$layoutDoc=Read-RepoText 'docs/VP-0107_RELEASE_LAYOUT.md'
Require ($layoutDoc -match 'libplacebo-388\.dll' -and $layoutDoc -notmatch 'libplacebo-360\.dll|VideoProcessorVPRenderer\.dll') 'Shipped release layout must document only API 388.'
Require ((Read-RepoText 'VideoProcessor.cfg') -notmatch 'Legacy\) keeps 7\.360') 'Sample configuration still claims a legacy backend is selectable.'
Require ((Read-RepoText 'packaging/release-manifest.json') -notmatch 'VideoProcessorVPRenderer\.dll') 'Manifest descriptions still name the retired plugin.'
