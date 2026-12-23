#!/system/bin/sh
D=/data/local/tmp/mw
N=${1:-40}
i=0
while [ $i -lt $N ]; do
    echo "$i $($D/mtgauge 5 dump 34 | sed -n 4p) $(cat /sys/class/power_supply/battery/status)"
    i=$((i + 1))
    sleep 1
done > $D/pg.log 2>&1
