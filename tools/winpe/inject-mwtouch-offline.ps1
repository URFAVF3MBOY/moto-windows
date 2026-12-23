param([int]$Index = 1, [string]$Iso = "D:\", [Parameter(Mandatory)][string]$Sys, [Parameter(Mandatory)][string]$Ufs, [Parameter(Mandatory)][string]$Out,
      [string]$Python = "python")
$ErrorActionPreference = "Stop"
$adk = Join-Path ${env:ProgramFiles(x86)} "Windows Kits/10/Assessment and Deployment Kit/Deployment Tools/amd64/DISM/dism.exe"
$dism = if (Test-Path $adk) { $adk } else { "dism.exe" }
New-Item -ItemType Directory -Force $Out | Out-Null
$wim = Join-Path $Out "boot.wim"; $mnt = "C:\mwmnt"
Copy-Item (Join-Path $Iso "sources\boot.wim") $wim -Force
attrib -r $wim
if (Test-Path "$mnt\Windows") { & $dism /English /Unmount-Wim /MountDir:$mnt /Discard | Out-Null }
New-Item -ItemType Directory -Force $mnt | Out-Null
& $dism /English /Mount-Wim /WimFile:$wim /Index:$Index /MountDir:$mnt
$ok = $false
try {
    Copy-Item $Sys (Join-Path $mnt "Windows\System32\drivers\MwTouch.sys") -Force
    if ($env:MWINFO -eq "1") { Copy-Item (Join-Path $PSScriptRoot "mwinfo.cmd") (Join-Path $mnt "mwinfo.cmd") -Force }
    Copy-Item $Ufs (Join-Path $mnt "Windows\System32\drivers\MwUfs.sys") -Force
    $hive = Join-Path $mnt "Windows\System32\config\SYSTEM"
    $orig = Join-Path $Out "SYSTEM.orig"; $new = Join-Path $Out "SYSTEM.new"
    Copy-Item $hive $orig -Force
    & $Python (Join-Path $PSScriptRoot "offreg_mwtouch.py") $orig $new
    if ($LASTEXITCODE -ne 0) { throw "offreg_mwtouch.py failed" }
    Copy-Item $new $hive -Force
    Get-ChildItem $hive | Format-Table Name, Length | Out-String
    $ok = $true
} finally {
    if ($ok) { & $dism /English /Unmount-Wim /MountDir:$mnt /Commit } else { & $dism /English /Unmount-Wim /MountDir:$mnt /Discard }
}
"done: $wim"
