#!/system/bin/sh
O=/data/local/tmp/mw/poff-$(date +%Y%m%d-%H%M%S); mkdir -p $O
cat /proc/pl_lk > $O/pl_lk 2>/dev/null
cat /proc/bootinfo > $O/bootinfo 2>/dev/null
cat /proc/cmdline > $O/cmdline
dmesg > $O/dmesg 2>/dev/null
echo "== PMIC status (pl_lk)"
grep -a -i -E 'poff|pon|boot.?reason|power.?off|uvlo|wdt|rgu|long.?press|thermal|ocp|ovp' $O/pl_lk | head -40
echo "== bootinfo"
cat $O/bootinfo
echo "== cmdline boot reason"
tr ' ' '\n' < $O/cmdline | grep -i -E 'reason|bootmode|poweroff|pwr'
echo "== MT6375 charger device tree"
for d in $(grep -l -r -a 'mt6375-chg' /sys/firmware/devicetree/base --include=compatible 2>/dev/null); do
  n=${d%/compatible}; echo "$n"
  for p in $n/*; do [ -f "$p" ] && echo "  ${p##*/} = $(od -An -tx1 "$p" | tr -s ' ' | head -c 80)"; done
done
echo "saved in $O"
