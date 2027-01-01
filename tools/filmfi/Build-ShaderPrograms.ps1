#requires -Version 7.4
# Offline API 388 D3D11 program generation. Use a dedicated build directory.
# Core exercises the measured 16-program Reconstruction worker. Movie adds
# Movie and TV, PQ and SDR, direct and FilmFI. Extended adds Smooth Motion,
# interlaced preparation and full-range/P010 combinations. Seed only from
# trusted output. programs.bin is a raw pl_cache, including possible LUTs.
# Resume by pointing -Seed at programs.bin. -Verify leaves that file unchanged
# and fails if any selected DXBC program was missing or needed translation.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildRoot,
    [ValidateSet('Core','Movie','Extended')][string]$Mode='Core',
    [string]$Seed,
    [switch]$Verify,
    [switch]$VerifyBundle,
    [switch]$Warp,
    [ValidateSet('Native','11_0','11_1','12_0','12_1')][string]$FeatureLevel='Native',
    [switch]$NoBuild,
    [switch]$BuildOnly
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$repo=Split-Path (Split-Path $PSScriptRoot)
$runtime=Join-Path $repo '3rdparty\libplacebo-beta'
if($VerifyBundle){
    if($Seed){throw 'Bundle verification uses the checked-in seed.'}
    $Seed=Join-Path $repo 'shaders\precompiled\api388-v1\Programs.bin'
    $Verify=$true
}
if($Verify -and !$Seed){throw 'Verification requires -Seed.'}
if($BuildOnly -and ($NoBuild -or $Verify)){throw 'Use -BuildOnly separately.'}
if($Seed){$Seed=(Resolve-Path -LiteralPath $Seed).Path}else{$Seed='-'}
$private=[IO.Directory]::CreateDirectory($BuildRoot).FullName
$output=Join-Path $private 'programs.bin'
if(!$BuildOnly -and !$Verify -and (Test-Path -LiteralPath $output) -and $Seed -ne $output){
    throw "Use a new build directory or resume with -Seed '$output'."
}
if(Test-Path -LiteralPath (Join-Path $private 'VideoProcessor.exe')){
    throw 'Use a dedicated tool directory, separate from the player.'
}
$executable=Join-Path $private 'PrecompileShaders.exe'
Push-Location -LiteralPath $private
try {
    if(!$NoBuild){
        $vswhere=Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
        $vs=& $vswhere -latest -products '*' -version '[17.0,19.0)' -requires Microsoft.Component.MSBuild -property installationPath
        if($LASTEXITCODE -or !$vs){throw 'MSVC 14.44.35207 with MFC is required.'}
        $vc=Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
        $cmd=Join-Path $private 'build.cmd'
@"
@echo off
call "$vc" -vcvars_ver=14.44.35207 >nul
if errorlevel 1 exit /b 1
if not "%VCToolsVersion%"=="14.44.35207" exit /b 2
cl /nologo /MD /EHsc /std:c++17 /O2 /DNDEBUG /D_AFXDLL /D_UNICODE /DUNICODE /I"$repo\src\VideoProcessor-Lib" /I"$runtime\include" "$PSScriptRoot\PrecompileShaders.cpp" /link "$runtime\lib\libplacebo-388.lib" d3d11.lib dxgi.lib ole32.lib bcrypt.lib
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $cmd -Encoding ascii
        & $cmd
        if($LASTEXITCODE){throw "Shader tool build failed in $private."}
    }
    foreach($file in Get-ChildItem -LiteralPath "$runtime\bin" -Filter '*.dll' -File){
        $target=Join-Path $private $file.Name
        if(!$NoBuild){Copy-Item -LiteralPath $file.FullName -Destination $target -Force}
        if((Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash){
            throw "Private runtime mismatch in $target"
        }
    }
    if(!$NoBuild){
        $bundle='precompiled\api388-v1'
        $null=New-Item -ItemType Directory -Force -Path "$private\$bundle"
        Copy-Item -LiteralPath "$repo\shaders\$bundle\Programs.bin" -Destination "$private\$bundle" -Force
    }
    if($BuildOnly){return}
    if(Get-Process VideoProcessor -ErrorAction SilentlyContinue){
        throw 'Stop playback before running this offline workload, including on WARP.'
    }
    $index=@{Core=0; Movie=1; Extended=2}[$Mode]
    $level=@{Native=0; '11_0'=0xb000; '11_1'=0xb100; '12_0'=0xc000; '12_1'=0xc100}[$FeatureLevel]
    $log=Join-Path $private ("{0}-{1}-{2:yyyyMMdd-HHmmss-fff}.log" -f $Mode,$FeatureLevel,(Get-Date))
    & $executable $Seed $index ([int]$Verify.IsPresent+[int]$VerifyBundle.IsPresent) ([int]$Warp.IsPresent) $level 2>&1 |
        Tee-Object -FilePath $log
    if($LASTEXITCODE){throw "Shader tool failed, see $log"}
    if(!$Verify){Get-FileHash -LiteralPath $output}
} finally {
    Pop-Location
}
