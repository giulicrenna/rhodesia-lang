#!/bin/bash
# Show the first differing line (--eval vs the default VM) for the given example files.
# Usage: bench/firstdiff.sh <binary> <example.rho>...
R=$1; shift; cd "$(dirname "$0")/.."
for f in "$@"; do
  d=$(dirname $f); b=$(basename $f)
  echo "== $f"
  diff <(cd $d && timeout 20 "$R" --eval "$b" 2>&1 </dev/null) <(cd $d && timeout 20 "$R" "$b" 2>&1 </dev/null) | head -${N:-6} | cut -c1-200
done
git checkout -- examples 2>/dev/null; git clean -fq -- examples
