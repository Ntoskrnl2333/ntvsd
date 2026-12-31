<#
.SYNOPSIS
    Compile and run the host-side unit parser tests.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$outDir = Join-Path $projectRoot 'tests\out'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$pf86 = ${env:ProgramFiles(x86)}
if (-not $pf86) { $pf86 = 'C:\Program Files (x86)' }
$vswhere = Join-Path $pf86 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw "vswhere.exe not found: $vswhere"
}
$vsInstall = @(& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null)
$vsInstall = $vsInstall | Where-Object { $_ } | Select-Object -First 1
if (-not $vsInstall) {
    throw 'No Visual Studio installation with the MSVC C++ tools was found by vswhere.'
}
$vsDevCmd = Join-Path $vsInstall 'Common7\Tools\VsDevCmd.bat'
if (-not (Test-Path -LiteralPath $vsDevCmd)) {
    throw "VsDevCmd.bat not found: $vsDevCmd"
}

$batchFile = Join-Path $outDir 'test-unit-host.cmd'
$exe = Join-Path $outDir 'test_unit.exe'
$lines = @(
    '@echo off',
    'setlocal',
    ('call "' + $vsDevCmd + '" -arch=x64 -host_arch=amd64 >nul'),
    'if errorlevel 1 exit /b 1',
    ('cd /d "' + $outDir + '"'),
    ('cl /nologo /W4 /TC /D_CRT_SECURE_NO_WARNINGS /I"' + (Join-Path $projectRoot 'include') + '" "' + (Join-Path $projectRoot 'tests\test_unit.c') + '" "' + (Join-Path $projectRoot 'src\unit_parse.c') + '" /Fe:"' + $exe + '" /Fo:"' + $outDir + '\\"'),
    'if errorlevel 1 exit /b 1',
    ('"' + $exe + '"'),
    'exit /b %errorlevel%'
)
[IO.File]::WriteAllText($batchFile, (($lines -join "`r`n") + "`r`n"), [Text.Encoding]::ASCII)
& cmd.exe /d /c $batchFile
if ($LASTEXITCODE -ne 0) {
    throw "host tests failed with exit code $LASTEXITCODE"
}
