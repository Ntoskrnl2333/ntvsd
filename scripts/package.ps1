<#
.SYNOPSIS
    Build ntvsd and assemble release zip files plus SHA256SUMS.txt under dist\.

.DESCRIPTION
    stable (default) packages the version read from VERSION; pre packages the
    version read from VERSION.pre. The selected version is written to VERSION
    inside every package, so prerelease installs report their own version.

.PARAMETER Version
    Explicit SemVer version. When set, the version file is not read.

.PARAMETER Channel
    Version channel: stable (default) reads VERSION; pre reads VERSION.pre.

.PARAMETER SkipBuild
    Reuse existing build output instead of running scripts\build.ps1.
#>
[CmdletBinding()]
param(
    [string]$Version = '',

    [ValidateSet('stable', 'pre')]
    [string]$Channel = 'stable',

    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$archives = @()

if (-not $Version) {
    $versionFileName = if ($Channel -eq 'pre') { 'VERSION.pre' } else { 'VERSION' }
    $versionFile = Join-Path $projectRoot $versionFileName
    if (-not (Test-Path -LiteralPath $versionFile)) {
        throw "version file not found: $versionFile"
    }
    $Version = (Get-Content -LiteralPath $versionFile -Raw).Trim()
    if ($Channel -eq 'pre') {
        if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+-[0-9A-Za-z.-]+$') {
            throw "$versionFileName is not a SemVer prerelease version: $Version"
        }
    } elseif ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+$') {
        throw "$versionFileName is not a SemVer release version: $Version"
    }
} elseif ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+([-+][0-9A-Za-z.-]+)?$') {
    throw "Version is not SemVer-compatible: $Version"
}

if (-not $SkipBuild) {
    & (Join-Path $PSScriptRoot 'build.ps1') -Channel $Channel -Version $Version
    if ($LASTEXITCODE -ne 0) {
        throw "build failed with exit code $LASTEXITCODE"
    }
}

foreach ($arch in @('x64', 'x86')) {
    $exe = Join-Path $projectRoot "build\$arch\ntvsd.exe"
    if (-not (Test-Path -LiteralPath $exe)) {
        throw "missing build output: $exe"
    }
    $name = "ntvsd-$Version-$arch"
    $stage = Join-Path $projectRoot "dist\$name"
    if (Test-Path -LiteralPath $stage) {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $stage | Out-Null
    Copy-Item -LiteralPath $exe -Destination (Join-Path $stage 'ntvsd.exe')
    $cli = Join-Path $projectRoot "build\$arch\ntvsdctl.exe"
    if (-not (Test-Path -LiteralPath $cli)) {
        throw "missing Win32 CLI output: $cli"
    }
    Copy-Item -LiteralPath $cli -Destination (Join-Path $stage 'ntvsdctl.exe')
    foreach ($item in @('README.md', 'LICENSE', 'docs', 'examples')) {
        $src = Join-Path $projectRoot $item
        if (Test-Path -LiteralPath $src) {
            Copy-Item -LiteralPath $src -Destination $stage -Recurse -Force
        }
    }
    # The staged VERSION identifies the package that was actually built. A
    # prerelease package gets VERSION.pre's contents, not the stable version.
    [IO.File]::WriteAllText((Join-Path $stage 'VERSION'), ($Version + "`r`n"), [Text.Encoding]::ASCII)
    Copy-Item -LiteralPath (Join-Path $projectRoot 'packaging\install.ps1') -Destination $stage
    Copy-Item -LiteralPath (Join-Path $projectRoot 'packaging\uninstall.ps1') -Destination $stage
    $zip = Join-Path $projectRoot "dist\$name.zip"
    if (Test-Path -LiteralPath $zip) {
        Remove-Item -LiteralPath $zip -Force
    }
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -Force
    $archives += $zip
    Write-Host "Packaged $zip"
}

# SHA-256 of the archives produced for this version, in a format accepted by
# sha256sum and Get-FileHash-based release smoke tests.
$checksumLines = @(
    $archives |
        Sort-Object |
        ForEach-Object {
            '{0}  {1}' -f (Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant(), [IO.Path]::GetFileName($_)
        }
)
$checksumFile = Join-Path $projectRoot 'dist\SHA256SUMS.txt'
[IO.File]::WriteAllLines($checksumFile, $checksumLines, [Text.Encoding]::ASCII)
Write-Host "Packaged $checksumFile"
