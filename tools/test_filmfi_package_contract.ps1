# Verify the FilmFI release allowlist independently of the package manifest.
# The positive end-to-end cases run on the actual setup stage and portable ZIP.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'runtime_packaging.ps1')
$manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\packaging\release-manifest.json') -Raw | ConvertFrom-Json
$provider = 'filmfi/VpFilmFi.dll'
$required = @(
    $provider, 'filmfi/README.txt', 'filmfi/LICENSE.txt', 'filmfi/python313.dll',
    'filmfi/tensorrt_onnxparser_rtx_1_8.dll', 'filmfi/tensorrt_rtx_1_8.dll',
    'filmfi/licenses/CUDA.txt', 'filmfi/licenses/DirectShow BaseClasses.txt',
    'filmfi/licenses/IFRNet.txt', 'filmfi/licenses/LICENSES.txt',
    'filmfi/licenses/TensorRT for RTX - acknowledgements.txt',
    'filmfi/models/ifrnetl_enc.onnx', 'filmfi/models/ifrnetl_flow.onnx',
    'filmfi/python/CPython-LICENSE.txt', 'filmfi/python/NVIDIA-Bindings-LICENSE.txt',
    'filmfi/python/python313.zip', 'filmfi/python/tensorrt_rtx.cp313-win_amd64.pyd',
    'filmfi/python/vp_filmfi_engine.py'
)
$files = @($manifest.files | Where-Object { $_.destination -like 'filmfi/*' })
if (($manifest.vcRuntime.buildArtifacts -cnotcontains $provider) -or
    (Compare-Object $required $files.destination -CaseSensitive)) {
    throw 'FilmFI distribution inventory changed. Review all private binaries, models and notices.'
}
$hashes = @{}
foreach ($item in $files) {
    if ($item.sourceRoot -ne 'build' -or $item.source -cne $item.destination) {
        throw "Incorrect release input for $($item.destination)"
    }
    if ($item.destination -notin $provider, 'filmfi/README.txt', 'filmfi/python/vp_filmfi_engine.py' -and
        $item.sha256 -notmatch '^[a-f0-9]{64}$') { throw "Missing pin: $($item.destination)" }
    $hashes[$item.destination] = 'a' * 64
}
Assert-VpFilmFiPaths -Paths $manifest.files.destination -Hashes $hashes
$ownership = @($required | ForEach-Object { [pscustomobject]@{ path=$_; policy='managed'; sha256=$hashes[$_] } })
Assert-VpFilmFiOwnership $ownership $hashes

function Assert-Rejected([scriptblock]$Action, [string]$Reason) {
    try { & $Action } catch {
        if ($_.Exception.Message -notlike "*$Reason*") { throw }
        return
    }
    throw "FilmFI packaging accepted an invalid fixture. Expected $Reason."
}
foreach ($missing in $required) {
    Assert-Rejected { Assert-VpFilmFiPaths ($required -ne $missing) $hashes } "Missing FilmFI file: $missing"
}
foreach ($extra in 'filmfi/engines/', 'filmfi\engines\plan', 'filmfi/plan.engine',
    'other/plan.engine.cache', 'vprenderer-beta/VideoProcessorShaderCache.bin') {
    Assert-Rejected { Assert-VpFilmFiPaths ($required + $extra) $hashes } 'Machine-specific cache'
}
Assert-Rejected { Assert-VpFilmFiPaths ($required + $provider.ToUpperInvariant()) $hashes } 'duplicate FilmFI'
Assert-Rejected { Assert-VpFilmFiPaths ($required + 'filmfi/old.dll') $hashes } 'Unexpected'
Assert-Rejected { Assert-VpFilmFiOwnership ($ownership | Where-Object path -ne $provider) $hashes } 'Missing FilmFI'
$ownership[0].policy = 'seed'
Assert-Rejected { Assert-VpFilmFiOwnership $ownership $hashes } 'manifest mismatch'
$ownership[0].policy = 'managed'
$ownership[0].sha256 = 'b' * 64
Assert-Rejected { Assert-VpFilmFiOwnership $ownership $hashes } 'manifest mismatch'
Write-Host "PASS FilmFI release inventory, setup ownership, missing files and local cache exclusions."
