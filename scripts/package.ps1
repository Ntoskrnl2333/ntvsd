<#
.SYNOPSIS
    Build ntvsd and assemble release zip files plus SHA256SUMS.txt under dist\.
#>
[CmdletBinding()]
param(
    [string]$Version = '0.1.0',
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot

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
    foreach ($item in @('README.md', 'LICENSE', 'docs', 'examples')) {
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
    Write-Host "Packaged $zip"
}

# SHA-256 of every architecture archive, in a format accepted by sha256sum and
# Get-FileHash-based release smoke tests.
$checksumLines = @(
    Get-ChildItem -LiteralPath (Join-Path $projectRoot 'dist') -Filter '*.zip' -File |
        Sort-Object Name |
        ForEach-Object {
            '{0}  {1}' -f (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), $_.Name
        }
)
$checksumFile = Join-Path $projectRoot 'dist\SHA256SUMS.txt'
[IO.File]::WriteAllLines($checksumFile, $checksumLines, [Text.Encoding]::ASCII)
Write-Host "Packaged $checksumFile"
