#!/system/bin/sh
set -e
D=/data/local/tmp/mw; [ -c /dev/mem ] || mknod /dev/mem c 1 1
printf 'MWBANDS1' > $D/bands.hdr; head -c 4088 /dev/zero >> $D/bands.hdr
$D/physcopy write $D/bands.hdr 200000000
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync; reboot
