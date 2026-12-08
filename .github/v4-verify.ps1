$ErrorActionPreference = 'Stop'
$qa = 'C:\vp-release-qa'
Start-Transcript -Path "$qa\qa.log"
try {
    $qaTemp = Join-Path $qa 'temp'
    New-Item -ItemType Directory -Path $qaTemp -Force | Out-Null
    $env:TEMP = $qaTemp
    $env:TMP = $qaTemp
    $env:USERPROFILE = [Environment]::GetFolderPath('UserProfile')
    $env:LOCALAPPDATA = Join-Path $env:USERPROFILE 'AppData\Local'
    $env:APPDATA = Join-Path $env:USERPROFILE 'AppData\Roaming'
    $env:USERPROFILE = [Environment]::GetFolderPath('UserProfile')
    Write-Host "QA user $([Environment]::UserName), profile $env:USERPROFILE, temp $env:TEMP"
    $setup = (Get-ChildItem "$qa\VideoProcessorSetup-*.exe").FullName
    $dest = Join-Path $qa 'InstalledVP'
    function Run-Setup([string]$label) {
        $proc = Start-Process $setup -ArgumentList @('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/SP-',"/DIR=`"$dest`"","/LOG=`"$qa\$label.log`"") -WindowStyle Hidden -PassThru -Wait
        if ($proc.ExitCode) { throw "$label returned $($proc.ExitCode)" }
    }
    Run-Setup 'fresh'
    $manifest = Get-Content "$dest\INSTALL-MANIFEST.json" -Raw | ConvertFrom-Json
    if ($manifest.sourceCommit -ne '111e68d8e7b68aa27760d1f1dc08dc708468cfbb') { throw 'Unexpected source identity' }
    foreach ($entry in $manifest.files) {
        if ((Get-FileHash -LiteralPath (Join-Path $dest $entry.path)).Hash -ne $entry.sha256) { throw "Installed hash mismatch for $($entry.path)" }
    }
    $config = Start-Process "$dest\config\VideoProcessorConfig.exe" -ArgumentList @('--offline','--background','--config',"`"$dest\VideoProcessor.cfg`"") -WindowStyle Hidden -PassThru
    try {
        Start-Sleep -Seconds 4
        if ($config.HasExited) { throw 'Installed Config exited early' }
        foreach ($name in @('Qt6Core.dll','Qt6Widgets.dll','msvcp140.dll','vcruntime140.dll','qwindows.dll')) {
            $module = @($config.Modules | Where-Object ModuleName -eq $name)
            if ($module.Count -ne 1 -or !$module[0].FileName.StartsWith("$dest\config\",[StringComparison]::OrdinalIgnoreCase)) { throw "Private Config dependency missing: $name" }
        }
    } finally { if (!$config.HasExited) { $config.Kill(); $config.WaitForExit() } }
    Add-Content "$dest\VideoProcessor.cfg" '# QA preservation sentinel'
    $saved = (Get-FileHash "$dest\VideoProcessor.cfg").Hash
    Run-Setup 'repair'
    if ((Get-FileHash "$dest\VideoProcessor.cfg").Hash -ne $saved) { throw 'Repair changed user settings' }
    $registration = Get-ItemProperty -LiteralPath 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{42D852F1-70E9-43ED-8739-D61752106D59}_is1'
    $uninstaller = $registration.UninstallString.Trim('"')
    $p = Start-Process $uninstaller -ArgumentList @('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',"/LOG=`"$qa\uninstall.log`"") -WindowStyle Hidden -PassThru -Wait
    if ($p.ExitCode -or (Test-Path "$dest\VideoProcessor.exe") -or (Get-FileHash "$dest\VideoProcessor.cfg").Hash -ne $saved) { throw 'Uninstall or configuration preservation failed' }
    & "$qa\tools\test_installer_support.ps1"
    'Fresh install, installed hashes, Config, repair, uninstall, settings preservation and helper tests passed.' | Set-Content "$qa\passed"
} finally { Stop-Transcript }
