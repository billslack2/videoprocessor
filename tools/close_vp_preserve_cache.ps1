# For an active VP beta renderer with persistent caching enabled. Never force
# the player to exit or replace its runtime before cache persistence succeeds.
[CmdletBinding()]
param([Parameter(Mandatory)][int]$PlayerId,
      [Parameter(Mandatory)][string]$InstallRoot)
$ErrorActionPreference='Stop'
$vp=Get-Process -Id $PlayerId
$exe=Join-Path $InstallRoot 'VideoProcessor.exe'
if ($vp.Path -ne [IO.Path]::GetFullPath($exe) -or !$vp.MainWindowHandle) {
    throw 'Cannot verify the active player window'
}
$log=Join-Path $InstallRoot 'logs\vp.log'
$cache=Join-Path $InstallRoot 'vprenderer-beta\VideoProcessorShaderCache.bin'
$started=[DateTime]::UtcNow
$offset=(Get-Item -LiteralPath $log).Length
if (!$vp.CloseMainWindow()) {throw 'VP declined the close request'}
if (!$vp.WaitForExit(30000)) {throw 'VP still running. Deployment stopped without forcing exit.'}
$stream=[IO.File]::Open($log,'Open','Read','ReadWrite')
try {
    if($stream.Length -lt $offset){throw 'VP log changed during shutdown'}
    $stream.Position=$offset
    $reader=[IO.StreamReader]::new($stream)
    try {$tail=$reader.ReadToEnd()} finally {$reader.Dispose()}
} finally {$stream.Dispose()}
$save=[regex]::Matches($tail,'persistent shader cache saved: (\d+) objects, (\d+) bytes')
if(!$save.Count){throw 'VP exited without confirming a shader cache save'}
$last=$save[$save.Count-1]
$file=Get-Item -LiteralPath $cache
if($file.LastWriteTimeUtc -lt $started -or $file.Length -ne [long]$last.Groups[2].Value -or
    [long]$last.Groups[1].Value -le 0){throw 'Shader cache save verification failed'}
"Verified $($last.Value) SHA256=$((Get-FileHash -LiteralPath $cache).Hash)"
