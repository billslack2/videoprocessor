[CmdletBinding()]
param([Parameter(Mandatory)][string]$Path)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$target = Get-Item -LiteralPath $Path -Force
if ($target.PSProvider.Name -ne 'FileSystem' -or ($target.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw "Expected a local release file or directory: $Path"
}
$status = Get-MpComputerStatus
if (!$status.AntivirusEnabled -or !$status.RealTimeProtectionEnabled -or $status.DefenderSignaturesOutOfDate) {
    throw 'Release blocked. Microsoft Defender must be active with current security intelligence.'
}
$platform = Join-Path $env:ProgramData 'Microsoft\Windows Defender\Platform'
$scanner = Get-ChildItem -LiteralPath $platform -Directory |
    Where-Object { $_.Name -match '^\d+(\.\d+){3}-\d+$' } |
    Sort-Object { [version]($_.Name.Split('-')[0]) } -Descending |
    ForEach-Object { Join-Path $_.FullName 'MpCmdRun.exe' } |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
    Select-Object -First 1
if (!$scanner) { $scanner = Join-Path $env:ProgramFiles 'Windows Defender\MpCmdRun.exe' }
$signature = Get-AuthenticodeSignature -LiteralPath $scanner
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'O=Microsoft Corporation(,|$)') {
    throw 'Release blocked. Could not authenticate Microsoft Defender CLI.'
}
# Real-time protection can quarantine a file independently of a custom scan.
# Bind a passing result to exactly the files that were presented for review.
function Get-ReleaseSnapshot {
    $files = if ($target.PSIsContainer) {
        Get-ChildItem -LiteralPath $target.FullName -Force -File -Recurse
    } else { $target }
    if (!$files) { throw "Empty release target: $Path" }
    $hashes = @{}
    foreach ($file in $files) {
        if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Unexpected link in release: $($file.FullName)"
        }
        $hashes[$file.FullName] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
    }
    return $hashes
}
$before = Get-ReleaseSnapshot
Write-Host "Defender $($status.AntivirusSignatureVersion) checking $($target.FullName)"
# Custom scan only. Keep real-time protection active and report detections as
# failures even if the scanner could otherwise remediate them and return zero.
& $scanner -Scan -ScanType 3 -File $target.FullName -DisableRemediation | Out-Host
if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $target.FullName)) {
    throw "Release blocked. Defender detected a threat or could not complete the scan (exit $LASTEXITCODE) for $Path"
}
$after = Get-ReleaseSnapshot
if ($before.Count -ne $after.Count) { throw "Release inventory changed during scan: $Path" }
foreach ($file in $before.Keys) {
    if ($before[$file] -ne $after[$file]) { throw "Release changed during scan: $file" }
}
Write-Host "Defender scan passed for $($after.Count) unchanged file(s)."
