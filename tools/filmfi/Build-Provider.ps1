[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildRoot,
    [Parameter(Mandatory)][string]$FilmFiSource,
    [string]$CudaRoot,
    [string]$TensorRtRoot,
    [switch]$Smoke
)
$ErrorActionPreference='Stop'
$repo=Split-Path (Split-Path $PSScriptRoot)
if ((git -C $FilmFiSource rev-parse HEAD) -ne '9fb8556ab66f8b7520217175a7447c7361b8c300' -or
    (git --no-optional-locks -C $FilmFiSource status --porcelain)) {throw 'Provide clean FilmFI v0.9.6 source.'}
$release=Join-Path $BuildRoot 'upstream\FilmFI-0.9.6'
$package=Join-Path $BuildRoot 'FilmFI-0.9.6.zip'
if ((Get-FileHash -LiteralPath $package).Hash -ne 'F0F3FFE553101556DE638F2D34EA4C2FC2ACE87B254BFCBB3D8433BC8A29A7AA') {
    throw 'FilmFI release hash mismatch'
}
Expand-Archive -LiteralPath $package -DestinationPath "$BuildRoot\upstream" -Force
$dest=Join-Path $BuildRoot 'filmfi'
$obj=Join-Path $BuildRoot 'provider-obj'
New-Item -ItemType Directory -Force -Path $dest,$obj | Out-Null
foreach($part in 'models','licenses','LICENSE.txt','tensorrt_rtx_1_8.dll','tensorrt_onnxparser_rtx_1_8.dll'){
    Copy-Item -LiteralPath (Join-Path $release $part) -Destination $dest -Recurse -Force
}
if(!$CudaRoot){$CudaRoot=Join-Path $BuildRoot 'sdk\cuda-13.5'}
$vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs=& $vswhere -latest -products '*' -version '[17.0,19.0)' -requires Microsoft.Component.MSBuild -property installationPath
$vc=Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$core=Join-Path $FilmFiSource 'filter\core'
$src=Join-Path $FilmFiSource 'filter\src'
$api=Join-Path $repo 'src\VideoProcessor-Lib\vprenderer'
$prepare=@"
@echo off
call "$vc" -vcvars_ver=14.44.35207 >nul
if errorlevel 1 exit /b 1
if not "%VCToolsVersion%"=="14.44.35207" exit /b 2
set "PATH=$CudaRoot\bin;%PATH%"
"@
function Invoke-ProviderCommand([string]$name,[string]$line){
    $batch=Join-Path $obj "$name.cmd"
    "$prepare`r`n$line`r`nexit /b %errorlevel%" | Set-Content -LiteralPath $batch -Encoding ascii
    & $batch
    if($LASTEXITCODE){throw "FilmFI $name failed with $LASTEXITCODE"}
}
Push-Location $obj
try {
    $sources=@("$core\film_core.cpp","$core\texture_reader.cpp","$core\texture_writer.cpp","$core\plane_device.cpp","$core\frame_download.cpp","$src\policy.cpp","$PSScriptRoot\Provider.cpp")
    if($TensorRtRoot){
        $sources+="$core\trt_engine.cpp"
        $engineInclude="/I`"$TensorRtRoot\include`""
        $engineLib="/libpath:`"$TensorRtRoot\lib`" tensorrt_rtx_1_8.lib tensorrt_onnxparser_rtx_1_8.lib"
    } else {
        & "$PSScriptRoot\Prepare-PythonEngine.ps1" -BuildRoot $BuildRoot
        $python=Join-Path $BuildRoot 'sdk\python-3.13.17\tools'
        $sources+="$PSScriptRoot\PythonEngine.cpp"
        $engineInclude="/I`"$python\include`""
        $engineLib="/libpath:`"$python\libs`" python313.lib"
    }
    # Turing, Ampere, Ada and Blackwell kernels plus PTX for newer devices.
    # Compile both translation units together on every provider build. Timestamps
    # alone cannot detect changes to headers, architectures or compiler flags.
    $targets='-gencode=arch=compute_75,code=sm_75 -gencode=arch=compute_80,code=sm_80 -gencode=arch=compute_86,code=[sm_86,compute_86] -gencode=arch=compute_89,code=sm_89 -gencode=arch=compute_120,code=sm_120'
    foreach($cu in "$core\kernels.cu","$PSScriptRoot\Rgb.cu"){
        $name=[IO.Path]::GetFileNameWithoutExtension($cu)
        Invoke-ProviderCommand $name "nvcc -std=c++17 -O3 $targets -Xcompiler=/MD -I`"$core`" -c `"$cu`" -o $name.obj"
    }
    $cpp=($sources | ForEach-Object {'"'+$_+'"'}) -join ' '
    Invoke-ProviderCommand 'provider' @"
cl /nologo /LD /DNOMINMAX /MD /EHsc /std:c++17 /O2 /Gy /I"$CudaRoot\include" /I"$core" /I"$src" /I"$api" $engineInclude $cpp kernels.obj Rgb.obj /link /OPT:REF /IMPLIB:VpFilmFi.lib /libpath:"$CudaRoot\lib\x64" cudart_static.lib $engineLib d3d11.lib d3dcompiler.lib dxgi.lib dxguid.lib /out:"$dest\VpFilmFi.dll"
"@
    if($Smoke){
        Invoke-ProviderCommand 'smoke' "cl /nologo /MD /EHsc /std:c++17 /O2 /I`"$api`" `"$PSScriptRoot\ProviderSmoke.cpp`" /link d3d11.lib dxgi.lib"
        & .\ProviderSmoke.exe $dest
        if($LASTEXITCODE){throw "FilmFI GPU smoke failed with $LASTEXITCODE"}
    }
} finally {Pop-Location}
