param([string]$Sys, [switch]$Off, [switch]$NoBoot)
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$mw = "/data/local/tmp/mw"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $here "..\..")
$py = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $py) { $py = "$env:LOCALAPPDATA\Programs\Python\Python314\python.exe" }
$offreg = Join-Path $here "..\winpe\offreg_usb.py"
$stamp = Get-Date -Format yyyyMMdd-HHmmss
$bakdir = Join-Path $root "installer\gpt-backup"
$exe = Join-Path $root "build-out\usb\mwusbd.exe"
if (-not (Test-Path $exe)) { throw "build tools\usb\build_usb.cmd first" }
if (-not $Sys) {
    $dl = Join-Path $root "build-out\usb\ci"
    Remove-Item $dl -Recurse -Force -ErrorAction SilentlyContinue
    $run = gh run list --workflow build-usbio.yml --status success -L 1 --json databaseId --jq ".[0].databaseId"
    gh run download $run -n MwUsbIo-arm64 -D $dl
    $Sys = Join-Path $dl "MwUsbIo.sys"
}
if (-not (Test-Path $Sys)) { throw "no $Sys" }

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
    $drv = "${L}:\Windows\System32\drivers\MwUsbIo.sys"
    if (Test-Path $drv) { takeown /f $drv /a | Out-Null; icacls $drv /grant "*S-1-5-32-544:F" | Out-Null }
    Copy-Item $Sys $drv -Force
    New-Item -ItemType Directory -Force "${L}:\mwgpu\logs" | Out-Null
    Copy-Item $exe "${L}:\mwgpu\mwusbd.exe" -Force
    Copy-Item (Join-Path (Split-Path $exe) "mwagent.exe") "${L}:\mwgpu\mwagent.exe" -Force
    Copy-Item (Join-Path (Split-Path $exe) "mwvnc.exe") "${L}:\mwgpu\mwvnc.exe" -Force
    "copied MwUsbIo.sys, mwusbd.exe, mwagent.exe, mwvnc.exe"
    New-Item -ItemType Directory -Force $bakdir | Out-Null
    $cfg = "${L}:\Windows\System32\config"
    foreach ($h in "SYSTEM", "SOFTWARE") {
        takeown /f "$cfg\$h" /a | Out-Null; icacls "$cfg\$h" /grant "*S-1-5-32-544:F" | Out-Null
        Copy-Item "$cfg\$h" (Join-Path $bakdir "$h-before-usb-$stamp")
    }
    $a = @("$cfg\SYSTEM", "$env:TEMP\SYSTEM-usb.new", "$cfg\SOFTWARE", "$env:TEMP\SOFTWARE-usb.new")
    if ($Off) { $a += "off" }
    & $py $offreg @a
    if ($LASTEXITCODE -ne 0) { throw "offreg_usb.py failed" }
    Copy-Item "$env:TEMP\SYSTEM-usb.new" "$cfg\SYSTEM" -Force
    Copy-Item "$env:TEMP\SOFTWARE-usb.new" "$cfg\SOFTWARE" -Force
    "hives updated"
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
}
adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
Start-Sleep 12
adb wait-for-device
if (-not $NoBoot) { adb shell "su -c 'sh $mw/boot-windows.sh'" }
