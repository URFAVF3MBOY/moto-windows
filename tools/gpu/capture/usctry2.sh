#!/bin/bash
export MSYS_NO_PATHCONV=1
USC_VA=${USC_VA:-e0000b1d00}
W=/data/local/tmp/mw
R=C:/Users/you/Documents/moto-windows
PY=C:/Users/you/AppData/Local/Programs/Python/Python314/python.exe
n=$1; P=""
G=${VKFILL_GROUPS:-1}
T=$n; [ "$G" = 1 ] || T=$n.g$G
if [ -n "$2" ]; then
  for t in $(echo "$2" | tr ',' ' '); do
    off=${t%%=*}; hex=${t#*=}
    P="$P${P:+,}$(printf '%x' $((0x$USC_VA + 0x$off)))=$hex"
  done
fi
run() {
  adb shell "rm -rf $W/cap; mkdir -p $W/cap; cd $W/capture && VKFILL_GROUPS=$G VKFILL_PRINT=${VKFILL_PRINT:-5} PVRHOOK_PATCH='$1' PVRHOOK_DIR=$W/cap LD_PRELOAD=\$PWD/pvrhook.so timeout 10 ./vkfill $n.spv" | grep -E "after|->"
  rm -rf "$2"; mkdir -p "$(dirname "$2")"
  adb pull $W/cap "$2" >/dev/null 2>&1
}
adb push "$R/build-out/corpus/$n.spv" $W/capture/$n.spv >/dev/null
B=$R/build-out/usctry/$T.base
[ -d "$B" ] || run "" "$B" >/dev/null
run "$P" "$R/build-out/usctry/$T.try"
"$PY" -I "$R/tools/gpu/capture/memdiff.py" "$B" "$R/build-out/usctry/$T.try"
