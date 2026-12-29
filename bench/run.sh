#!/bin/bash
# Compara Rhodesia VM (default, sin --eval) vs Python en cada caso de banco
# de pruebas de bench/*.rho que tenga un bench/*.py gemelo.
# Mide el mejor de N pasadas y declara el ganador (tiempo menor) de cada caso.
# Usage: run.sh [rhodesia_binary] [python]
set -u
cd "$(dirname "$0")"

RH=${1:-}
if [ -z "$RH" ]; then
    for cand in "../build/rhodesia" "./rhodesia" "/usr/local/bin/rhodesia"; do
        if [ -x "$cand" ]; then RH="$cand"; break; fi
    done
fi
if [ -z "$RH" ]; then
    echo "rhodesia binary not found. Pass path as arg 1 (or build it)." >&2
    exit 1
fi

PY=${2:-python3}
if ! command -v "$PY" >/dev/null 2>&1; then PY=python; fi
if ! command -v "$PY" >/dev/null 2>&1; then
    echo "python not found. Pass path as arg 2." >&2
    exit 1
fi

RUNS=${BENCH_RUNS:-3}

# best of RUNS, wall-clock seconds
secs() {
    local best=999999 s e t i
    for i in $(seq 1 "$RUNS"); do
        s=$(date +%s%N); "$@" >/dev/null 2>&1; e=$(date +%s%N)
        t=$(( (e - s) / 1000000 ))   # ms
        [ "$t" -lt "$best" ] && best=$t
    done
    awk -v b="$best" 'BEGIN{printf "%.3f", b/1000}'
}

printf '%-12s %12s %12s %s\n' "case" "rhodesia_vm" "python" "winner"
printf '%-12s %12s %12s %s\n' "----" "------------" "------------" "------"

for rho in *.rho; do
    [ -f "$rho" ] || continue
    name=${rho%.rho}
    [ -f "$name.py" ] || continue

    tvm=$(secs "$RH" "$rho")
    tpy=$(secs "$PY" "$name.py")

    winner=$(awk -v a="$tvm" -v b="$tpy" 'BEGIN{
        if (a < b) print "Rhodesia VM"; else if (b < a) print "Python"; else print "tie"
    }')
    printf '%-12s %12s %12s %s\n' "$name" "$tvm" "$tpy" "$winner"
done
