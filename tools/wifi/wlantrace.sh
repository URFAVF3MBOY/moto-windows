#!/system/bin/sh
T=/sys/kernel/tracing; G=wlan_drv_gen4m_6855
echo 0 > $T/tracing_on; echo > $T/trace; echo > $T/kprobe_events
add() { echo "$1" >> $T/kprobe_events || { echo "failed: $1"; cat $T/error_log | tail -2; exit 1; }; }
add "p:rw $G:kalDevRegWrite a=%x1:x32 v=%x2:x32"
add "p:rr $G:kalDevRegRead a=%x1:x32"
add "p:pw $G:kalDevPortWrite port=%x1:x16 len=%x2:u32 d=+0(%x3):x8[64] e=+64(%x3):x8[64]"
add "p:sc $G:wlanImageSectionConfig addr=%x1:x32 len=%x2:x32 mode=%x3:x32"
add "p:emi $G:wlanDownloadEMISection"
add "p:fwstart $G:wlanConfigWifiFunc"
add "p:stptx wmt_drv:mtk_wcn_consys_stp_btif_tx len=%x1:u32 d=+0(%x0):x8[64] e=+64(%x0):x8[64]"
add "p:stprx wmt_drv:mtk_wcn_stp_parser_data len=%x1:u32 d=+0(%x0):x8[64] e=+64(%x0):x8[64]"
add "p:hwon wmt_drv:mtk_wcn_consys_hw_pwr_on"
echo 65536 > $T/buffer_size_kb
cmd wifi set-wifi-enabled disabled; cmd bluetooth_manager disable >/dev/null
i=0; while [ $i -lt 90 ]; do [ "$(/data/local/tmp/mw/mmio r 1C001E04 | cut -d' ' -f2)" = 00000012 ] && break; sleep 1; i=$((i+1)); done
echo "CONNSYS off after $i s"
echo 1 > $T/events/kprobes/enable; echo 1 > $T/tracing_on
cmd wifi set-wifi-enabled enabled; sleep 15
echo 0 > $T/tracing_on; cat $T/trace > /data/local/tmp/mw/wl.txt; echo 0 > $T/events/kprobes/enable; echo > $T/kprobe_events
cmd bluetooth_manager enable >/dev/null
wc -l /data/local/tmp/mw/wl.txt; cmd wifi status | head -1
