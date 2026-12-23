#!/system/bin/sh
D=/data/local/tmp/mw; O=$D/cpu; mkdir -p $O
[ -c /dev/mem ] || mknod /dev/mem c 1 1
for p in /sys/devices/system/cpu/cpufreq/policy*; do
  echo "== ${p##*/}: cpus $(cat $p/related_cpus) cur $(cat $p/scaling_cur_freq) min $(cat $p/scaling_min_freq) max $(cat $p/scaling_max_freq) gov $(cat $p/scaling_governor)"
  echo "   freqs: $(cat $p/scaling_available_frequencies)"
done
for z in /sys/class/thermal/thermal_zone*; do
  t=$(cat $z/type); case $t in *cpu*|*soc*|*ap*|mtktscpu*) echo "temp $t $(cat $z/temp)";; esac
done 2>/dev/null
$D/physcopy read 11B000 0x2000 $O/csram.bin > /dev/null && echo "saved $O/csram.bin"
