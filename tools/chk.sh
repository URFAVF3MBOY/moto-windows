#!/bin/bash
R=$(ls ~/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf)
cd /mnt/c/Users/you/Documents/moto-windows/twrp/woa-bin
for f in *; do echo "== $f: $($R -h $f | grep -E 'Type:' | awk '{print $2}') interp=$($R -l $f | grep -o 'interpreter: [^]]*')"; $R -d $f | grep NEEDED | awk '{print "   ", $5}'; done
