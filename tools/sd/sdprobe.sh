#!/system/bin/sh
set -e
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
if [ "$1" = write ]; then printf 'MWSDPRB2' > $D/sd.hdr; else printf 'MWSDPRB1' > $D/sd.hdr; fi; head -c 4088 /dev/zero >> $D/sd.hdr
$P write $D/sd.hdr 200000000
sh $D/readlog.sh clear >/dev/null
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync; reboot
