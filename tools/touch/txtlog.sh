#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
if [ "$1" = clear ]; then head -c 4096 /dev/zero > $D/zero4k; $P write $D/zero4k 23CF10000; echo cleared; exit; fi
$P read 23CF10000 0xF0000 $D/txtlog.bin && ls -l $D/txtlog.bin
