#!/bin/bash
set -e
CC=$(ls ~/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang)
cd "$(dirname "$0")"
$CC -O2 -static -Wall -o mmio mmio.c
ls -l mmio
