param([Parameter(Mandatory)][string]$Sys, [switch]$DriverStore, [switch]$NoBoot)
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$mw = "/data/local/tmp/mw"
adb wait-for-device
adb shell "su -c 'setsid sh $mw/winmsc.sh start > $mw/winmsc.log 2>&1 < /dev/null &'"
$disk = $null
for ($i = 0; $i -lt 30 -and -not $disk; $i++) {
    Start-Sleep 2
    $disk = Get-Disk | Where-Object { $_.FriendlyName -like '*File-Stor*' -and $_.LogicalSectorSize -eq 4096 }
}
if (-not $disk) { throw "the phone's USB drive did not show up" }
$used = (Get-PSDrive -PSProvider FileSystem).Name
$L = [char[]](80..90) | ForEach-Object { [string]$_ } | Where-Object { $used -notcontains $_ } | Select-Object -First 1
Add-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
try {
    $name = Split-Path $Sys -Leaf
    $dst = "${L}:\Windows\System32\drivers\" + $name
    if ($DriverStore) {
        $repo = Get-ChildItem "${L}:\Windows\System32\DriverStore\FileRepository" -Directory -Filter ("{0}.inf_arm64_*" -f [IO.Path]::GetFileNameWithoutExtension($name)) | Select-Object -First 1
        if (-not $repo) { throw "no DriverStore package for $name" }
        $dst = Join-Path $repo.FullName $name
    }
    if (Test-Path $dst) { takeown /f $dst /a | Out-Null; icacls $dst /grant "*S-1-5-32-544:F" | Out-Null }
    Copy-Item $Sys $dst -Force
    "updated $dst " + (Get-FileHash $dst).Hash.Substring(0, 16)
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
}
adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
Start-Sleep 12
adb wait-for-device
if (-not $NoBoot) { adb shell "su -c 'sh $mw/ufslog.sh clear >/dev/null; sh $mw/boot-windows.sh'" }
