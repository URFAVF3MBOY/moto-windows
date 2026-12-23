param([Parameter(Mandatory)][string]$Adb, [switch]$Again)
$ErrorActionPreference = "Stop"
$skip = "super", "userdata", "metadata", "expdb", "logs"
$must = "nvram", "nvdata", "nvcfg", "protect1", "protect2", "persist", "proinfo", "md1img_a"

function Invoke-Root($cmd) { & $Adb shell "su -c '$cmd'" }
function Invoke-Pull($from, $to) { $ErrorActionPreference = "Continue"; & $Adb pull $from $to 2>&1 | Out-Null }

try {
    $serial = ([string](& $Adb get-serialno)).Trim() -replace "[^0-9A-Za-z]", "_"
    if (-not $serial -or $serial -eq "unknown") { throw "no phone" }
    $base = Join-Path (Split-Path $PSScriptRoot) "phone-backup\$serial"

    if (-not $Again) {
        foreach ($d in @(Get-ChildItem $base -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending)) {
            $list = Join-Path $d.FullName "SHA256SUMS.txt"
            if (-not (Test-Path $list)) { continue }
            $bad = @(Get-Content $list | Where-Object { $_ } | Where-Object {
                $h, $n = $_ -split "\s+", 2
                $f = Join-Path $d.FullName $n
                -not (Test-Path $f) -or (Get-FileHash $f).Hash -ne $h
            })
            if (-not $bad) { "Phone backup: already there and intact ($($d.FullName))"; exit 0 }
            "The backup in $($d.FullName) is damaged, making a new one."
        }
    }

    $parts = [ordered]@{}
    foreach ($l in @(Invoke-Root 'for p in /dev/block/by-name/*; do d=$(readlink -f $p); [ -b $d ] && echo PART $(basename $p) $d $(blockdev --getsize64 $d); done')) {
        if ("$l".Trim() -match "^PART (\S+) (/dev/block/\S+) (\d+)$" -and $skip -notcontains $Matches[1]) { $parts[$Matches[1]] = @($Matches[2], [long]$Matches[3]) }
    }
    $miss = @($must | Where-Object { -not $parts.Contains($_) })
    if ($miss) { throw "partitions not found: $($miss -join ', ')" }
    $big = @($parts.Keys | Where-Object { $parts[$_][1] -gt 1GB })
    foreach ($n in $big) { $parts.Remove($n) }

    $total = 0L; foreach ($n in $parts.Keys) { $total += $parts[$n][1] }
    $out = Join-Path $base (Get-Date -Format "yyyyMMdd-HHmmss")
    New-Item -ItemType Directory -Force $out | Out-Null
    $free = (New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($out))).AvailableFreeSpace
    if ($free -lt $total + 500MB) { throw "not enough space on this PC: $([math]::Ceiling($total / 1MB)) MB needed" }
    "Phone backup: $($parts.Count) partitions, $([math]::Ceiling($total / 1MB)) MB, to $out"

    $t = "/data/local/tmp/mw/backup.tmp"
    Invoke-Root "mkdir -p /data/local/tmp/mw; sync" | Out-Null
    $sums = @(); $done = 0L
    foreach ($n in $parts.Keys) {
        $dev, $size = $parts[$n]
        $file = Join-Path $out "$n.img"
        $want = ([string](Invoke-Root "rm -f $t; touch $t; chmod 600 $t; chown shell $t; cat $dev > $t && sha256sum $t")).Trim().Split(" ")[0]
        Invoke-Pull $t $file
        if ($want.Length -ne 64 -or -not (Test-Path $file) -or (Get-Item $file).Length -ne $size -or (Get-FileHash $file).Hash -ne $want) { throw "could not copy $n" }
        $sums += "$want  $n.img"
        $done += $size
        Write-Progress -Activity "Phone backup" -Status $n -PercentComplete ([math]::Min(100, 100 * $done / $total))
    }
    Write-Progress -Activity "Phone backup" -Completed
    [IO.File]::WriteAllText((Join-Path $out "READ-ME.txt"), "This phone's own calibration, IMEI and keys, and its modem and boot partitions.`r`n" +
        "Copy this folder to a second place. Give it to nobody and never write it to another phone.`r`n")
    [IO.File]::WriteAllLines((Join-Path $out "SHA256SUMS.txt"), $sums)
    "Phone backup: done, every file checked. Copy the folder to a second place too, and give it to nobody: it has the phone's IMEI and keys."
    exit 0
} catch {
    "*** No phone backup: $_ ***"
    exit 1
} finally {
    if ($t) { Invoke-Root "rm -f $t" | Out-Null }
}
