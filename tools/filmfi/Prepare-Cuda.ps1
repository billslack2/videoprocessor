# Unpack the command-line CUDA toolchain for the optional FilmFI plug-in.
# No CUDA installation, driver updates or global PATH changes.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$BuildRoot)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$sdk=Join-Path ([IO.Path]::GetFullPath($BuildRoot)) 'sdk'
$archives=Join-Path $sdk 'cuda-archives'
$kit=Join-Path $sdk 'cuda-13.5'
$null=New-Item -ItemType Directory -Force -Path $archives,$kit
function Get-CudaPackage([string]$relative,[string]$sha256) {
    $path=Join-Path $archives (Split-Path -Leaf $relative)
    if ($env:VP_FILMFI_DOWNLOADS -and !(Test-Path -LiteralPath $path)) {
        $cached=Join-Path $env:VP_FILMFI_DOWNLOADS ('sdk\cuda-archives\'+[IO.Path]::GetFileName($path))
        if (Test-Path -LiteralPath $cached -PathType Leaf) {
            Copy-Item -LiteralPath $cached -Destination $path
        }
    }
    if(!(Test-Path -LiteralPath $path)){
        curl.exe --fail --silent --show-error --location "https://developer.download.nvidia.com/compute/cuda/redist/$relative" --output $path
        if($LASTEXITCODE){throw "Download failed for $relative"}
    }
    if((Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash -ne $sha256){
        throw "CUDA checksum mismatch for $relative"
    }
    return $path
}

$manifest=Get-CudaPackage 'redistrib_13.5.0.json' '401529e951b845788177f999c0756c520c4d0db1cd4cd05c0a295e331884b596'
$packages=Get-Content -Raw -LiteralPath $manifest | ConvertFrom-Json
foreach($name in 'cccl','cuda_crt','cuda_cudart','cuda_nvcc','libnvvm'){
    $component=$packages.$name.'windows-x86_64'
    $archive=Get-CudaPackage $component.relative_path $component.sha256
    tar.exe -xf $archive --strip-components 1 -C $kit
    if($LASTEXITCODE){throw "Extraction failed for $name"}
}
& (Join-Path $kit 'bin\nvcc.exe') --version
if($LASTEXITCODE){throw 'CUDA compiler failed to start'}
Write-Host "Private CUDA toolkit at $kit"
