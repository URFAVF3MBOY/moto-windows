#!/bin/bash
set -e
CC=$(ls ~/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang)
cd /mnt/c/Users/you/Documents/moto-windows/tools/partition
for t in f2fs_resize loop4k gptshrink; do
    $CC -O2 -static -Wall -o ../../installer/phone/$t $t.c
done
file ../../installer/phone/{f2fs_resize,loop4k,gptshrink}
$CC -O2 -static -Wall -o ../../images/mtgauge ../battery/mtgauge.c
