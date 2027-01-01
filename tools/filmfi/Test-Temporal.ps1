# Standalone offscreen x64 Release checks. The temporal test needs the optional
# provider beside the harness. Shader coverage runs without the provider.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildRoot,
    [switch]$ShadersOnly,
    [switch]$ReadbackOnly,
    [string]$ShaderCache,
    [switch]$PrepareSeed
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$repo=Split-Path (Split-Path $PSScriptRoot)
$runtime=Join-Path $repo '3rdparty\libplacebo-beta'
$root=(Resolve-Path -LiteralPath $BuildRoot).Path
$plugin=Join-Path $root 'filmfi\VpFilmFi.dll'
if($ShadersOnly -and $ReadbackOnly){throw 'Choose either the shader or the readback test'}
$program=if($ShadersOnly){'ShaderSmoke'}elseif($ReadbackOnly){'ReadbackSmoke'}else{'TemporalSmoke'}
$needsProvider=!$ShadersOnly -and !$ReadbackOnly
if($needsProvider -and !(Test-Path -LiteralPath $plugin -PathType Leaf)){throw "Missing optional provider: $plugin"}
$arguments=@()
if($ShaderCache) {
    if(!$ShadersOnly){throw 'Use -ShaderCache with -ShadersOnly'}
    $arguments+= (Resolve-Path -LiteralPath $ShaderCache).Path
}
if($PrepareSeed) {
    if(!$ShadersOnly -or !$ShaderCache){throw 'PrepareSeed requires -ShadersOnly and -ShaderCache'}
    $prepared=Join-Path $root ("prepared-"+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
    $arguments+=$prepared
}
$vswhere=Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs=& $vswhere -latest -products '*' -version '[17.0,19.0)' -requires Microsoft.Component.MSBuild -property installationPath
if($LASTEXITCODE -ne 0 -or !$vs){throw 'Visual Studio and MSVC 14.44 are required.'}
$vc=Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$cmd=Join-Path $root "$program.cmd"
$report=Join-Path $root ("$program-"+(Get-Date -Format 'yyyyMMdd-HHmmss-fff')+'.log')
@"
@echo off
call "$vc" -vcvars_ver=14.44.35207 >nul
if errorlevel 1 exit /b 1
if not "%VCToolsVersion%"=="14.44.35207" exit /b 2
cl /nologo /MD /EHsc /std:c++17 /O2 /DNDEBUG /D_AFXDLL /D_UNICODE /DUNICODE /I"$repo\src\VideoProcessor-Lib" /I"$runtime\include" "$PSScriptRoot\$program.cpp" "$repo\src\VideoProcessor-Lib\DisplayRefreshRatePolicy.cpp" /link "$runtime\lib\libplacebo-388.lib" d3d11.lib dxgi.lib
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $cmd -Encoding ascii
$oldPath=$env:PATH
Push-Location -LiteralPath $root
try {
    "API 388 SHA256 $((Get-FileHash -LiteralPath (Join-Path $runtime 'bin\libplacebo-388.dll')).Hash)" | Set-Content -LiteralPath $report
    if($needsProvider){"FilmFI SHA256 $((Get-FileHash -LiteralPath $plugin).Hash)" | Add-Content -LiteralPath $report}
    if($ShaderCache){"Read-only seed SHA256 $((Get-FileHash -LiteralPath $arguments[0]).Hash)" | Add-Content -LiteralPath $report}
    & $cmd 2>&1 | Tee-Object -FilePath $report -Append
    if($LASTEXITCODE){throw "$program build failed with $LASTEXITCODE. See $report"}
    $env:PATH="$runtime\bin;$oldPath"
    & (Join-Path $root "$program.exe") @arguments 2>&1 | Tee-Object -FilePath $report -Append
    if($LASTEXITCODE){throw "$program failed with $LASTEXITCODE. See $report"}
    if($PrepareSeed) {
        $target=Join-Path $prepared 'VideoProcessorShaderCache.bin'
        $dlls=[ordered]@{}
        foreach($dll in Get-ChildItem (Join-Path $runtime 'bin') -File -Filter '*.dll'){
            $dlls[$dll.Name]=(Get-FileHash -LiteralPath $dll.FullName).Hash
        }
        [ordered]@{
            api=388; runtimeSha256=$dlls; source=$arguments[0]
            sourceSha256=(Get-FileHash -LiteralPath $arguments[0]).Hash
            seed=[ordered]@{path=$target; bytes=(Get-Item $target).Length; sha256=(Get-FileHash $target).Hash}
            testLog=$report; harnessSha256=(Get-FileHash (Join-Path $root "$program.exe")).Hash
        } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $prepared 'manifest.json') -Encoding utf8
        Write-Host "Verified cache saved in $prepared"
    }
    Write-Host "$program results saved in $report"
} finally { $env:PATH=$oldPath; Pop-Location }
