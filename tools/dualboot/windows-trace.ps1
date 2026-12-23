param([Parameter(Mandatory)][ValidateSet("on", "off", "fetch")][string]$Mode, [string]$Out = "build-out\wintrace")
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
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
    if ($Mode -eq "fetch") {
        New-Item -ItemType Directory -Force $Out | Out-Null
        Copy-Item "${L}:\Windows\System32\LogFiles\WMI\MwWifiTrace*.etl" $Out -Force
        Copy-Item "${L}:\Windows\System32\winevt\Logs\Microsoft-Windows-WLAN-AutoConfig%4Operational.evtx" $Out -Force
        Get-ChildItem $Out
    } else {
        $hive = "${L}:\Windows\System32\config\SYSTEM"
        takeown /f $hive /a | Out-Null; icacls $hive /grant "*S-1-5-32-544:F" | Out-Null
        $bak = Join-Path $here ("..\..\installer\gpt-backup\SYSTEM-before-trace-$Mode-" + (Get-Date -Format yyyyMMdd-HHmmss))
        Copy-Item $hive $bak
        "hive backup: $bak"
        $new = "$env:TEMP\SYSTEM-trace.new"
        Push-Location (Join-Path $here "..\winpe")
        try { python offreg_autologger.py $hive $new $Mode } finally { Pop-Location }
        if ($LASTEXITCODE -ne 0) { throw "offreg_autologger.py failed" }
        Copy-Item $new $hive -Force
        "SYSTEM hive updated (trace $Mode)"
    }
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
    adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
}
