#!/system/bin/sh
set -e
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
grep -q "mem=7G" /proc/cmdline || { echo "mem=7G kernel needed"; exit 1; }
$P write $D/preload.bin 200000000
printf '\001\000\000\000\000\000\000\000' > $D/menuflag.bin; head -c 4088 /dev/zero >> $D/menuflag.bin
dd if=$D/preload.bin bs=4096 count=1 2>/dev/null > $D/hdr.bin
dd if=$D/menuflag.bin of=$D/hdr.bin bs=1 seek=24 count=8 conv=notrunc 2>/dev/null
$P write $D/hdr.bin 200000000
sh $D/readlog.sh clear >/dev/null
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync; reboot
