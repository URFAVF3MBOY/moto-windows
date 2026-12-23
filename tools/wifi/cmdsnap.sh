#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; W=${1:-25}
cmd wifi set-wifi-enabled disabled; cmd bluetooth_manager disable > /dev/null
i=0; while [ $i -lt 90 ]; do [ "$($D/mmio r 1C001E04 | cut -d' ' -f2)" = 00000012 ] && break; sleep 1; i=$((i+1)); done
echo "CONNSYS off after $i s"
cmd wifi set-wifi-enabled enabled; sleep $W
cmd wifi status | head -3
$P read be000000 0x600000 $D/dma.bin
cmd bluetooth_manager enable > /dev/null
