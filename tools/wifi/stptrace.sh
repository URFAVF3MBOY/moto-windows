#!/system/bin/sh
T=/sys/kernel/tracing
case "$1" in
on)
  echo 0 > $T/tracing_on; echo > $T/trace
  echo > $T/kprobe_events
  echo 'p:stptx wmt_drv:mtk_wcn_consys_stp_btif_tx len=%x1:u32 d=+0(%x0):x8[64] e=+64(%x0):x8[64]' >> $T/kprobe_events || exit 1
  echo 'p:stprx wmt_drv:mtk_wcn_stp_parser_data len=%x1:u32 d=+0(%x0):x8[64] e=+64(%x0):x8[64]' >> $T/kprobe_events || exit 1
  echo 'p:hwon wmt_drv:mtk_wcn_consys_hw_pwr_on' >> $T/kprobe_events
  echo 'p:swinit wmt_drv:mtk_wcn_soc_sw_init' >> $T/kprobe_events
  echo 16384 > $T/buffer_size_kb
  echo 1 > $T/events/kprobes/enable; echo 1 > $T/tracing_on; echo armed;;
off)
  echo 0 > $T/tracing_on; cat $T/trace > /data/local/tmp/mw/kp.txt; echo 0 > $T/events/kprobes/enable; echo > $T/kprobe_events
  wc -l /data/local/tmp/mw/kp.txt;;
esac
