#!/system/bin/sh
T=/sys/kernel/tracing; G=wlan_drv_gen4m_6855; D=/data/local/tmp/mw; W=${2:-12}
echo 0 > $T/tracing_on; echo > $T/trace; echo > $T/kprobe_events
B='+24(%x1)'; i=0
while [ $i -lt 9 ]; do
  o=$((i*256))
  l="p:q$i $G:halWpdmaWriteCmd len=+20(%x1):u16"
  if [ $i -lt 8 ]; then l="$l a=+$o($B):x8[64] b=+$((o+64))($B):x8[64] c=+$((o+128))($B):x8[64] d=+$((o+192))($B):x8[64]"; else l="$l a=+$o($B):x8[64]"; fi
  echo "$l" >> $T/kprobe_events || { echo "failed: $l"; exit 1; }
  i=$((i+1))
done
echo 32768 > $T/buffer_size_kb
cmd wifi set-wifi-enabled disabled; cmd bluetooth_manager disable > /dev/null
i=0; while [ $i -lt 60 ]; do [ "$($D/mmio r 1C001E04 | cut -d' ' -f2)" = 00000012 ] && break; sleep 1; i=$((i+1)); done
echo "CONNSYS off after $i s"
echo 1 > $T/events/kprobes/enable; echo 1 > $T/tracing_on
cmd wifi set-wifi-enabled enabled; sleep $W
echo 0 > $T/tracing_on; cat $T/trace > $1; echo 0 > $T/events/kprobes/enable; echo > $T/kprobe_events
cmd bluetooth_manager enable > /dev/null
cmd wifi status | grep -oE "Tx Link speed: [0-9]+Mbps|RSSI: -[0-9]+" | head -2; wc -l < $1
