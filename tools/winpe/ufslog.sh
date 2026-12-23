#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
if [ "$1" = clear ]; then head -c 4096 /dev/zero > $D/zero4k; $P write $D/zero4k 23CF02000; echo cleared; exit; fi
$P read 23CF02000 0xE000 $D/ufslog.bin && ls -l $D/ufslog.bin
