#!/system/bin/sh
set -e
D=/data/local/tmp/mw
P=$D/physcopy
[ -x "$P" ] || { echo "no $P"; exit 1; }
grep -q "mem=7G" /proc/cmdline || { echo "mem=7G not on the kernel cmdline"; exit 1; }
[ -c /dev/mem ] || mknod /dev/mem c 1 1
head -c 4096 /dev/zero > $D/zero4k
$P write $D/zero4k 200000000
if [ -f $D/touchfw.bin ]; then
  $P write $D/touchfw.bin 23C000000
  $P verify $D/touchfw.bin 23C000000
else
  echo "no touchfw.bin: Windows starts without touch"
fi
F=/vendor/firmware
le32() { printf "\\$(printf %03o $(($1 & 255)))\\$(printf %03o $((($1 >> 8) & 255)))\\$(printf %03o $((($1 >> 16) & 255)))\\$(printf %03o $((($1 >> 24) & 255)))"; }
printf 'MWWIFIFW' > $D/wififw.hdr
for f in soc2_2_ram_mcu_1b_1_hdr.bin:230000000 soc2_2_ram_bt_1b_1_hdr.bin:230100000 \
         soc2_2_ram_wifi_1b_1_hdr.bin:230200000 WIFI_RAM_CODE_soc2_2_1b_1.bin:230300000; do
  $P write $F/${f%%:*} ${f#*:} > /dev/null
  le32 $(stat -c %s $F/${f%%:*}) >> $D/wififw.hdr
done
head -c 4072 /dev/zero >> $D/wififw.hdr
$P write $D/wififw.hdr 230F00000 > /dev/null
if [ -f $D/wifiinit.bin ]; then $P write $D/wifiinit.bin 230400000 > /dev/null
else $P write $D/zero4k 230400000 > /dev/null; fi
$P write $D/zero4k 230500000 > /dev/null
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync
reboot
