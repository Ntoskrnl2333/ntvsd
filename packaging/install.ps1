#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Install ntvsd into C:\Windows\ntvsd.

.DESCRIPTION
    The package directory must contain ntvsd.exe next to this script. The
    installer keeps existing units in C:\Windows\ntvsd\units and never copies
    example units into the active unit directory.

    -RegisterBoot adds "C:\Windows\ntvsd\ntvsd.exe boot" to BootExecute. The
    supervisor is then started by smss.exe before NativeShell and the Win32
    subsystem. It must be placed before NativeShell because BootExecute
    entries run sequentially and NativeShell is interactive.
#>
[CmdletBinding()]
param(
    [string]$SourceDir = $PSScriptRoot,
    [switch]$RegisterBoot
)

$ErrorActionPreference = 'Stop'
$installDir = 'C:\Windows\ntvsd'
$sourceExe = Join-Path $SourceDir 'ntvsd.exe'

if (-not (Test-Path -LiteralPath $sourceExe -PathType Leaf)) {
    throw "ntvsd.exe was not found next to install.ps1: $sourceExe"
}
$running = Get-Process -Name ntvsd -ErrorAction SilentlyContinue
if ($running) {
    throw "ntvsd is running. From NativeShell run 'C:\Windows\ntvsd\ntvsd.exe exit', then retry the installer."
}

New-Item -ItemType Directory -Force -Path $installDir, (Join-Path $installDir 'units'), (Join-Path $installDir 'run') | Out-Null
Copy-Item -LiteralPath $sourceExe -Destination (Join-Path $installDir 'ntvsd.exe') -Force
foreach ($item in @('README.md', 'LICENSE', 'docs', 'examples')) {
    $src = Join-Path $SourceDir $item
    if (Test-Path -LiteralPath $src) {
        Copy-Item -LiteralPath $src -Destination $installDir -Recurse -Force
    }
}

Write-Host "Installed: $installDir\ntvsd.exe"
Write-Host "Units:     $installDir\units"

if ($RegisterBoot) {
    $smKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager'
    $hook = 'C:\Windows\ntvsd\ntvsd.exe boot'
    $current = @((Get-ItemProperty -Path $smKey -Name BootExecute).BootExecute)
    $backup = Join-Path $installDir 'boot-execute.original.txt'
    if (-not (Test-Path -LiteralPath $backup) -and -not ($current -contains $hook)) {
        Set-Content -LiteralPath $backup -Value $current -Encoding UTF8
    }
    if ($current -contains $hook) {
        Write-Host "BootExecute: hook already present."
    } else {
        $new = New-Object System.Collections.Generic.List[string]
        $inserted = $false
        foreach ($entry in $current) {
            if (-not $inserted -and $entry -notmatch '^(?i)autocheck\b') {
                $new.Add($hook)
                $inserted = $true
            }
            $new.Add($entry)
        }
        if (-not $inserted) { $new.Add($hook) }
        Set-ItemProperty -Path $smKey -Name BootExecute -Value ([string[]]$new.ToArray()) -Type MultiString
        Write-Host "BootExecute: added '$hook' before the first non-autocheck entry."
    }
    Write-Host "BootExecute is now: $((@((Get-ItemProperty -Path $smKey -Name BootExecute).BootExecute)) -join ' | ')"
} else {
    Write-Host "BootExecute was not changed. Pass -RegisterBoot to start ntvsd at boot."
}

Write-Host ""
Write-Host "Add .service/.target files to $installDir\units, then from NativeShell run:"
Write-Host "  C:\Windows\ntvsd\ntvsd.exe list-units"
Write-Host "  C:\Windows\ntvsd\ntvsd.exe start your.target"
