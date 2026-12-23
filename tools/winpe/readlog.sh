#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
if [ "$1" = clear ]; then head -c 4096 /dev/zero > $D/zero4k; $P write $D/zero4k 23D000000; echo cleared; exit; fi
$P read 23D000000 0x1000000 $D/uefilog.raw && ls -l $D/uefilog.raw
