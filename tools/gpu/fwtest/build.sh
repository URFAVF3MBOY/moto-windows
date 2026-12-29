#!/bin/sh
cd "$(dirname "$0")"
VC=$(cygpath -m "$(ls -d "/c/Program Files/Microsoft Visual Studio/"*/*/VC/Tools/MSVC/* | tail -1)")
SDK="C:/Program Files (x86)/Windows Kits/10"; V=$(ls "$SDK/Include" | tail -1)
export INCLUDE="$VC/include;$SDK/Include/$V/ucrt;$SDK/Include/$V/shared;$SDK/Include/$V/um"
export LIB="$VC/lib/x64;$SDK/Lib/$V/ucrt/x64;$SDK/Lib/$V/um/x64"
K=../../../drivers/gpu-probe/ddk
"$VC/bin/Hostx64/x64/cl.exe" -nologo -W3 -wd4005 -I$K/shim -I$K/include -I$K/include/public -I$K/include/volcanic \
  -I$K/hwdefs/volcanic -I$K/hwdefs/volcanic/km -I$K/services/include fwtest.c -Fefwtest.exe >cl.log 2>&1 || { cat cl.log; exit 1; }
./fwtest.exe "${1:-../../../build-out/gpufw/rgx.fw}"
