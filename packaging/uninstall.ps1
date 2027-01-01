#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Remove the ntvsd BootExecute entry and optionally the installation.

.DESCRIPTION
    Removes C:\Windows\ntvsd\ntvsd.exe init (or the legacy boot hook) from
    BootExecute. The installer may have removed other entries (for example a
    NativeShell entry); -RestoreBoot restores the original list saved in
    boot-execute.original.txt.

    -Purge deletes C:\Windows\ntvsd after checking that ntvsd is not running.
#>
[CmdletBinding()]
param(
    [switch]$Purge,
    [switch]$RestoreBoot
)

$ErrorActionPreference = 'Stop'
$installDir = 'C:\Windows\ntvsd'
$smKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager'
$hookPattern = '(?i)^C:\\Windows\\ntvsd\\ntvsd\.exe\s+(?:boot|init)$'
$backup = Join-Path $installDir 'boot-execute.original.txt'

$current = @((Get-ItemProperty -Path $smKey -Name BootExecute).BootExecute | Where-Object { $_ -ne '' })
$remaining = @($current | Where-Object { $_ -notmatch $hookPattern })
if ($remaining.Count -ne $current.Count) {
    Set-ItemProperty -Path $smKey -Name BootExecute -Value ([string[]]$remaining) -Type MultiString
    Write-Host 'BootExecute: removed the ntvsd init hook.'
} else {
    Write-Host 'BootExecute: ntvsd init hook was not present.'
}

if ($RestoreBoot) {
    if (Test-Path -LiteralPath $backup -PathType Leaf) {
        $original = @(Get-Content -LiteralPath $backup | Where-Object { $_.Trim() -ne '' } | Where-Object { $_ -notmatch $hookPattern })
        Set-ItemProperty -Path $smKey -Name BootExecute -Value ([string[]]$original) -Type MultiString
        Write-Host "BootExecute: restored the saved original list from $backup."
    } else {
        Write-Warning "No saved BootExecute list was found at $backup; nothing was restored."
    }
}

if ($Purge) {
    $running = Get-Process -Name ntvsd -ErrorAction SilentlyContinue
    if ($running) {
        throw "ntvsd is still running. Stop the resident supervisor with a Native client ('C:\Windows\ntvsd\ntvsd.exe exit') or from Win32 with 'Stop-Process -Name ntvsd -Force' (the latter may leave services running), then run uninstall again."
    }
    if (Test-Path -LiteralPath $installDir) {
        Remove-Item -LiteralPath $installDir -Recurse -Force
        Write-Host "Removed $installDir"
    }
} else {
    Write-Host "Installation files kept at $installDir (use -Purge to remove)."
}

Write-Host "BootExecute is now: $((@((Get-ItemProperty -Path $smKey -Name BootExecute).BootExecute)) -join ' | ')"
