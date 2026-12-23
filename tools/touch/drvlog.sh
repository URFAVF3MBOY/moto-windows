#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
if [ "$1" = clear ]; then head -c 8192 /dev/zero > $D/zero8k; $P write $D/zero8k 23CF00000; echo cleared; exit; fi
$P read 23CF00000 0x2000 $D/drvlog.bin && ls -l $D/drvlog.bin
