#!/bin/bash
export MSYS_NO_PATHCONV=1
R=C:/Users/you/Documents/moto-windows
n=$1; off=$((0x$2)); nw=$3; first=${4:-0}; last=${5:-$((nw*32-1))}
f=$R/build-out/corpus/$n/kick0_in_e0000ac000.bin
for b in $(seq $first $last); do
  wi=$((b/32)); bit=$((b%32)); o=$((off + wi*4))
  w=$(od -An -tx4 -j $((0x5d00 + o)) -N4 "$f" | tr -d ' ')
  nwv=$(printf '%08x' $(( 0x$w ^ (1<<bit) )))
  le=$(echo $nwv | sed 's/\(..\)\(..\)\(..\)\(..\)/\4\3\2\1/')
  out=$(bash $R/tools/gpu/capture/usctry2.sh $n "$(printf '%x' $o)=$le" 2>&1 | grep -v pushed)
  buf=$(echo "$out" | grep after | sed 's/buffer after: *//')
  flt=$(echo "$out" | grep -q '8000000900:' && echo FAULT)
  oth=$(echo "$out" | grep -E '^  [0-9a-f]+: ' | grep -vE '^  (8000000000|8000067000|8000068000):' | sed 's/ words differ//' | tr -d '\n')
  printf 'w%d.b%-2d %s  %s %s %s\n' $wi $bit $nwv "$buf" "$flt" "$oth"
done
