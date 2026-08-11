<#
    dump-esp.ps1 - copy the USB stick's EFI System Partition to a file.

    Windows hides EFI System Partitions and restricts access even when a drive
    letter is forced onto them, so "mount it and look" is unreliable. Reading
    the partition's raw bytes off the physical device is not: the result is a
    plain FAT32 image that any tool can open, and it cannot be confused by
    whatever the OS thinks about the partition type.

    Must be run ELEVATED (raw device access needs it). Reads only; writes
    nothing to the stick.

    Usage:
        .\tools\dump-esp.ps1 -DiskNumber 1
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [int]$DiskNumber,

    [string]$OutFile = "$PSScriptRoot\..\build\esp-dump.img"
)

$ErrorActionPreference = 'Stop'
function Fail($m) { Write-Host "ERROR: $m" -ForegroundColor Red; exit 1 }

$principal = New-Object Security.Principal.WindowsPrincipal(
    [Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Fail "not elevated. Right-click PowerShell and 'Run as Administrator'."
}

$disk = Get-Disk -Number $DiskNumber -ErrorAction SilentlyContinue
if (-not $disk)                      { Fail "no disk $DiskNumber" }
if ($disk.IsSystem -or $disk.IsBoot) { Fail "disk $DiskNumber is your system disk. Refusing." }
if ($disk.BusType -ne 'USB')         { Fail "disk $DiskNumber is $($disk.BusType), not USB. Refusing." }

Write-Host "Disk $DiskNumber : $($disk.FriendlyName)  $($disk.PartitionStyle)  $([math]::Round($disk.Size/1GB,2)) GB"

$parts = @(Get-Partition -DiskNumber $DiskNumber -ErrorAction SilentlyContinue)
if ($parts.Count -eq 0) {
    Write-Host "NO PARTITIONS on this disk." -ForegroundColor Yellow
    Write-Host "The partition table is gone - the stick was not written, or was" -ForegroundColor Yellow
    Write-Host "wiped afterwards (a Windows 'format' would do this)." -ForegroundColor Yellow
    exit 1
}

foreach ($p in $parts) {
    Write-Host ("  partition {0}: offset {1}  size {2} MB  type {3}" -f `
        $p.PartitionNumber, $p.Offset, [math]::Round($p.Size/1MB,0), $p.GptType)
}

$esp = $parts | Select-Object -First 1
$offset = [int64]$esp.Offset
$length = [int64]$esp.Size

Write-Host ""
Write-Host "Reading $length bytes from offset $offset ..."

$path = "\\.\PhysicalDrive$DiskNumber"
$fs = New-Object System.IO.FileStream($path,
        [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
        [System.IO.FileShare]::ReadWrite, 512)
$buf = New-Object byte[] $length
try {
    $fs.Seek($offset, [System.IO.SeekOrigin]::Begin) | Out-Null
    $got = 0
    while ($got -lt $length) {
        $n = $fs.Read($buf, $got, [Math]::Min(1MB, $length - $got))
        if ($n -le 0) { break }
        $got += $n
    }
} finally {
    $fs.Close()
}

$dir = Split-Path $OutFile -Parent
if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir | Out-Null }
[System.IO.File]::WriteAllBytes($OutFile, $buf)

Write-Host ("Wrote {0:N0} bytes to {1}" -f $got, $OutFile) -ForegroundColor Green

# Identify the filesystem so a wiped or reformatted stick is obvious.
$oem = [System.Text.Encoding]::ASCII.GetString($buf, 3, 8)
$fat32 = [System.Text.Encoding]::ASCII.GetString($buf, 0x52, 8)
$sig = '{0:X2}{1:X2}' -f $buf[511], $buf[510]
Write-Host "  OEM string   : '$oem'"
Write-Host "  FS type field: '$fat32'"
Write-Host "  signature    : 0x$sig"
