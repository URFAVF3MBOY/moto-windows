#!/bin/bash
export MSYS_NO_PATHCONV=1
R=C:/Users/you/Documents/moto-windows
S=C:/Temp/moto-windows
cmd /c "$(cygpath -w $R/tools/gpu/andload/build_win.cmd)" 2>&1 | grep -E "error|built" || exit 1
powershell -NoProfile -Command "& '$R/tools/winpe/add-kmdf-to-bootwim.ps1' -Wim '$S/pe/boot.wim' -Sys '$S/kmd/MwGpuKmd.sys' -Service MwGpuKmd -Hid MWGP0001 -Desc 'PowerVR BXM-8-256 (Imagination)' -Display -GpuTrace -Extra @('$R/build-out/gpufw/rgx.fw', '$S/kmd/kmttest.exe', '$R/build-out/andload/test_usc.exe', '$R/build-out/andload/test_vk.exe', '$R/build-out/andload/pvr_vk.dll', '$R/build-out/andload/vkfill.exe', '$R/build-out/andload/vkcopy.exe', '$R/build-out/andload/vktri.exe', '$R/build-out/andload/fill.spv', '$S/vlib/libusc.so', '$S/vlib/libsrv_um.so', '$S/vlib/libufwriter.so', '$S/vlib/vulkan.mtk.so', '$S/vlib/libc++.so', '$R/build-out/bridge/fill.bin', '$R/build-out/gpufw/rgx.sh', '$R/build-out/capture/tri.vert.spv', '$R/build-out/capture/tri.frag.spv') -Python C:/Users/you/AppData/Local/Programs/Python/Python314/python.exe" | grep -E "done:|rror"
C:/Users/you/AppData/Local/Programs/Python/Python314/python.exe $R/tools/winpe/mkpreload.py "$S/pe/iso" --bcd $R/images/winpe-bcd/BCD --wim "$S/pe/boot.wim" -o $R/build-out/preload-gpu.bin | tail -1
adb push $R/build-out/preload-gpu.bin /data/local/tmp/mw/preload-gpu.bin | tail -1
adb shell "su -c 'sh /data/local/tmp/mw/gpulog.sh clear; sh /data/local/tmp/mw/txtlog.sh clear; sh /data/local/tmp/mw/boot-winpe.sh /data/local/tmp/mw/preload-gpu.bin'" 2>&1 | tail -1
sleep 60
for i in $(seq 1 60); do
  if [ "$(adb get-state 2>/dev/null)" = device ] && [ "$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ]; then break; fi
  sleep 10
done
L=$S/txtlog-${1:-andload}.bin
adb shell "su -c 'sh /data/local/tmp/mw/txtlog.sh'" >/dev/null && adb pull /data/local/tmp/mw/txtlog.bin $L >/dev/null
tail -c +17 $L | tr -d "\000" | sed -n "/andload exit/,/andload vk exit/p" | grep -v "elfload: .*unresolved\|open(/dev/dri/renderD1[2-9][0-9]" > $S/${1:-andload}.txt; cat $S/${1:-andload}.txt
