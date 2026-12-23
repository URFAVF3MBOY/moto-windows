param([Parameter(Mandatory)][string]$Sys, [Parameter(Mandatory)][string]$Hid, [string]$Class = "",
      [Parameter(Mandatory)][string]$Desc, [int]$BusType = -1, [switch]$Display)
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$mw = "/data/local/tmp/mw"
$svc = [IO.Path]::GetFileNameWithoutExtension($Sys)
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$offreg = Join-Path $here "..\winpe\offreg_driver.py"
$bak = Join-Path $here ("..\..\installer\gpt-backup\SYSTEM-before-$svc-" + (Get-Date -Format yyyyMMdd-HHmmss))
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
    $dst = "${L}:\Windows\System32\drivers\" + (Split-Path $Sys -Leaf)
    if (Test-Path $dst) { takeown /f $dst /a | Out-Null; icacls $dst /grant "*S-1-5-32-544:F" | Out-Null }
    Copy-Item $Sys $dst -Force
    "copied $dst"
    $hive = "${L}:\Windows\System32\config\SYSTEM"
    takeown /f $hive /a | Out-Null; icacls $hive /grant "*S-1-5-32-544:F" | Out-Null
    New-Item -ItemType Directory -Force (Split-Path $bak) | Out-Null
    Copy-Item $hive $bak
    "hive backup: $bak"
    $new = "$env:TEMP\SYSTEM-$svc.new"
    if ($Display) { python (Join-Path $here "..\winpe\offreg_display.py") $hive $new $svc $Hid $Desc }
    elseif ($BusType -ge 0) { python $offreg $hive $new $svc $Hid $Class $Desc $BusType }
    else { python $offreg $hive $new $svc $Hid $Class $Desc }
    if ($LASTEXITCODE -ne 0) { throw "offreg_driver.py failed" }
    Copy-Item $new $hive -Force
    "SYSTEM hive updated ($svc for ACPI\$Hid)"
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
}
adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
Start-Sleep 12
adb wait-for-device
