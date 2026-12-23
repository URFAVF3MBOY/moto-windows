#!/bin/bash
set -e
NDK=~/android-ndk-r27c
SRC=/mnt/c/Users/you/Documents/moto-windows/tools/gpu/capture
OUT=/mnt/c/Users/you/Documents/moto-windows/build-out/corpus
mkdir -p $OUT
for c in $SRC/corpus/*${1}*.comp; do
  n=$(basename $c .comp)
  $NDK/shader-tools/linux-x86_64/glslc -fshader-stage=compute -o $OUT/$n.spv $c
done
echo compiled
