param([int]$Index = 1, [string]$Iso = "D:\",[Parameter(Mandatory)][string]$Drivers, [Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = "Stop"
$adkDism = Join-Path ${env:ProgramFiles(x86)} "Windows Kits/10/Assessment and Deployment Kit/Deployment Tools/amd64/DISM/dism.exe"
$dism = if (Test-Path $adkDism) { $adkDism } else { "dism.exe" }
"using DISM: $dism"
New-Item -ItemType Directory -Force $Out | Out-Null
$wim = Join-Path $Out "boot.wim"; $mnt = Join-Path $Out "mount"
Copy-Item (Join-Path $Iso "sources\boot.wim") $wim -Force
attrib -r $wim
New-Item -ItemType Directory -Force $mnt | Out-Null
& $dism /English /Mount-Wim /WimFile:$wim /Index:$Index /MountDir:$mnt
try {
    & $dism /English /Image:$mnt /Add-Driver /Driver:$Drivers /Recurse /ForceUnsigned
    & $dism /English /Image:$mnt /Get-Drivers | Select-String -Pattern "mwtouch" -Context 0,6
} finally {
    & $dism /English /Unmount-Wim /MountDir:$mnt /Commit
}
"done: $wim"
