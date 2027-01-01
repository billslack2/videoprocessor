[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][ValidatePattern('^\d+\.\d+\.\d+(?:-[A-Za-z0-9.-]+)?$')][string]$CoreVersion,
    [Parameter(Mandatory=$true)][string]$VcRedistPath,
    [Parameter(Mandatory=$true)][string]$IsccPath,
    [string]$MSBuildPath, [string[]]$RuntimeDirectories, [switch]$SkipBuild, [switch]$PortableZip,
    [ValidateSet('full','config')][string]$Flavor = 'full',
    [ValidateSet('stable','beta')][string]$UpdateChannel = 'beta',
    [ValidateRange(0,9007199254740991)][long]$ReleaseSequence = 0
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'installer_build_identity.ps1')
Push-Location $root
try {
    $identity = Get-VpSourceIdentity $root
    $commit = $identity.commit
    $buildLabel = $identity.label
    $installerBaseName = Get-VpInstallerBaseName $CoreVersion $identity
    if ($Flavor -eq 'config') { $installerBaseName = $installerBaseName.Replace('VideoProcessorSetup-', 'VideoProcessorConfigSetup-') }
    $numbers = ($CoreVersion -split '-', 2)[0].Split('.')
    if (@($numbers | Where-Object { [int]$_ -gt 65535 }).Count) { throw 'Version components must fit Windows version metadata (0-65535).' }
    $fileVersion = (($numbers | ForEach-Object { [int]$_ }) -join '.') + '.0'
    $IsccPath = (Resolve-Path -LiteralPath $IsccPath).Path
    $artifactRoot = Join-Path $root 'artifacts'
    $null = New-Item -ItemType Directory -Path $artifactRoot -Force
    $receiptPath = Join-Path $artifactRoot 'installer-build.json'
    $requiredBinaries = Get-VpInstallerBuildPaths (Get-Content -LiteralPath (Join-Path $root 'packaging/release-manifest.json') -Raw | ConvertFrom-Json)
    if (-not $SkipBuild) {
        if (-not $MSBuildPath) {
            $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
            $MSBuildPath = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
        }
        if (-not $MSBuildPath) { throw 'Install Visual Studio C++ build tools and Qt as documented.' }
        # A failed new attempt must not leave a previous receipt eligible for resume.
        $buildTarget = 'Rebuild'
        [ordered]@{ status='started'; commit=$commit } | ConvertTo-Json | Set-Content -LiteralPath $receiptPath -Encoding UTF8
        & $MSBuildPath VideoProcessor.sln "/t:$buildTarget" /m /p:Configuration=Release /p:Platform=x64 /nologo /v:minimal /fl "/flp:logfile=$artifactRoot\installer-build.log;verbosity=normal"
        if ($LASTEXITCODE -ne 0) { throw 'x64 Release solution rebuild failed. No installer was generated.' }
        $binaries = @(foreach ($relative in $requiredBinaries) {
            $file = Join-Path $root "x64\Release\$relative"
            [ordered]@{ path=$relative; sha256=(Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash }
        })
        $afterBuild = Get-VpSourceIdentity $root
        if ($afterBuild.build -ne $identity.build -or $afterBuild.fingerprint -ne $identity.fingerprint) {
            throw 'Sources changed during the build.'
        }
        [ordered]@{ buildTarget=$buildTarget; coreVersion=$CoreVersion; commit=$commit; sourceFingerprint=$identity.fingerprint; dirty=$identity.dirty; configuration='Release'; architecture='x64'; binaries=$binaries } |
            ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $receiptPath -Encoding UTF8
    }
    $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
    if (-not (Test-VpInstallerRebuildReceipt $receipt $CoreVersion) -or
        -not $receipt.PSObject.Properties['sourceFingerprint'] -or $receipt.sourceFingerprint -ne $identity.fingerprint -or
        $receipt.dirty -ne $identity.dirty -or $receipt.commit -ne $commit -or $receipt.configuration -ne 'Release' -or $receipt.architecture -ne 'x64' -or
        -not (Test-VpInstallerReceiptPaths $requiredBinaries $receipt.binaries)) {
        throw 'No verified x64 Release rebuild for this version and source. Rerun without -SkipBuild.'
    }
    foreach ($binary in $receipt.binaries) {
        if ((Get-FileHash -LiteralPath (Join-Path $root "x64\Release\$($binary.path)") -Algorithm SHA256).Hash -ne $binary.sha256) {
            throw "Build output changed since successful rebuild: $($binary.path)"
        }
    }
    $supportBuild = Join-Path $artifactRoot 'installer-support\VideoProcessorInstallSupport.exe'
    & (Join-Path $PSScriptRoot 'build_installer_support.ps1') -OutputPath $supportBuild
    if ($LASTEXITCODE -ne 0) { throw 'x64 Release installer support helper build failed.' }
    $installerSupport = [ordered]@{
        path='setup/install-support.exe'; architecture='x64'; configuration='Release'
        targetFramework='.NET Framework 4.0'; sha256=(Get-FileHash -LiteralPath $supportBuild -Algorithm SHA256).Hash
    }
    $receipt | Add-Member -NotePropertyName installerSupport -NotePropertyValue $installerSupport -Force
    $receipt | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $receiptPath -Encoding UTF8
    & (Join-Path $PSScriptRoot 'package_release.ps1') -VcRedistPath $VcRedistPath
    $payload = Join-Path $artifactRoot 'release\VideoProcessor'
    $localRuntime = & (Join-Path $PSScriptRoot 'stage_app_local_runtime.ps1') -PayloadRoot $payload -RuntimeDirectories $RuntimeDirectories
    # The updater is managed .NET Framework code using Windows' existing runtime.
    # Stage it after native dependency closure, so it is not treated as a VC binary.
    & (Join-Path $PSScriptRoot 'build_updater.ps1') -OutputPath (Join-Path $payload 'VideoProcessorUpdate.exe')
    $null = New-Item -ItemType Directory -Path (Join-Path $payload 'setup') -Force
    Copy-Item -LiteralPath $supportBuild -Destination (Join-Path $payload 'setup\install-support.exe')
    if ((Get-FileHash -LiteralPath (Join-Path $payload 'setup\install-support.exe') -Algorithm SHA256).Hash -ne $installerSupport.sha256) { throw 'Staged installer helper hash does not match build evidence.' }
    Copy-Item -LiteralPath (Join-Path $root 'docs\VP-0192_INSTALLER.md') -Destination (Join-Path $payload 'setup\RECOVERY.md')
    # This is only the distributable default; Inno seeds it only when absent.
    Copy-Item -LiteralPath (Join-Path $payload 'VideoProcessor.cfg.example') -Destination (Join-Path $payload 'VideoProcessor.cfg')
    # The portable release remains the validated build input. Only application files
    # enter Inno's installed payload; setup tools are embedded with dontcopy below.
    $setupOnly = @(
        'START-HERE.txt', 'SETUP-RUNTIME.cmd', 'RELEASE-MANIFEST.json', 'RELEASE-LAYOUT.md',
        'VideoProcessor.cfg.example', 'docs/REQ-006-sdr-transfer-implementation.md',
        'docs/VP-0174-config-ui.md'
    )
    $cleanupFiles = @()
    # Retire the prior setup helper only when an old ownership hash still matches.
    $cleanupFiles += [ordered]@{ path='setup/install-support.ps1'; sha256='AD78B0967E2F180FEC1833869B86D811C4D3E5608B1BF1351CE730045C043A64' }
    $files = @(Get-ChildItem -LiteralPath $payload -Recurse -File | Sort-Object FullName | ForEach-Object {
        $relative = $_.FullName.Substring($payload.Length + 1)
        $portablePath = $relative.Replace('\','/')
        if ($portablePath -in $setupOnly -or $portablePath -match '^(prerequisites|setup)/') {
            $cleanupFiles += [ordered]@{ path=$portablePath; sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }
            return
        }
        if ($Flavor -eq 'config' -and $portablePath -notmatch '^(config/|licenses/|LICENSE\.txt$|CONFIGURATION\.html$|VideoProcessorUpdate\.exe$)') { return }
        $policy = if ($relative -match '^shaders\\|^VideoProcessor\.cfg$') { 'seed' } else { 'managed' }
        [ordered]@{ path=$relative.Replace('\','/'); policy=$policy; sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }
    })
    if ($Flavor -eq 'config') { $localRuntime.files = @($localRuntime.files | Where-Object { $_.path -like 'config/*' }) }
    $protocol = Get-Content -LiteralPath (Join-Path $root 'src\VideoProcessor-ConfigCore\ConfigurationRpcProtocol.h') -Raw
    if ($protocol -notmatch 'constexpr\s+\w+\s+Version\s*=\s*(\d+)') { throw 'RPC protocol version not found.' }
    $rpcVersion = [int]$Matches[1]
    if ($protocol -notmatch 'constexpr\s+\w+\s+ConfigurationCompatibilityVersion\s*=\s*(\d+)') { throw 'Configuration compatibility version not found.' }
    $configurationVersion = [int]$Matches[1]
    [ordered]@{
        schemaVersion=1; applicationId=$(if ($Flavor -eq 'full') { 'VideoProcessor-42D852F1-70E9-43ED-8739-D61752106D59' } else { 'VideoProcessorConfig-BA15DBE8-210F-42AA-AE86-B4628395E77F' }); flavor=$Flavor; updateSequence=$ReleaseSequence; updateChannel=$UpdateChannel; rpcVersion=$rpcVersion; configurationVersion=$configurationVersion
        coreVersion=$CoreVersion; build=$identity.build; sourceCommit=$commit; sourceFingerprint=$identity.fingerprint; dirty=$identity.dirty; uninstallEntryPoint=$(if ($Flavor -eq 'full') { 'Uninstall VideoProcessor.lnk' } else { 'Uninstall VideoProcessor Config.lnk' }); runtimeMode='app-local'; appLocalRuntime=$localRuntime; installerSupport=$installerSupport; compiler='Inno Setup 6.7.3'; files=$files; cleanupFiles=$cleanupFiles
    } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $payload 'INSTALL-MANIFEST.json') -Encoding UTF8
    if ($Flavor -eq 'full') {
        & (Join-Path $PSScriptRoot 'test_filmfi_package_contract.ps1')
        & (Join-Path $PSScriptRoot 'test_filmfi_package.ps1') -PayloadRoot $payload -BuildRoot (Join-Path $root 'x64\Release')
    }
    $include = Join-Path $artifactRoot ('installer-payload-' + $Flavor + '.iss')
    $lines = @(foreach ($entry in $files) {
        $relative = $entry.path.Replace('/','\')
        $directory = Split-Path -Parent $relative
        $dest = if ($directory) { "{app}\$directory" } else { '{app}' }
        $flags = if ($entry.policy -eq 'seed') { 'onlyifdoesntexist uninsneveruninstall' } else { 'ignoreversion' }
        'Source: "' + (Join-Path $payload $relative) + '"; DestDir: "' + $dest + '"; Flags: ' + $flags
    })
    $lines | Set-Content -LiteralPath $include -Encoding UTF8
    $output = Join-Path $artifactRoot 'installers'
    $flavorArguments = @(); if ($Flavor -eq 'config') { $flavorArguments += '/DConfigOnly' }
    & (Join-Path $PSScriptRoot 'test_release_defender.ps1') -Path $payload
    & $IsccPath @flavorArguments "/DPayloadRoot=$payload" "/DPayloadInclude=$include" "/DOutputRoot=$output" "/DCoreVersion=$CoreVersion" "/DBuildCommit=$buildLabel" "/DInstallerBaseName=$installerBaseName" "/DFileVersion=$fileVersion" "/DSetupIcon=$root\images\VideoProcessor.ico" (Join-Path $root 'packaging\installer\VideoProcessor.iss')
    if ($LASTEXITCODE -ne 0) { throw 'Inno Setup compilation failed.' }
    $installer = Join-Path $output "$installerBaseName.exe"
    try {
        & (Join-Path $PSScriptRoot 'test_release_defender.ps1') -Path $installer
    } catch {
        if (Test-Path -LiteralPath $installer -PathType Leaf) {
            Move-Item -LiteralPath $installer -Destination ($installer + '.invalid-' + [guid]::NewGuid().ToString('N'))
        }
        throw
    }
    "$((Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash)  $([IO.Path]::GetFileName($installer))" |
        Set-Content -LiteralPath ($installer + '.sha256') -Encoding ASCII
    $manifestCopy = $installer + '.manifest.json'
    Copy-Item -LiteralPath (Join-Path $payload 'INSTALL-MANIFEST.json') -Destination $manifestCopy
    $distributionFiles = @($installer, ($installer + '.sha256'), $manifestCopy)
    if ($PortableZip) {
        & (Join-Path $PSScriptRoot 'test_portable_config_contract.ps1')
        # Export the same self-contained payload, without installing anything.
        $portable = [IO.Path]::GetFullPath((Join-Path $artifactRoot ('portable\' + $(if ($Flavor -eq 'full') { 'VideoProcessor' } else { 'VideoProcessorConfig' }))))
        if (-not $portable.StartsWith($artifactRoot + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Unsafe portable stage.' }
        if (Test-Path -LiteralPath $portable) { Remove-Item -LiteralPath $portable -Recurse -Force }
        $portableManifest = Get-Content -LiteralPath (Join-Path $payload 'INSTALL-MANIFEST.json') -Raw | ConvertFrom-Json
        foreach ($entry in $portableManifest.files) {
            $source = Join-Path $payload $entry.path
            if ($entry.path -eq 'VideoProcessor.cfg') { $entry.path = 'VideoProcessor.cfg.example' }
            $destination = Join-Path $portable $entry.path
            $null = New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force
            Copy-Item -LiteralPath $source -Destination $destination
        }
        if ($Flavor -eq 'config') {
            $sample = Join-Path $root 'VideoProcessor.cfg'
            Copy-Item -LiteralPath $sample -Destination (Join-Path $portable 'VideoProcessor.cfg.example')
            $portableManifest.files += [pscustomobject]@{path='VideoProcessor.cfg.example';policy='seed';sha256=(Get-FileHash -LiteralPath $sample -Algorithm SHA256).Hash}
        }
        $portableManifest.cleanupFiles = @($portableManifest.cleanupFiles | Where-Object { $_.path -notin $portableManifest.files.path })
        $portableManifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $portable 'INSTALL-MANIFEST.json') -Encoding UTF8
        $portableName = if ($Flavor -eq 'full') { 'VideoProcessor' } else { 'VideoProcessorConfig' }
        $zip = Join-Path $output "$portableName-$CoreVersion-$buildLabel-x64-Portable.zip"
        Compress-Archive -Path (Join-Path $portable '*') -DestinationPath $zip -Force
        try {
            & (Join-Path $PSScriptRoot 'test_release_defender.ps1') -Path $zip
            & (Join-Path $PSScriptRoot 'test_portable_config.ps1') -ZipPath $zip
            if ($Flavor -eq 'full') {
                & (Join-Path $PSScriptRoot 'test_filmfi_package.ps1') -ZipPath $zip -BuildRoot (Join-Path $root 'x64\Release')
            }
        } catch {
            if (Test-Path -LiteralPath $zip -PathType Leaf) {
                Move-Item -LiteralPath $zip -Destination ($zip + '.invalid-' + [guid]::NewGuid().ToString('N'))
            }
            throw
        }
        "$((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash)  $([IO.Path]::GetFileName($zip))" |
            Set-Content -LiteralPath ($zip + '.sha256') -Encoding ASCII
        $distributionFiles += @($zip, ($zip + '.sha256'))
    }
    # Publish the optional Vertex2 EDID beside every Setup/portable release.
    # It is applied manually to the HDMI device, never to the VP installation.
    $edid = Join-Path $output 'vertex2-lg-dv30-hdr10bit.bin'
    Copy-Item -LiteralPath (Join-Path $root 'docs\edid\vertex2-lg-dv30-hdr10bit.bin') -Destination $edid
    "$((Get-FileHash -LiteralPath $edid -Algorithm SHA256).Hash)  $([IO.Path]::GetFileName($edid))" |
        Set-Content -LiteralPath ($edid + '.sha256') -Encoding ASCII
    $distributionFiles += @($edid, ($edid + '.sha256'))
    $after = Get-VpSourceIdentity $root
    if ($after.build -ne $identity.build -or $after.fingerprint -ne $identity.fingerprint) {
        # Keep an interrupted package out of the distributable output directory.
        foreach ($file in $distributionFiles) {
            Move-Item -LiteralPath $file -Destination ($file + '.invalid-' + [guid]::NewGuid().ToString('N'))
        }
        throw 'Sources changed during packaging; the installer is invalid and must not be distributed.'
    }
    Write-Host "Installer: $installer"
    Write-Host "Source: $($identity.build)"
    Write-Host 'Publish only qualified builds with a signed vp-update.json descriptor. Windows publisher signing is separate. See docs/VP_UPDATES.md.'
} finally { Pop-Location }
