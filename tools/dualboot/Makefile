selector.bin: selector.S
	clang --target=aarch64-linux-gnu -c selector.S -o selector.o
	llvm-objcopy -O binary selector.o selector.bin
