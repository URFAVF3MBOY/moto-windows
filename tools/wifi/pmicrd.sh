#!/system/bin/sh
M=/data/local/tmp/mw/mmio
acc=$(printf %08x $(( (3 << 30) | ($1 << 24) | 0x$2 )))
$M w 1C8048C0 $acc > /dev/null
i=0; while [ $i -lt 50 ]; do s=0x$($M r 1C8048E8 | cut -d' ' -f2); [ $(( (s >> 1) & 7 )) = 6 ] && break; i=$((i+1)); done
d=$($M r 1C8048D4 | cut -d' ' -f2)
$M w 1C8048E4 1 > /dev/null
echo "sid $1 0x$2 = 0x${d#??????} (sta $s, $i polls)"
