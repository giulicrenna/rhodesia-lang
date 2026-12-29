#!/bin/bash
# Time every bench/*.rho (Evaluator via --eval, and the default VM) for each given binary, plus its .py twin.
# Usage: bench/bench.sh <binary>...
cd "$(dirname "$0")"
# best of 3, wall-clock seconds
secs() {
  local best=999999 s e t i
  for i in 1 2 3; do
    s=$(date +%s%N); "$@" >/dev/null 2>&1; e=$(date +%s%N)
    t=$(( (e - s) / 1000000 ))   # ms
    [ "$t" -lt "$best" ] && best=$t
  done
  echo "$best" | awk '{printf "%.2f", $1/1000}'
}
for rho in *.rho; do
  t=${rho%.rho}
  printf '%-8s' "$t"
  for bin in "$@"; do
    printf ' %s: eval=%.2f vm=%.2f |' "$(basename "$bin")" "$(secs "$bin" --eval "$rho")" "$(secs "$bin" "$rho")"
  done
  [ -f "$t.py" ] && printf ' python=%.2f' "$(secs python3 "$t.py")"
  echo
done
