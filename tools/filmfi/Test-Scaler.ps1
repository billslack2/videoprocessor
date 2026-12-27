#requires -Version 7.4
# Separate processes deliberately load the same EXE beside different private
# API 388 DLLs. All caches are in memory. There is no capture or swap chain.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildRoot,
    [Parameter(Mandatory)][string]$ReferenceBin,
    [string]$CandidateBin,
    [switch]$Hardware,
    [switch]$Uhd
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$repo=Split-Path (Split-Path $PSScriptRoot)
$runtime=Join-Path $repo '3rdparty\libplacebo-beta'
if(!$CandidateBin){$CandidateBin=Join-Path $runtime 'bin'}
# WARP also competes for CPU time with live capture and presentation.
function Assert-ScalerPlayerIdle {
    if(Get-Process VideoProcessor -ErrorAction SilentlyContinue){
        throw 'VideoProcessor is active. Run this benchmark with playback stopped, including in software mode.'
    }
}
Assert-ScalerPlayerIdle
$bins=[ordered]@{
    reference=(Resolve-Path -LiteralPath $ReferenceBin).Path
    candidate=(Resolve-Path -LiteralPath $CandidateBin).Path
}
$private=Join-Path (Resolve-Path -LiteralPath $BuildRoot).Path ('scaler-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $private|Out-Null
$vswhere=Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs=& $vswhere -latest -products '*' -version '[17.0,19.0)' -requires Microsoft.Component.MSBuild -property installationPath
if($LASTEXITCODE -or !$vs){throw 'MSVC 14.44.35207 is required.'}
$vc=Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$cmd=Join-Path $private 'build.cmd'
@"
@echo off
call "$vc" -vcvars_ver=14.44.35207 >nul
if errorlevel 1 exit /b 1
if not "%VCToolsVersion%"=="14.44.35207" exit /b 2
cl /nologo /MD /EHsc /std:c++17 /O2 /DNDEBUG /I"$runtime\include" "$PSScriptRoot\ScalerSmoke.cpp" /link "$runtime\lib\libplacebo-388.lib" d3d11.lib dxgi.lib bcrypt.lib
exit /b %errorlevel%
"@|Set-Content -LiteralPath $cmd -Encoding ascii
Push-Location $private
try{
    & $cmd
    if($LASTEXITCODE){throw "Scaler harness compilation failed in $private"}
    $manifest=@()
    foreach($name in $bins.Keys){
        [void](New-Item -ItemType Directory -Path $name)
        Copy-Item -LiteralPath '.\ScalerSmoke.exe' -Destination $name
        foreach($file in Get-ChildItem -LiteralPath "$runtime\bin" -Filter '*.dll' -File){
            $src=Join-Path $bins[$name] $file.Name
            $sha=(Get-FileHash -LiteralPath $src).Hash
            if($file.Name -ne 'libplacebo-388.dll' -and $sha -ne (Get-FileHash -LiteralPath $file.FullName).Hash){
                throw "Dependency mismatch in $src"
            }
            Copy-Item -LiteralPath $src -Destination $name
            if((Get-FileHash -LiteralPath (Join-Path $name $file.Name)).Hash -ne $sha){throw $src}
            $manifest+=[pscustomobject]@{version=$name;file=$src;sha256=$sha}
        }
    }
    $manifest|Export-Csv -LiteralPath 'runtime.csv' -NoTypeInformation
    $results=@()
    $runs=@('lanczos','catmull','lanczos-float','catmull-float')
    if($Uhd){$runs+=@('lanczos-4k','catmull-float-4k')}
    foreach($caseName in $runs){
        $flags=@()
        if(!$Hardware){$flags+='--warp'}
        if($caseName -like 'catmull*'){$flags+='--catmull'}
        if($caseName -like '*float*'){$flags+='--float'}
        $uhdCase=$caseName.EndsWith('4k')
        if($uhdCase){$flags+=@('--4k','--dynamic-only','--extreme')}
        $baseline=@()
        foreach($name in $bins.Keys){
            Assert-ScalerPlayerIdle
            $log=Join-Path $private "$name\$caseName.log"
            & (Join-Path $private "$name\ScalerSmoke.exe") @flags *> $log
            if($LASTEXITCODE){throw "$name failed, see $log"}
            $lines=Get-Content -LiteralPath $log
            if(!$lines[1].StartsWith("DLL path=$private\$name\libplacebo-388.dll ", [StringComparison]::OrdinalIgnoreCase)){throw "Incorrect library in $log"}
            $checks=@($lines -match '^(PIXELS |KEYS mode=static )')
            $expected=if($uhdCase){34*3}else{31*3*2+1}
            if($checks.Count -ne $expected){throw "Incomplete output in $log"}
            if($name -eq 'reference'){$baseline=$checks}
            elseif(Compare-Object $baseline $checks -SyncWindow 0){throw "Output or static key mismatch in $log"}
            $summary=@($lines -match '^SUMMARY mode=dynamic ')
            if($summary.Count -ne 3){throw "Missing results in $log"}
            foreach($line in $summary){
                $r=[ordered]@{case=$caseName;version=$name}
                foreach($m in [regex]::Matches($line,'(\w+)=(\S+)')){$r[$m.Groups[1].Value]=$m.Groups[2].Value}
                $results+=[pscustomobject]$r
                if($name -eq 'reference' -and $r.phase -eq 'cold' -and [int]$r.objects -lt 10){
                    throw 'Expected the unmodified API 388 reference before the dynamic scaler change.'
                }
                if($name -eq 'candidate' -and ([int]$r.objects -ne 4 -or
                    ($r.phase -eq 'cold' -and ([int]$r.hits -ne 0 -or [int]$r.translations -ne 8)) -or
                    ($r.phase -eq 'repeat' -and [int]$r.hits -ne 0) -or
                    ($r.phase -eq 'reload' -and [int]$r.hits -ne 4))){
                    throw "Unexpected pass creation or cache lookup count in $log"
                }
            }
        }
        Write-Host "PASS $caseName ($expected comparisons)"
    }
    $results|Export-Csv -LiteralPath 'results.csv' -NoTypeInformation
    Write-Host "Results in $private"
}finally{Pop-Location}
