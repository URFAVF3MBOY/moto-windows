#!/system/bin/sh
set -e
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
[ -f $D/touchfw.bin ] || { echo "no $D/touchfw.bin"; exit 1; }
$P write $D/touchfw.bin 23C000000
$P verify $D/touchfw.bin 23C000000
printf 'MWTOUCH2\000\000\000\074\002\000\000\000' > $D/touch2.hdr
head -c 4080 /dev/zero >> $D/touch2.hdr
$P write $D/touch2.hdr 200000000
sh $D/readlog.sh clear >/dev/null
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync; reboot
