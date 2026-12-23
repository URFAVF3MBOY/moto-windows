#!/bin/bash
export MSYS_NO_PATHCONV=1
R=C:/Users/you/Documents/moto-windows
n=$1; o=$((0x$2)); bits=($3); k=${#bits[@]}
f=$R/build-out/corpus/$n/kick0_in_e0000ac000.bin
w=$(od -An -tx4 -j $((0x5d00 + o)) -N4 "$f" | tr -d ' ')
for ((v = 0; v < (1 << k); v++)); do
  x=0; lab=""
  for ((j = 0; j < k; j++)); do (( (v >> j) & 1 )) && { x=$(( x | (1 << ${bits[j]}) )); lab="$lab+${bits[j]}"; }; done
  nw=$(printf '%08x' $(( 0x$w ^ x )))
  le=$(echo $nw | sed 's/\(..\)\(..\)\(..\)\(..\)/\4\3\2\1/')
  out=$(bash $R/tools/gpu/capture/usctry2.sh $n "$(printf '%x' $o)=$le" 2>&1 | grep -v pushed)
  buf=$(echo "$out" | grep after | sed 's/buffer after: *//; s/55555555/__/g')
  flt=$(echo "$out" | grep -q '8000000900:' && echo FAULT)
  printf '%-16s %s  %s %s\n' "${lab:-base}" $nw "$buf" "$flt"
done
