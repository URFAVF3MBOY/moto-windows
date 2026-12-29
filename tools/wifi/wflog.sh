#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
$P read 231000000 0x40000 $D/wflog.bin > /dev/null || exit 1
[ "$(head -c 8 $D/wflog.bin)" = MWWFLOG1 ] || { echo "no wifi-probe log"; exit 1; }
n=$(od -An -t u4 -j 8 -N 4 $D/wflog.bin | tr -d ' ')
tail -c +17 $D/wflog.bin | head -c $n
