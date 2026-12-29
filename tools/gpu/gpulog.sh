#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
if [ "$1" = clear ]; then head -c 4096 /dev/zero > $D/zero4k; $P write $D/zero4k 233000000; echo cleared; exit; fi
$P read 233000000 0x40000 $D/gpulog.bin >/dev/null || exit 1
[ "$(head -c 8 $D/gpulog.bin)" = MWGPLOG1 ] || { echo "no gpu-probe log"; exit 1; }
len=$(od -A n -t u4 -j 8 -N 4 $D/gpulog.bin | tr -d ' ')
wrapped=$(od -A n -t u4 -j 12 -N 4 $D/gpulog.bin | tr -d ' ')
if [ "$wrapped" = 1 ]; then
  echo "(log wrapped: oldest part first)"
  dd if=$D/gpulog.bin bs=1 skip=$((16 + len)) count=$((0x40000 - 16 - 64 - 1 - len)) 2>/dev/null
fi
dd if=$D/gpulog.bin bs=1 skip=16 count=$len 2>/dev/null
echo; echo "counters:"; od -A n -t x8 -j $((0x40000 - 56)) -N 32 $D/gpulog.bin
