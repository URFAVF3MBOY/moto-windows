#!/bin/bash
set -e
CC=$(ls ~/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang)
cd /mnt/c/Users/you/Documents/moto-windows/tools/winpe
$CC -O2 -static -Wall -o physcopy physcopy.c
file physcopy 2>/dev/null || ls -l physcopy
