#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Install ntvsd into C:\Windows\ntvsd and optionally make it the Native boot entry.

.DESCRIPTION
    The package directory must contain ntvsd.exe next to this script. Existing
    units in C:\Windows\ntvsd\units are preserved and example units are never
    copied into the active unit directory.

    -RegisterBoot replaces BootExecute with the autocheck entry followed by
    "C:\Windows\ntvsd\ntvsd.exe init" and saves the previous list to
    boot-execute.original.txt. Other non-autocheck entries (including a
    NativeShell entry) are removed because NativeShell is no longer used.

    The init entry forks a resident copy of itself (ntvsd.exe --resident) and
    immediately returns, so smss.exe can continue starting Win32. The resident
    copy starts default.target when present, supervises Native services and
    keeps serving the command pipe during the Win32 phase. The installer does
    not create default.target or any session service.
#>
[CmdletBinding()]
param(
    [string]$SourceDir = $PSScriptRoot,
    [switch]$RegisterBoot
)

$ErrorActionPreference = 'Stop'
$installDir = 'C:\Windows\ntvsd'
$unitDir = Join-Path $installDir 'units'
$sourceExe = Join-Path $SourceDir 'ntvsd.exe'
$sourceCli = Join-Path $SourceDir 'ntvsdctl.exe'
$smKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager'
$hook = 'C:\Windows\ntvsd\ntvsd.exe init'
$backup = Join-Path $installDir 'boot-execute.original.txt'
$hookPattern = '(?i)^C:\\Windows\\ntvsd\\ntvsd\.exe\s+(?:boot|init)$'

if (-not (Test-Path -LiteralPath $sourceExe -PathType Leaf)) {
    throw "ntvsd.exe was not found next to install.ps1: $sourceExe"
}
if (-not (Test-Path -LiteralPath $sourceCli -PathType Leaf)) {
    throw "ntvsdctl.exe was not found next to install.ps1: $sourceCli"
}
$running = Get-Process -Name ntvsd -ErrorAction SilentlyContinue
if ($running) {
    throw "ntvsd is running. Stop it first: from Win32 run 'Stop-Process -Name ntvsd -Force', or from a Native client run 'C:\Windows\ntvsd\ntvsd.exe exit'."
}

New-Item -ItemType Directory -Force -Path $installDir, $unitDir, (Join-Path $installDir 'run'), (Join-Path $installDir 'logs') | Out-Null
Copy-Item -LiteralPath $sourceExe -Destination (Join-Path $installDir 'ntvsd.exe') -Force
Copy-Item -LiteralPath $sourceCli -Destination (Join-Path $installDir 'ntvsdctl.exe') -Force
foreach ($item in @('README.md', 'LICENSE', 'VERSION', 'docs', 'examples')) {
    $src = Join-Path $SourceDir $item
    if (Test-Path -LiteralPath $src) {
        Copy-Item -LiteralPath $src -Destination $installDir -Recurse -Force
    }
}

$targetPath = Join-Path $unitDir 'default.target'
if (Test-Path -LiteralPath $targetPath -PathType Leaf) {
    if (Select-String -LiteralPath $targetPath -Pattern '^\s*Session\s*=' -Quiet) {
        Write-Warning 'default.target still contains Session=. That key is obsolete and ignored; remove it.'
    }
} else {
    Write-Host "Units:     no default.target is installed; the resident supervisor will start idle."
}
if (Test-Path -LiteralPath (Join-Path $unitDir 'native-shell.service') -PathType Leaf) {
    Write-Warning 'units\native-shell.service is the obsolete NativeShell session unit; remove it if unused.'
}

Write-Host "Installed: $installDir\ntvsd.exe"
Write-Host "Win32 CLI: $installDir\ntvsdctl.exe (run elevated)"
Write-Host "Units:     $unitDir"

if ($RegisterBoot) {
    $current = @((Get-ItemProperty -Path $smKey -Name BootExecute).BootExecute | Where-Object { $_ -ne '' })
    if (-not (Test-Path -LiteralPath $backup) -and -not ($current -match $hookPattern)) {
        Set-Content -LiteralPath $backup -Value $current -Encoding ASCII
        Write-Host "BootExecute: saved previous entries to $backup"
    }
    $previousWithoutNtvsd = @($current | Where-Object { $_ -notmatch $hookPattern })
    $auto = @($previousWithoutNtvsd | Where-Object { $_ -match '^(?i)autocheck(?:\s|$)' })
    if ($auto.Count -eq 0) { $auto = @('autocheck autochk *') }
    $new = @($auto + $hook)
    if (($current -join "`n") -eq ($new -join "`n")) {
        Write-Host 'BootExecute: init hook already active.'
    } else {
        Set-ItemProperty -Path $smKey -Name BootExecute -Value ([string[]]$new) -Type MultiString
        Write-Host 'BootExecute: installed the init entry.'
        $dropped = @($previousWithoutNtvsd | Where-Object { $_ -notmatch '^(?i)autocheck(?:\s|$)' })
        if ($dropped.Count -gt 0) {
            Write-Host 'BootExecute: removed entries now managed as Native services (saved in the backup):'
            foreach ($entry in $dropped) { Write-Host "  $entry" }
        }
    }
    Write-Host "BootExecute is now: $((@((Get-ItemProperty -Path $smKey -Name BootExecute).BootExecute)) -join ' | ')"
    Write-Host 'ntvsd.exe init forks the resident supervisor and returns; Win32 startup is not blocked.'
} else {
    Write-Host 'BootExecute was not changed. Pass -RegisterBoot to install the Native boot entry.'
}

Write-Host ''
Write-Host "Add .service/.target files to $installDir\units (for example a default.target), then control the resident supervisor with $installDir\ntvsdctl.exe (elevated) or a Native client."
Write-Host "  C:\Windows\ntvsd\ntvsdctl.exe status"
