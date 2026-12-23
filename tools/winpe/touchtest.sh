#!/system/bin/sh
set -e
D=/data/local/tmp/mw; [ -c /dev/mem ] || mknod /dev/mem c 1 1
printf 'MWTOUCH1' > $D/touch.hdr; head -c 4088 /dev/zero >> $D/touch.hdr
$D/physcopy write $D/touch.hdr 200000000
sh $D/readlog.sh clear >/dev/null
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync; reboot
