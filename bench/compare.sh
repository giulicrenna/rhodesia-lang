#!/bin/bash
# Compare tree-walking Evaluator (--eval) vs the default VM output on every non-interactive example.
# Usage: bench/compare.sh <rhodesia binary>
R=$(realpath "$1"); cd "$(dirname "$0")/.."
same=0; diff=0; vmfail=0; list=""
for f in $(find examples -name '*.rho' | grep -v -E 'interactive\.rho|network|_tmp' | sort); do
  a=$(cd "$(dirname $f)" && timeout 20 "$R" --eval "$(basename $f)" 2>&1 </dev/null | head -c 20000)
  b=$(cd "$(dirname $f)" && timeout 20 "$R" "$(basename $f)" 2>&1 </dev/null | head -c 20000)
  if [ "$a" == "$b" ]; then same=$((same+1)); else
    diff=$((diff+1)); list="$list\n$f"; fi
done
echo "same=$same different=$diff"; echo -e "$list"
