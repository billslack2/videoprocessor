# Build-only validates source expansion without creating a GPU device.
# Full generation exercises the production offscreen D3D11 worker and writes
# intermediate API 388 records for the shader packer, never a live cache.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildRoot,
    [string]$Seed,
    [switch]$Verify,
    [switch]$Extended,
    [ValidateSet('Native','11_0','11_1','12_0','12_1')][string]$FeatureLevel='Native',
    [switch]$BuildOnly,
    [switch]$NoBuild
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$repo=Split-Path (Split-Path $PSScriptRoot)
$runtime=Join-Path $repo '3rdparty\libplacebo-beta'
$root=[IO.Directory]::CreateDirectory($BuildRoot).FullName
$program=Join-Path $root 'NlsPrecompile.exe'
$target=Join-Path $root 'NlsPrecompile.bin'
$shaders=Join-Path $repo 'shaders'
if($Verify -and !$Seed){throw 'Verification requires -Seed.'}
if($Seed){$Seed=(Resolve-Path -LiteralPath $Seed).Path}else{$Seed='-'}
if(Test-Path -LiteralPath (Join-Path $root 'VideoProcessor.exe')){
    throw 'Use a dedicated tool directory separate from the player.'
}
Push-Location -LiteralPath $root
try {
    if(!$NoBuild) {
        $vswhere=Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
        $vs=& $vswhere -latest -products '*' -version '[17.0,19.0)' -requires Microsoft.Component.MSBuild -property installationPath
        if($LASTEXITCODE -ne 0 -or !$vs){throw 'Visual Studio and MSVC 14.44 are required.'}
        $vc=Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
        $cmd=Join-Path $root 'NlsPrecompile.cmd'
        @"
@echo off
call "$vc" -vcvars_ver=14.44.35207 >nul
if errorlevel 1 exit /b 1
if not "%VCToolsVersion%"=="14.44.35207" exit /b 2
cl /nologo /MD /EHsc /std:c++17 /O2 /DNDEBUG /D_UNICODE /DUNICODE /I"$repo\src\VideoProcessor-Lib" /I"$runtime\include" "$PSScriptRoot\NlsPrecompile.cpp" /link "$runtime\lib\libplacebo-388.lib" ole32.lib d3d11.lib dxgi.lib
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $cmd -Encoding ascii
        & $cmd
        if($LASTEXITCODE){throw "NLS precompiler build failed with $LASTEXITCODE"}
    }
    foreach($file in Get-ChildItem -LiteralPath "$runtime\bin" -Filter '*.dll' -File){
        $dll=Join-Path $root $file.Name
        if(!$NoBuild){Copy-Item -LiteralPath $file.FullName -Destination $dll -Force}
        if((Get-FileHash -LiteralPath $dll).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash){
            throw "Private runtime mismatch in $dll"
        }
    }
    if($BuildOnly){
        & $program $shaders --check-source
        if($LASTEXITCODE){throw 'NLS source expansion failed'}
        return
    }
    if(Get-Process VideoProcessor -ErrorAction SilentlyContinue){
        throw 'Stop playback before running offline NLS generation.'
    }
    $level=@{Native=0; '11_0'=0xb000; '11_1'=0xb100; '12_0'=0xc000; '12_1'=0xc100}[$FeatureLevel]
    $log=Join-Path $root ("NLS-{0}-{1:yyyyMMdd-HHmmss-fff}.log" -f $FeatureLevel,(Get-Date))
    & $program $shaders $target $Seed ([int]$Verify.IsPresent) $level ([int]$Extended.IsPresent) 2>&1 |
        Tee-Object -FilePath $log
    if($LASTEXITCODE){throw "NLS precompiler failed, see $log"}
    if(!$Verify){Get-FileHash -LiteralPath $target}
} finally {
    Pop-Location
}
