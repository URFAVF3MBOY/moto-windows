#!/system/bin/sh
set -e
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
printf 'MWUFSEXP' > $D/ufsexp.hdr
head -c 4088 /dev/zero >> $D/ufsexp.hdr
$P write $D/ufsexp.hdr 200000000
sh $D/readlog.sh clear >/dev/null
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync; reboot
