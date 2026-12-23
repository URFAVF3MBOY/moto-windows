#!/system/bin/sh
O=/data/local/tmp/mw/ili_live.txt
rm -f $O
dmesg -w | grep --line-buffered ILITEK > $O &
P=$!
sleep 1
cat /proc/ilitek/debug_level
cat /proc/ilitek/fw_upgrade
sleep 3
cat /proc/ilitek/debug_level
sleep 1
kill $P 2>/dev/null
chmod 644 $O; wc -l $O
