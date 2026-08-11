<#
    read-log.ps1 - pull \xoslog.txt off the USB stick's EFI System Partition.

    Windows hides ESPs and gives them no drive letter, so this assigns one
    temporarily, copies the log out, and removes the letter again.

    Must be run ELEVATED (diskpart needs it).

    Usage:
        .\tools\read-log.ps1 -DiskNumber 1
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [int]$DiskNumber,

    [string]$OutFile = "$PSScriptRoot\..\build\xoslog.txt",

    # Leave the letter assigned afterwards instead of removing it.
    [switch]$KeepLetter
)

$ErrorActionPreference = 'Stop'
function Fail($m) { Write-Host "ERROR: $m" -ForegroundColor Red; exit 1 }

$principal = New-Object Security.Principal.WindowsPrincipal(
    [Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Fail "not elevated. Right-click PowerShell and 'Run as Administrator'."
}

$disk = Get-Disk -Number $DiskNumber -ErrorAction SilentlyContinue
if (-not $disk)                  { Fail "no disk $DiskNumber" }
if ($disk.IsSystem -or $disk.IsBoot) { Fail "disk $DiskNumber is your system disk. Refusing." }
if ($disk.BusType -ne 'USB')     { Fail "disk $DiskNumber is $($disk.BusType), not USB. Refusing." }

# Pick a drive letter nothing is using.
$used = (Get-PSDrive -PSProvider FileSystem).Name
$letter = ('X','Y','W','V','U','T' | Where-Object { $used -notcontains $_ } | Select-Object -First 1)
if (-not $letter) { Fail "no free drive letter" }

Write-Host "Assigning $letter`: to disk $DiskNumber partition 1..."
@"
select disk $DiskNumber
select partition 1
assign letter=$letter
"@ | diskpart | Out-Null

Start-Sleep -Seconds 2

$src = "${letter}:\xoslog.txt"
$found = Test-Path $src

if ($found) {
    $dir = Split-Path $OutFile -Parent
    if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir | Out-Null }
    Copy-Item $src $OutFile -Force
    $bytes = (Get-Item $OutFile).Length
    $entries = (Select-String -Path $OutFile -Pattern 'x86-os UEFI loader' -AllMatches).Count
    Write-Host ""
    Write-Host "Copied $bytes bytes to $OutFile" -ForegroundColor Green
    Write-Host "Boot attempts recorded: $entries" -ForegroundColor Green
    Write-Host ""
    Write-Host "------------------------ xoslog.txt ------------------------"
    Get-Content $OutFile
    Write-Host "------------------------------------------------------------"
} else {
    Write-Host ""
    Write-Host "No \xoslog.txt on the stick." -ForegroundColor Yellow
    Write-Host "That means the loader never got as far as writing it - which is" -ForegroundColor Yellow
    Write-Host "itself the answer: the firmware is not running BOOTX64.EFI." -ForegroundColor Yellow
    Write-Host ""
    Write-Host "Files present on the ESP:"
    Get-ChildItem "${letter}:\" -Recurse -ErrorAction SilentlyContinue |
        ForEach-Object { "   $($_.FullName)" }
}

if (-not $KeepLetter) {
    @"
select disk $DiskNumber
select partition 1
remove letter=$letter
"@ | diskpart | Out-Null
    Write-Host ""
    Write-Host "Drive letter removed."
}
