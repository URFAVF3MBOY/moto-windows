#!/bin/bash
set -e
NDK=~/android-ndk-r27c
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
CC=$BIN/aarch64-linux-android30-clang
SRC=/mnt/c/Users/you/Documents/moto-windows/tools/gpu/capture
OUT=/mnt/c/Users/you/Documents/moto-windows/build-out/capture
mkdir -p $OUT
$CC -O2 -Wall -shared -fPIC -o $OUT/pvrhook.so $SRC/pvrhook.c -ldl
$CC -O2 -Wall -o $OUT/vkfill $SRC/vkfill.c -ldl
$CC -O2 -Wall -o $OUT/vkcopy $SRC/vkcopy.c -ldl
$CC -O2 -Wall -o $OUT/vktri $SRC/vktri.c -ldl
$CC -O2 -Wall -o $OUT/vkimg $SRC/vkimg.c -ldl
$NDK/shader-tools/linux-x86_64/glslc -o $OUT/tri.vert.spv $SRC/tri.vert
$NDK/shader-tools/linux-x86_64/glslc -o $OUT/tri.frag.spv $SRC/tri.frag
$NDK/shader-tools/linux-x86_64/glslc -fshader-stage=compute -o $OUT/fill.spv $SRC/fill.comp
ls -l $OUT
