#!/bin/bash
export MSYS_NO_PATHCONV=1
R=/c/Users/you/Documents/moto-windows
B=$R/build-out
W=/data/local/tmp/mw
adb push "C:/Users/you/Documents/moto-windows/build-out/capture/pvrhook.so" "C:/Users/you/Documents/moto-windows/build-out/capture/vkfill" $W/capture/ >/dev/null
adb shell "chmod 755 $W/capture/vkfill"
for s in $B/corpus/*${1}*.spv; do
  n=$(basename $s .spv)
  adb push "C:/Users/you/Documents/moto-windows/build-out/corpus/$n.spv" $W/capture/$n.spv >/dev/null
  adb shell "rm -rf $W/cap; mkdir -p $W/cap; cd $W/capture && PVRHOOK_DIR=$W/cap LD_PRELOAD=\$PWD/pvrhook.so ./vkfill $n.spv" | grep "after" | sed "s/^/$n: /"
  rm -rf $B/corpus/$n; adb pull $W/cap "C:/Users/you/Documents/moto-windows/build-out/corpus/$n" >/dev/null
done
