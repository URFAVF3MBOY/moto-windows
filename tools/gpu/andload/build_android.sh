#!/bin/bash
NDK=~/android-ndk-r27c
CC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang
SRC=/mnt/c/Users/you/Documents/moto-windows/tools/gpu/andload
OUT=/mnt/c/Users/you/Documents/moto-windows/build-out/andload
mkdir -p $OUT
$CC -O1 -g -Wall -o $OUT/test_usc $SRC/test_usc.c $SRC/elfload.c $SRC/os_android.c $SRC/srvemu.c $SRC/srvemu_fake.c -ldl
$CC -O1 -g -Wall -c -o $OUT/vkcopy_andload.o -Dmain=vkcopy_main $SRC/../capture/vkcopy.c && $CC -O1 -g -Wall -c -o $OUT/vktri_andload.o -Dmain=vktri_main $SRC/../capture/vktri.c && $CC -O1 -g -Wall -c -o $OUT/vkfill_andload.o -Dmain=vkfill_main $SRC/../capture/vkfill.c && $CC -O1 -g -Wall -o $OUT/test_vk $SRC/test_vk.c $SRC/elfload.c $SRC/os_android.c $SRC/srvemu.c $SRC/srvemu_fake.c $OUT/vkfill_andload.o $OUT/vkcopy_andload.o $OUT/vktri_andload.o -ldl
