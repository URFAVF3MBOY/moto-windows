param([Parameter(Mandatory)][string]$Msi, [ValidateSet("on", "off")][string]$Touch = "off", [switch]$NoBoot)
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$mw = "/data/local/tmp/mw"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Resolve-Path (Join-Path $here "..\..")
$py = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $py) { $py = "$env:LOCALAPPDATA\Programs\Python\Python314\python.exe" }
$offreg = Join-Path $here "..\winpe\offreg_vnc.py"
$stamp = Get-Date -Format yyyyMMdd-HHmmss
$bakdir = Join-Path $root "installer\gpt-backup"

$pwfile = Join-Path $root "notes\vnc.txt"
if (Test-Path $pwfile) { $pw = (Get-Content $pwfile -TotalCount 1).Trim() }
else {
    $chars = "abcdefghijkmnpqrstuvwxyz23456789".ToCharArray()
    $pw = -join (1..8 | ForEach-Object { $chars | Get-Random })
    New-Item -ItemType Directory -Force (Split-Path $pwfile) | Out-Null
    Set-Content -Encoding ascii $pwfile $pw
}

$x = Join-Path $env:TEMP "mwvnc-$stamp"
Start-Process msiexec -ArgumentList "/a `"$((Resolve-Path $Msi).Path)`" /qn TARGETDIR=`"$x`"" -Wait
$src = Join-Path $x "PFiles\TightVNC"
if (-not (Test-Path "$src\tvnserver.exe")) { throw "tvnserver.exe not found after unpacking $Msi" }
$viewer = Join-Path $root "build-out\vnc"
New-Item -ItemType Directory -Force $viewer | Out-Null
Copy-Item "$src\tvnviewer.exe" $viewer -Force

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
    $dst = "${L}:\Program Files\TightVNC"
    New-Item -ItemType Directory -Force $dst | Out-Null
    Copy-Item "$src\*" $dst -Force
    "copied: " + ((Get-ChildItem $dst -File).Name -join ", ")
    New-Item -ItemType Directory -Force $bakdir | Out-Null
    $cfg = "${L}:\Windows\System32\config"
    foreach ($h in "SYSTEM", "SOFTWARE") {
        takeown /f "$cfg\$h" /a | Out-Null; icacls "$cfg\$h" /grant "*S-1-5-32-544:F" | Out-Null
        Copy-Item "$cfg\$h" (Join-Path $bakdir "$h-before-vnc-$stamp")
    }
    "hive backups: $bakdir\*-before-vnc-$stamp"
    & $py $offreg "$cfg\SYSTEM" "$env:TEMP\SYSTEM-vnc.new" "$cfg\SOFTWARE" "$env:TEMP\SOFTWARE-vnc.new" $pw $Touch
    if ($LASTEXITCODE -ne 0) { throw "offreg_vnc.py failed" }
    Copy-Item "$env:TEMP\SYSTEM-vnc.new" "$cfg\SYSTEM" -Force
    Copy-Item "$env:TEMP\SOFTWARE-vnc.new" "$cfg\SOFTWARE" -Force
    "hives updated (touch $Touch); VNC password in notes\vnc.txt"
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
}
adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
Start-Sleep 12
adb wait-for-device
if (-not $NoBoot) { adb shell "su -c 'sh $mw/ufslog.sh clear >/dev/null; sh $mw/boot-windows.sh'" }
