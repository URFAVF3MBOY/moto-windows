#!/system/bin/sh
T=/sys/kernel/tracing; G=wlan_drv_gen4m_6855; D=/data/local/tmp/mw; W=${1:-25}
echo 0 > $T/tracing_on; echo > $T/trace; echo > $T/kprobe_events
add() { echo "$1" >> $T/kprobe_events || { echo "failed: $1"; tail -2 $T/error_log; exit 1; }; }
B='+24(%x1)'
add "p:c0 $G:halWpdmaWriteCmd len=+20(%x1):u16 a=+0($B):x8[64] b=+64($B):x8[64] c=+128($B):x8[64] d=+192($B):x8[64] e=+256($B):x8[64] f=+320($B):x8[64] g=+384($B):x8[64] h=+448($B):x8[64]"
add "p:c1 $G:halWpdmaWriteCmd a=+512($B):x8[64] b=+576($B):x8[64] c=+640($B):x8[64] d=+704($B):x8[64] e=+768($B):x8[64] f=+832($B):x8[64] g=+896($B):x8[64] h=+960($B):x8[64]"
add "p:c2 $G:halWpdmaWriteCmd a=+1024($B):x8[64] b=+1088($B):x8[64] c=+1152($B):x8[64] d=+1216($B):x8[64] e=+1280($B):x8[64] f=+1344($B):x8[64] g=+1408($B):x8[64] h=+1472($B):x8[64]"
add "p:c3 $G:halWpdmaWriteCmd a=+1536($B):x8[64] b=+1600($B):x8[64] c=+1664($B):x8[64] d=+1728($B):x8[64] e=+1792($B):x8[64] f=+1856($B):x8[64] g=+1920($B):x8[64] h=+1984($B):x8[64]"
add "p:c4 $G:halWpdmaWriteCmd a=+2048($B):x8[64]"
add "p:m $G:halWpdmaWriteCmd type=+16(%x1):u32 txd=+108(%x1):u32 txp=+112(%x1):u32 a=+0(+120(%x1)):x8[64] b=+0(+128(%x1)):x8[64] c=+64(+128(%x1)):x8[64] d=+128(+128(%x1)):x8[64]"
add "p:rm $G:nicRxProcessMgmtPacket a=+0($B):x8[64] b=+64($B):x8[64] c=+128($B):x8[64] d=+192($B):x8[64]"
add "p:rd $G:nicRxProcessDataPacket a=+0($B):x8[64] b=+64($B):x8[64]"
add "p:ev $G:nicRxProcessEventPacket a=+0($B):x8[64] b=+64($B):x8[64] c=+128($B):x8[64] d=+192($B):x8[64]"
echo 65536 > $T/buffer_size_kb
cmd wifi set-wifi-enabled disabled; cmd bluetooth_manager disable > /dev/null
i=0; while [ $i -lt 90 ]; do [ "$($D/mmio r 1C001E04 | cut -d' ' -f2)" = 00000012 ] && break; sleep 1; i=$((i+1)); done
echo "CONNSYS off after $i s"
echo 1 > $T/events/kprobes/enable; echo 1 > $T/tracing_on
cmd wifi set-wifi-enabled enabled; sleep $W
echo 0 > $T/tracing_on; cat $T/trace > $D/ct.txt; echo 0 > $T/events/kprobes/enable; echo > $T/kprobe_events
cmd bluetooth_manager enable > /dev/null
cmd wifi status | head -1; wc -l $D/ct.txt
