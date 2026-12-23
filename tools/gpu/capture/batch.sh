#!/bin/bash
export MSYS_NO_PATHCONV=1
R=C:/Users/you/Documents/moto-windows
USC_VA=${USC_VA:-e0000b1d00}
W=/data/local/tmp/mw
TMP=$R/build-out/usctry; mkdir -p $TMP
n=$1; mode=$2; [ "$mode" = list ] || off=$((0x$3))
f=$R/build-out/corpus/$n/kick0_in_e0000ac000.bin
word() { od -An -tx4 -j $((0x5d00 + $1)) -N4 "$f" | tr -d ' '; }
le() { echo $1 | sed 's/\(..\)\(..\)\(..\)\(..\)/\4\3\2\1/'; }
L=$TMP/batch.lab; P=$TMP/batch.txt
echo base > $L; echo - > $P
add() {
  echo "$1 $3" >> $L
  printf '%x=%s\n' $((0x$USC_VA + $2)) $(le $3) >> $P
}
case $mode in
  scan) for ((b = 0; b < $4 * 32; b++)); do
          o=$((off + (b / 32) * 4)); w=$(word $o)
          add "w$((b / 32)).b$((b % 32))" $o $(printf '%08x' $(( 0x$w ^ (1 << (b % 32)) )))
        done ;;
  combo) bits=($4); k=${#bits[@]}; w=$(word $off)
        for ((v = 1; v < (1 << k); v++)); do
          x=0; lab=""
          for ((j = 0; j < k; j++)); do (( (v >> j) & 1 )) && { x=$(( x | (1 << ${bits[j]}) )); lab="$lab+${bits[j]}"; }; done
          add "$lab" $off $(printf '%08x' $(( 0x$w ^ x )))
        done ;;
  words) shift 3; for w in "$@"; do add "$w" $off $w; done ;;
  list) while read -r lab spec; do
          [ -z "$lab" ] && continue
          echo "$lab" >> $L; line=""
          for t in $(echo "$spec" | tr ',' ' '); do
            if [[ $t == *^* ]]; then o=$((0x${t%%^*})); v=$(printf '%08x' $(( 0x$(word $o) ^ 0x${t#*^} )))
            else o=$((0x${t%%:*})); v=${t#*:}; fi
            line="$line${line:+,}$(printf '%x' $((0x$USC_VA + o)))=$(le $v)"
          done
          echo "$line" >> $P
        done < "$3" ;;
esac
adb push "$R/build-out/corpus/$n.spv" $P $W/capture/ >/dev/null 2>&1
total=$(wc -l < $P); : > $TMP/batch.out
while [ $(wc -l < $TMP/batch.out) -lt $total ]; do
  start=$(wc -l < $TMP/batch.out)
  adb shell "cd $W/capture && VKFILL_FILL=${VKFILL_FILL:-55} VKFILL_BATCH_START=$start VKFILL_GROUPS=${VKFILL_GROUPS:-4} VKFILL_PRINT=${VKFILL_PRINT:-17} VKFILL_BATCH=$W/capture/batch.txt PVRHOOK_NODUMP=1 PVRHOOK_DIR=$W/cap LD_PRELOAD=\$PWD/pvrhook.so timeout 600 ./vkfill $n.spv" \
    | tr -d '\r' | grep -E '^R ' >> $TMP/batch.out
  if [ $(wc -l < $TMP/batch.out) -eq $start ]; then
    tries=$((tries + 1)); [ $tries -gt 5 ] && { echo "(no progress at line $start)"; break; }; sleep 2
  else tries=0; fi
done
paste -d' ' $L <(sed 's/^R [0-9]* //; s/^LOST.*/LOST/' $TMP/batch.out) | sed 's/55555555/__/g; s/ 00000000 00000000 / . /; s/ a0000\([0-9a-f][0-9a-f][0-9a-f]\)/ @\1/g' | awk '{printf "%-18s", $1; $1=""; print}'
