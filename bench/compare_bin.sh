#!/bin/bash
# Regression check: same example output from two binaries in one engine.
# Usage: bench/compare_bin.sh <old binary> <new binary> [vm|eval; default vm]
# <old binary> may predate the VM-by-default switch: it gets --vm / no flag, the new one --vm / --eval.
# Examples with unseeded randomness / timings differ run to run; see bench/known-diffs.txt.
A=$(realpath "$1"); B=$(realpath "$2"); MODE=${3:-vm}; if [ "$MODE" = eval ]; then OLDF=""; NEWF="--eval"; else OLDF="--vm"; NEWF="--vm"; fi; cd "$(dirname "$0")/.."
same=0; diff=0; list=""
for f in $(find examples -name '*.rho' | grep -v -E 'interactive\.rho|network|_tmp|tcp_|udp_|net_module' | sort); do
  d=$(dirname $f); b=$(basename $f)
  a=$(cd $d && timeout 20 "$A" $OLDF "$b" 2>&1 </dev/null | head -c 20000)
  c=$(cd $d && timeout 20 "$B" $NEWF "$b" 2>&1 </dev/null | head -c 20000)
  if [ "$a" == "$c" ]; then same=$((same+1)); else diff=$((diff+1)); list="$list\n$f"; fi
done
echo "same=$same different=$diff"; echo -e "$list"
git checkout -- examples 2>/dev/null; git clean -fq -- examples
