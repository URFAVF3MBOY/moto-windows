#!/system/bin/sh
set -e
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
printf 'MWCPUPRB' > $D/cpu.hdr; head -c 4088 /dev/zero >> $D/cpu.hdr
$P write $D/cpu.hdr 200000000
sh $D/readlog.sh clear >/dev/null
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync; reboot
