# Build a standalone x64 Release harness next to the optional provider.
# Run Build-Provider.ps1 -Smoke first to verify the provider and warm its engines.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$BuildRoot)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$repo=Split-Path (Split-Path $PSScriptRoot)
$runtime=Join-Path $repo '3rdparty\libplacebo-beta'
$root=(Resolve-Path -LiteralPath $BuildRoot).Path
$plugin=Join-Path $root 'filmfi\VpFilmFi.dll'
if(!(Test-Path -LiteralPath $plugin -PathType Leaf)){throw "Missing optional provider: $plugin"}
$vswhere=Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs=& $vswhere -latest -products '*' -version '[17.0,19.0)' -requires Microsoft.Component.MSBuild -property installationPath
if($LASTEXITCODE -ne 0 -or !$vs){throw 'Visual Studio and MSVC 14.44 are required.'}
$vc=Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$cmd=Join-Path $root 'TemporalSmoke.cmd'
$report=Join-Path $root ('TemporalSmoke-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff')+'.log')
@"
@echo off
call "$vc" -vcvars_ver=14.44.35207 >nul
if errorlevel 1 exit /b 1
if not "%VCToolsVersion%"=="14.44.35207" exit /b 2
cl /nologo /MD /EHsc /std:c++17 /O2 /DNDEBUG /D_AFXDLL /D_UNICODE /DUNICODE /I"$repo\src\VideoProcessor-Lib" /I"$runtime\include" "$PSScriptRoot\TemporalSmoke.cpp" /link "$runtime\lib\libplacebo-388.lib" d3d11.lib dxgi.lib
if errorlevel 1 exit /b %errorlevel%
set "PATH=$runtime\bin;%PATH%"
TemporalSmoke.exe
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $cmd -Encoding ascii
Push-Location -LiteralPath $root
try {
    "FilmFI SHA256 $((Get-FileHash -LiteralPath $plugin).Hash)" | Set-Content -LiteralPath $report
    "API 388 SHA256 $((Get-FileHash -LiteralPath (Join-Path $runtime 'bin\libplacebo-388.dll')).Hash)" | Add-Content -LiteralPath $report
    & $cmd 2>&1 | Tee-Object -FilePath $report -Append
    if($LASTEXITCODE){throw "Temporal FilmFI smoke failed with $LASTEXITCODE. See $report"}
    Write-Host "Temporal FilmFI results saved in $report"
} finally { Pop-Location }
