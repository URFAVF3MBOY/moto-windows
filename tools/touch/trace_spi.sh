#!/system/bin/sh
T=/sys/kernel/tracing; [ -d $T/events ] || T=/sys/kernel/debug/tracing
O=/data/local/tmp/mw/spi_trace.txt
echo 0 > $T/tracing_on
echo > $T/trace
echo 32768 > $T/buffer_size_kb
for e in spi_transfer_start spi_transfer_stop; do
  echo "bus_num == 3" > $T/events/spi/$e/filter
  echo 1 > $T/events/spi/$e/enable
done
echo 1 > $T/tracing_on
cat /proc/ilitek/fw_upgrade
sleep 1
echo 0 > $T/tracing_on
for e in spi_transfer_start spi_transfer_stop; do echo 0 > $T/events/spi/$e/enable; echo 0 > $T/events/spi/$e/filter; done
cat $T/trace > $O; chmod 644 $O; wc -l $O
