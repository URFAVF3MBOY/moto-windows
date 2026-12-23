param([Parameter(Mandatory)][string]$Touch, [Parameter(Mandatory)][string]$Ufs)
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$mw = "/data/local/tmp/mw"
$Touch = (Resolve-Path $Touch).Path; $Ufs = (Resolve-Path $Ufs).Path
$offreg = Join-Path $PSScriptRoot "..\winpe\offreg_mwtouch.py"
$adk = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\Assessment and Deployment Kit\Deployment Tools\amd64\DISM\dism.exe"
$dism = if (Test-Path $adk) { $adk } else { "dism.exe" }
$work = Join-Path $env:TEMP "winre-mw"
$mnt = Join-Path $work "mnt"
$wim = Join-Path $work "Winre.wim"
if (Test-Path $mnt) { & $dism /English /Unmount-Image /MountDir:$mnt /Discard | Out-Null }
Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $mnt | Out-Null

adb wait-for-device
adb shell "su -c 'setsid sh $mw/winmsc.sh start > $mw/winmsc.log 2>&1 < /dev/null &'"
$disk = $null
for ($i = 0; $i -lt 30 -and -not $disk; $i++) {
    Start-Sleep 2
    $disk = Get-Disk | Where-Object { $_.FriendlyName -like '*File-Stor*' -and $_.LogicalSectorSize -eq 4096 }
}
if (-not $disk) { throw "the phone's USB drive did not show up" }
$used = (Get-PSDrive -PSProvider FileSystem).Name
$free = [char[]](80..90) | ForEach-Object { [string]$_ } | Where-Object { $used -notcontains $_ }
$W = $free[0]; $S = $free[1]
Add-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${W}:\"
Add-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 2 -AccessPath "${S}:\"
try {
    $src = "${W}:\Recovery\WindowsRE\Winre.wim"
    $re = "${W}:\Recovery\WindowsRE"
    takeown /f $re /r /d y /a | Out-Null
    icacls $re /grant "*S-1-5-32-544:F" /t | Out-Null
    attrib -s -h -r $src
    if (-not (Test-Path "$src.bak")) { Copy-Item $src "$src.bak"; "backup: $src.bak" }
    Copy-Item $src $wim
    attrib -s -h -r $wim
    & $dism /English /Mount-Image /ImageFile:$wim /Index:1 /MountDir:$mnt
    if ($LASTEXITCODE -ne 0) { throw "mount failed" }
    $ok = $false
    try {
        Copy-Item $Touch "$mnt\Windows\System32\drivers\MwTouch.sys" -Force
        Copy-Item $Ufs "$mnt\Windows\System32\drivers\MwUfs.sys" -Force
        $hive = "$mnt\Windows\System32\config\SYSTEM"
        Copy-Item $hive "$work\SYSTEM.orig"
        python $offreg "$work\SYSTEM.orig" "$work\SYSTEM.new"
        if ($LASTEXITCODE -eq 0) { Copy-Item "$work\SYSTEM.new" $hive -Force; $ok = $true }
    } catch { $_ }
    & $dism /English /Unmount-Image /MountDir:$mnt $(if ($ok) { "/Commit" } else { "/Discard" })
    if (-not $ok) { throw "adding the drivers failed, Winre.wim left as it was" }
    Copy-Item $wim $src -Force
    "Winre.wim updated ($([math]::Round((Get-Item $src).Length / 1MB)) MB)"

    $xml = [xml](Get-Content "${W}:\Windows\System32\Recovery\ReAgent.xml")
    $id = $xml.WindowsRE.WinreBCD.id
    $bcd = "${S}:\EFI\Microsoft\Boot\BCD"
    bcdedit /store $bcd /set $id testsigning on
    bcdedit /store $bcd /enum $id | Select-String "description|testsigning|osdevice"
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 2 -AccessPath "${S}:\"
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${W}:\"
    adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
}
