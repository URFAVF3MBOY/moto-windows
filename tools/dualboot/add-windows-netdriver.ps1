param([Parameter(Mandatory)][string]$Package, [Parameter(Mandatory)][string]$Hid, [Parameter(Mandatory)][string]$Name)
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$mw = "/data/local/tmp/mw"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$py = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $py) { $py = "$env:LOCALAPPDATA\Programs\Python\Python314\python.exe" }
$offreg = Join-Path $here "..\winpe\offreg_netinstall.py"
$stamp = Get-Date -Format yyyyMMdd-HHmmss
$bakdir = Join-Path $here "..\..\installer\gpt-backup"
$inf = (Get-ChildItem $Package -Filter *.inf | Select-Object -First 1).Name
if (-not $inf) { throw "no .inf in $Package" }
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
    $dst = "${L}:\mwdrv\$Name"
    New-Item -ItemType Directory -Force $dst | Out-Null
    Get-ChildItem $Package -File | Where-Object { $_.Extension -in '.inf', '.sys', '.cat', '.cer' } | Copy-Item -Destination $dst -Force
    "staged: " + ((Get-ChildItem $dst -File).Name -join ", ")
    New-Item -ItemType Directory -Force $bakdir | Out-Null
    $cfg = "${L}:\Windows\System32\config"
    foreach ($h in "SYSTEM", "SOFTWARE") {
        takeown /f "$cfg\$h" /a | Out-Null; icacls "$cfg\$h" /grant "*S-1-5-32-544:F" | Out-Null
        Copy-Item "$cfg\$h" (Join-Path $bakdir "$h-before-$Name-$stamp")
    }
    "hive backups: $bakdir\*-before-$Name-$stamp"
    & $py $offreg "$cfg\SYSTEM" "$env:TEMP\SYSTEM-$Name.new" "$cfg\SOFTWARE" "$env:TEMP\SOFTWARE-$Name.new" $Hid $Name "C:\mwdrv\$Name\$inf" "C:\mwdrv\$Name\pnputil.log"
    if ($LASTEXITCODE -ne 0) { throw "offreg_netinstall.py failed" }
    Copy-Item "$env:TEMP\SYSTEM-$Name.new" "$cfg\SYSTEM" -Force
    Copy-Item "$env:TEMP\SOFTWARE-$Name.new" "$cfg\SOFTWARE" -Force
    "hives updated"
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
}
adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
Start-Sleep 12
adb wait-for-device
