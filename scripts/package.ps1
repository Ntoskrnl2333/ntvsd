<#
.SYNOPSIS
    Build ntvsd and assemble release zip files plus SHA256SUMS.txt under dist\.
#>
[CmdletBinding()]
param(
    [string]$Version = '',
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$archives = @()

if (-not $Version) {
    $versionFile = Join-Path $projectRoot 'VERSION'
    if (-not (Test-Path -LiteralPath $versionFile)) {
        throw "version file not found: $versionFile"
    }
    $Version = (Get-Content -LiteralPath $versionFile -Raw).Trim()
    if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+([-+][0-9A-Za-z.-]+)?$') {
        throw "VERSION is not SemVer-compatible: $Version"
    }
}

if (-not $SkipBuild) {
    & (Join-Path $PSScriptRoot 'build.ps1')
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
    foreach ($item in @('README.md', 'LICENSE', 'VERSION', 'docs', 'examples')) {
        $src = Join-Path $projectRoot $item
        if (Test-Path -LiteralPath $src) {
            Copy-Item -LiteralPath $src -Destination $stage -Recurse -Force
        }
    }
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
