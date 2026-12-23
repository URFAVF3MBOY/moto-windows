#!/system/bin/sh
P=/data/local/tmp/mw/physcopy; T=/data/local/tmp/gs
rd() { $P read $1 0x1000 $T.bin >/dev/null; for o in $2; do printf "%s+%s=%s  " $1 $o $(xxd -s 0x$o -l 4 -e $T.bin | cut -d' ' -f2); done; echo; }
rd 1C001000 "EB8 EBC EC0 EC4 EC8 F30 F3C F40 6AC"
rd 13FA0000 "8 C 10 14 38 3C 40 44"
rd 13F91000 "34 48"
rd 10001000 "CA0 CAC C60 C6C"
