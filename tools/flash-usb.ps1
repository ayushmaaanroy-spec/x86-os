<#
    flash-usb.ps1 - write the raw OS image to a USB stick.

    Must be run from an ELEVATED PowerShell. Raw sector access to a physical
    drive requires administrator rights; an unelevated shell cannot even open
    the handle.

    This DESTROYS everything on the target disk. Every guard below exists
    because the failure mode is unrecoverable and the wrong answer is somebody's
    system drive.

    Usage:
        .\tools\flash-usb.ps1 -DiskNumber 1
        .\tools\flash-usb.ps1 -DiskNumber 1 -ImagePath C:\path\to\os-image.bin
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [int]$DiskNumber,

    [string]$ImagePath = "$PSScriptRoot\..\build\os-image.bin",

    # Compare what is on the disk against the image without writing anything.
    # Use after Windows has offered to "format" the stick, to confirm nothing
    # scribbled on sector 0.
    [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'

function Fail($msg) { Write-Host "ERROR: $msg" -ForegroundColor Red; exit 1 }

# --- 1. elevation -----------------------------------------------------------
$principal = New-Object Security.Principal.WindowsPrincipal(
    [Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Fail "not elevated. Right-click PowerShell and 'Run as Administrator'."
}

# --- 2. the image -----------------------------------------------------------
if (-not (Test-Path $ImagePath)) { Fail "image not found: $ImagePath" }
$ImagePath = (Resolve-Path $ImagePath).Path
$image = [System.IO.File]::ReadAllBytes($ImagePath)

if ($image.Length % 512 -ne 0) {
    Fail "image is $($image.Length) bytes, not a whole number of 512-byte sectors."
}
if ($image[510] -ne 0x55 -or $image[511] -ne 0xAA) {
    Fail "image has no 0xAA55 boot signature at offset 510 - this is not a bootable image."
}

# --- 3. the target ----------------------------------------------------------
$disk = Get-Disk -Number $DiskNumber
if (-not $disk) { Fail "no disk number $DiskNumber" }

if ($disk.IsSystem) { Fail "disk $DiskNumber is the SYSTEM disk. Refusing." }
if ($disk.IsBoot)   { Fail "disk $DiskNumber is the BOOT disk. Refusing." }
if ($disk.BusType -ne 'USB') {
    Fail "disk $DiskNumber is BusType '$($disk.BusType)', not USB. Refusing."
}
if ($disk.Size -gt 128GB) {
    Fail "disk $DiskNumber is $([math]::Round($disk.Size/1GB,1)) GB - too large to be the stick you meant. Refusing."
}
if ($image.Length -gt $disk.Size) { Fail "image is larger than the disk." }

# Needed by both the write path and the verify path, so it must be set before
# the -VerifyOnly branch skips over the former.
$path = "\\.\PhysicalDrive$DiskNumber"

# --- 4. show and confirm ----------------------------------------------------
if ($VerifyOnly) {
    Write-Host "`nVerify only - nothing will be written.`n" -ForegroundColor Cyan
} else {
Write-Host ""
Write-Host "About to ERASE and overwrite:" -ForegroundColor Yellow
Write-Host ("  Disk {0}: {1}" -f $disk.Number, $disk.FriendlyName)
Write-Host ("  Size   : {0} GB   Bus: {1}   Partitions: {2}" -f `
    [math]::Round($disk.Size/1GB,1), $disk.BusType, $disk.PartitionStyle)
Get-Partition -DiskNumber $DiskNumber -ErrorAction SilentlyContinue |
    ForEach-Object {
        $dl = if ($_.DriveLetter) { "$($_.DriveLetter):" } else { "(no letter)" }
        Write-Host ("           partition {0}  {1}  {2} MB" -f `
            $_.PartitionNumber, $dl, [math]::Round($_.Size/1MB,0))
    }
Write-Host ""
Write-Host ("  Writing : {0} ({1:N0} bytes)" -f $ImagePath, $image.Length)
Write-Host ""
Write-Host "ALL DATA ON THIS DISK WILL BE LOST." -ForegroundColor Red
$answer = Read-Host "Type ERASE to continue"
if ($answer -cne 'ERASE') { Write-Host "Aborted."; exit 0 }

# --- 5. clear partitions so nothing holds the device ------------------------
Write-Host "`nClearing partition table..."
@"
select disk $DiskNumber
clean
"@ | diskpart | Out-Null
Start-Sleep -Seconds 2

# --- 6. write ---------------------------------------------------------------
Write-Host "Writing $($image.Length) bytes to \\.\PhysicalDrive$DiskNumber ..."
$fs = New-Object System.IO.FileStream($path,
        [System.IO.FileMode]::Open,
        [System.IO.FileAccess]::Write,
        [System.IO.FileShare]::None,
        512,
        [System.IO.FileOptions]::WriteThrough)
try {
    $fs.Write($image, 0, $image.Length)
    $fs.Flush()
} finally {
    $fs.Close()
}
}   # end of the write path skipped by -VerifyOnly

# --- 7. read it back and compare -------------------------------------------
Write-Host "Verifying..."
Start-Sleep -Seconds 1
$fs = New-Object System.IO.FileStream($path,
        [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read,
        [System.IO.FileShare]::ReadWrite, 512)
$readback = New-Object byte[] $image.Length
try {
    $got = 0
    while ($got -lt $image.Length) {
        $n = $fs.Read($readback, $got, $image.Length - $got)
        if ($n -le 0) { break }
        $got += $n
    }
} finally {
    $fs.Close()
}

# Compare with SHA-256 rather than a byte-at-a-time loop. PowerShell manages
# roughly a million loop iterations a second, so scanning a 64 MB image that way
# takes minutes and looks like a hang; hashing is native code and takes about a
# second. The chunk search below only runs when something is actually wrong.
$sha = [System.Security.Cryptography.SHA256]::Create()
$hashWritten = [BitConverter]::ToString($sha.ComputeHash($image)) -replace '-'
$hashOnDisk  = [BitConverter]::ToString($sha.ComputeHash($readback)) -replace '-'

$mismatch = -1
if ($hashWritten -ne $hashOnDisk) {
    # Narrow to a 1 MB chunk with native comparisons, then scan just that chunk.
    $chunk = 1MB
    for ($base = 0; $base -lt $image.Length; $base += $chunk) {
        $len = [Math]::Min($chunk, $image.Length - $base)
        $a = New-Object byte[] $len
        $b = New-Object byte[] $len
        [Array]::Copy($image, $base, $a, 0, $len)
        [Array]::Copy($readback, $base, $b, 0, $len)
        if (-not [System.Linq.Enumerable]::SequenceEqual([byte[]]$a, [byte[]]$b)) {
            for ($i = 0; $i -lt $len; $i++) {
                if ($a[$i] -ne $b[$i]) { $mismatch = $base + $i; break }
            }
            break
        }
    }
    if ($mismatch -lt 0) { $mismatch = 0 }
}

Write-Host ""
if ($mismatch -ge 0) {
    # Say *what* differs, not just where. A GPT image is not inert once an OS
    # has seen it: the primary header at LBA 1 carries a CRC and a pointer to
    # the backup header at the end of the *disk*, and our image was built for a
    # 64 MB disk rather than this stick. Windows repairing that is expected and
    # harmless, it is not a failed write, and the distinction matters.
    $isGpt = ($image.Length -gt 1024) -and
             ([System.Text.Encoding]::ASCII.GetString($image, 512, 8) -eq 'EFI PART')

    $where = "unknown region"
    if     ($mismatch -lt 440)  { $where = "protective MBR boot code" }
    elseif ($mismatch -lt 512)  { $where = "protective MBR partition table / signature" }
    elseif ($mismatch -lt 1024) { $where = "GPT header (offset $($mismatch - 512) within it)" }
    elseif ($mismatch -lt 1048576) { $where = "GPT partition entries / pre-partition gap" }
    else { $where = "inside the EFI System Partition" }

    Write-Host "Difference at byte $mismatch - $where" -ForegroundColor Yellow
    $lo = [Math]::Max(0, $mismatch - 8)
    $hi = [Math]::Min($image.Length - 1, $mismatch + 23)
    Write-Host ("  image: " + (($lo..$hi | ForEach-Object { '{0:X2}' -f $image[$_] }) -join ' '))
    Write-Host ("  disk : " + (($lo..$hi | ForEach-Object { '{0:X2}' -f $readback[$_] }) -join ' '))
    Write-Host ""

    if ($isGpt -and $mismatch -ge 512 -and $mismatch -lt 1048576) {
        Write-Host "This is GPT metadata, not the boot payload. An OS that has seen the" -ForegroundColor Yellow
        Write-Host "disk rewrites it to match the real device size. Re-checking only the" -ForegroundColor Yellow
        Write-Host "EFI System Partition, which is what actually boots..." -ForegroundColor Yellow
        Write-Host ""

        $espStart = 1048576
        $espLen   = [Math]::Min(65011712, $image.Length - $espStart)
        $ea = New-Object byte[] $espLen
        $eb = New-Object byte[] $espLen
        [Array]::Copy($image,    $espStart, $ea, 0, $espLen)
        [Array]::Copy($readback, $espStart, $eb, 0, $espLen)

        if ([System.Linq.Enumerable]::SequenceEqual([byte[]]$ea, [byte[]]$eb)) {
            Write-Host ("OK - EFI System Partition matches ({0:N0} bytes)." -f $espLen) -ForegroundColor Green
            Write-Host "The bootloader and kernel on the stick are correct." -ForegroundColor Green
            exit 0
        }

        Fail "the EFI System Partition itself differs - the write really did fail."
    }

    Fail "readback differs at byte $mismatch. The write did not land correctly."
}
Write-Host ("OK - {0:N0} bytes verified (sha256 {1}...)" -f $image.Length, $hashWritten.Substring(0,16)) -ForegroundColor Green
# NB: the format expression must be parenthesised. Bare `-f` after a string
# binds to Write-Host's -ForegroundColor by prefix match, and then fails trying
# to convert a byte into a ConsoleColor.
Write-Host ("Boot signature at 510: 0x{0:X2}{1:X2}" -f $readback[511], $readback[510])
Write-Host ""
Write-Host "Windows will now offer to format this disk because it cannot read" -ForegroundColor Yellow
Write-Host "our MBR. CANCEL that - it is what success looks like." -ForegroundColor Yellow
