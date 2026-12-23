param([Parameter(Mandatory)][string]$Edit, [string]$Copy, [string]$Arg)
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$mw = "/data/local/tmp/mw"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$offreg = Join-Path $here "..\winpe\offreg_$Edit.py"
if (-not (Test-Path $offreg)) { throw "no $offreg" }
$bak = Join-Path $here ("..\..\installer\gpt-backup\SYSTEM-before-$Edit-" + (Get-Date -Format yyyyMMdd-HHmmss))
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
    if ($Copy) {
        $dst = "${L}:\Windows\System32\drivers\" + (Split-Path $Copy -Leaf)
        if (Test-Path $dst) { takeown /f $dst /a | Out-Null; icacls $dst /grant "*S-1-5-32-544:F" | Out-Null }
        Copy-Item $Copy $dst -Force
        "copied $dst"
    }
    $hive = "${L}:\Windows\System32\config\SYSTEM"
    takeown /f $hive /a | Out-Null; icacls $hive /grant "*S-1-5-32-544:F" | Out-Null
    New-Item -ItemType Directory -Force (Split-Path $bak) | Out-Null
    Copy-Item $hive $bak
    "hive backup: $bak"
    $new = "$env:TEMP\SYSTEM-$Edit.new"
    Remove-Item $new -ErrorAction SilentlyContinue
    if ($Arg) { python $offreg $hive $new $Arg } else { python $offreg $hive $new }
    if ($LASTEXITCODE -ne 0) { throw "offreg_$Edit.py failed" }
    if (Test-Path $new) { Copy-Item $new $hive -Force; "SYSTEM hive updated ($Edit $Arg)" }
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
}
adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
