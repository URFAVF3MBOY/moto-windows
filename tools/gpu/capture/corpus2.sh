#!/bin/bash
NDK=~/android-ndk-r27c
SRC=/mnt/c/Users/you/Documents/moto-windows/tools/gpu/capture
OUT=/mnt/c/Users/you/Documents/moto-windows/build-out/corpus
for c in $SRC/corpus2/*.comp; do $NDK/shader-tools/linux-x86_64/glslc -fshader-stage=compute -o $OUT/$(basename $c .comp).spv $c; done
