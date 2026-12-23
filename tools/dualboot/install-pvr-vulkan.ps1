param([Parameter(Mandatory)][string]$Build, [Parameter(Mandatory)][string]$Kmd, [Parameter(Mandatory)][string]$Trace,
      [Parameter(Mandatory)][string]$RgxSh, [string]$Spv, [string]$Loader, [switch]$NoBoot)
$ErrorActionPreference = "Stop"
$env:MSYS_NO_PATHCONV = "1"
$mw = "/data/local/tmp/mw"
$tmp = Join-Path $env:TEMP "pvr-vendor"
New-Item -ItemType Directory -Force $tmp | Out-Null
adb wait-for-device
foreach ($f in "lib64/libsrv_um.so", "lib64/libusc.so", "lib64/libufwriter.so", "lib64/hw/vulkan.mtk.so") { adb pull "/vendor/$f" $tmp | Out-Null }
adb pull /system/lib64/libc++.so $tmp | Out-Null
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
    $sys = "${L}:\Windows\System32"
    function Put($src, $dst) {
        if (Test-Path $dst) { takeown /f $dst /a | Out-Null; icacls $dst /grant "*S-1-5-32-544:F" | Out-Null }
        Copy-Item $src $dst -Force
    }
    Put $Kmd "$sys\drivers\MwGpuKmd.sys"
    Put (Join-Path $Build "pvr_vk.dll") "$sys\pvr_vk.dll"
    '{ "file_format_version": "1.0.0", "ICD": { "library_path": "pvr_vk.dll", "api_version": "1.1.0" } }' |
        Set-Content -Encoding ascii "$sys\pvr_vk.json"
    New-Item -ItemType Directory -Force "$sys\pvr" | Out-Null
    Get-ChildItem $tmp -File | ForEach-Object { Put $_.FullName "$sys\pvr\$($_.Name)" }
    Put $Trace "$sys\pvr\fill.bin"
    Put $RgxSh "$sys\pvr\rgx.sh"
    New-Item -ItemType Directory -Force "${L}:\mwgpu" | Out-Null
    New-Item -ItemType Directory -Force "${L}:\mwgpu\logs" | Out-Null
    icacls "${L}:\mwgpu\logs" /grant "*S-1-1-0:(OI)(CI)F" /grant "*S-1-15-2-1:(OI)(CI)F" | Out-Null
    icacls "${L}:\mwgpu\logs" /setintegritylevel "(OI)(CI)low" | Out-Null
    foreach ($t in "vkfill.exe", "vkcopy.exe", "vktri.exe", "fill.spv", "vkwin.exe", "win.vert.spv", "win.frag.spv") { Copy-Item (Join-Path $Build $t) "${L}:\mwgpu\" -Force }
    @'
@echo off
rem A turning triangle in a window, drawn by the GPU through the Vulkan loader and the PowerVR ICD: 10 s light,
rem then 30 s with 20000 triangles per frame (open Task Manager > Performance > GPU). Output in vkwin-test.txt.
cd /d %~dp0
set O=%~dp0vkwin-test.txt
echo vkwin test %date% %time% > %O%
vkwin.exe 10 1 >> %O% 2>&1
echo light exit %errorlevel% >> %O%
vkwin.exe 30 20000 >> %O% 2>&1
echo heavy exit %errorlevel% >> %O%
type logs\pvr_vk-vk*.log >> %O% 2>&1
'@ | Set-Content -Encoding ascii "${L}:\mwgpu\vkwin-test.cmd"
    if ($Spv) { Get-ChildItem $Spv -Filter "tri.*.spv" | Copy-Item -Destination "${L}:\mwgpu\" -Force }
    @'
@echo off
rem Vulkan tests with the PowerVR ICD: loaded directly, through the Vulkan loader (adapter registry), and through
rem the loader with VK_DRIVER_FILES. Output in vulkan-test.txt next to this file.
cd /d %~dp0
set O=%~dp0vulkan-test.txt
echo vulkan test %date% %time% > %O%
echo == ICD loaded directly >> %O%
set VKFILL_ICD=%SystemRoot%\System32\pvr_vk.dll
set ANDLOAD_ICD=%SystemRoot%\System32\pvr_vk.dll
vkfill.exe fill.spv >> %O% 2>&1
echo fill exit %errorlevel% >> %O%
vkcopy.exe >> %O% 2>&1
echo copy exit %errorlevel% >> %O%
vktri.exe >> %O% 2>&1
echo tri exit %errorlevel% >> %O%
type logs\pvr_vk-vk*.log >> %O% 2>&1
set VKFILL_ICD=
set ANDLOAD_ICD=
echo == through the Vulkan loader >> %O%
set VK_LOADER_DEBUG=error,warn,driver
vkfill.exe fill.spv >> %O% 2>&1
echo loader fill exit %errorlevel% >> %O%
vkcopy.exe >> %O% 2>&1
echo loader copy exit %errorlevel% >> %O%
vktri.exe >> %O% 2>&1
echo loader tri exit %errorlevel% >> %O%
echo == loader with VK_DRIVER_FILES >> %O%
set VK_DRIVER_FILES=%SystemRoot%\System32\pvr_vk.json
vkfill.exe fill.spv >> %O% 2>&1
echo loader+files fill exit %errorlevel% >> %O%
echo done >> %O%
'@ | Set-Content -Encoding ascii "${L}:\mwgpu\vulkan-test.cmd"
    if ($Loader -and -not (Test-Path "$sys\vulkan-1.dll")) { Copy-Item $Loader "$sys\vulkan-1.dll"; "copied the Vulkan loader" }
    @'
@echo off
rem Edge drawing through ANGLE's Vulkan backend on the PowerVR ICD, opening edge://gpu. Its own profile, so an Edge
rem that is already running (startup boost) can't swallow the switches. basicGLLineRasterization is off: it reserves
rem 4 varying components, which leaves 60 of the driver's 64 and caps ANGLE at ES 2.0 (it is skipped on vendor
rem PowerVR, but DXGI and so the Vulkan device report the ACPI IDs). Not --enable-features=Vulkan: Skia's own
rem Vulkan path wants the Win32 external memory extensions. DevTools on 9222 (mwusb-pc 5903:9222 reaches it).
rem Logs: C:\mwgpu\logs\edge.log and pvr_vk-msedge-<pid>.log.
taskkill /f /im msedge.exe >nul 2>&1
timeout /t 2 /nobreak >nul
start "" "%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe" --user-data-dir=C:\mwgpu\edge-profile --no-first-run --remote-debugging-port=9222 --use-angle=vulkan --disable-angle-features=basicGLLineRasterization --ignore-gpu-blocklist --enable-logging --v=1 --log-file=C:\mwgpu\logs\edge.log edge://gpu
'@ | Set-Content -Encoding ascii "${L}:\mwgpu\edge-vulkan.cmd"
    "Vulkan loader in the installed Windows: " + $(if (Test-Path "$sys\vulkan-1.dll") { "yes, " + (Get-Item "$sys\vulkan-1.dll").VersionInfo.FileVersion } else { "NO (vulkan-1.dll missing)" })
    "installed: MwGpuKmd.sys, pvr_vk.dll, pvr_vk.json, System32\pvr ($((Get-ChildItem "$sys\pvr").Count) files), C:\mwgpu\vulkan-test.cmd"
} finally {
    Remove-PartitionAccessPath -DiskNumber $disk.Number -PartitionNumber 3 -AccessPath "${L}:\"
}
adb shell "su -c 'setsid sh $mw/winmsc.sh stop > $mw/winmsc.log 2>&1 < /dev/null &'"
Start-Sleep 12
adb wait-for-device
if (-not $NoBoot) { adb shell "su -c 'sh $mw/ufslog.sh clear >/dev/null; sh $mw/boot-windows.sh'" }
