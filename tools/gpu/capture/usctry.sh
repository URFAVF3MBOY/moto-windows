#!/bin/bash
export MSYS_NO_PATHCONV=1
USC_VA=${USC_VA:-e0000b1d00}
W=/data/local/tmp/mw
n=$1; shift
P=""
if [ -n "$1" ]; then
  for t in $(echo "$1" | tr ',' ' '); do
    off=${t%%=*}; hex=${t#*=}
    va=$(printf '%x' $((0x$USC_VA + 0x$off)))
    P="$P${P:+,}$va=$hex"
  done
fi
adb push "C:/Users/you/Documents/moto-windows/build-out/corpus/$n.spv" $W/capture/$n.spv >/dev/null
adb shell "rm -rf $W/cap; mkdir -p $W/cap; cd $W/capture && PVRHOOK_PATCH='$P' PVRHOOK_DIR=$W/cap LD_PRELOAD=\$PWD/pvrhook.so timeout 10 ./vkfill $n.spv" | grep -E "after|->"
adb shell "grep -E 'patch' $W/cap/log.txt"
