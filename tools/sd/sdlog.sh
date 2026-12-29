#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
if [ "$1" = clear ]; then head -c 4096 /dev/zero > $D/zero4k; $P write $D/zero4k 232000000; echo cleared; exit; fi
$P read 232000000 0x10000 $D/sdlog.bin >/dev/null || exit 1
[ "$(head -c 8 $D/sdlog.bin)" = MWSDLOG1 ] || { echo "no sdcard log"; exit 1; }
len=$(od -A n -t u4 -j 8 -N 4 $D/sdlog.bin | tr -d ' ')
dd if=$D/sdlog.bin bs=1 skip=16 count=$len 2>/dev/null
echo; echo "counters:"; od -A n -t u8 -j $((0x10000 - 56)) -N 32 $D/sdlog.bin
