param([Parameter(Mandatory)][string]$Wim, [Parameter(Mandatory)][string]$Sys, [Parameter(Mandatory)][string]$Service,
      [Parameter(Mandatory)][string]$Hid, [string]$Class = "", [Parameter(Mandatory)][string]$Desc,
      [string[]]$Extra = @(), [int]$Index = 1, [string]$Python = "python", [switch]$Display, [switch]$GpuTrace)
$ErrorActionPreference = "Stop"
$adk = Join-Path ${env:ProgramFiles(x86)} "Windows Kits/10/Assessment and Deployment Kit/Deployment Tools/amd64/DISM/dism.exe"
$dism = if (Test-Path $adk) { $adk } else { "dism.exe" }
$mnt = "C:\mwmnt"
attrib -r $Wim
if (Test-Path "$mnt\Windows") { & $dism /English /Unmount-Wim /MountDir:$mnt /Discard | Out-Null }
New-Item -ItemType Directory -Force $mnt | Out-Null
& $dism /English /Mount-Wim /WimFile:$Wim /Index:$Index /MountDir:$mnt
if ($LASTEXITCODE -ne 0) { throw "mount failed" }
$ok = $false
try {
    Copy-Item $Sys (Join-Path $mnt "Windows\System32\drivers\$Service.sys") -Force
    foreach ($e in $Extra) { Copy-Item $e (Join-Path $mnt "Windows\System32\drivers") -Force }
    $hive = Join-Path $mnt "Windows\System32\config\SYSTEM"
    $tmp = Join-Path $env:TEMP "mw-system"
    New-Item -ItemType Directory -Force $tmp | Out-Null
    Copy-Item $hive "$tmp\SYSTEM.orig" -Force
    if ($Display) { & $Python (Join-Path $PSScriptRoot "offreg_display.py") "$tmp\SYSTEM.orig" "$tmp\SYSTEM.new" $Service $Hid $Desc }
    else { & $Python (Join-Path $PSScriptRoot "offreg_driver.py") "$tmp\SYSTEM.orig" "$tmp\SYSTEM.new" $Service $Hid $Class $Desc }
    if ($LASTEXITCODE -ne 0) { throw "offreg script failed" }
    if ($GpuTrace) {
        Copy-Item (Join-Path $PSScriptRoot "mwgpu.cmd") (Join-Path $mnt "mwgpu.cmd") -Force
        Move-Item "$tmp\SYSTEM.new" "$tmp\SYSTEM.mid" -Force
        & $Python (Join-Path $PSScriptRoot "offreg_gputrace.py") "$tmp\SYSTEM.mid" "$tmp\SYSTEM.new" pe
        if ($LASTEXITCODE -ne 0) { throw "offreg_gputrace.py failed" }
    }
    Copy-Item "$tmp\SYSTEM.new" $hive -Force
    $ok = $true
} finally {
    if ($ok) { & $dism /English /Unmount-Wim /MountDir:$mnt /Commit } else { & $dism /English /Unmount-Wim /MountDir:$mnt /Discard }
}
"done: $Wim"
