#!/system/bin/sh
set -e
D=/data/local/tmp/mw
BLOB=${1:-$D/preload.bin}
P=$D/physcopy
[ -f "$BLOB" ] || { echo "no $BLOB"; exit 1; }
[ -x "$P" ] || { echo "no $P"; exit 1; }

if grep -E "^ *2[0-9a-f]{8}-[0-9a-f]+ : System RAM" /proc/iomem >/dev/null; then
  echo "RAM above 0x200000000 is in use by Linux - is the mem=7G kernel running?"; exit 1
fi
grep -q "mem=7G" /proc/cmdline || { echo "mem=7G not on the kernel cmdline"; exit 1; }
[ -c /dev/mem ] || mknod /dev/mem c 1 1

$P write "$BLOB" 200000000
$P verify "$BLOB" 200000000
if [ -f $D/touchfw.bin ]; then
  $P write $D/touchfw.bin 23C000000
  $P verify $D/touchfw.bin 23C000000
fi
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0
sync
reboot
