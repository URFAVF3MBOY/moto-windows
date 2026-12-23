#!/system/bin/sh
D=/data/local/tmp/mw; P=$D/physcopy; [ -c /dev/mem ] || mknod /dev/mem c 1 1
case "$1" in
  write) head -c 4194304 /dev/urandom > $D/pat.bin
         $P write $D/pat.bin 200000000 && $P write $D/pat.bin 23F000000 ;;
  check) $P verify $D/pat.bin 200000000; $P verify $D/pat.bin 23F000000 ;;
esac
