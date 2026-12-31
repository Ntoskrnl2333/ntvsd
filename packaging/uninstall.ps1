#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Remove the ntvsd BootExecute hook and optionally the installation.
#>
[CmdletBinding()]
param(
    [switch]$Purge
)

$ErrorActionPreference = 'Stop'
$installDir = 'C:\Windows\ntvsd'
$smKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager'
$hook = 'C:\Windows\ntvsd\ntvsd.exe boot'
$current = @((Get-ItemProperty -Path $smKey -Name BootExecute).BootExecute)
if ($current -contains $hook) {
    $remaining = @($current | Where-Object { $_ -ne $hook })
    Set-ItemProperty -Path $smKey -Name BootExecute -Value ([string[]]$remaining) -Type MultiString
    Write-Host "BootExecute: removed ntvsd hook."
} else {
    Write-Host "BootExecute: ntvsd hook was not present."
}

if ($Purge) {
    $running = Get-Process -Name ntvsd -ErrorAction SilentlyContinue
    if ($running) {
        throw "ntvsd is still running. From NativeShell run 'C:\Windows\ntvsd\ntvsd.exe exit', then run uninstall again."
    }
    if (Test-Path -LiteralPath $installDir) {
        Remove-Item -LiteralPath $installDir -Recurse -Force
        Write-Host "Removed $installDir"
    }
} else {
    Write-Host "Installation files kept at $installDir (use -Purge to remove)."
}
