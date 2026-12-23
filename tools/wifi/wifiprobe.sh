#!/system/bin/sh
set -e
D=/data/local/tmp/mw; P=$D/physcopy; F=/vendor/firmware; [ -c /dev/mem ] || mknod /dev/mem c 1 1
le32() { printf "\\$(printf %03o $(($1 & 255)))\\$(printf %03o $((($1 >> 8) & 255)))\\$(printf %03o $((($1 >> 16) & 255)))\\$(printf %03o $((($1 >> 24) & 255)))"; }
if [ "$1" = patch ]; then
  printf 'MWWIFI02' > $D/wifi.hdr
  for p in mcu:230000000 bt:230100000 wifi:230200000; do
    f=$F/soc2_2_ram_${p%%:*}_1b_1_hdr.bin
    $P write $f ${p#*:}
    le32 $(stat -c %s $f) >> $D/wifi.hdr
  done
  f=$F/WIFI_RAM_CODE_soc2_2_1b_1.bin
  $P write $f 230300000
  le32 $(stat -c %s $f) >> $D/wifi.hdr
  head -c 4072 /dev/zero >> $D/wifi.hdr
  if [ -f $D/wifiinit.bin ]; then $P write $D/wifiinit.bin 230400000; else head -c 4096 /dev/zero > $D/zero4k; $P write $D/zero4k 230400000; fi
  head -c 4096 /dev/zero > $D/zero4k; if [ -f $D/wificonn.bin ]; then $P write $D/wificonn.bin 230500000; else $P write $D/zero4k 230500000; fi
else
  printf 'MWWIFI01' > $D/wifi.hdr; head -c 4088 /dev/zero >> $D/wifi.hdr
fi
$P write $D/wifi.hdr 200000000
xxd -l 32 $D/wifi.hdr 2>/dev/null || true
sh $D/readlog.sh clear >/dev/null
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync; reboot
