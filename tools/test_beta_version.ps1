# Exercise the build script in an isolated repository with no network access.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$fixture = Join-Path $root ('artifacts\beta-version-' + [guid]::NewGuid().ToString('N'))
$repo = Join-Path $fixture 'source'
$null = New-Item -ItemType Directory -Path $repo -Force
function Invoke-FixtureGit([string[]]$Arguments) {
  & git -C $repo @Arguments
  if ($LASTEXITCODE -ne 0) { throw "Git fixture failed for $Arguments" }
}
function Assert-Description([string]$Expected) {
  & "$PSScriptRoot\generate_version.ps1" -Project $fixture -GitRoot $repo | Out-Null
  $header = Get-Content -LiteralPath "$fixture\version.h" -Raw
  if (!$header.Contains('VERSION_DESCRIBE=TEXT("' + $Expected + '")')) { throw "Expected $Expected in $header" }
  Write-Host "PASS $Expected"
}
Invoke-FixtureGit @('init','--quiet','-b','work')
Invoke-FixtureGit @('config','user.email','beta-version@example.invalid')
Invoke-FixtureGit @('config','user.name','Beta Fixture')
Invoke-FixtureGit @('commit','--quiet','--allow-empty','-m','original')
$first = Invoke-FixtureGit @('rev-parse','--short=7','HEAD')
Assert-Description "git-$first"
Invoke-FixtureGit @('tag','v1.0.0-rc1')
Assert-Description 'v1.0.0-rc1'
Invoke-FixtureGit @('commit','--quiet','--allow-empty','-m','prior beta')
$old = Invoke-FixtureGit @('rev-parse','--short=7','HEAD')
Invoke-FixtureGit @('update-ref','refs/remotes/origin/v2.0.9-beta','HEAD')
Invoke-FixtureGit @('symbolic-ref','refs/remotes/origin/HEAD','refs/remotes/origin/v2.0.9-beta')
Assert-Description "v2.0.9-beta-$old"
Invoke-FixtureGit @('commit','--quiet','--allow-empty','-m','next beta')
$new = Invoke-FixtureGit @('rev-parse','--short=7','HEAD')
Invoke-FixtureGit @('update-ref','refs/remotes/origin/v2.0.10-beta','HEAD')
Assert-Description "v2.0.10-beta-$new"
Invoke-FixtureGit @('commit','--quiet','--allow-empty','-m','feature')
$tip = Invoke-FixtureGit @('rev-parse','--short=7','HEAD')
Assert-Description "v2.0.10-beta-$tip"
Invoke-FixtureGit @('switch','--quiet','--detach',$new)
Assert-Description "v2.0.10-beta-$new"
Invoke-FixtureGit @('switch','--quiet','--detach',$old)
Assert-Description "v2.0.9-beta-$old"
Invoke-FixtureGit @('switch','--quiet','--no-track','-c','v2.0.9-beta',$new)
Assert-Description "v2.0.9-beta-$new"
